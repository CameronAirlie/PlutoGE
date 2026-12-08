// Surface cache debug views (DDGI "Debug View", PLUTO_DDGI_VIEW_SURFACE_CACHE_*; SurfaceCacheDebugView):
//   Atlas     the radiance atlas across the screen, tone mapped
//   Coverage  the scene in grey where the cache holds each pixel's surface, pink where it does not (as Flax shows it)
//   Radiance  the cache's radiance at each pixel's surface, tone mapped, pink where the cache does not hold it
#include "Fullscreen.slang"
#include "ScreenSpaceCommon.slang"
#include "../include/PlutoGE/render/DdgiConfig.h"
#include "../include/PlutoGE/render/SurfaceCacheConfig.h"
#include "SurfaceCacheSampling.slang"

[[vk::binding(0, 0)]] cbuffer SurfaceCacheDebugParameters
{
    column_major float4x4 inverseViewProjection;
    uint4 view;        // x the view, y flipped Y, z zero-to-one clip depth
    float4 lookup;     // x threshold (world units), y exposure
};
[[vk::binding(1, 0)]] Sampler2D sceneTexture;
[[vk::binding(2, 0)]] Sampler2D depthTexture;
[[vk::binding(3, 0)]] Sampler2D normalTexture;

[shader("vertex")] FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

float3 toneMap(float3 value) { value *= lookup.y; return value / (1.0 + value); }

[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, view.y);
    const float3 pink = float3(1.0, 0.0, 1.0);
    if (view.x == PLUTO_DDGI_VIEW_SURFACE_CACHE_ATLAS)
        return float4(toneMap(surfaceCacheRadianceLayer.SampleLevel(uv, 0.0).rgb), 1.0);
    const float depth = depthTexture.SampleLevel(uv, 0.0).r;
    const float3 scene = sceneTexture.SampleLevel(uv, 0.0).rgb;
    // Sky: nothing to look up.
    if (depth <= 0.0000001)
        return float4(toneMap(scene) * 0.25, 1.0);
    const float3 world = reconstructWorldPosition(uv, depth, inverseViewProjection, view.y, view.z);
    const float3 normal = decodeNormal(normalTexture.SampleLevel(uv, 0.0).xyz);
    float coverage;
    const float3 radiance = surfaceCacheRadiance(world, normal, lookup.x, false, coverage);
    if (view.x == PLUTO_DDGI_VIEW_SURFACE_CACHE_COVERAGE)
        return float4(lerp(pink, float3(dot(toneMap(scene), float3(0.2126, 0.7152, 0.0722))), coverage), 1.0);
    return float4(lerp(pink * 0.5, toneMap(radiance), coverage), 1.0);
}
