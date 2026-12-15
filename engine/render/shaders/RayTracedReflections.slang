// Ray-traced reflections (RayTracedReflections.h, docs/REFLECTIONS.md): the hardware ray source of stochastic
// screen-space reflections (SSRStochastic.slang). Per trace pixel it follows the same GGX visible-normal ray the
// screen-space march would (SSRStochasticRays.slang), against the hardware ray-traced scene (RayTracingScene), and
// writes the ray with the radiance it met. SSR's ray reuse, temporal accumulation and guided upsample then integrate
// the lobe exactly as for screen rays, so rough surfaces get blurred reflections and the roughness fade is SSR's;
// on-screen hits there take the lit scene colour, the rest this pass's shading.
//
// A hit is shaded as DDGI's hardware rays shade theirs (RayTracedHitShading.slang): the instance's material (textured
// where the build and device allow), the sun with a shadow ray and the cloud shadow map, unshadowed local lights, and
// for indirect light the DDGI volume's irradiance (DDGIForward.slang), or the sky's where no volume covers the hit. A
// ray that meets a back face, or leaves below the horizon without a hit, is a miss (the environment reflection
// stands): the traced scene does not hold the ground beyond its range, nor the inside of closed meshes.
//
// Lanes (pass.parameters): SSRStochastic.slang's 0..6; 7 x maximum ray distance (0 unlimited), y the angle one
// full-resolution pixel spans (radians, for texture footprints).
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "ScreenSpaceGuideCommon.slang"
#include "EnvironmentBRDF.slang"
#include "ReflectionLobes.slang"

static const float PI = 3.14159265358979;

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> rayOutput : register(u2, space0);
[[vk::binding(3, 0)]] [format("rgba16f")] RWTexture2D<float4> radianceOutput : register(u3, space0);
// Bindings 4 (lights), 5 and 6 (the traced scene) and set 4 (hit textures): RayTracedHitShading.slang, RayTracedScene.slang.
[[vk::binding(7, 0)]] Sampler2D guideTexture : register(t7, space0);
// SSRCommon.slang's screen-march helpers name it; this pass does not march.
[[vk::binding(8, 0)]] Sampler2D depthTexture : register(t8, space0);
// The sky lighting atlas: the sky's cached irradiance quadrature and the cloud shadow map.
[[vk::binding(13, 0)]] Sampler2D skyQuadratureTexture : register(t13, space0);
#define PLUTO_CLOUD_SHADOW_ATLAS skyQuadratureTexture
#define PLUTO_SKY_LIGHTING_ATLAS skyQuadratureTexture
#define PLUTO_SKY_QUADRATURE_TEXTURE 1

#include "SSRCommon.slang"
#include "SSRStochasticRays.slang"
#include "../include/PlutoGE/render/PhysicalSkyLayout.h"
#include "CloudOcclusion.slang"

// Mirrors RayTracedReflectionEnvironment (RayTracedReflections.cpp). The physical-sky lanes keep the names
// PhysicalSkyEnvironment.slang expects, so misses see exactly the sky the geometry pass reflected.
[[vk::binding(1, 0)]] cbuffer RayTracedReflectionEnvironment : register(b1, space0)
{
    float4 physicalSkyParameters[PLUTO_SKY_LANE_COUNT];
    float4 physicalSkySettings; // x enabled, y exposure, z ambient scale, w 1 when the sky lighting atlas is filled
    float4 reflectionAmbient;   // x flat ambient radiance (without the physical sky)
    CloudOcclusionParameters reflectionClouds;
};

#include "PhysicalSkyEnvironment.slang"
// Hits take indirect light from the DDGI volume when one ran this frame (zero coverage otherwise).
#include "DDGIForward.slang"
#include "RayTracedScene.slang"
#include "RayTracedHitShading.slang"

static const float ReflectionRayBias = 0.002;
// Hits brighter than this (luminance) are clamped: a lone mirror ray onto a small emitter would otherwise flicker as the
// camera moves.
static const float ReflectionHitClamp = 64.0;

// The clear sky a ray leaving the scene meets, with the clouds over `origin` replacing what they block. The directional
// light owns the sun disc (the geometry pass's specular term), as in every environment reflection.
float3 reflectionSky(float3 origin, float3 direction)
{
    const float3 clear = physicalSkySettings.x > 0.5 ? samplePhysicalSkyEnvironment(direction, 0.0) * physicalSkySettings.z
                                                     : float3(reflectionAmbient.x);
    const CloudLighting cloud = evaluateCloudLighting(reflectionClouds, origin, float3(0.0, 1.0, 0.0));
    return cloudySky(clear, cloudOvercastRadiance(cloud.overcast, direction), cloud);
}

// Indirect diffuse light at a hit, as mean radiance (times albedo): the DDGI volume where it covers the hit, otherwise
// the open sky. The sky overestimates hits in enclosed spaces, but only those the volume does not reach.
float3 hitAmbient(float3 position, float3 normal, float3 direction)
{
    float coverage;
    const float3 probes = ddgiForwardIrradiance(position, normal, -direction, coverage);
    if (coverage >= 1.0)
        return probes;
    const float3 clear = physicalSkySettings.x > 0.5 ? samplePhysicalSkyIrradiance(normal) * physicalSkySettings.z
                                                     : float3(reflectionAmbient.x);
    const CloudLighting cloud = evaluateCloudLighting(reflectionClouds, position, float3(0.0, 1.0, 0.0));
    const float3 sky = cloudySky(clear, cloudOvercastRadiance(cloud.overcast, normal), cloud);
    return lerp(sky, probes, saturate(coverage));
}

struct ReflectionHit
{
    float3 radiance;
    float distance;
    bool valid; // false: keep the environment reflection
    bool sky;   // the ray left the scene
};

ReflectionHit traceReflection(float3 origin, float3 direction, float footprintSpread)
{
    ReflectionHit result;
    result.radiance = 0.0;
    result.distance = 0.0;
    result.valid = false;
    result.sky = false;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = pass.parameters[7].x > 0.0 ? pass.parameters[7].x : PLUTO_RT_MAX_DISTANCE;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, PLUTO_RT_MASK_STATIC, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            foliageRandom(origin, direction, query.CandidateTriangleRayT()) < instances[query.CandidateInstanceID()].foliage.a)
            query.CommitNonOpaqueTriangleHit();
    }
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        // Below the horizon the traced scene has simply run out (terrain and far geometry beyond its range).
        if (direction.y < 0.0 || ray.TMax < PLUTO_RT_MAX_DISTANCE)
            return result;
        result.radiance = reflectionSky(origin, direction);
        result.valid = true;
        result.sky = true;
        return result;
    }
    const RayTracedInstance instance = instances[query.CommittedInstanceID()];
    const bool foliage = instance.foliage.a < 1.0;
    // Inside a closed mesh (the receiver's own, through a bias too small for it): nothing sensible to show.
    if (!foliage && !query.CommittedTriangleFrontFace())
        return result;
    const float distance = query.CommittedRayT();
    const float3 corners[3] = query.CommittedGetIntersectionTriangleVertexPositions();
    const float3 objectNormal = cross(corners[1] - corners[0], corners[2] - corners[0]);
    const float3 worldNormal = mul(objectNormal, (float3x3)query.CommittedWorldToObject3x4());
    const float normalLength = length(worldNormal);
    float3 normal = normalLength > 1.0e-12 ? worldNormal / normalLength : -direction;
    if (dot(normal, direction) > 0.0) normal = -normal;
    const float3 position = origin + direction * distance;
    float3 albedo = instance.albedo.rgb;
    float3 emission = instance.emission.rgb;
#ifdef PLUTO_RT_TEXTURED_HITS
    if (any(instance.geometry != 0u))
    {
        const float3x4 objectToWorld = query.CommittedObjectToWorld3x4();
        const float3 worldEdge1 = mul(objectToWorld, float4(corners[1] - corners[0], 0.0));
        const float3 worldEdge2 = mul(objectToWorld, float4(corners[2] - corners[0], 0.0));
        const float footprint = distance * footprintSpread / max(abs(dot(normal, direction)), 0.1);
        texturedSurface(instance, query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                        length(cross(worldEdge1, worldEdge2)), footprint, albedo, emission);
    }
#endif
    float3 radiance = emission + albedo * (rayTracedDirectLight(reflectionClouds, position, normal) +
                                           hitAmbient(position, normal, direction));
    if (foliage)
        radiance += instance.foliage.rgb * rayTracedDirectLight(reflectionClouds, position, -normal);
    const float luminance = dot(radiance, float3(0.2126, 0.7152, 0.0722));
    if (luminance > ReflectionHitClamp)
        radiance *= ReflectionHitClamp / luminance;
    result.radiance = radiance;
    result.distance = distance;
    result.valid = true;
    return result;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void traceMain(uint3 id : SV_DispatchThreadID)
{
    const int2 pixel = int2(id.xy);
    if (any(pixel >= traceSize())) return;
    const Receiver receiver = loadReceiver(guideTexture, pixel);
    float3 ray;
    if (!receiver.traced || !sampleReflectionRay(receiver, pixel, ray))
    {
        rayOutput[pixel] = 0.0;
        radianceOutput[pixel] = 0.0;
        return;
    }
    // World space for the traced scene; the view matrix is rigid, so distances carry over unchanged.
    const float3x3 viewToWorld = transpose((float3x3)pass.view);
    const float3 position = pass.cameraPosition.xyz + mul(viewToWorld, receiver.position);
    const float3 normal = normalize(mul(viewToWorld, receiver.normal));
    const float3 direction = normalize(mul(viewToWorld, ray));
    // The ray stands for a cone a full-resolution pixel wide, widened by its lobe (texture footprints).
    const float spread = pass.parameters[7].y * 2.0 + receiver.roughness * receiver.roughness;
    // Off the surface along its normal, scaled with distance: depth precision falls with it.
    const float bias = ReflectionRayBias * (1.0 + length(receiver.position) * 0.01);
    const float3 origin = position + normal * bias;
    const ReflectionHit hit = traceReflection(origin, direction, spread);
    float travel = MissTravel;
    if (hit.valid && hit.sky)
        travel = SkyTravel;
    else if (hit.valid)
    {
        // Measured from where SSR reconstructs rays (the receiver lifted by the start offset), so the reuse stage
        // finds the hit point it was given.
        const float start = max(pass.parameters[0].w, 0.001);
        const float3 hitPoint = origin + direction * hit.distance;
        travel = max(dot(hitPoint - (position + normal * start), direction), 0.0);
    }
    rayOutput[pixel] = float4(encodeOctahedral(ray), travel, 1.0);
    radianceOutput[pixel] = float4(hit.radiance, 1.0);
}
