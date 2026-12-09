// DDGI ray source backed by hardware ray tracing (RayQueryDdgiRaySource): traces each probe ray against the scene's
// triangles (RayTracingScene's top-level acceleration structure) with an inline ray query. Same bindings and output
// as DDGIVoxelTrace.slang, which documents the contract:
//   rgb  radiance arriving along the ray
//   a    distance to the first solid surface, PLUTO_DDGI_MISS_DISTANCE for a ray that sees the sky, or minus the
//        distance to a back face when the probe starts inside geometry.
//
// A hit is shaded from its instance's record (RayTracingScene: diffuse albedo, emission, transmittance): the directional
// light with a shadow ray and the cloud shadow map at the hit, the local lights unshadowed, and with multiple bounces (ddgiState.w) the volume's own
// irradiance. Normals come from the hit triangle's positions (VK_KHR_ray_tracing_position_fetch).
//
// Built with PLUTO_RT_TEXTURED_HITS (DDGIRayQueryTraceTextured), a hit whose record names textures samples its base
// colour and emission at the hit's texture coordinates, read through the record's buffer addresses, at the mip level
// of the ray's footprint (a cone as wide as the probe's ray spacing); other hits, and every hit of the plain build, use
// the record's means. Textured hits need the device's bindless table and 64-bit shader integers
// (rhi::RayTracingSupport::texturedHits).
//
// Foliage instances are non-opaque, and their alpha is not sampled: a ray meeting a leaf triangle stops with the
// probability of the instance's mean opacity and passes otherwise (docs/FOLIAGE_TRANSMISSION.md). Rays that place or
// classify probes, and the occlusion volume, trace solid instances only.
//
// visibilityMain traces the probe occlusion volume exactly: a segment is visible when no solid triangle crosses it.
[[vk::binding(1, 0)]] StructuredBuffer<uint> probeList : register(t1, space0);
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> rayOutput : register(u2, space0);
[[vk::binding(3, 0)]] Sampler2D probeStateTexture : register(t3, space0);
[[vk::binding(14, 0)]] Sampler2D irradianceAtlas : register(t14, space0);
[[vk::binding(15, 0)]] Sampler2D distanceAtlas : register(t15, space0);
[[vk::binding(16, 0)]] RWStructuredBuffer<uint> ddgiOcclusion : register(u16, space0);
// The sky lighting atlas, for its cloud shadow map: hits take the sun the clouds over them let through, as the geometry
// pass's surfaces do, rather than one deck estimate for the whole scene (CloudOcclusion.slang). Bound by the trace only.
[[vk::binding(17, 0)]] Sampler2D cloudShadowAtlas : register(t17, space0);
#define PLUTO_CLOUD_SHADOW_ATLAS cloudShadowAtlas

#define PLUTO_DDGI_SAMPLING
// Hits lie on ray-source geometry, which ordinary probes always cover: the fallback lattice is not for them.
#define PLUTO_DDGI_HIT_LOOKUPS
#include "DDGICommon.slang"
#include "PhysicalSkyEnvironment.slang"
#include "../include/PlutoGE/render/RayTracingConfig.h"

// Mirrors RayTracedLighting (RayQueryDdgiRaySource.cpp).
[[vk::binding(4, 0)]] cbuffer RayTracedLighting : register(b4, space0)
{
    float4 sunDirectionIntensity;                        // xyz towards the light, w illuminance
    float4 sunColor;                                     // rgb colour, w 1 when shadowed by rays
    uint4 localLightCount;                               // x count
    float4 localPositionRange[PLUTO_RT_MAX_LOCAL_LIGHTS];   // xyz position, w range
    float4 localColorIntensity[PLUTO_RT_MAX_LOCAL_LIGHTS];  // rgb colour, w intensity (candela)
    float4 localDirectionType[PLUTO_RT_MAX_LOCAL_LIGHTS];   // xyz direction, w 0 point, 1 spot, 2 one-sided rectangle
    float4 localCone[PLUTO_RT_MAX_LOCAL_LIGHTS];            // spot inner, outer cone cosines
};
// The traced scene (bindings 5 and 6) and its occlusion queries.
#include "RayTracedScene.slang"

static const float RayOffset = 0.001;

#ifdef PLUTO_RT_TEXTURED_HITS
[[vk::binding(0, 4)]] Sampler2D bindlessTextures[] : register(t0, space4);

// A texture coordinate set at the hit (barycentric `weights`), and twice its triangle's area in it.
float2 hitCoordinates(uint64_t vertices, uint3 corner, uint offset, float3 weights, out float area)
{
    const float2 a = *((float2 *)(vertices + uint64_t(corner.x) * PLUTO_RT_VERTEX_STRIDE + offset));
    const float2 b = *((float2 *)(vertices + uint64_t(corner.y) * PLUTO_RT_VERTEX_STRIDE + offset));
    const float2 c = *((float2 *)(vertices + uint64_t(corner.z) * PLUTO_RT_VERTEX_STRIDE + offset));
    area = abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y));
    return a * weights.x + b * weights.y + c * weights.z;
}

// A bindless texture sampled over a ray's footprint: `footprint` world units wide on a triangle whose texture
// coordinates cover `uvArea` where it covers `worldArea` (both doubled).
float3 sampleHitTexture(uint texture, float2 uv, float uvArea, float worldArea, float footprint)
{
    uint width, height, levels;
    bindlessTextures[NonUniformResourceIndex(texture)].GetDimensions(0, width, height, levels);
    const float texelsPerUnit = sqrt(uvArea * float(width) * float(height) / max(worldArea, 1.0e-12));
    const float lod = clamp(log2(max(footprint * texelsPerUnit, 1.0e-6)), 0.0, float(max(levels, 1u) - 1u));
    return bindlessTextures[NonUniformResourceIndex(texture)].SampleLevel(uv, lod).rgb;
}

// Replaces the record's mean albedo and emission with the textures it names, sampled at the committed hit.
void texturedSurface(RayTracedInstance instance, uint primitive, float2 barycentrics, float worldArea, float footprint,
                     inout float3 albedo, inout float3 emission)
{
    const uint64_t vertices = (uint64_t(instance.geometry.y) << 32) | uint64_t(instance.geometry.x);
    const uint64_t indices = (uint64_t(instance.geometry.w) << 32) | uint64_t(instance.geometry.z);
    uint *triangle = (uint *)(indices + uint64_t(instance.surface.x + primitive * 3u) * 4u);
    const uint3 corner = uint3(triangle[0], triangle[1], triangle[2]);
    const float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    const float2 scale = instance.uvScale.xy;
    const float scaleArea = abs(scale.x * scale.y);
    if (instance.surface.y != PLUTO_RT_NO_TEXTURE)
    {
        float uvArea;
        const float2 uv = hitCoordinates(vertices, corner, PLUTO_RT_VERTEX_UV_OFFSET, weights, uvArea) * scale;
        albedo = saturate(sampleHitTexture(instance.surface.y, uv, uvArea * scaleArea, worldArea, footprint) *
                          instance.albedoFactor.rgb);
    }
    if (instance.surface.z != PLUTO_RT_NO_TEXTURE)
    {
        const uint offset = (instance.surface.w & PLUTO_RT_SURFACE_EMISSION_UV2) != 0u ? PLUTO_RT_VERTEX_UV2_OFFSET
                                                                                     : PLUTO_RT_VERTEX_UV_OFFSET;
        float uvArea;
        const float2 uv = hitCoordinates(vertices, corner, offset, weights, uvArea) * scale;
        emission = max(sampleHitTexture(instance.surface.z, uv, uvArea * scaleArea, worldArea, footprint) *
                       instance.emissionFactor.rgb, 0.0);
    }
}
#endif

float3 missRadiance(float3 origin, float3 direction)
{
    // The directional light owns the sun disc, exactly as the geometry pass's sky irradiance.
    return ddgiCloudySky(ddgiSky.x > 0.5 ? samplePhysicalSkyEnvironment(direction, 0.0) * physicalSkySettings.z
                                         : float3(ddgiSky.y), origin, direction);
}

// As the voxel source: only rays leaving above the horizon reach the sky. Below it the scene ends in ground it does
// not hold, so such rays report the distance travelled.
float escapeDistance(float3 direction, float travelled)
{
    return direction.y >= 0.0 ? PLUTO_DDGI_MISS_DISTANCE : travelled;
}


// Direct light reaching a surface at `position` with `normal`, per unit of diffuse reflectance (times 1 / pi).
float3 directLight(float3 position, float3 normal)
{
    float3 light = 0.0;
    const float3 towardsSun = sunDirectionIntensity.xyz;
    const float sunCosine = dot(normal, towardsSun);
    if (sunDirectionIntensity.w > 0.0 && sunCosine > 0.0)
    {
        // The clouds first: under a cloud's shadow the shadow ray is not worth tracing.
        const float cloudSun = evaluateCloudLighting(ddgiClouds, position, towardsSun).sun;
        if (cloudSun > 1.0 / 1024.0 &&
            (sunColor.w < 0.5 || !occludedThroughFoliage(position + normal * RayOffset, towardsSun, PLUTO_RT_MAX_DISTANCE)))
            light += sunColor.rgb * sunDirectionIntensity.w * sunCosine * cloudSun;
    }
    for (uint index = 0; index < min(localLightCount.x, uint(PLUTO_RT_MAX_LOCAL_LIGHTS)); ++index)
    {
        const float3 offset = localPositionRange[index].xyz - position;
        const float distanceSquared = dot(offset, offset);
        const float range = localPositionRange[index].w;
        if (distanceSquared >= range * range) continue;
        const float distance = sqrt(distanceSquared);
        const float3 l = offset / max(distance, 0.0001);
        const float cosine = dot(normal, l);
        if (cosine <= 0.0) continue;
        float attenuation = (1.0 - smoothstep(range * 0.9, range, distance)) / max(distanceSquared, 0.0001);
        const float type = localDirectionType[index].w;
        if (type > 1.5)
            // A rectangle far from the hit: a cosine emitter at its centre.
            attenuation *= saturate(dot(-l, localDirectionType[index].xyz));
        else if (type > 0.5)
            attenuation *= smoothstep(localCone[index].x, max(localCone[index].y, localCone[index].x + 0.000001),
                                      dot(-l, localDirectionType[index].xyz));
        light += localColorIntensity[index].rgb * localColorIntensity[index].w * attenuation * cosine;
    }
    return light / PI;
}

// `reach`: how far the caller reads hits; fixed rays need only ddgiFixedRayReach and no radiance.
float4 traceRay(float3 origin, float3 direction, float reach)
{
    const bool fixedRay = reach < PLUTO_RT_MAX_DISTANCE;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_NONE> query;
    // Fixed rays place and classify probes, which leaves must not move or switch off: they see solid instances only.
    query.TraceRayInline(scene, RAY_FLAG_NONE, fixedRay ? PLUTO_RT_MASK_SOLID : 0xFF, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            foliageRandom(origin, direction, query.CandidateTriangleRayT()) < instances[query.CandidateInstanceID()].foliage.a)
            query.CommitNonOpaqueTriangleHit();
    }
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        return float4(fixedRay ? float3(0.0) : missRadiance(origin, direction), escapeDistance(direction, reach));
    const float distance = query.CommittedRayT();
    const RayTracedInstance instance = instances[query.CommittedInstanceID()];
    const bool foliage = instance.foliage.a < 1.0;
    // A probe inside geometry first meets a back face: report how far it must travel to leave (negative). Leaves have no
    // inside.
    if (!foliage && !query.CommittedTriangleFrontFace())
        return float4(0.0, 0.0, 0.0, -distance);
    if (fixedRay)
        return float4(0.0, 0.0, 0.0, distance);
    const float3 corners[3] = query.CommittedGetIntersectionTriangleVertexPositions();
    const float3 objectNormal = cross(corners[1] - corners[0], corners[2] - corners[0]);
    const float3 worldNormal = mul(objectNormal, (float3x3)query.CommittedWorldToObject3x4());
    // A zero-area triangle has no normal; normalising it would write NaN into the probe's history for good.
    const float normalLength = length(worldNormal);
    float3 normal = normalLength > 1.0e-12 ? worldNormal / normalLength : -direction;
    if (dot(normal, direction) > 0.0) normal = -normal;
    const float3 position = origin + direction * distance;
    float3 albedo = instance.albedo.rgb;
    float3 emission = instance.emission.rgb;
#ifdef PLUTO_RT_TEXTURED_HITS
    if (any(instance.geometry != 0u))
    {
        // The ray stands for a cone as wide as the probe's rays are apart, widened where it meets the surface
        // obliquely.
        const float3x4 objectToWorld = query.CommittedObjectToWorld3x4();
        const float3 worldEdge1 = mul(objectToWorld, float4(corners[1] - corners[0], 0.0));
        const float3 worldEdge2 = mul(objectToWorld, float4(corners[2] - corners[0], 0.0));
        const float spread = sqrt(4.0 * PI / float(max(ddgiRays.y, 1u)));
        const float footprint = distance * spread / max(abs(dot(normal, direction)), 0.1);
        texturedSurface(instance, query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                        length(cross(worldEdge1, worldEdge2)), footprint, albedo, emission);
    }
#endif
    float3 radiance = emission + albedo * directLight(position, normal);
    if (foliage)
        radiance += instance.foliage.rgb * directLight(position, -normal);
    if (ddgiState.w > 0.0)
    {
        float coverage;
        const float3 irradiance = ddgiIrradiance(position, normal, -direction, coverage);
        radiance += ddgiState.w * albedo * irradiance * coverage;
        if (foliage)
        {
            const float3 farIrradiance = ddgiIrradianceToward(position, normal, -direction, -normal, coverage);
            radiance += ddgiState.w * instance.foliage.rgb * farIrradiance * coverage;
        }
    }
    // Bright, small sources make single rays dominate a probe update: limit the luminance a ray gathers from the
    // scene (the sky is never clamped), as the voxel source does.
    const float luminance = dot(radiance, float3(0.2126, 0.7152, 0.0722));
    if (luminance > ddgiBlend.y)
        radiance *= ddgiBlend.y / luminance;
    // Leaves are not surfaces to probes' visibility (DDGIVoxelTrace.slang explains why). A ray stopped by one reports what
    // lies beyond: the solid surface there, or something far that is still not sky to reflections.
    if (foliage)
    {
        const float solid = solidSurfaceDistance(origin, direction, PLUTO_RT_MAX_DISTANCE);
        return float4(radiance, solid >= 0.0 ? solid : PLUTO_RT_MAX_DISTANCE);
    }
    return float4(radiance, distance);
}

// The probe occlusion volume (DdgiVisibilityInputs): one group per (cell, listed probe), one thread per sub-cell.
[shader("compute")]
[numthreads(PLUTO_DDGI_VISIBILITY_GROUP, 1, 1)]
void visibilityMain(uint3 group : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    const uint slot = group.y;
    if (slot >= ddgiRays.z)
        return;
    const uint storage = probeList[slot];
    const float4 state = probeStateTexture.Load(int3(ddgiTile(storage), 0));
    // Fallback probes are read without the occlusion volume (ddgiFallbackSample), and ordinary lookups skip them, so
    // they leave the volume as it would be without them.
    if (ddgiHasFlag(state, PLUTO_DDGI_PROBE_INACTIVE | PLUTO_DDGI_PROBE_FALLBACK))
        return;
    const uint cascade = ddgiCascadeOf(storage);
    const int3 gridCoordinate = ddgiGridFromStorage(cascade, ddgiStorageFromIndex(storage));
    const uint corner = group.x;
    const int3 base = gridCoordinate - int3(corner & 1u, (corner >> 1) & 1u, corner >> 2);
    if (any(base < 0) || any(base > ddgiCounts.xyz - 2))
        return;
    const int subdivision = PLUTO_DDGI_OCCLUSION_SUBDIVISION;
    const int3 subcell = int3(int(threadIndex) % subdivision, (int(threadIndex) / subdivision) % subdivision,
                              int(threadIndex) / (subdivision * subdivision));
    const float3 centre = ddgiCascadeOrigins[cascade].xyz +
                          (float3(base) + (float3(subcell) + 0.5) / float(subdivision)) * ddgiSpacing(cascade);
    const float3 probe = ddgiProbePosition(cascade, gridCoordinate, state);
    const float3 delta = probe - centre;
    const float segment = length(delta);
    const bool visible = segment < 0.0001 || !occluded(centre, delta / segment, segment);
    const uint index = ddgiOcclusionIndex(cascade, base, subcell);
    const uint shift = ddgiOcclusionShift(corner);
    InterlockedAnd(ddgiOcclusion[index], ~(15u << shift));
    InterlockedOr(ddgiOcclusion[index], (visible ? 15u : 0u) << shift);
}

[shader("compute")]
[numthreads(PLUTO_DDGI_TRACE_GROUP, 1, 1)]
void traceMain(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    const uint ray = group.x * PLUTO_DDGI_TRACE_GROUP + local.x;
    const uint slot = group.y;
    if (slot >= ddgiRays.z || ray >= ddgiRays.w)
        return;
    const uint storage = probeList[slot];
    const float4 state = probeStateTexture.Load(int3(ddgiTile(storage), 0));
    if (ddgiHasFlag(state, PLUTO_DDGI_PROBE_INACTIVE) && ray >= ddgiRays.x)
        return;
    const float reach = ray < ddgiRays.x ? ddgiFixedRayReach(ddgiCascadeOf(storage)) : PLUTO_RT_MAX_DISTANCE;
    rayOutput[int2(ray, slot)] = traceRay(ddgiProbePositionOf(storage, state), ddgiRayDirection(ray), reach);
}
