// Draws one cookie texture into its layer of the light cookie atlas (render/src/lighting/LightCookieAtlas.cpp). The
// viewport covers the layer; implicit derivatives pick the source mip that matches the layer's size.
#include "Fullscreen.slang"
#include "../include/PlutoGE/render/LightCookieConfig.h"

[[vk::binding(0, 0)]] cbuffer CookieCopyParameters : register(b0, space0)
{
    float4 layer; // x the layer's first atlas row, y the layer's size in texels
};
[[vk::binding(1, 0)]] Sampler2D source : register(t1, space0);

[shader("vertex")] FullscreenVertexOutput vertexMain(uint vertexId : SV_VertexID)
{
    return fullscreenVertex(vertexId);
}

[shader("fragment")] float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    float2 uv = (input.position.xy - float2(0.0, layer.x)) / layer.y;
    return float4(source.Sample(saturate(uv)).rgb, 1.0);
}
