// Surface cache lookups (docs/dev/surface-cache-plan.md, "Lookup"; SurfaceCacheGrid.h binds them): the lit radiance the
// cache holds for a surface at a world position, found through the camera-centred chunk grid.
//
// A lookup walks the objects its chunk lists. For each whose box (widened by the threshold) holds the position, it
// projects the position into the up to three cards facing the normal, keeps those whose captured depth lies within the
// threshold of the position (so a card showing another surface in front is ignored), and blends their radiance by how
// squarely the card faces the normal. Coverage is the share of the normal the cards found answered: callers blend to
// their own shading by it, so a surface the cache does not hold is never black.
#ifndef PLUTO_SURFACE_CACHE_SAMPLING
#define PLUTO_SURFACE_CACHE_SAMPLING

#include "SurfaceCacheLayers.slang"

// Mirrors SurfaceCacheObjectRecord (SurfaceCacheGrid.h).
struct SurfaceCacheObjectRecord
{
    float4 worldToLocal[3]; // rows of the world-to-local affine transform
    float4 boxMin;          // xyz the local box's minimum, w local units per world unit
    float4 boxSize;
    uint4 cards[3];         // per face (xy even, zw odd): x | y << 16, width | height << 16
};

[[vk::binding(PLUTO_SURFACE_CACHE_GRID_PARAMETERS_BINDING, 0)]] cbuffer SurfaceCacheGridParameters
{
    float4 surfaceCacheGrid;  // xyz origin, w chunk size
    uint4 surfaceCacheCounts; // x chunks per axis, y objects (0: no cache), z atlas size, w objects walked per chunk
};
[[vk::binding(PLUTO_SURFACE_CACHE_RADIANCE_BINDING, 0)]] Sampler2D surfaceCacheRadianceLayer;
[[vk::binding(PLUTO_SURFACE_CACHE_DEPTH_BINDING, 0)]] Sampler2D surfaceCacheDepthLayer;
[[vk::binding(PLUTO_SURFACE_CACHE_EMISSION_BINDING, 0)]] Sampler2D surfaceCacheEmissionLayer;
[[vk::binding(PLUTO_SURFACE_CACHE_OBJECTS_BINDING, 0)]] StructuredBuffer<SurfaceCacheObjectRecord> surfaceCacheObjects;
[[vk::binding(PLUTO_SURFACE_CACHE_GRID_BINDING, 0)]] StructuredBuffer<uint> surfaceCacheGridData;

bool surfaceCacheAvailable() { return surfaceCacheCounts.y != 0u; }

// x, y, width, height of `object`'s card for `face` (width 0 without one).
uint4 surfaceCacheCard(SurfaceCacheObjectRecord object, uint face)
{
    const uint4 pair = object.cards[face / 2u];
    const uint2 packed = (face & 1u) == 0u ? pair.xy : pair.zw;
    return uint4(packed.x & 0xffffu, packed.x >> 16u, packed.y & 0xffffu, packed.y >> 16u);
}

float4 surfaceCacheLayerTexel(Sampler2D layer, float2 texel)
{
    return layer.SampleLevel(texel / float(surfaceCacheCounts.z), 0.0);
}

// Adds what `object`'s cards hold for the surface at `world` facing `normal`. `directOnly` leaves emission out.
void surfaceCacheGatherObject(SurfaceCacheObjectRecord object, float3 world, float3 normal, float threshold,
                              bool directOnly, inout float3 sum, inout float weight)
{
    const float4 position = float4(world, 1.0);
    const float3 local = float3(dot(object.worldToLocal[0], position), dot(object.worldToLocal[1], position),
                                dot(object.worldToLocal[2], position));
    const float3 box = (local - object.boxMin.xyz) / object.boxSize.xyz;
    // The threshold in units of the box along each axis.
    const float3 tolerance = threshold * object.boxMin.w / object.boxSize.xyz;
    if (any(box < -tolerance) || any(box > 1.0 + tolerance))
        return;
    const float3 localNormal = normalize(float3(dot(object.worldToLocal[0].xyz, normal), dot(object.worldToLocal[1].xyz, normal),
                                                dot(object.worldToLocal[2].xyz, normal)));
    [unroll]
    for (uint axis = 0; axis < 3u; ++axis)
    {
        const float facing = localNormal[axis];
        const float share = facing * facing;
        if (share < 0.05)
            continue;
        const uint4 card = surfaceCacheCard(object, axis * 2u + (facing > 0.0 ? 0u : 1u));
        if (card.z == 0u)
            continue;
        // As SurfaceCacheCapture.slang lays the card out: u along axis + 1, v along axis + 2, the first row at v = 1,
        // depth 0 at the face the card looks from.
        const float u = saturate(box[(axis + 1u) % 3u]);
        const float v = saturate(box[(axis + 2u) % 3u]);
        const float2 usable = float2(card.zw) - PLUTO_SURFACE_CACHE_CARD_PADDING;
        const float2 texel = float2(card.xy) + min(floor(float2(u, 1.0 - v) * usable), usable - 1.0) + 0.5;
        const float expected = facing > 0.0 ? 1.0 - box[axis] : box[axis];
        if (abs(surfaceCacheLayerTexel(surfaceCacheDepthLayer, texel).r - expected) > tolerance[axis])
            continue;
        const float4 radiance = surfaceCacheLayerTexel(surfaceCacheRadianceLayer, texel);
        if (radiance.a < 0.5)
            continue;
        float3 value = radiance.rgb;
        if (directOnly)
            value = max(value - surfaceCacheDecodeEmission(surfaceCacheLayerTexel(surfaceCacheEmissionLayer, texel)), 0.0);
        sum += value * share;
        weight += share;
    }
}

// The cache's radiance at the surface at `world` facing `normal` (unit), from cards whose surface lies within
// `threshold` world units of it. `coverage` (0-1) is how much of the result the cache answered.
float3 surfaceCacheRadiance(float3 world, float3 normal, float threshold, bool directOnly, out float coverage)
{
    coverage = 0.0;
    if (!surfaceCacheAvailable())
        return 0.0;
    const int chunks = int(surfaceCacheCounts.x);
    const int3 chunk = int3(floor((world - surfaceCacheGrid.xyz) / surfaceCacheGrid.w));
    if (any(chunk < 0) || any(chunk >= chunks))
        return 0.0;
    const uint cell = uint((chunk.z * chunks + chunk.y) * chunks + chunk.x);
    const uint offset = surfaceCacheGridData[cell * 2u];
    const uint count = min(surfaceCacheGridData[cell * 2u + 1u], surfaceCacheCounts.w);
    float3 sum = 0.0;
    float weight = 0.0;
    for (uint index = 0; index < count; ++index)
        surfaceCacheGatherObject(surfaceCacheObjects[surfaceCacheGridData[offset + index]], world, normal, threshold,
                                 directOnly, sum, weight);
    coverage = saturate(weight);
    return weight > 0.0 ? sum / weight : 0.0;
}

#endif
