// Screen-space global illumination (ScreenSpaceGlobalIllumination). At the surface guide's resolution unless noted:
//
//   traceMain      cosine-weighted rays per pixel (1-4), stratified over 4 x 4 tiles, marched against the depth
//                  buffer. A ray that hits an on-screen surface gathers its lit colour (capped relative to the mean
//                  scene luminance); one that misses or leaves the screen gathers nothing and leaves that share of the
//                  hemisphere to the existing ambient. Output: rgb = mean gathered radiance over all rays (hit
//                  fraction times the mean radiance of the hits), a = hit fraction.
//   filterMain     edge-aware 3 x 3 a-trous pass at stride parameters[5].w, guided by plane and normal agreement.
//   temporalMain   reprojects history along surface motion, rejects disocclusions against the previous guide and
//                  accumulates by 1 / history length (kept per texel in a second target with a fast luminance
//                  history). History that the fast history or this frame's hit fraction contradicts loses length.
//   compositeMain  full resolution: bilateral upsample against the guide, then replaces the hit share of the ambient
//                  irradiance the indirect target holds (the geometry pass's, or DDGI's):
//                      indirect' = indirect + intensity * (response * gathered - hitFraction * indirect)
//                  and moves scene colour by the same amount. Unlit and glass pixels (indirect alpha zero) are left
//                  alone. Writes scene colour and the new indirect term.
//
// Lanes: 0 = intensity, ray distance, thickness, history weight; 1 = rays per pixel, debug view (1 indirect,
// 2 hit fraction), history depth tolerance (fraction of depth), history normal threshold; 5 = trace size, frame
// index, filter stride; 6.x = history valid, 6.y = previous guide valid. Quality is the march step count.
// worldToLocal: current view space to the previous frame's unjittered clip space.
#include "Fullscreen.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "ScreenSpaceGuideCommon.slang"
#include "DiffuseResponse.slang"

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(1, 0)]] Sampler2D inputTexture : register(t1, space0);
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> rayOutput : register(u2, space0);
[[vk::binding(3, 0)]] Sampler2D guideTexture : register(t3, space0);
[[vk::binding(4, 0)]] Sampler2D depthTexture : register(t4, space0);
[[vk::binding(5, 0)]] Sampler2D normalTexture : register(t5, space0);
[[vk::binding(6, 0)]] Sampler2D materialTexture : register(t6, space0);
[[vk::binding(7, 0)]] Sampler2D motionTexture : register(t7, space0);
[[vk::binding(8, 0)]] Sampler2D sceneTexture : register(t8, space0);
[[vk::binding(9, 0)]] Sampler2D albedoTexture : register(t9, space0);
[[vk::binding(10, 0)]] Sampler2D indirectTexture : register(t10, space0);
[[vk::binding(11, 0)]] Sampler2D historyLengthTexture : register(t11, space0);
[[vk::binding(13, 0)]] Sampler2D historyTexture : register(t13, space0);
[[vk::binding(14, 0)]] Sampler2D previousGuideTexture : register(t14, space0);

#include "SSRCommon.slang"

static const float Pi = 3.141592654;
// Temporal staleness (temporalMain): frames in the fast history; how far history may sit from it, in deviations of
// its noise plus a share of its value; and how fast history beyond that loses length (per tolerance of excess).
static const float FastHistoryFrames = 4.0;
static const float TemporalStaleDeviations = 3.0;
static const float TemporalStaleFloor = 0.1;
static const float TemporalStaleResponse = 4.0;
static const float HitFractionTolerance = 0.05;
// Ray radiance limit, in multiples of the scene's mean luminance (traceMain).
static const float FireflyLimit = 12.0;

int2 traceSize() { return int2(pass.parameters[5].xy); }
int2 fullSize() { return int2(round(1.0 / pass.inverseResolution)); }
float intensity() { return max(pass.parameters[0].x, 0.0); }
float thickness() { return max(pass.parameters[0].z, 0.01); }

struct Surface
{
    float3 position, normal; // view space
    bool valid;
};

Surface loadSurface(Sampler2D source, int2 pixel)
{
    const GuideSurface guide = decodeGuide(source.Load(int3(pixel, 0)));
    Surface surface;
    surface.valid = guide.depth > 0.0;
    surface.position = viewPositionFromLinearDepth(guideRepresentativeUv(pixel, traceSize(), fullSize()), guide.depth,
                                                   pass);
    surface.normal = normalize(mul((float3x3)pass.view, guide.normal));
    return surface;
}

// Cosine-weighted direction about `normal` for the stratified sample u in [0, 1)^2.
float3 cosineDirection(float3 normal, float2 u)
{
    const float3 tangent = normalize(cross(abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(1, 0, 0), normal));
    const float3 bitangent = cross(normal, tangent);
    const float radius = sqrt(u.x);
    const float phi = 2.0 * Pi * u.y;
    return normalize(tangent * (radius * cos(phi)) + bitangent * (radius * sin(phi)) +
                     normal * sqrt(max(1.0 - u.x, 0.0)));
}

float sceneLuminance(float3 color) { return dot(color, float3(0.2126, 0.7152, 0.0722)); }

// One ray: the gathered radiance weighted by its on-screen confidence (rgb) and that confidence (a). Radiance is
// limited to `maxLuminance` (see traceMain).
float4 traceRay(Surface surface, float3 ray, float maxLuminance)
{
    const float start = max(0.01 * -surface.position.z, 0.01);
    const float distance = max(pass.parameters[0].y, start * 2.0);
    const float3 origin = surface.position + surface.normal * start;
    const float4 clipOrigin = mul(pass.projection, float4(origin, 1.0));
    const float4 clipRay = mul(pass.projection, float4(ray, 0.0));
    float low, high, sceneDepth;
    float2 uv;
    if (!firstCrossing(clipOrigin, clipRay, start, distance, clamp(pass.quality, 4u, 64u), low, high, uv, sceneDepth))
        return 0.0;
    for (uint refinement = 0; refinement < 3; ++refinement)
    {
        const float middle = (low + high) * 0.5;
        float2 middleUv;
        float middleDepth, middleSceneDepth;
        if (!projectRay(clipOrigin + clipRay * middle, middleUv, middleDepth)) break;
        if (behindSurface(middleUv, middleDepth, middleSceneDepth))
        {
            high = middle;
            uv = middleUv;
            sceneDepth = middleSceneDepth;
        }
        else low = middle;
    }
    const float4x4 clipToView = mul(pass.view, pass.inverseViewProjection);
    const float rayDepth = -(origin.z + ray.z * high);
    const float delta = depthDelta(uv, sceneDepth, rayDepth, clipToView[2], pass.inverseViewProjection[3]);
    // Behind a thin surface rather than on it, or arriving at its back: light cannot pass.
    const float3 hitNormal = mul((float3x3)pass.view, decodeNormal(normalTexture.SampleLevel(uv, 0.0).xyz));
    if (delta < 0.0 || delta > thickness() || dot(ray, hitNormal) > 0.0)
        return 0.0;
    const float confidence = edgeFade(uv, 0.1);
    float3 radiance = max(sceneTexture.SampleLevel(uv, 0.0).rgb, 0.0);
    const float hitLuminance = sceneLuminance(radiance);
    if (hitLuminance > maxLuminance) radiance *= maxLuminance / hitLuminance;
    return float4(radiance * confidence, confidence);
}

// 4 x 4 Bayer (ordered dither) index of a pixel within its tile: neighbours in any 2 x 2 block differ by 4, 8 and 12.
uint sampleStratum(uint2 position)
{
    static const uint bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    return bayer[position.y * 4u + position.x];
}

groupshared float sharedLuminance[64];

// Mean luminance of the lit scene over a 16 x 16 grid, four taps per thread of the group: a brightness scale for what
// the frame shows, whatever the scene's units or exposure. Every group meters the same taps, so all agree. It is the
// arithmetic mean, not the geometric one auto exposure meters: black pixels (an unlit floor, a night sky) would drag
// a geometric mean to nothing and the limit would remove all bounce light.
float meterSceneLuminance(uint threadIndex)
{
    float sum = 0.0;
    [ForceUnroll] for (uint tap = 0; tap < 4; ++tap)
    {
        const uint cell = threadIndex + tap * 64u;
        const float2 uv = (float2(cell & 15u, cell >> 4) + 0.5) / 16.0;
        sum += sceneLuminance(max(sceneTexture.SampleLevel(uv, 0.0).rgb, 0.0));
    }
    sharedLuminance[threadIndex] = sum;
    GroupMemoryBarrierWithGroupSync();
    [ForceUnroll] for (uint stride = 32; stride > 0; stride >>= 1)
    {
        if (threadIndex < stride) sharedLuminance[threadIndex] += sharedLuminance[threadIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    return sharedLuminance[0] / 256.0;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void traceMain(uint3 id : SV_DispatchThreadID, uint threadIndex : SV_GroupIndex)
{
    const int2 pixel = int2(id.xy);
    // Every thread meters before any returns. Fireflies: one ray in hundreds that finds a tiny, very bright
    // source (an emissive lamp, a sun glint) carries more light than the filters and history can average away, and
    // shows as a flickering dot. As production does (Lumen's maximum ray intensity on pre-exposed colour), each
    // ray's radiance is capped, here at FireflyLimit times the mean scene luminance; sunlit walls and floors stay
    // below it and keep their full bounce.
    const float maxLuminance = FireflyLimit * meterSceneLuminance(threadIndex);
    if (any(pixel >= traceSize())) return;
    const Surface surface = loadSurface(guideTexture, pixel);
    if (!surface.valid || intensity() <= 0.0)
    {
        rayOutput[pixel] = 0.0;
        return;
    }
    const uint rays = clamp(uint(pass.parameters[1].x), 1u, 4u);
    // Ray directions are stratified over each 4 x 4 tile (as production SSGI and Lumen's screen probes do): every
    // frame the tile's 16 pixels take the 16 cells of a 4 x 4 grid over the cosine-weighted hemisphere, and each 2 x 2
    // block covers its four quadrants. With per-pixel random directions a small bright source (a sunlit patch seen
    // from a shaded ceiling) is hit by a clumped, random subset of pixels each frame, and the filters smear every
    // lucky hit into a blob that boils even when nothing moves. The cell assignment advances by an odd step every
    // frame, so each pixel visits every cell in 16 frames, and a per-tile R2 jitter moves the sample inside its cell.
    const uint frame = uint(pass.parameters[5].z);
    const uint bayer = sampleStratum(uint2(pixel) & 3u);
    const float2 jitter = reflectionSampleRotation(float2(pixel >> 2));
    float4 gathered = 0.0;
    for (uint index = 0; index < rays; ++index)
    {
        const uint sample = frame * rays + index;
        const uint cell = (bayer + sample * 7u) & 15u;
        // Upper two bits pick the quadrant, so the four pixels of a 2 x 2 block (Bayer values 4 apart) cover all four.
        const uint quadrant = cell >> 2, sub = cell & 3u;
        const float2 cellCorner = float2((quadrant & 1u) * 2u + (sub & 1u), (quadrant >> 1) * 2u + (sub >> 1));
        const float2 u = (cellCorner + frac(jitter + float(sample) * float2(0.754877666, 0.569840291))) * 0.25;
        gathered += traceRay(surface, cosineDirection(surface.normal, u), maxLuminance);
    }
    rayOutput[pixel] = gathered / float(rays);
}

[shader("vertex")] FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

// Agreement of a neighbouring guide texel with the receiver: on its plane and facing the same way.
float geometryWeight(Surface receiver, Surface neighbour)
{
    if (!neighbour.valid) return 0.0;
    const float tolerance = thickness() * 0.5 + 0.02 * -receiver.position.z;
    const float plane = saturate(1.0 - abs(dot(neighbour.position - receiver.position, receiver.normal)) / tolerance);
    return plane * pow(saturate(dot(receiver.normal, neighbour.normal)), 16.0);
}

[shader("fragment")]
float4 filterMain(FullscreenVertexOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy);
    const Surface receiver = loadSurface(guideTexture, pixel);
    if (!receiver.valid) return 0.0;
    const int stride = max(int(pass.parameters[5].w), 1);
    const float kernel[3] = {0.25, 0.5, 0.25};
    float4 sum = 0.0;
    float weightSum = 0.0;
    [ForceUnroll] for (int y = -1; y <= 1; ++y)
        [ForceUnroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = pixel + int2(x, y) * stride;
            if (any(tap < 0) || any(tap >= traceSize())) continue;
            const float weight = kernel[x + 1] * kernel[y + 1] *
                                 (x == 0 && y == 0 ? 1.0 : geometryWeight(receiver, loadSurface(guideTexture, tap)));
            sum += inputTexture.Load(int3(tap, 0)) * weight;
            weightSum += weight;
        }
    return sum / max(weightSum, 0.000001);
}

struct TemporalOutput
{
    float4 signal : SV_Target0;
    // x = frames accumulated (the next frame's history length); y, z = fast history: the mean and variance of this
    // texel's luminance over about the last FastHistoryFrames frames.
    float4 moments : SV_Target1;
};

TemporalOutput temporalResult(float4 signal, float length, float2 fast)
{
    TemporalOutput output;
    output.signal = signal;
    output.moments = float4(length, fast, 0.0);
    return output;
}

// A history restart: only this frame's light, with the fast history seeded from it.
TemporalOutput temporalRestart(float4 current)
{
    return temporalResult(current, 1.0, float2(sceneLuminance(current.rgb), 0.0));
}

// Accumulates like SVGF and NVIDIA's ReBLUR rather than TAA: each texel keeps how many frames its history holds and
// blends by 1 / length, so a revealed surface converges in a few frames and a settled one averages over up to
// maxLength frames (from the Temporal Blend setting).
//
// History is not clamped to this frame's neighbourhood as TAA does. At one or two rays per pixel the neighbourhood of
// a surface lit by a small bright source (a sunlit patch seen from a shaded ceiling) often holds no ray that found
// it, and comparing against that frame alone reads noise as change: converged light is dragged down until the next
// lucky ray pushes it up again, so it boils even when nothing moves. Instead (ReBLUR's anti-lag) each texel also
// keeps a fast history of its luminance over a few frames and that luminance's temporal variance (as SVGF tracks
// moments). Slow history further from the fast history than that noise explains is stale (a light moved, an occluder
// left): it loses length in proportion, so it adapts within a few frames.
[shader("fragment")]
TemporalOutput temporalMain(FullscreenVertexOutput input)
{
    const int2 pixel = int2(input.position.xy);
    const Surface receiver = loadSurface(guideTexture, pixel);
    if (!receiver.valid) return temporalResult(0.0, 0.0, 0.0);
    const float4 current = inputTexture.Load(int3(pixel, 0));
    if (pass.parameters[6].x < 0.5) return temporalRestart(current);
    const float2 uv = (float2(pixel) + 0.5) / float2(traceSize());
    const int2 surfacePixel = guideRepresentativePixel(pixel, traceSize(), fullSize());
    const float2 orientation = float2(1.0, pass.flipY != 0 ? -1.0 : 1.0);
    const float2 previousUv = uv - motionTexture.Load(int3(surfacePixel, 0)).xy * orientation;
    if (any(previousUv < 0.0) || any(previousUv > 1.0)) return temporalRestart(current);
    const int2 previousPixel = clamp(int2(previousUv * float2(traceSize())), int2(0), traceSize() - 1);
    // The surface must have been visible there last frame.
    if (pass.parameters[6].y > 0.5)
    {
        const GuideSurface previous = decodeGuide(previousGuideTexture.Load(int3(previousPixel, 0)));
        const float4 previousClip = mul(pass.worldToLocal, float4(receiver.position, 1.0));
        const float expectedDepth = abs(pass.projection[3][2]) > 0.000001 ? previousClip.w : previous.depth;
        const float3 worldNormal = mul(receiver.normal, (float3x3)pass.view);
        if (previous.depth <= 0.0 || abs(previous.depth - expectedDepth) > pass.parameters[1].z * expectedDepth ||
            dot(previous.normal, worldNormal) < pass.parameters[1].w)
            return temporalRestart(current);
    }
    float4 history = historyTexture.SampleLevel(previousUv, 0.0);
    const float4 previousMoments = historyLengthTexture.Load(int3(previousPixel, 0));
    const float maxLength = 1.0 / max(1.0 - saturate(pass.parameters[0].w), 1.0 / 64.0);
    float length = min(previousMoments.x, maxLength);
    // Exponentially weighted mean and variance (West's incremental form, stable in half precision).
    const float fastWeight = 1.0 / min(length + 1.0, FastHistoryFrames);
    const float delta = sceneLuminance(current.rgb) - previousMoments.y;
    const float2 fast = float2(previousMoments.y + fastWeight * delta,
                               (1.0 - fastWeight) * (max(previousMoments.z, 0.0) + fastWeight * delta * delta));
    // The fast mean's own noise: the per-frame deviation over the frames it averages. (Judged before this frame it
    // would be zero after every restart, and restarts would chain.)
    const float noise = sqrt(fast.y * fastWeight);
    const float tolerance = TemporalStaleDeviations * noise + TemporalStaleFloor * max(fast.x, 0.0) + 1e-6;
    // A sudden change widens that variance with it, so changes of geometry are read from the hit fraction. Unlike
    // radiance it is not sparse: with stratified rays every tile samples the whole hemisphere, so this frame's 5 x 5
    // neighbourhood measures it well, and it moves at once when an occluder arrives or leaves.
    float hitMean = 0.0, hitSquare = 0.0;
    [ForceUnroll] for (int y = -1; y <= 1; ++y)
        [ForceUnroll] for (int x = -1; x <= 1; ++x)
        {
            const float hit = inputTexture.Load(int3(clamp(pixel + int2(x, y) * 2, int2(0), traceSize() - 1), 0)).a;
            hitMean += hit;
            hitSquare += hit * hit;
        }
    hitMean /= 9.0;
    const float hitDeviation = TemporalStaleDeviations * sqrt(max(hitSquare / 9.0 - hitMean * hitMean, 0.0));
    const float hitTolerance = HitFractionTolerance + hitDeviation;
    const float staleness = max(max(abs(sceneLuminance(history.rgb) - fast.x) - tolerance, 0.0) / tolerance,
                                max(abs(history.a - hitMean) - hitTolerance, 0.0) / hitTolerance);
    length = clamp(length / (1.0 + staleness * TemporalStaleResponse) + 1.0, 1.0, maxLength);
    // History's hit fraction is held within the neighbourhood's deviations, its gathered light scaled with it (the light per hit is
    // kept): unlike a radiance clamp this cannot drag down converged light from sparse bright hits.
    const float clampedHit = clamp(history.a, hitMean - hitDeviation, hitMean + hitDeviation);
    if (history.a > 0.0001) history *= clampedHit / history.a;
    else history = float4(0.0, 0.0, 0.0, clampedHit);
    return temporalResult(lerp(history, current, 1.0 / length), length, fast);
}

struct CompositeOutput
{
    float4 color : SV_Target0;
    float4 indirect : SV_Target1;
};

[shader("fragment")]
CompositeOutput compositeMain(FullscreenVertexOutput input)
{
    const int2 pixel = int2(input.position.xy);
    CompositeOutput output;
    output.color = sceneTexture.Load(int3(pixel, 0));
    output.indirect = indirectTexture.Load(int3(pixel, 0));
    const uint debugView = uint(pass.parameters[1].y);
    const float depth = linearViewDepth(depthTexture.Load(int3(pixel, 0)).r, pass.projection, pass.zeroToOneDepth);
    if (depth <= 0.0 || output.indirect.a < 0.5)
    {
        if (debugView != 0) output.color = float4(0.0, 0.0, 0.0, 1.0);
        return output;
    }
    const float2 uv = (float2(pixel) + 0.5) * pass.inverseResolution;
    const float3 position = viewPositionFromLinearDepth(uv, depth, pass);
    const float3 normal = decodeNormal(normalTexture.Load(int3(pixel, 0)).xyz);
    Surface receiver;
    receiver.position = position;
    receiver.normal = mul((float3x3)pass.view, normal);
    receiver.valid = true;
    const float2 coordinate = uv * float2(traceSize()) - 0.5;
    const int2 base = int2(floor(coordinate));
    const float2 fraction = frac(coordinate);
    float4 gathered = 0.0;
    float weightSum = 0.0;
    [ForceUnroll] for (int y = 0; y < 2; ++y)
        [ForceUnroll] for (int x = 0; x < 2; ++x)
        {
            const int2 texel = clamp(base + int2(x, y), int2(0), traceSize() - 1);
            const float2 bilinear = lerp(1.0 - fraction, fraction, float2(x, y));
            const float weight = bilinear.x * bilinear.y * geometryWeight(receiver, loadSurface(guideTexture, texel));
            gathered += inputTexture.Load(int3(texel, 0)) * weight;
            weightSum += weight;
        }
    // Silhouettes without a matching reduced texel keep the ambient they have.
    gathered = weightSum > 0.0001 ? gathered / weightSum : 0.0;
    const float3 viewDirection = -normalize(position);
    const float4 material = saturate(materialTexture.Load(int3(pixel, 0)));
    // A hit share replaces ambient light on both sides of a thin surface; rays only leave the near one, so its light
    // stands for both.
    const float4 albedoTexel = albedoTexture.Load(int3(pixel, 0));
    const float3 response = ambientDiffuseResponse(albedoTexel.rgb, material.x, material.y,
        receiver.normal, viewDirection, material.a) + foliageFarResponse(albedoTexel, material.a);
    const float3 indirect = max(output.indirect.rgb +
        intensity() * (response * gathered.rgb - saturate(gathered.a) * output.indirect.rgb), 0.0);
    if (debugView == 1)
        output.color = float4(indirect, 1.0);
    else if (debugView == 2)
        output.color = float4(saturate(gathered.aaa), 1.0);
    else
        output.color.rgb = max(output.color.rgb + indirect - output.indirect.rgb, 0.0);
    output.indirect.rgb = indirect;
    return output;
}
