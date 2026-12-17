#include "VCTLightingParameters.slang"
[[vk::binding(0, 0)]] cbuffer Lighting : register(b0, space0) { VoxelParameters voxel; };
[[vk::binding(4, 0)]] cbuffer Region : register(b4, space0) { uint4 regionOrigin; uint4 regionExtent; };
[[vk::binding(1, 0)]] RWTexture3D<uint> surfaceRecord : register(u1, space0);
[[vk::binding(2, 0)]] RWTexture3D<uint> accumulationWeight : register(u2, space0);
[[vk::binding(3, 0)]] RWTexture3D<float4> directVolume : register(u3, space0);
[[vk::binding(10, 0)]] Sampler2D shadowTexture0 : register(t10, space0);
[[vk::binding(11, 0)]] Sampler2D shadowTexture1 : register(t11, space0);
[[vk::binding(12, 0)]] Sampler2D shadowTexture2 : register(t12, space0);
[[vk::binding(13, 0)]] Sampler2D shadowTexture3 : register(t13, space0);
#include "VCTLighting.slang"
#include "VCTVoxelOpacity.slang"
#ifdef PLUTO_VCT_SURFACE_CACHE
// The surface cache variant (VCTRelightSurfaceCache.slang, docs/dev/surface-cache-plan.md step 4): where the cache holds
// the voxel's surface, its direct light comes from the cache's lit cards (shadowed per texel, local lights occluded by
// walls) rather than from the voxel's centre. The cache holds direct light and emission only (VCT adds its own bounce),
// and emission is left out here, as the voxel's raster record carries it.
#include "../include/PlutoGE/render/SurfaceCacheConfig.h"
#include "SurfaceCacheSampling.slang"
#endif

[shader("compute")]
[numthreads(4, 4, 4)]
void computeMain(uint3 thread : SV_DispatchThreadID)
{
    if (any(thread >= regionExtent.xyz)) return;
    uint3 cell = thread + regionOrigin.xyz;
    uint packed = surfaceRecord[cell];
    float3 radiance = 0.0;
    if (packed != 0)
    {
        float3 normal = normalize(float3(packed & 31u, (packed >> 5) & 31u, (packed >> 10) & 31u) / 31.0 * 2.0 - 1.0);
        float3 diffuse = float3((packed >> 15) & 31u, (packed >> 20) & 31u, (packed >> 25) & 31u) / 31.0;
        float3 world = voxel.volumeOrigin + (float3(cell) + 0.5) * (voxel.volumeSize / voxel.resolution);
        float3 direct = evaluateDirectLighting(world, normal);
        // Foliage records hold what both sides pass on (VCTVoxelize.slang): half of it for each side's light.
        if (vctRecordIsFoliage(packed))
            direct = (direct + evaluateDirectLighting(world, -normal)) * 0.5;
        float3 lit = diffuse * direct / 3.14159265;
#ifdef PLUTO_VCT_SURFACE_CACHE
        // Foliage records stand for both sides of thin leaves, which cards do not resolve: they keep the voxel's light.
        if (!vctRecordIsFoliage(packed))
        {
            // A voxel's centre lies within about a voxel of its surface.
            const float voxelSize = voxel.volumeSize / voxel.resolution;
            float coverage;
            float3 cached = surfaceCacheRadiance(world, normal, voxelSize, true, coverage);
            // A voxel straddling a thin wall or floor keeps one normal for both faces (the record's InterlockedMax picks
            // +X, +Y or +Z), and its light reaches both sides. The lookup refuses a face whose surface lies in front of
            // the centre, so the light must come from the face on the centre's side: the opposite one. Taking the
            // record's face regardless lit rooms under sunlit roofs and behind sunlit walls.
            if (coverage <= 0.0)
                cached = surfaceCacheRadiance(world, -normal, voxelSize, true, coverage);
            lit = lerp(lit, cached, coverage);
        }
#endif
        radiance = clamp(lit, 0.0, 16.0) * vctVoxelOpacity(accumulationWeight[cell], packed);
    }
    directVolume[cell] = float4(radiance, 0);
}
