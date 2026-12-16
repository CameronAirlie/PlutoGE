#include "../include/PlutoGE/render/PostProcessLayout.h"
#include "Fullscreen.slang"
#include "ColorOperations.slang"

struct ColorOperation
{
    float4 control; // type: 0 tone map, 1 gamma, 2 grading; exposure, gamma, reserved
    float4 parameters[PLUTO_POST_PROCESS_LANES];
};
[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0)
{
    float4 header; // operation count, flipY, time, HDR headroom (expandToneMapHeadroom; 0 for SDR)
    // Passes folded in ahead of the operations (step 12 of docs/dev/renderer-parity-plan.md): x bloom intensity and
    // y 1 when bloom composites (Bloom.slang compositeMain), z 1 when auto exposure applies (AutoExposure.slang
    // applyMain).
    float4 prefix;
    ColorOperation operations[8];
};
[[vk::binding(1, 0)]] Sampler2D sceneTexture : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D bloomTexture : register(t2, space0);
[[vk::binding(3, 0)]] Sampler2D exposureTexture : register(t3, space0);

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, (uint)header.y);
    float3 color = sceneTexture.Sample(uv).rgb;
    if (prefix.y > 0.5)
        color += max(bloomTexture.Sample(uv).rgb, 0.0) * max(prefix.x, 0.0);
    if (prefix.z > 0.5)
        color *= max(exposureTexture.Sample(float2(0.5, 0.5)).r, 0.0);
    for (uint index = 0; index < min((uint)header.x, 8u); ++index)
    {
        const ColorOperation operation = operations[index];
        if (operation.control.x < 0.5)
            color = pow(expandToneMapHeadroom(toneMapCurve(color * max(operation.control.y, 0.0), operation.parameters[0].x),
                                              header.w),
                        1.0 / max(operation.control.z, 0.001));
        else if (operation.control.x < 1.5)
            color = pow(max(color, 0.0), 1.0 / max(operation.control.z, 0.001));
        else
            color = applyColorGrading(color, uv, input.position.xy, header.z, operation.parameters);
    }
    return float4(color, 1);
}
