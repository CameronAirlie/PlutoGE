#include "Fullscreen.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"

[[vk::binding(0, 0)]]
cbuffer Parameters : register(b0, space0)
{
    PostProcessParameterBlock pass;
};
[[vk::binding(1, 0)]]
Sampler2D sceneTexture : register(t1, space0);
[[vk::binding(2, 0)]]
Sampler2D depthTexture : register(t2, space0);
[[vk::binding(3, 0)]]
Sampler2D normalTexture : register(t3, space0);
[[vk::binding(5, 0)]]
Sampler2D motionTexture : register(t5, space0);
[[vk::binding(6, 0)]]
Sampler2D historyTexture : register(t6, space0);
// Per-pixel previous depth and camera layer, composed before the shared resolve.
[[vk::binding(8, 0)]] Sampler2D temporalMetadataTexture : register(t8, space0);
[[vk::binding(9, 0)]] Sampler2D historyCoverageTexture : register(t9, space0);
// Layered depth (NDC depth + 2 * camera layer) needs full float precision, so
// it lives beside the half-precision colour history. Read with exact loads.
[[vk::binding(10, 0)]] Sampler2D historyDepthTexture : register(t10, space0);
// Compute resolve (computeMain) outputs, matching the fragment targets.
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> resolvedColor : register(u11, space0);
[[vk::binding(12, 0)]] [[vk::image_format("r32f")]] RWTexture2D<float> resolvedCoverage : register(u12, space0);
[[vk::binding(13, 0)]] [[vk::image_format("r32f")]] RWTexture2D<float> resolvedDepth : register(u13, space0);

// This frame's colour, depth and normal around the resolved pixel, at whole-pixel offsets clamped to the image. The
// fragment resolve samples the textures; the compute resolve reads a tile its group loaded once (step 13 of
// docs/dev/renderer-parity-plan.md).
interface ITaaNeighbourhood
{
    float3 color(int2 offset);
    float depth(int2 offset);
    float3 normal(int2 offset);
}

struct SampledNeighbourhood : ITaaNeighbourhood
{
    float2 uv;
    float2 at(int2 offset) { return saturate(uv + float2(offset) * pass.inverseResolution); }
    float3 color(int2 offset) { return sceneTexture.Sample(at(offset)).rgb; }
    float depth(int2 offset) { return depthTexture.Sample(at(offset)).r; }
    float3 normal(int2 offset) { return normalize(normalTexture.Sample(at(offset)).rgb * 2.0 - 1.0); }
}

static const uint TaaGroupSize = 8;
static const uint TaaTileSize = TaaGroupSize + 2;
groupshared float3 taaTileColor[TaaTileSize * TaaTileSize];
groupshared float taaTileDepth[TaaTileSize * TaaTileSize];
groupshared float3 taaTileNormal[TaaTileSize * TaaTileSize];

struct SharedNeighbourhood : ITaaNeighbourhood
{
    int2 local; // the pixel's place in its group
    uint at(int2 offset) { return uint(local.y + 1 + offset.y) * TaaTileSize + uint(local.x + 1 + offset.x); }
    float3 color(int2 offset) { return taaTileColor[at(offset)]; }
    float depth(int2 offset) { return taaTileDepth[at(offset)]; }
    float3 normal(int2 offset) { return taaTileNormal[at(offset)]; }
}

struct TemporalOutput
{
    float4 color : SV_Target0;
    float coverage : SV_Target1;
    float encodedDepth : SV_Target2;
};

TemporalOutput temporalOutput(float3 color, float encodedDepth, float coverage)
{
    TemporalOutput output;
    output.color = float4(color, 1.0);
    output.coverage = coverage;
    output.encodedDepth = encodedDepth;
    return output;
}

float cameraLayer(float2 uv)
{
    return pass.parameters[4].w > 0.5 ? round(temporalMetadataTexture.SampleLevel(uv, 0).y) : 0.0;
}

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint vertexId: SV_VertexID)
{
    return fullscreenVertex(vertexId);
}

float luma(float3 color)
{
    return dot(color, float3(0.299, 0.587, 0.114));
}

float3 tonemap(float3 color)
{
    return color / (max(max(color.r, color.g), color.b) + 1.0);
}

float3 inverseTonemap(float3 color)
{
    return color / max(1.0 - clamp(max(max(color.r, color.g), color.b), 0.0, 0.999), 0.001);
}

float3 clipHistoryToNeighborhood(float3 historyColor, float3 minColor, float3 maxColor)
{
    const float3 center = 0.5 * (maxColor + minColor);
    const float3 extent = 0.5 * (maxColor - minColor) + 0.0001;
    const float3 offset = historyColor - center;
    const float3 unit = offset / extent;
    const float maxUnit = max(max(abs(unit.x), abs(unit.y)), abs(unit.z));
    return maxUnit > 1.0 ? center + offset / maxUnit : historyColor;
}

// Bicubic Catmull-Rom from bilinear taps. Bilinear history alone re-filters
// every reprojected frame, compounding into blur over the history's lifetime;
// Catmull-Rom keeps the frequencies a pixel can hold. The corner taps carry
// the smallest weights (w0*w3 products): dropping them and renormalising costs
// little sharpness for five taps instead of nine.
float4 sampleCatmullRom(Sampler2D source, float2 uv, bool corners)
{
    return sampleCatmullRomLevel(source, uv, corners);
}

float4 sampleCatmullRomLevel(Sampler2D source, float2 uv, bool corners)
{
    uint width = 0;
    uint height = 0;
    source.GetDimensions(width, height);
    const float2 size = float2(width, height);
    const float2 samplePosition = uv * size - 0.5;
    const float2 texel = floor(samplePosition);
    const float2 f = samplePosition - texel;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;
    const float2 w0 = f2 - 0.5 * (f3 + f);
    const float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    const float2 w3 = 0.5 * (f3 - f2);
    const float2 w2 = 1.0 - w0 - w1 - w3;
    const float2 w12 = w1 + w2;
    const float2 offset12 = w2 / max(w12, float2(0.0001));
    const float2 inverseSize = 1.0 / size;
    const float2 uv0 = (texel - 0.5) * inverseSize;
    const float2 uv12 = (texel + 0.5 + offset12) * inverseSize;
    const float2 uv3 = (texel + 2.5) * inverseSize;

    float4 result = 0.0;
    float weight = 0.0;
    result += source.SampleLevel(float2(uv12.x, uv0.y), 0) * (w12.x * w0.y);
    result += source.SampleLevel(float2(uv0.x, uv12.y), 0) * (w0.x * w12.y);
    result += source.SampleLevel(float2(uv12.x, uv12.y), 0) * (w12.x * w12.y);
    result += source.SampleLevel(float2(uv3.x, uv12.y), 0) * (w3.x * w12.y);
    result += source.SampleLevel(float2(uv12.x, uv3.y), 0) * (w12.x * w3.y);
    weight += w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    if (corners)
    {
        result += source.SampleLevel(float2(uv0.x, uv0.y), 0) * (w0.x * w0.y);
        result += source.SampleLevel(float2(uv3.x, uv0.y), 0) * (w3.x * w0.y);
        result += source.SampleLevel(float2(uv0.x, uv3.y), 0) * (w0.x * w3.y);
        result += source.SampleLevel(float2(uv3.x, uv3.y), 0) * (w3.x * w3.y);
        weight += w0.x * w0.y + w3.x * w0.y + w0.x * w3.y + w3.x * w3.y;
    }
    // Negative lobes can ring below zero next to bright HDR edges.
    return max(result / max(weight, 0.0001), 0.0);
}

float2 responsiveMotion<N : ITaaNeighbourhood>(float2 uv, N neighbourhood)
{
    float closestDepth = neighbourhood.depth(int2(0));
    float closestLayer = cameraLayer(uv);
    float2 bestMotion = motionTexture.SampleLevel(uv, 0).xy;
    const int2 offsets[4] = {
        int2(-1, 0), int2(1, 0),
        int2(0, -1), int2(0, 1)
    };
    for (uint index = 0; index < 4; ++index)
    {
        const float2 sampleUv = saturate(uv + float2(offsets[index]) * pass.inverseResolution);
        const float sampleDepth = neighbourhood.depth(offsets[index]);
        const float sampleLayer = cameraLayer(sampleUv);
        // Reverse-Z: the largest depth belongs to the nearest surface. Dilate
        // its velocity by one pixel so rasterized silhouette gaps do not pick
        // the background velocity and lose temporal coverage.
        if (sampleLayer > closestLayer || (sampleLayer == closestLayer && sampleDepth > closestDepth))
        {
            closestDepth = sampleDepth;
            closestLayer = sampleLayer;
            bestMotion = motionTexture.SampleLevel(sampleUv, 0).xy;
        }
    }
    return bestMotion;
}

TemporalOutput resolveTemporal<N : ITaaNeighbourhood>(float2 uv, N neighbourhood)
{
    const float layer = cameraLayer(uv);
    // Separate camera depth ranges in history without losing depth precision.
    const float encodedDepth = neighbourhood.depth(int2(0)) + layer * 2.0;
    const float coverage = neighbourhood.depth(int2(0)) > 0.000001 ? 1.0 : 0.0;
    if (pass.parameters[3].x > 0.5)
    {
        // Show the raw raster result. RhiSceneRenderer exaggerates projection
        // jitter to four pixels while this diagnostic is active.
        float3 raw = neighbourhood.color(int2(0));
        // A magenta top/left marker makes it impossible to confuse this with
        // an ordinary history-free TAA frame.
        if (uv.x < 0.012 || uv.y < 0.018)
            raw = lerp(raw, float3(1.0, 0.0, 1.0), 0.8);
        return temporalOutput(raw, encodedDepth, coverage);
    }
    const float2 textureOrientation = float2(1.0, pass.flipY != 0 ? -1.0 : 1.0);
    const float2 currentJitterUv = pass.parameters[2].xy * textureOrientation;
    const float2 previousJitterUv = pass.parameters[2].zw * textureOrientation;
    // A jittered raster sample still belongs to this output pixel; jitter
    // changes its sub-pixel sample location, not its texture address. Shifting
    // the color buffer back here bilinearly filters every pixel on every frame
    // and produces the characteristic stationary whole-frame blur.
    const float2 currentUv = uv;
    const float4 current = float4(neighbourhood.color(int2(0)), 1.0);
    const float currentDepth = neighbourhood.depth(int2(0));
    if (pass.parameters[5].w < 0.5)
        return temporalOutput(current.rgb, encodedDepth, coverage);

    const float2 encodedMotion = responsiveMotion(currentUv, neighbourhood) * textureOrientation;
    // Motion vectors are generated from unjittered matrices and history is
    // stored on the stable output grid, so only geometric motion belongs in
    // history reprojection. Different jitter phases accumulate at the same
    // output texel to provide temporal supersampling.
    const float2 motion = encodedMotion;
    const float2 historyUv = uv - motion;
    if (any(historyUv < 0.0) || any(historyUv > 1.0))
        return temporalOutput(current.rgb, encodedDepth, coverage);

    float3 minColor = 1.0e20;
    float3 maxColor = -1.0e20;
    float3 minHdrColor = 1.0e20;
    float3 maxHdrColor = -1.0e20;
    float3 moment1 = 0.0;
    float3 moment2 = 0.0;
    float3 spatial = 0.0;
    float spatialWeight = 0.0;
    const float centerLuma = luma(current.rgb);
    float minLuma = 1.0e20;
    float maxLuma = -1.0e20;
    float minDepth = currentDepth;
    float maxDepth = currentDepth;
    const float3 centerNormal = neighbourhood.normal(int2(0));
    float minNormalAgreement = 1.0;
    // This frame's colour at the pixel centre rather than at its jittered sample: each neighbour's sample lies its
    // offset plus the jitter from the centre (as reconstructWorldPosition below assumes), weighted by a Blackman-Harris
    // approximation. Moving pixels resolve towards it (see below).
    const float2 jitterPixels = currentJitterUv / max(pass.inverseResolution, float2(0.000001));
    float3 reconstructed = 0.0;
    float reconstructedWeight = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const float3 sampleColor = neighbourhood.color(int2(x, y));
            const float3 mapped = tonemap(sampleColor);
            minColor = min(minColor, mapped);
            maxColor = max(maxColor, mapped);
            minHdrColor = min(minHdrColor, sampleColor);
            maxHdrColor = max(maxHdrColor, sampleColor);
            moment1 += mapped;
            moment2 += mapped * mapped;
            const float sampleLuma = luma(sampleColor);
            minLuma = min(minLuma, sampleLuma);
            maxLuma = max(maxLuma, sampleLuma);
            const float rangeWeight = exp(-abs(sampleLuma - centerLuma) * 4.0);
            const float kernelWeight = (x == 0 && y == 0) ? 4.0 : ((x == 0 || y == 0) ? 2.0 : 1.0);
            const float weight = kernelWeight * rangeWeight;
            spatial += sampleColor * weight;
            spatialWeight += weight;
            const float2 sampleOffset = float2(x, y) + jitterPixels;
            const float centreWeight = exp(-2.29 * dot(sampleOffset, sampleOffset));
            reconstructed += sampleColor * centreWeight;
            reconstructedWeight += centreWeight;
            const float sampleDepth = neighbourhood.depth(int2(x, y));
            minDepth = min(minDepth, sampleDepth);
            maxDepth = max(maxDepth, sampleDepth);
            const float3 sampleNormal = neighbourhood.normal(int2(x, y));
            minNormalAgreement = min(minNormalAgreement, dot(centerNormal, sampleNormal));
        }
    }

    // Quality: Balanced 5-tap, High 9-tap Catmull-Rom.
    const float4 historySample = sampleCatmullRomLevel(historyTexture, historyUv, pass.quality > 0);
    moment1 /= 9.0;
    moment2 /= 9.0;
    const float3 sigma = sqrt(max(moment2 - moment1 * moment1, 0.0));
    // A one-sigma clip collapses legitimate alternating sub-pixel coverage at
    // silhouettes back toward the current jagged sample. A modest production-
    // style variance expansion retains those samples while the depth, normal,
    // velocity and HDR bounds below still reject stale history.
    // Upsampling's neighbourhood is bilinear between render samples, which narrows it: widen the clip.
    const float varianceGamma = pass.parameters[3].z > 0.0 ? 2.0 : 1.25;
    minColor = max(minColor, moment1 - sigma * varianceGamma);
    maxColor = min(maxColor, moment1 + sigma * varianceGamma);
    const float3 clippedHistoryMapped = clipHistoryToNeighborhood(
        tonemap(historySample.rgb), minColor, maxColor);
    const float3 history = inverseTonemap(clippedHistoryMapped);

    // History alpha contains last frame's depth. Sampling this frame's depth
    // and normals at historyUv compares different surfaces during a pan.
    const float3 world = reconstructWorldPosition(currentUv + currentJitterUv, currentDepth,
        pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
    const float4 previousClip = mul(pass.worldToLocal, float4(world, 1.0));
    const float previousNdcDepth = previousClip.z / max(previousClip.w, 0.000001);
    const float expectedDepth = pass.parameters[4].w > 0.5
        ? temporalMetadataTexture.SampleLevel(currentUv, 0).x
        : (pass.zeroToOneDepth != 0 ? previousNdcDepth : previousNdcDepth * 0.5 + 0.5);
    // A bilinear alpha sample invents intermediate depths at silhouettes.
    // Test the contributing history texels' depth interval instead, preserving
    // legitimate fractional edge coverage while rejecting uncovered surfaces.
    // The history's texel size: the output's when TAA upsamples (lane 3.zw), else this frame's.
    const float2 historyInverse = pass.parameters[3].z > 0.0 ? pass.parameters[3].zw : pass.inverseResolution;
    const float2 historyBase = floor(historyUv / historyInverse - 0.5);
    float historyMinDepth = 1.0, historyMaxDepth = 0.0;
    bool hasMatchingLayer = false;
    bool historyLayersSupported = true;
    uint historyWidth, historyHeight;
    historyDepthTexture.GetDimensions(historyWidth, historyHeight);
    // Encoded depths of the 2x2 history footprint, indexed y * 2 + x.
    float4 historyDepths;
    if (all(abs(float2(historyWidth, historyHeight) * historyInverse - 1.0) < 0.0001))
    {
        // History at the output resolution: one raw gather returns the same
        // four texels; clamp addressing matches the clamped loads below.
        historyDepths = historyDepthTexture.GatherRed((historyBase + 1.0) * historyInverse).wzxy;
    }
    else
    {
        for (int tap = 0; tap < 4; ++tap)
        {
            const float2 tapUv = (historyBase + float2(tap & 1, tap >> 1) + 0.5) * historyInverse;
            const int2 historyTexel = clamp(int2(floor(saturate(tapUv) * float2(historyWidth, historyHeight))),
                                            int2(0), int2(historyWidth, historyHeight) - 1);
            historyDepths[tap] = historyDepthTexture.Load(int3(historyTexel, 0)).r;
        }
    }
    // The camera layers of the current 3x3 neighbourhood, one bit each: gathered once, the first time a history texel
    // holds another layer than this pixel's (only along layer silhouettes), rather than once per such texel.
    uint neighborhoodLayers = 0u;
    bool neighborhoodGathered = false;
    for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 2; ++x)
    {
        const float sampleEncodedDepth = historyDepths[y * 2 + x];
        const float sampleLayer = floor(sampleEncodedDepth * 0.5);
        const float sampleDepth = sampleEncodedDepth - sampleLayer * 2.0;
        if (sampleLayer == layer)
        {
            hasMatchingLayer = true;
            historyMinDepth = min(historyMinDepth, sampleDepth);
            historyMaxDepth = max(historyMaxDepth, sampleDepth);
        }
        if (pass.parameters[4].w > 0.5 && sampleLayer != layer)
        {
            // Jitter can exchange base/overlay samples along a silhouette.
            // Keep that coverage, but reject a layer that has moved away.
            if (!neighborhoodGathered)
            {
                neighborhoodGathered = true;
                for (int ny = -1; ny <= 1; ++ny)
                for (int nx = -1; nx <= 1; ++nx)
                    neighborhoodLayers |= 1u << min(uint(max(cameraLayer(saturate(currentUv + float2(nx, ny) *
                        pass.inverseResolution)), 0.0)), 31u);
            }
            historyLayersSupported = historyLayersSupported &&
                ((neighborhoodLayers >> min(uint(max(sampleLayer, 0.0)), 31u)) & 1u) != 0u;
        }
    }
    const float depthDelta = max(max(historyMinDepth - expectedDepth, expectedDepth - historyMaxDepth), 0.0);
    const float depthValidity = hasMatchingLayer ? 1.0 - smoothstep(pass.parameters[1].x,
        pass.parameters[1].x * 2.0, depthDelta) : 0.0;
    const float motionPixels = length(motion / max(pass.inverseResolution, float2(0.000001)));
    const float disocclusionWeight = smoothstep(0.35, 2.0, motionPixels);
    float validity = lerp(1.0, depthValidity, disocclusionWeight);
    validity *= historyLayersSupported ? 1.0 : 0.0;
    validity *= 1.0 / (1.0 + length(motion) * max(pass.parameters[1].z, 0.0));
    // Coverage at an edge naturally differs from the current jitter sample.
    // Reject lighting changes only outside the entire current neighborhood.
    const float historyLuma = luma(historySample.rgb);
    const float lightingDelta = max(max(minLuma - historyLuma, historyLuma - maxLuma), 0.0) / max(maxLuma, 0.05);
    const float lightingValidity = 1.0 - smoothstep(0.08, 0.30, lightingDelta);
    validity *= lerp(1.0, lightingValidity, disocclusionWeight);

    const float3 lowpass = spatial / max(spatialWeight, 0.0001);
    const float localContrast = (maxLuma - minLuma) / max(maxLuma, 0.01);
    const float detailContrast = length(current.rgb - lowpass) /
                                 max(centerLuma + 0.05, 0.05);
    const float detailHistoryScale = lerp(1.0, 0.82,
        saturate(max(localContrast * 0.75, detailContrast * 0.65)));
    const float motionWeight = lerp(pass.parameters[0].y, pass.parameters[0].z,
                                    saturate(motionPixels * 0.35));
    const float interiorHistoryWeight = min(pass.parameters[0].x, motionWeight) *
                                        detailHistoryScale;
    const float depthEdge = smoothstep(pass.parameters[1].x,
                                       pass.parameters[1].x * 4.0,
                                       maxDepth - minDepth);
    const float normalEdge = 1.0 - smoothstep(pass.parameters[1].y - 0.20,
                                              pass.parameters[1].y,
                                              minNormalAgreement);
    // Require a strong luminance transition so ordinary texture detail is not
    // treated like a silhouette and given long-lived history.
    const float luminanceEdge = smoothstep(0.22, 0.55, localContrast);
    const float edgeConfidence = saturate(max(depthEdge, max(normalEdge, luminanceEdge)));
    const float stableEdgeWeight = lerp(0.96, pass.parameters[0].z,
                                        saturate(motionPixels * 0.35));
    const float requestedHistoryWeight = lerp(interiorHistoryWeight,
                                               stableEdgeWeight,
                                               edgeConfidence);
    // Lane 3.y: this frame's sample weight from its jitter offset, mean one
    // (TemporalSampling.h TaaCurrentSampleWeight). Centred samples count more,
    // narrowing the converged filter below the pixel box that equal weights
    // give. Applied before validity so rejected history still yields current.
    const float currentSampleWeight = max(pass.parameters[3].y, 0.0);
    const float weightedHistoryWeight = saturate(1.0 - (1.0 - requestedHistoryWeight) * currentSampleWeight);
    const float historyWeight = clamp(weightedHistoryWeight * validity, 0.0, 0.96);
    // A still pixel keeps its raw jittered sample: history averages the jitter phases on the stable grid, and a
    // reconstruction would soften every frame. A moving pixel takes less history, so its raw sample would carry the
    // jitter into the output and the whole moving image would wobble by a fraction of a pixel each frame; it takes
    // the centred reconstruction instead.
    const float3 centred = reconstructed / max(reconstructedWeight, 0.0001);
    float3 currentColor = lerp(current.rgb, centred, saturate(motionPixels * 0.5));
    float blendHistory = historyWeight;
    if (pass.parameters[3].z > 0.0)
    {
        // Upsampling (lane 3.zw): this output pixel lies between the render's jittered samples. Weight the nearest
        // 3x3 samples by their distance to the pixel's centre in render pixels, and lean on history by how far the
        // closest one fell, so the output gathers each frame's samples where they land.
        const float2 renderSize = 1.0 / max(pass.inverseResolution, float2(1.0e-6));
        const float2 centre = currentUv * renderSize;
        const int2 nearest = int2(floor(centre));
        float3 upsampled = 0.0;
        float upsampledWeight = 0.0, closest = 0.0;
        for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const int2 texel = clamp(nearest + int2(x, y), int2(0), int2(renderSize) - 1);
            const float2 offset = float2(nearest + int2(x, y)) + 0.5 + jitterPixels - centre;
            const float weight = exp(-2.29 * dot(offset, offset));
            upsampled += sceneTexture.Load(int3(texel, 0)).rgb * weight;
            upsampledWeight += weight;
            closest = max(closest, weight);
        }
        currentColor = upsampled / max(upsampledWeight, 0.0001);
        // closest is 1 for a sample on the centre and about 0.56 half a render pixel away.
        const float confidence = saturate((closest - 0.25) / 0.75);
        blendHistory = validity > 0.0 ? lerp(max(historyWeight, 0.96), historyWeight, confidence) : historyWeight;
    }
    // Sharpening runs after the resolve on the output only (UpscalerSharpening),
    // so this history never accumulates it.
    float3 resolved = lerp(currentColor, history, blendHistory);
    const float3 hdrExtent = max(maxHdrColor - minHdrColor, 0.001);
    resolved = clamp(resolved, minHdrColor - hdrExtent * 0.35,
                     maxHdrColor + hdrExtent * 0.35);
    const float historyCoverage = historyCoverageTexture.SampleLevel(historyUv, 0).r;
    // Resolve the cutout mask with the same reprojection and history weight as
    // color. Reject removed geometry outside the current coverage neighborhood.
    const float resolvedCoverage = clamp(lerp(coverage, historyCoverage, historyWeight),
        minDepth > 0.000001 ? 1.0 : 0.0, maxDepth > 0.000001 ? 1.0 : 0.0);
    return temporalOutput(max(resolved, 0.0), encodedDepth, resolvedCoverage);
}

[shader("fragment")]
TemporalOutput fragmentMain(FullscreenVertexOutput input)
{
    SampledNeighbourhood neighbourhood;
    neighbourhood.uv = orientFullscreenUv(input.uv, pass.flipY);
    return resolveTemporal(neighbourhood.uv, neighbourhood);
}

// The same resolve, one thread per texel: each 8x8 group loads its texels and a one-texel border of colour, depth and
// normal into a tile once, instead of every pixel sampling its 3x3 neighbourhood (27 fetches) from the textures.
[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    const int2 size = int2(round(1.0 / max(pass.inverseResolution, float2(1.0e-6))));
    const int2 origin = int2(groupId.xy) * int(TaaGroupSize) - 1;
    for (uint index = groupIndex; index < TaaTileSize * TaaTileSize; index += TaaGroupSize * TaaGroupSize)
    {
        const int2 texel = clamp(origin + int2(index % TaaTileSize, index / TaaTileSize), int2(0), size - 1);
        taaTileColor[index] = sceneTexture.Load(int3(texel, 0)).rgb;
        taaTileDepth[index] = depthTexture.Load(int3(texel, 0)).r;
        taaTileNormal[index] = normalize(normalTexture.Load(int3(texel, 0)).rgb * 2.0 - 1.0);
    }
    GroupMemoryBarrierWithGroupSync();
    const int2 texel = int2(groupId.xy * TaaGroupSize + threadId.xy);
    if (any(texel >= size))
        return;
    SharedNeighbourhood neighbourhood;
    neighbourhood.local = int2(threadId.xy);
    // Texel rows run with uv (orientFullscreenUv); the output pixel is the fragment resolve's for this uv.
    const float2 uv = (float2(texel) + 0.5) * pass.inverseResolution;
    const TemporalOutput output = resolveTemporal(uv, neighbourhood);
    const int2 pixel = int2(texel.x, pass.flipY != 0 ? texel.y : size.y - 1 - texel.y);
    resolvedColor[pixel] = output.color;
    resolvedCoverage[pixel] = output.coverage;
    resolvedDepth[pixel] = output.encodedDepth;
}
