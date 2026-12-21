// Image-based lens flare (docs/LENS_FLARE.md), after the approach of Unreal's lens flare and John Chapman's
// pseudo lens flare:
//   prefilterMain    bright pass at a quarter of the view's resolution (Karis-weighted, soft threshold)
//   downsampleMain   the bright pass at an eighth: one aperture sprite per texel
//   sprite*          every bright texel drawn as the aperture's shape (the cookie), added up at a quarter resolution
//   streakMain       one pass of the anamorphic streak blur (Kawase streak: four passes of growing step)
//   ghostsMain       ghosts (mirrored, scaled copies of the sprite image), halo and streaks
//   compositeMain    the flare added to the scene at full resolution
//
// Lanes (RhiPostProcessAdapter AdaptLensFlare; BasicRenderer::RenderLensFlare fills 4.w, 6.w and 7):
//   0: intensity, threshold, soft knee, cookie size (share of the view's height)
//   1: ghost intensity, ghost spacing, ghost chromatic shift, edge fade
//   2: halo intensity, halo radius, halo width, halo chromatic shift
//   3: streak intensity, streak length, streak angle (radians), cookie rotation (radians)
//   4: streak tint, w 1 when a cookie texture is bound
//   5: tint, w aperture blades
//   6: x blade roundness, w the view's aspect (width / height)
//   7: per pass. Prefilter/streak/composite: xy the sampled texture's texel size; streak z the step in texels;
//      sprites zw the sprite grid's size; ghosts z 1 when streaks are bound.
#include "Fullscreen.slang"
#include "PostProcessParameters.slang"

[[vk::binding(0, 0)]] cbuffer LensFlareParameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(1, 0)]] Sampler2D sourceTexture : register(t1, space0);
[[vk::binding(7, 0)]] Sampler2D auxiliaryTexture : register(t7, space0);
[[vk::binding(8, 0)]] Sampler2D streakTexture : register(t8, space0);
[[vk::binding(9, 0)]] Sampler2D cookieTexture : register(t9, space0);

static const float kPi = 3.14159265;
// The share of a sprite's square the aperture covers, so the sprite carries the light of the texel it stands for.
static const float kApertureCoverage = 0.7;

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint vertexId : SV_VertexID) { return fullscreenVertex(vertexId); }

float luminance(float3 color) { return dot(color, float3(0.2126, 0.7152, 0.0722)); }

// One prefilter tap weighted by 1 / (1 + luma) (Karis average), so a lone sub-pixel highlight cannot become a
// flickering ghost. Non-finite colour is dropped.
void karisTap(float2 uv, inout float3 sum, inout float weightSum)
{
    float3 color = sourceTexture.SampleLevel(uv, 0.0).rgb;
    color = all(isfinite(color)) ? max(color, 0.0) : float3(0.0);
    const float weight = 1.0 / (1.0 + luminance(color));
    sum += color * weight;
    weightSum += weight;
}

[shader("fragment")]
float4 prefilterMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float2 texel = pass.parameters[7].xy;
    // Four bilinear taps cover the 4x4 source texels under this quarter-resolution texel.
    float3 sum = 0.0;
    float weightSum = 0.0;
    karisTap(uv + float2(-texel.x, -texel.y), sum, weightSum);
    karisTap(uv + float2(texel.x, -texel.y), sum, weightSum);
    karisTap(uv + float2(-texel.x, texel.y), sum, weightSum);
    karisTap(uv + float2(texel.x, texel.y), sum, weightSum);
    const float3 color = sum / max(weightSum, 1.0e-6);

    const float brightness = max(color.r, max(color.g, color.b));
    const float threshold = max(pass.parameters[0].y, 0.0);
    const float knee = max(threshold * saturate(pass.parameters[0].z), 1.0e-4);
    float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1.0e-5);
    const float contribution = max(soft, brightness - threshold) / max(brightness, 1.0e-5);
    return float4(color * max(contribution, 0.0), 1.0);
}

[shader("fragment")]
float4 downsampleMain(FullscreenVertexOutput input) : SV_Target
{
    // Bilinear at the texel's centre averages the 2x2 bright texels under it.
    return float4(max(sourceTexture.SampleLevel(orientFullscreenUv(input.uv, pass.flipY), 0.0).rgb, 0.0), 1.0);
}

struct SpriteOutput
{
    float4 position : SV_Position;
    float2 local : TEXCOORD0; // -1..1 across the sprite, +y down the image
    float3 color : TEXCOORD1;
};

// Six vertices per sprite (Draw(6 * sprites)): one sprite per texel of the eighth-resolution bright image, collapsed
// to nothing when that texel is dark, which most are.
[shader("vertex")]
SpriteOutput spriteVertex(uint vertexId : SV_VertexID)
{
    const float2 corners[6] = {float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
                               float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)};
    const uint gridWidth = max(uint(pass.parameters[7].z), 1u);
    const uint gridHeight = max(uint(pass.parameters[7].w), 1u);
    const uint sprite = vertexId / 6u;
    const float2 corner = corners[vertexId % 6u];

    SpriteOutput output;
    output.position = float4(2.0, 2.0, 0.0, 1.0);
    output.local = corner;
    output.color = 0.0;
    const uint2 texel = uint2(sprite % gridWidth, sprite / gridWidth);
    const float2 center = (float2(texel) + 0.5) / float2(gridWidth, gridHeight);
    const float3 color = sourceTexture.SampleLevel(center, 0.0).rgb;
    if (sprite >= gridWidth * gridHeight || max(color.r, max(color.g, color.b)) <= 1.0e-4)
        return output;

    // The sprite is square on screen and at least a few target texels across.
    const float aspect = max(pass.parameters[6].w, 1.0e-3);
    const float halfHeight = max(pass.parameters[0].w * 0.5, 1.5 * pass.inverseResolution.y);
    const float2 halfSize = float2(halfHeight / aspect, halfHeight);
    // The texel's light, spread over the sprite: its share of the image over the sprite's share.
    const float spread = (1.0 / float(gridWidth * gridHeight)) / (4.0 * halfSize.x * halfSize.y * kApertureCoverage);
    const float2 uv = center + corner * halfSize;
    output.position = float4(orientFullscreenUv(uv, pass.flipY) * 2.0 - 1.0, 0.0, 1.0);
    output.color = color * spread;
    return output;
}

// The default aperture: a polygon of `blades` blades with circumradius 1, rounded toward a circle by `roundness`. 0
// at the centre, 1 on the edge.
float apertureDistance(float2 p, float blades, float roundness)
{
    const float radius = length(p);
    const float sector = 2.0 * kPi / blades;
    const float angle = atan2(p.y, p.x) + kPi * 4.0;
    const float offset = angle - sector * floor(angle / sector) - sector * 0.5;
    const float polygon = radius * cos(offset) / cos(kPi / blades);
    return lerp(polygon, radius, roundness);
}

[shader("fragment")]
float4 spriteFragment(SpriteOutput input) : SV_Target
{
    const float rotation = pass.parameters[3].w;
    const float c = cos(rotation), s = sin(rotation);
    const float2 p = float2(c * input.local.x + s * input.local.y, -s * input.local.x + c * input.local.y);
    float3 shape;
    if (pass.parameters[4].w > 0.5)
    {
        const float2 cookieUv = p * 0.5 + 0.5;
        const float inside = all(cookieUv >= 0.0) && all(cookieUv <= 1.0) ? 1.0 : 0.0;
        shape = max(cookieTexture.Sample(cookieUv).rgb, 0.0) * inside;
    }
    else
    {
        const float distance = apertureDistance(p, clamp(pass.parameters[5].w, 3.0, 16.0), saturate(pass.parameters[6].x));
        const float edge = max(fwidth(distance), 1.0e-3);
        const float mask = saturate((1.0 - distance) / edge + 0.5);
        // Real bokeh is brighter toward its rim (spherical aberration).
        shape = mask * lerp(0.85, 1.25, smoothstep(0.4, 1.0, distance));
    }
    // Premultiplied blend with alpha 0: the sprites add up.
    return float4(input.color * shape, 0.0);
}

// Fades sources near the image's edge, so lights fade out of the flare instead of popping as they leave the view.
float edgeWindow(float2 uv)
{
    const float fade = max(pass.parameters[1].w, 1.0e-3);
    const float2 window = saturate(min(uv, 1.0 - uv) / fade);
    const float2 smoothWindow = window * window * (3.0 - 2.0 * window);
    return all(uv >= 0.0) && all(uv <= 1.0) ? smoothWindow.x * smoothWindow.y : 0.0;
}

[shader("fragment")]
float4 streakMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float2 texel = pass.parameters[7].xy;
    const float step = max(pass.parameters[7].z, 1.0);
    const float angle = pass.parameters[3].z;
    const float2 direction = float2(cos(angle), sin(angle)) * texel;
    // Weight falls to 1% at the streak's half length (Streak Length is a share of the view's width).
    const float halfLength = max(pass.parameters[3].y * 0.5 / texel.x, 1.0);
    const float falloff = log(0.01) / halfLength;
    float3 sum = 0.0;
    float weightSum = 0.0;
    for (int tap = -3; tap <= 3; ++tap)
    {
        const float distance = abs(float(tap)) * step;
        const float2 sampleUv = uv + direction * float(tap) * step;
        const float weight = exp(falloff * distance);
        const float inside = all(sampleUv >= 0.0) && all(sampleUv <= 1.0) ? 1.0 : 0.0;
        sum += sourceTexture.SampleLevel(sampleUv, 0.0).rgb * weight * inside;
        weightSum += weight;
    }
    return float4(sum / weightSum, 1.0);
}

// Ghosts: x their scale through the image's centre (negative mirrors to the light's opposite side), yzw their tint.
static const float4 kGhosts[8] = {
    float4(-0.25, 1.00, 0.80, 0.55), float4(-0.50, 0.45, 0.85, 1.00), float4(-0.90, 0.75, 0.55, 1.00),
    float4(-1.50, 0.55, 1.00, 0.60), float4(-2.50, 1.00, 0.60, 0.30), float4(0.45, 0.50, 0.65, 1.00),
    float4(0.75, 1.00, 0.55, 0.75), float4(1.35, 0.50, 1.00, 0.95)};
static const float kGhostWeights[8] = {0.9, 0.7, 0.5, 0.35, 0.2, 0.6, 0.4, 0.3};

float3 ghostSample(float2 fromCenter, float scale, float chromatic)
{
    // A light at p from the centre makes this ghost at scale * p, so this texel shows the light at offset / scale.
    const float2 red = 0.5 + fromCenter / (scale * (1.0 + chromatic));
    const float2 green = 0.5 + fromCenter / scale;
    const float2 blue = 0.5 + fromCenter / (scale * (1.0 - chromatic));
    return float3(auxiliaryTexture.SampleLevel(red, 0.0).r * edgeWindow(red),
                  auxiliaryTexture.SampleLevel(green, 0.0).g * edgeWindow(green),
                  auxiliaryTexture.SampleLevel(blue, 0.0).b * edgeWindow(blue));
}

float haloTap(float2 fromCenter, float2 direction, float radius, int channel)
{
    const float aspect = max(pass.parameters[6].w, 1.0e-3);
    const float2 sampleUv = 0.5 + fromCenter - float2(direction.x / aspect, direction.y) * radius;
    // Fades the warped image away from the centre, so the halo reads as a ring (Chapman's halo weight).
    const float2 centred = float2((sampleUv.x - 0.5) * aspect, sampleUv.y - 0.5);
    const float ring = pow(saturate(1.0 - length(centred) / 0.75), 5.0);
    return sourceTexture.SampleLevel(sampleUv, 0.0)[channel] * ring * edgeWindow(sampleUv);
}

[shader("fragment")]
float4 ghostsMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float2 fromCenter = uv - 0.5;

    float3 ghosts = 0.0;
    const float spacing = max(pass.parameters[1].y, 0.1);
    const float chromatic = pass.parameters[1].z;
    if (pass.parameters[1].x > 0.0)
        for (int index = 0; index < 8; ++index)
            ghosts += ghostSample(fromCenter, kGhosts[index].x * spacing, chromatic) * kGhosts[index].yzw *
                      kGhostWeights[index];

    float3 halo = 0.0;
    if (pass.parameters[2].x > 0.0)
    {
        const float aspect = max(pass.parameters[6].w, 1.0e-3);
        const float2 centred = float2(fromCenter.x * aspect, fromCenter.y);
        const float distance = length(centred);
        const float2 direction = distance > 1.0e-5 ? centred / distance : float2(0.0, 0.0);
        const float radius = pass.parameters[2].y;
        const float width = pass.parameters[2].z;
        const float chromaticRadius = pass.parameters[2].w * radius;
        for (int channel = 0; channel < 3; ++channel)
        {
            const float channelRadius = radius + chromaticRadius * float(channel - 1);
            halo[channel] = haloTap(fromCenter, direction, channelRadius - width, channel) * 0.25 +
                            haloTap(fromCenter, direction, channelRadius, channel) * 0.5 +
                            haloTap(fromCenter, direction, channelRadius + width, channel) * 0.25;
        }
    }

    float3 streaks = 0.0;
    if (pass.parameters[7].z > 0.5)
        streaks = streakTexture.SampleLevel(uv, 0.0).rgb * pass.parameters[4].rgb * pass.parameters[3].x;

    const float3 flare = ghosts * pass.parameters[1].x + halo * pass.parameters[2].x + streaks;
    return float4(max(flare, 0.0), 1.0);
}

[shader("fragment")]
float4 compositeMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float4 scene = sourceTexture.Sample(uv);
    // 3x3 tent over the quarter-resolution flare, so the aperture's edges do not show its texels.
    const float2 d = pass.parameters[7].xy;
    float3 flare = auxiliaryTexture.Sample(uv).rgb * 4.0;
    flare += (auxiliaryTexture.Sample(uv + float2(d.x, 0.0)).rgb + auxiliaryTexture.Sample(uv - float2(d.x, 0.0)).rgb +
              auxiliaryTexture.Sample(uv + float2(0.0, d.y)).rgb + auxiliaryTexture.Sample(uv - float2(0.0, d.y)).rgb) * 2.0;
    flare += auxiliaryTexture.Sample(uv + d).rgb + auxiliaryTexture.Sample(uv - d).rgb +
             auxiliaryTexture.Sample(uv + float2(d.x, -d.y)).rgb + auxiliaryTexture.Sample(uv + float2(-d.x, d.y)).rgb;
    flare = max(flare * (1.0 / 16.0), 0.0);
    return float4(scene.rgb + flare * pass.parameters[5].rgb * max(pass.parameters[0].x, 0.0), scene.a);
}
