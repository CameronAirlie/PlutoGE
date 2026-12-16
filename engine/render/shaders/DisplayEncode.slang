#include "Fullscreen.slang"
// Encodes a frame for an HDR display (docs/HDR_OUTPUT.md, DisplayOutputEncoder.h). Both inputs are display gamma
// with paper white at 1: `display` is the 8-bit display target with the UI and outlines drawn over it, `hdr` the
// same frame before them with its highlights above 1. Where the two differ the UI drew, and the display target is
// shown at paper white; elsewhere the highlights are kept.

[[vk::binding(0, 0)]] cbuffer EncodeParameters : register(b0, space0)
{
    float4 settings; // x mode (1 HDR10, 2 scRGB), y paper white nits, z peak nits, w 1 when there is no HDR input
};
[[vk::binding(1, 0)]] Sampler2D displayTexture : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D hdrTexture : register(t2, space0);

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

// SMPTE ST 2084 (PQ) from absolute luminance, nits.
float3 encodePq(float3 nits)
{
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    const float3 y = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

// Linear Rec. 709 to Rec. 2020 primaries (ITU-R BT.2087).
float3 rec709ToRec2020(float3 color)
{
    return float3(dot(color, float3(0.6274, 0.3293, 0.0433)), dot(color, float3(0.0691, 0.9195, 0.0114)),
                  dot(color, float3(0.0164, 0.0880, 0.8956)));
}

[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy);
    const float3 display = displayTexture.Load(int3(pixel, 0)).rgb;
    float3 signal = display;
    if (settings.w < 0.5)
    {
        const float3 hdr = hdrTexture.Load(int3(pixel, 0)).rgb;
        // The display target holds saturate(hdr) in 8 bits until something draws over it.
        const float3 difference = abs(display - round(saturate(hdr) * 255.0) / 255.0);
        if (max(difference.r, max(difference.g, difference.b)) < 1.5 / 255.0)
            signal = hdr;
    }
    const float paperWhite = max(settings.y, 1.0);
    const float3 nits = min(pow(max(signal, 0.0), 2.2) * paperWhite, max(settings.z, paperWhite));
    if (settings.x > 1.5)
        return float4(nits / 80.0, 1.0);
    return float4(encodePq(rec709ToRec2020(nits)), 1.0);
}
