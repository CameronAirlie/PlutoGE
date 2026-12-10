// Ray-traced reflections (RayTracedReflections.h, docs/REFLECTIONS.md): one mirror ray per smooth pixel against the
// hardware ray-traced scene (RayTracingScene), replacing the share of the environment reflection the pixel's traced lobe
// owns (ReflectionLobes.slang) with what the ray meets. Runs before screen-space reflections, which then correct it
// further where the screen holds the reflected surface (the screen also has skinned and moving geometry the traced
// scene leaves out).
//
// Follows the environment-specular replacement contract (ScreenSpaceLighting): writes the scene colour with the
// reflection replaced, and the new environment specular (alpha its sky share), so later passes see what the colour holds.
//
// A hit is shaded as DDGI's hardware rays shade theirs (RayTracedHitShading.slang): the instance's material (textured
// where the build and device allow), the sun with a shadow ray and the cloud shadow map, unshadowed local lights, and
// for indirect light the DDGI volume's irradiance (DDGIForward.slang), or the sky's where no volume covers the hit. A
// ray that meets a back face, or leaves below the horizon without a hit, keeps the environment reflection: the traced
// scene does not hold the ground beyond its range, nor the inside of closed meshes.
//
// Effect lanes (pass.parameters): 0 x intensity, y roughness above which reflections are not traced, z maximum ray
// distance, w fade width below that roughness; 1 x the angle one pixel spans (radians, for texture footprints).
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "EnvironmentBRDF.slang"
#include "ReflectionLobes.slang"

static const float PI = 3.14159265358979;

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> colorOutput : register(u2, space0);
[[vk::binding(3, 0)]] [format("rgba16f")] RWTexture2D<float4> environmentOutput : register(u3, space0);
// Bindings 4 (lights), 5 and 6 (the traced scene) and set 4 (hit textures): RayTracedHitShading.slang, RayTracedScene.slang.
[[vk::binding(7, 0)]] Sampler2D depthTexture : register(t7, space0);
[[vk::binding(8, 0)]] Sampler2D normalTexture : register(t8, space0);
[[vk::binding(9, 0)]] Sampler2D materialTexture : register(t9, space0);
[[vk::binding(10, 0)]] Sampler2D albedoTexture : register(t10, space0);
[[vk::binding(11, 0)]] Sampler2D sceneTexture : register(t11, space0);
[[vk::binding(12, 0)]] Sampler2D environmentSpecularTexture : register(t12, space0);
// The sky lighting atlas: the sky's cached irradiance quadrature and the cloud shadow map.
[[vk::binding(13, 0)]] Sampler2D skyQuadratureTexture : register(t13, space0);
#define PLUTO_CLOUD_SHADOW_ATLAS skyQuadratureTexture
#define PLUTO_SKY_LIGHTING_ATLAS skyQuadratureTexture
#define PLUTO_SKY_QUADRATURE_TEXTURE 1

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
    bool valid; // false: keep the environment reflection
    bool sky;   // the ray left the scene
};

ReflectionHit traceReflection(float3 origin, float3 direction, float footprintSpread)
{
    ReflectionHit result;
    result.radiance = 0.0;
    result.valid = false;
    result.sky = false;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = pass.parameters[0].z > 0.0 ? pass.parameters[0].z : PLUTO_RT_MAX_DISTANCE;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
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
    result.valid = true;
    return result;
}

// How much of the traced lobe this pixel replaces: full below the roughness cutoff's fade, none above it.
float reflectionTraceWeight(float roughness)
{
    const float maxRoughness = max(pass.parameters[0].y, 0.0);
    const float fade = clamp(pass.parameters[0].w, 0.001, max(maxRoughness, 0.001));
    return saturate(pass.parameters[0].x) * (1.0 - smoothstep(maxRoughness - fade, maxRoughness, roughness));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void traceMain(uint3 id : SV_DispatchThreadID)
{
    const int2 size = int2(round(1.0 / pass.inverseResolution));
    if (any(int2(id.xy) >= size))
        return;
    const int3 texel = int3(id.xy, 0);
    const float4 sceneColor = sceneTexture.Load(texel);
    const float4 environment = environmentSpecularTexture.Load(texel);
    colorOutput[id.xy] = sceneColor;
    environmentOutput[id.xy] = environment;
    const float depth = depthTexture.Load(texel).r;
    if (depth <= 0.000001)
        return;
    const float4 encodedNormal = normalTexture.Load(texel);
    const float4 material = materialTexture.Load(texel);
    const float traceRoughness = reflectionTraceRoughness(material, encodedNormal.a);
    const float weight = reflectionTraceWeight(traceRoughness);
    if (weight <= 0.0)
        return;
    const float2 uv = (float2(id.xy) + 0.5) * pass.inverseResolution;
    const float3 position = reconstructWorldPosition(uv, depth, pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
    const float3 normal = decodeNormal(encodedNormal.xyz);
    const float3 view = normalize(pass.cameraPosition.xyz - position);
    const float ndotv = dot(normal, view);
    if (ndotv <= 0.0)
        return;
    const float metallic = saturate(material.r);
    const float3 baseF0 = lerp(float3(0.04), albedoTexture.Load(texel).rgb, metallic);
    const ReflectionLobes lobes = reflectionLobes(baseF0, material.g, reflectionLayerCode(material, encodedNormal.a), ndotv);
    if (all(lobes.traced <= 0.0))
        return;
    const float3 direction = reflect(-view, normal);
    // The ray stands for a cone a pixel wide, widened by the lobe it replaces.
    const float spread = pass.parameters[1].x + traceRoughness * traceRoughness;
    // Off the surface along its normal, scaled with distance: depth precision falls with it.
    const float bias = ReflectionRayBias * (1.0 + length(pass.cameraPosition.xyz - position) * 0.01);
    const ReflectionHit hit = traceReflection(position + normal * bias, direction, spread);
    if (!hit.valid)
        return;
    const float3 traced = hit.radiance * lobes.traced;
    const float3 replaced = reflectionTracedEnvironment(lobes, environment.rgb);
    const float3 reflection = max(environment.rgb + weight * (traced - replaced), 0.0);
    // The sky share of the replaced part becomes the ray's: all sky on a miss, none on a hit.
    const float share = weight * saturate(dot(lobes.traced, 1.0) / max(dot(lobes.total, 1.0), 1.0e-6));
    const float skyShare = lerp(environment.a, hit.sky ? 1.0 : 0.0, share);
    environmentOutput[id.xy] = float4(reflection, skyShare);
    colorOutput[id.xy] = float4(max(sceneColor.rgb + reflection - environment.rgb, 0.0), sceneColor.a);
}
