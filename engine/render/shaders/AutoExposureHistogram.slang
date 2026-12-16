// The histogram metering of auto exposure (AutoExposureEffect, AutoExposureConfig.h): clearMain zeroes the bins, then
// buildMain reads the image as a fixed grid of cells, four bilinear taps each, and adds each tap's weight to its log2
// luminance bin. Taps near the centre weigh up to four times as much (Centre Weight, parameters[2].w). meterMain in
// AutoExposure.slang reads the bins.
#include "PostProcessParameters.slang"
#include "../include/PlutoGE/render/AutoExposureConfig.h"

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(1, 0)]] Sampler2D sceneTexture : register(t1, space0);
// Bloom's glow when the fused tone and color pass composites it (lane 6: x intensity, y 1 when bound).
[[vk::binding(3, 0)]] Sampler2D bloomTexture : register(t3, space0);
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> histogram : register(u2, space0);

groupshared uint localBins[PLUTO_EXPOSURE_BINS];

uint exposureBin(float3 color)
{
    const float luminance = max(dot(max(color, 0.0), float3(0.2126, 0.7152, 0.0722)), 0.0001);
    const float t = (log2(luminance) - PLUTO_EXPOSURE_LOG_MIN) / (PLUTO_EXPOSURE_LOG_MAX - PLUTO_EXPOSURE_LOG_MIN);
    return uint(clamp(t * PLUTO_EXPOSURE_BINS, 0.0, PLUTO_EXPOSURE_BINS - 1.0));
}

[shader("compute")]
[numthreads(PLUTO_EXPOSURE_BINS, 1, 1)]
void clearMain(uint3 thread : SV_DispatchThreadID)
{
    histogram[thread.x] = 0u;
}

[shader("compute")]
[numthreads(PLUTO_EXPOSURE_GROUP_X, PLUTO_EXPOSURE_GROUP_Y, 1)]
void buildMain(uint3 thread : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    for (uint bin = index; bin < PLUTO_EXPOSURE_BINS; bin += PLUTO_EXPOSURE_GROUP_X * PLUTO_EXPOSURE_GROUP_Y)
        localBins[bin] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (thread.x < PLUTO_EXPOSURE_GRID_X && thread.y < PLUTO_EXPOSURE_GRID_Y)
    {
        const float2 cell = 1.0 / float2(PLUTO_EXPOSURE_GRID_X, PLUTO_EXPOSURE_GRID_Y);
        const float2 centre = (float2(thread.xy) + 0.5) * cell;
        // 0 at the centre, 1 at the middle of an edge.
        const float2 offset = (centre - 0.5) * 2.0;
        const float centreness = exp(-2.5 * dot(offset, offset));
        const uint weight = uint(PLUTO_EXPOSURE_WEIGHT_UNIT * (1.0 + 3.0 * saturate(pass.parameters[2].w) * centreness) + 0.5);
        [unroll]
        for (uint tap = 0; tap < 4; ++tap)
        {
            const float2 uv = centre + (float2(tap & 1u, tap >> 1u) - 0.5) * 0.5 * cell;
            float3 color = sceneTexture.SampleLevel(uv, 0.0).rgb;
            if (pass.parameters[6].y > 0.5)
                color += max(bloomTexture.SampleLevel(uv, 0.0).rgb, 0.0) * max(pass.parameters[6].x, 0.0);
            InterlockedAdd(localBins[exposureBin(color)], weight);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint bin = index; bin < PLUTO_EXPOSURE_BINS; bin += PLUTO_EXPOSURE_GROUP_X * PLUTO_EXPOSURE_GROUP_Y)
        if (localBins[bin] != 0u)
            InterlockedAdd(histogram[bin], localBins[bin]);
}
