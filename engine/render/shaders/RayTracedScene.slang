// The scene hardware ray queries trace (RayTracingScene): its top-level acceleration structure and a record per traced
// draw. Shared by DDGI's hardware ray source (DDGIRayQueryTrace.slang) and the light visibility mask's ray-traced
// occlusion (LightVisibilityRayQuery.slang).
//
// Bindings: set 0 binding 5 the top-level structure, 6 the instance records.
#ifndef PLUTO_RAY_TRACED_SCENE
#define PLUTO_RAY_TRACED_SCENE

#include "../include/PlutoGE/render/RayTracingConfig.h"

[[vk::binding(5, 0)]] RaytracingAccelerationStructure scene : register(t5, space0);

// Mirrors RayTracedInstance (RayTracedSurface.h), indexed by the instance's custom index.
struct RayTracedInstance
{
    float4 albedo;   // rgb mean diffuse reflectance
    float4 emission; // rgb mean emitted radiance
    float4 foliage;  // rgb diffuse transmittance, a chance a ray stops at a triangle (1 for solid instances)
    // Textured hits (zero geometry: the means alone). Vertex and index buffer addresses (low, high words each).
    uint4 geometry;
    // x first index in the index buffer, y base colour and z emission bindless indices (PLUTO_RT_NO_TEXTURE: the mean),
    // w PLUTO_RT_SURFACE_* flags.
    uint4 surface;
    float4 albedoFactor;   // rgb times the sampled base colour
    float4 emissionFactor; // rgb times the sampled emission
    float4 uvScale;        // xy texture coordinate scale
};
[[vk::binding(6, 0)]] StructuredBuffer<RayTracedInstance> instances : register(t6, space0);

bool occluded(float3 origin, float3 direction, float distance)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = distance;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, PLUTO_RT_MASK_SOLID, ray);
    query.Proceed();
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// A uniform value in [0, 1) for a ray meeting a triangle at `t`. A probe's rays turn at every update, so this varies
// over updates and the blend averages it.
float foliageRandom(float3 origin, float3 direction, float t)
{
    uint state = asuint(direction.x) ^ (asuint(direction.y) * 3u) ^ (asuint(direction.z) * 5u) ^ (asuint(origin.x + origin.z) * 7u) ^
                 (asuint(t) * 11u);
    state = state * 747796405u + 2891336453u;
    state = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    state = (state >> 22u) ^ state;
    return float(state >> 8u) * (1.0 / 16777216.0);
}

// Whether anything of the instances in `mask` (PLUTO_RT_MASK_*) blocks the ray between `tMin` and `tMax`: solid
// surfaces, and leaves with their instance's chance.
bool segmentOccludedThroughFoliageMasked(float3 origin, float3 direction, float tMin, float tMax, uint mask)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            foliageRandom(origin, direction, query.CandidateTriangleRayT()) < instances[query.CandidateInstanceID()].foliage.a)
            query.CommitNonOpaqueTriangleHit();
    }
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// The static scene: solid surfaces, and leaves with their chance.
bool segmentOccludedThroughFoliage(float3 origin, float3 direction, float tMin, float tMax)
{
    return segmentOccludedThroughFoliageMasked(origin, direction, tMin, tMax, PLUTO_RT_MASK_STATIC);
}

// Whether a ray reaches `distance`, stopped by solid surfaces and by leaves with their chance.
bool occludedThroughFoliage(float3 origin, float3 direction, float distance)
{
    return segmentOccludedThroughFoliage(origin, direction, 0.0, distance);
}

// The nearest solid surface along a ray, or a negative value.
float solidSurfaceDistance(float3 origin, float3 direction, float reach)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, PLUTO_RT_MASK_SOLID, ray);
    while (query.Proceed()) {}
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : -1.0;
}

#endif
