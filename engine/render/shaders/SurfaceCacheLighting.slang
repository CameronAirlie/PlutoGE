// Surface cache card lighting (SurfaceCacheLighting, docs/dev/surface-cache-plan.md step 3): lights the texels of the
// scheduled cards in texture space and writes their outgoing diffuse radiance to the radiance layer.
//
// One 8 x 8 group per tile of a card. A texel's world position comes from its card (SurfaceCacheCardToWorld: u, v
// across the card, depth from the depth layer) and its normal from the normal layer. Its radiance is
//     albedo * (direct / pi + DDGI irradiance) + emission
// with the sun (shadowed by the virtual shadow maps where they hold the texel, else an optional shadow map), up to 16
// local lights (attenuated as VCT injection does, shaped by their photometric profiles and occluded by marching the
// voxel scene) and DDGI's bounce (DDGIForward.slang, absent without a volume or when the consumer adds its own). Texels without a surface, and the card's padding, are cleared,
// so bilinear reads at a card's edge fade out rather than reading a neighbour.
#include "SurfaceCacheLayers.slang"
#include "DDGIForward.slang"
#include "VoxelSceneSampling.slang"
#include "LightProfileSampling.slang"
#include "VirtualShadowCommon.slang"
#include "VirtualShadowSampling.slang"

struct SurfaceCacheLocalLight
{
    float4 positionRange;  // xyz position, w range
    float4 colorIntensity; // rgb colour, a intensity
    float4 directionSpot;  // xyz direction, w 1 for spots
    float4 cone;           // x outer, y inner cone cosines
    float4 profileAxisLayer; // the profile's nadir and atlas layer, w < 0 for none
    float4 profileRight;     // its horizontal angle 0
};

struct SurfaceCacheLitCard
{
    column_major float4x4 cardToWorld; // (u, v, depth, 1) to world
    uint4 rect;                        // atlas x, y, width, height (padding included)
};

// SurfaceCacheLightingParameters.counts.w flags.
static const uint SurfaceCacheSun = 1u, SurfaceCacheShadowMap = 2u, SurfaceCacheVirtualShadows = 4u,
                  SurfaceCacheVoxelOcclusion = 8u, SurfaceCacheBounce = 16u;

// Mirrors SurfaceCacheLightingParameters (SurfaceCacheLighting.cpp). Bindings 20-32 stay clear of the voxel scene's (4,
// 8-13) and DDGI's forward lookup (44-49).
[[vk::binding(20, 0)]] cbuffer SurfaceCacheLightingParameters
{
    float4 sunDirection;            // xyz towards the sun, w 1 when it shines
    float4 sunRadiance;             // rgb colour times intensity
    column_major float4x4 shadowMatrix;
    float4 shadowParameters;        // x depth scale, y depth bias, z 1 to flip v, w receiver bias
    float4 shadowTexel;             // xy one shadow texel in uv
    uint4 counts;                   // x local lights, y tiles, z atlas size, w flags
    SurfaceCacheLocalLight localLights[16];
};
[[vk::binding(21, 0)]] StructuredBuffer<SurfaceCacheLitCard> litCards;
[[vk::binding(22, 0)]] StructuredBuffer<uint4> litTiles;
[[vk::binding(23, 0)]] Sampler2D albedoLayer;
[[vk::binding(24, 0)]] Sampler2D normalLayer;
[[vk::binding(25, 0)]] Sampler2D emissionLayer;
[[vk::binding(26, 0)]] Sampler2D depthLayer;
[[vk::binding(27, 0)]] RWTexture2D<float4> radianceLayer;
[[vk::binding(28, 0)]] Sampler2D shadowMap;
[[vk::binding(29, 0)]] Sampler2D lightProfiles;
[[vk::binding(30, 0)]] cbuffer SurfaceCacheVirtualShadows { VirtualShadowParameters surfaceCacheVsm; };
[[vk::binding(31, 0)]] Sampler2D virtualShadowAtlas;
[[vk::binding(32, 0)]] Sampler2D virtualShadowTable;

bool surfaceCacheFlag(uint flag) { return (counts.w & flag) != 0u; }

static const float SurfaceCachePi = 3.14159265;

float4 atlasTexel(Sampler2D layer, uint2 texel)
{
    return layer.SampleLevel((float2(texel) + 0.5) / float(counts.z), 0.0);
}

float shadowMapVisibility(float3 world)
{
    if (!surfaceCacheFlag(SurfaceCacheShadowMap))
        return 1.0;
    const float4 clip = mul(shadowMatrix, float4(world, 1.0));
    const float3 coordinate = clip.xyz / clip.w;
    float2 uv = coordinate.xy * 0.5 + 0.5;
    if (shadowParameters.z > 0.5)
        uv.y = 1.0 - uv.y;
    if (any(uv < 0.0) || any(uv > 1.0) || coordinate.z < 0.0 || coordinate.z > 1.0)
        return 1.0;
    const float receiver = coordinate.z * shadowParameters.x + shadowParameters.y - shadowParameters.w;
    float visible = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            visible += receiver <= shadowMap.SampleLevel(uv + float2(x, y) * shadowTexel.xy, 0.0).r ? 1.0 : 0.0;
    return visible / 9.0;
}

float sunVisibility(float3 world, float3 normal)
{
    if (surfaceCacheFlag(SurfaceCacheVirtualShadows))
    {
        // A texel off the camera's surroundings has no resident page (-1): the shadow map answers it.
        const float texel = max(surfaceCacheVsm.metrics[0].x, 0.00001);
        const float visibility = virtualShadowVolumeVisibility(surfaceCacheVsm, virtualShadowAtlas, virtualShadowTable,
                                                               world + normal * texel, -1.0);
        if (visibility >= 0.0)
            return visibility;
    }
    return shadowMapVisibility(world);
}

float3 localLight(SurfaceCacheLocalLight light, float3 world, float3 normal)
{
    const float3 toLight = light.positionRange.xyz - world;
    const float distance = length(toLight);
    if (distance >= light.positionRange.w)
        return 0.0;
    const float3 direction = toLight / max(distance, 0.0001);
    const float facing = dot(normal, direction);
    if (facing <= 0.0)
        return 0.0;
    float attenuation = (1.0 - smoothstep(light.positionRange.w * 0.9, light.positionRange.w, distance)) /
                        max(distance * distance, 0.0001);
    if (light.directionSpot.w > 0.5)
        attenuation *= smoothstep(light.cone.x, max(light.cone.y, light.cone.x + 0.000001),
                                  dot(-direction, normalize(light.directionSpot.xyz)));
    attenuation *= sampleLightProfile(lightProfiles, light.profileAxisLayer, light.profileRight.xyz, -direction);
    if (attenuation <= 0.0)
        return 0.0;
    // Walls between the texel and the light: march the voxel scene from a voxel off the surface to a voxel short of
    // the light (its fixture fills the voxels around it).
    if (surfaceCacheFlag(SurfaceCacheVoxelOcclusion))
    {
        float covered, voxel;
        const float4 start = sampleScene(world, direction, 0.0, covered, voxel);
        if (covered > 0.0 && distance > 2.0 * voxel)
            attenuation *= segmentVisibility(world + normal * voxel, light.positionRange.xyz - direction * voxel);
    }
    return light.colorIntensity.rgb * light.colorIntensity.a * attenuation * facing;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    if (group.x >= counts.y)
        return;
    const uint4 tile = litTiles[group.x];
    const SurfaceCacheLitCard card = litCards[tile.z];
    const uint2 texel = tile.xy + thread.xy;
    if (any(texel >= card.rect.xy + card.rect.zw))
        return;
    const uint2 usable = card.rect.zw - PLUTO_SURFACE_CACHE_CARD_PADDING;
    const uint2 inCard = texel - card.rect.xy;
    const float4 albedo = atlasTexel(albedoLayer, texel);
    if (any(inCard >= usable) || albedo.a < 0.5)
    {
        radianceLayer[texel] = 0.0;
        return;
    }
    // The capture's viewport is flipped: the card's first row is v = 1.
    const float u = (float(inCard.x) + 0.5) / float(usable.x);
    const float v = 1.0 - (float(inCard.y) + 0.5) / float(usable.y);
    const float depth = atlasTexel(depthLayer, texel).r;
    const float3 world = mul(card.cardToWorld, float4(u, v, depth, 1.0)).xyz;
    const float3 normal = surfaceCacheDecodeNormal(atlasTexel(normalLayer, texel));

    float3 direct = 0.0;
    if (surfaceCacheFlag(SurfaceCacheSun))
    {
        const float facing = max(dot(normal, sunDirection.xyz), 0.0);
        if (facing > 0.0)
            direct += sunRadiance.rgb * facing * sunVisibility(world, normal);
    }
    for (uint index = 0; index < min(counts.x, 16u); ++index)
        direct += localLight(localLights[index], world, normal);
    float3 bounce = 0.0;
    if (surfaceCacheFlag(SurfaceCacheBounce))
    {
        float coverage;
        bounce = ddgiForwardIrradiance(world, normal, normal, coverage);
    }
    const float3 emission = surfaceCacheDecodeEmission(atlasTexel(emissionLayer, texel));
    radianceLayer[texel] = float4(albedo.rgb * (direct / SurfaceCachePi + bounce) + emission, 1.0);
}
