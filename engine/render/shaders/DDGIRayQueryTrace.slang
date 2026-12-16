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
// Where DDGI's surface cache holds a solid hit's surface, its lit radiance replaces the hit's direct light and emission
// by its coverage: the cache shadows local lights per texel (walls stop them) and lights the texture detail it captured,
// where hits here leave local lights unshadowed. The cache's own bounce is off; the volume's irradiance still adds the
// rest with multiple bounces.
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

// The traced scene (bindings 5 and 6) and its occlusion queries.
#include "RayTracedScene.slang"
// Hit materials and lighting, shared with ray-traced reflections (RayTracedReflections.slang).
#include "RayTracedHitShading.slang"
// DDGI's surface cache (bindings 56-61; an empty lookup without it).
#include "SurfaceCacheSampling.slang"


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
    query.TraceRayInline(scene, RAY_FLAG_NONE, fixedRay ? PLUTO_RT_MASK_SOLID : PLUTO_RT_MASK_STATIC, ray);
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
    float3 radiance = emission + albedo * rayTracedDirectLight(ddgiClouds, position, normal);
    if (!foliage && surfaceCacheAvailable())
    {
        // A card's depth is accurate to a fraction of its texel; the hit is exact, so the tolerance follows the ray's
        // footprint, never below a few centimetres.
        const float spacing = sqrt(4.0 * PI / float(max(ddgiRays.y, 1u)));
        float coverage;
        const float3 cached = surfaceCacheRadiance(position, normal, max(0.05, distance * spacing * 0.5), false, coverage);
        radiance = lerp(radiance, cached, coverage);
    }
    if (foliage)
        radiance += instance.foliage.rgb * rayTracedDirectLight(ddgiClouds, position, -normal);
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
