// Surface cache card capture (SurfaceCacheScene, docs/dev/surface-cache-plan.md step 2): draws one object into one
// card of the atlas, orthographically along the card's face, and writes what lighting needs there.
//
// A card covers the object's local box: texel (x, y) of the card is the box's (u, v) coordinate across the face, and
// depth is the distance in from the face, 0 at the face and 1 at the far side, so the depth test keeps the surface
// nearest the face. Outputs (SurfaceCacheLayers.slang decodes them):
//   0 albedo    rgb diffuse reflectance (base colour less metal and transmission), a 1 where a surface is
//   1 normal    rgb world normal * 0.5 + 0.5, a 1 where a surface is
//   2 emission  RGBM: rgb * a * PLUTO_SURFACE_CACHE_EMISSION_RANGE is the emitted radiance
//   depth       as above
// The surface's material comes from the draw's hit-surface description (RayTracedSurface.h): its base colour and
// emission textures times their factors where it samples them, its means otherwise. Masked materials discard below
// their cutoff, so leaf cards capture leaves, not their quads.
#include "SurfaceCacheLayers.slang"

// Mirrors SurfaceCacheCardCapture (SurfaceCacheScene.cpp).
[[vk::binding(0, 0)]] cbuffer SurfaceCacheCardCapture : register(b0, space0)
{
    column_major float4x4 normalMatrix; // object to world, for normals (inverse transpose)
    float4 boxMin;          // xyz the local box's minimum
    float4 boxSize;         // xyz its size (never zero)
    uint4 face;             // x the axis the card looks along, y its u axis, z its v axis, w 1 when it looks from +
    float4 albedoFactor;    // rgb times the sampled base colour; a 1 when the base colour texture is sampled
    float4 emissionFactor;  // rgb times the sampled emission; a 1 when the emission texture is sampled
    float4 meanAlbedo;      // rgb the albedo without a texture; a the alpha cutoff
    float4 meanEmission;    // rgb the emission without a texture; a 1 when emission reads uv2
    float4 uvScaleAlpha;    // xy texture coordinate scale; z 1 for masked materials; w the base colour's alpha factor
};
[[vk::binding(1, 0)]] Sampler2D baseColorTexture : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D emissionTexture : register(t2, space0);

struct VertexInput
{
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    [[vk::location(5)]] float2 uv2 : TEXCOORD1;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float2 uv2 : TEXCOORD1;
};

struct FragmentOutput
{
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
    float4 emission : SV_Target2;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    const float3 local = (input.position - boxMin.xyz) / boxSize.xyz;
    const float across = local[face.x];
    VertexOutput output;
    output.position = float4(local[face.y] * 2.0 - 1.0, local[face.z] * 2.0 - 1.0, face.w != 0u ? 1.0 - across : across, 1.0);
    output.normal = mul((float3x3)normalMatrix, input.normal);
    output.uv = input.uv * uvScaleAlpha.xy;
    output.uv2 = input.uv2 * uvScaleAlpha.xy;
    return output;
}

[shader("fragment")]
FragmentOutput fragmentMain(VertexOutput input)
{
    float3 albedo = meanAlbedo.rgb;
    if (albedoFactor.a > 0.5 || uvScaleAlpha.z > 0.5)
    {
        const float4 texel = baseColorTexture.Sample(input.uv);
        if (uvScaleAlpha.z > 0.5 && texel.a * uvScaleAlpha.w < meanAlbedo.a)
            discard;
        if (albedoFactor.a > 0.5)
            albedo = texel.rgb * albedoFactor.rgb;
    }
    float3 emission = meanEmission.rgb;
    if (emissionFactor.a > 0.5)
        emission = emissionTexture.Sample(meanEmission.a > 0.5 ? input.uv2 : input.uv).rgb * emissionFactor.rgb;
    const float normalLength = length(input.normal);
    const float3 normal = normalLength > 1.0e-6 ? input.normal / normalLength : float3(0.0, 1.0, 0.0);
    FragmentOutput output;
    output.albedo = float4(saturate(albedo), 1.0);
    output.normal = float4(normal * 0.5 + 0.5, 1.0);
    output.emission = surfaceCacheEncodeEmission(emission);
    return output;
}
