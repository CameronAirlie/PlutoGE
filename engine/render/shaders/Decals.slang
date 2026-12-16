#include "Fullscreen.slang"
#include "ScreenSpaceCommon.slang"
#include "../include/PlutoGE/render/DecalBufferConfig.h"
[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0)
{
    float4x4 inverseViewProjection, inverseModel;
    float4 color, projectorNormal, material, viewport;
    // Decal buffer only (BasicDecalParameters): roughness, metallic, normal strength, PLUTO_DECAL_* flags; and the camera.
    float4 surface, cameraPosition;
};
[[vk::binding(1, 0)]] Sampler2D sceneColor : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D sceneAlbedo : register(t2, space0);
[[vk::binding(3, 0)]] Sampler2D sceneDepth : register(t3, space0);
[[vk::binding(4, 0)]] Sampler2D sceneNormal : register(t4, space0);
[[vk::binding(5, 0)]] Sampler2D decalTexture : register(t5, space0);
[[vk::binding(6, 0)]] Sampler2D decalNormalTexture : register(t6, space0);
struct DecalOutput { float4 color : SV_Target0; float4 albedo : SV_Target1; };
[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }
[shader("fragment")]
DecalOutput snapshotMain(FullscreenVertexOutput input)
{
    uint width, height; sceneColor.GetDimensions(width, height);
    float2 uv = input.position.xy / float2(width, height);
    DecalOutput result;
    result.color = sceneColor.SampleLevel(uv, 0);
    result.albedo = sceneAlbedo.SampleLevel(uv, 0);
    return result;
}
[shader("fragment")]
DecalOutput fragmentMain(FullscreenVertexOutput input)
{
    float2 uv = input.position.xy * viewport.xy;
    float depth = sceneDepth.SampleLevel(uv, 0).r;
    if (depth <= 0.000001) discard;
    uint conventions = uint(viewport.z);
    float3 world = reconstructWorldPosition(uv, depth, inverseViewProjection, conventions & 1, (conventions >> 1) & 1);
    float3 local = mul(inverseModel, float4(world, 1)).xyz;
    if (any(abs(local) > 0.5)) discard;
    float3 normal = decodeNormal(sceneNormal.SampleLevel(uv, 0).xyz);
    if (dot(normal, projectorNormal.xyz) < projectorNormal.w) discard;
    float4 sample = viewport.w > 0.5 ? decalTexture.Sample((local.xy + 0.5) * material.xy) : float4(1);
    if (material.z == 1 && sample.a < material.w) discard;
    // Lifetime fading is independent of the material's alpha-test coverage.
    float alpha = material.z == 2 ? sample.a * color.a : color.a;
    if (alpha <= 0.001) discard;
    float4 albedo = sceneAlbedo.SampleLevel(uv, 0);
    float3 illumination = sceneColor.SampleLevel(uv, 0).rgb / max(albedo.rgb, float3(0.04));
    float3 decal = sample.rgb * color.rgb;
    DecalOutput result;
    result.color = float4(decal * illumination * alpha, alpha);
    // The blend state preserves receiver coverage in both attachment alphas.
    result.albedo = float4(decal * alpha, alpha);
    return result;
}

// The decal buffer (DecalBufferConfig.h): before surfaces shade, so there is no scene normal or colour yet. The receiver's
// facing comes from its depth, and each target gets the decal's value times its coverage, composited by premultiplied
// blending.
struct DecalBufferOutput { float4 albedo : SV_Target0; float4 normal : SV_Target1; float4 surface : SV_Target2; };
[shader("fragment")]
DecalBufferOutput bufferMain(FullscreenVertexOutput input)
{
    float2 uv = input.position.xy * viewport.xy;
    float depth = sceneDepth.SampleLevel(uv, 0).r;
    uint conventions = uint(viewport.z);
    float3 world = reconstructWorldPosition(uv, depth, inverseViewProjection, conventions & 1, (conventions >> 1) & 1);
    // Derivatives before any lane leaves: the receiver's face normal, turned towards the camera.
    float3 receiverNormal = cross(ddx(world), ddy(world));
    receiverNormal = dot(receiverNormal, receiverNormal) > 1e-20 ? normalize(receiverNormal) : projectorNormal.xyz;
    if (dot(receiverNormal, cameraPosition.xyz - world) < 0.0) receiverNormal = -receiverNormal;
    if (depth <= 0.000001) discard;
    float3 local = mul(inverseModel, float4(world, 1)).xyz;
    if (any(abs(local) > 0.5)) discard;
    if (dot(receiverNormal, projectorNormal.xyz) < projectorNormal.w) discard;
    const float2 decalUv = (local.xy + 0.5) * material.xy;
    float4 sample = viewport.w > 0.5 ? decalTexture.Sample(decalUv) : float4(1);
    if (material.z == 1 && sample.a < material.w) discard;
    float alpha = material.z == 2 ? sample.a * color.a : color.a;
    if (alpha <= 0.001) discard;
    const uint flags = uint(surface.w);
    DecalBufferOutput result = (DecalBufferOutput)0;
    if ((flags & PLUTO_DECAL_AFFECTS_ALBEDO) != 0u)
        result.albedo = float4(sample.rgb * color.rgb * alpha, alpha);
    if ((flags & PLUTO_DECAL_AFFECTS_NORMAL) != 0u)
    {
        float3 normal = receiverNormal;
        if ((flags & PLUTO_DECAL_NORMAL_TEXTURE) != 0u)
        {
            // The decal's x and y axes, flattened onto the receiver, are its texture's tangent frame.
            float3 tangent = inverseModel[0].xyz - receiverNormal * dot(inverseModel[0].xyz, receiverNormal);
            float3 bitangent = inverseModel[1].xyz - receiverNormal * dot(inverseModel[1].xyz, receiverNormal);
            tangent = dot(tangent, tangent) > 1e-12 ? normalize(tangent) : float3(1, 0, 0);
            bitangent = dot(bitangent, bitangent) > 1e-12 ? normalize(bitangent) : cross(receiverNormal, tangent);
            float3 tangentNormal = decalNormalTexture.Sample(decalUv).xyz * 2.0 - 1.0;
            tangentNormal.xy *= surface.z;
            normal = normalize(tangent * tangentNormal.x + bitangent * tangentNormal.y + receiverNormal * max(tangentNormal.z, 0.001));
        }
        result.normal = float4((normal * 0.5 + 0.5) * alpha, alpha);
    }
    if ((flags & PLUTO_DECAL_AFFECTS_SURFACE) != 0u)
        result.surface = float4(saturate(surface.x) * alpha, saturate(surface.y) * alpha, 0.0, alpha);
    return result;
}
