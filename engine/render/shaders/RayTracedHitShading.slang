// Shading of a hardware ray's hit (RayTracingScene): the instance record's material, optionally textured, and the
// lights that reach it. Shared by DDGI's hardware ray source (DDGIRayQueryTrace.slang) and ray-traced reflections
// (RayTracedReflections.slang), so a surface seen in a traced reflection is lit exactly as the probes see it.
//
// The includer provides PI, CloudOcclusion.slang (evaluateCloudLighting, and the cloud shadow atlas it samples) and
// RayTracedScene.slang (the traced scene, occludedThroughFoliage). The lights are a RayTracedLighting constant buffer
// (raytracing/RayTracedLighting.h) at set 0, binding PLUTO_RT_LIGHTING_BINDING (4 unless defined first).
//
// With PLUTO_RT_TEXTURED_HITS a hit can sample its record's textures through the bindless table (set 4), at the mip
// level of the ray's footprint.
#ifndef PLUTO_RAY_TRACED_HIT_SHADING
#define PLUTO_RAY_TRACED_HIT_SHADING

#include "../include/PlutoGE/render/RayTracingConfig.h"

#ifndef PLUTO_RT_LIGHTING_BINDING
#define PLUTO_RT_LIGHTING_BINDING 4
#endif

// Mirrors RayTracedLighting (raytracing/RayTracedLighting.h).
[[vk::binding(PLUTO_RT_LIGHTING_BINDING, 0)]] cbuffer RayTracedLighting
{
    float4 sunDirectionIntensity;                        // xyz towards the light, w illuminance
    float4 sunColor;                                     // rgb colour, w 1 when shadowed by rays
    uint4 localLightCount;                               // x count
    float4 localPositionRange[PLUTO_RT_MAX_LOCAL_LIGHTS];   // xyz position, w range
    float4 localColorIntensity[PLUTO_RT_MAX_LOCAL_LIGHTS];  // rgb colour, w intensity (candela)
    float4 localDirectionType[PLUTO_RT_MAX_LOCAL_LIGHTS];   // xyz direction, w 0 point, 1 spot, 2 one-sided rectangle
    float4 localCone[PLUTO_RT_MAX_LOCAL_LIGHTS];            // spot inner, outer cone cosines
};

// How far secondary rays start off the surface they leave.
static const float RayOffset = 0.001;

#ifdef PLUTO_RT_TEXTURED_HITS
[[vk::binding(0, 4)]] Sampler2D bindlessTextures[] : register(t0, space4);

// A texture coordinate set at the hit (barycentric `weights`), and twice its triangle's area in it.
float2 hitCoordinates(uint64_t vertices, uint3 corner, uint offset, float3 weights, out float area)
{
    const float2 a = *((float2 *)(vertices + uint64_t(corner.x) * PLUTO_RT_VERTEX_STRIDE + offset));
    const float2 b = *((float2 *)(vertices + uint64_t(corner.y) * PLUTO_RT_VERTEX_STRIDE + offset));
    const float2 c = *((float2 *)(vertices + uint64_t(corner.z) * PLUTO_RT_VERTEX_STRIDE + offset));
    area = abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y));
    return a * weights.x + b * weights.y + c * weights.z;
}

// A bindless texture sampled over a ray's footprint: `footprint` world units wide on a triangle whose texture
// coordinates cover `uvArea` where it covers `worldArea` (both doubled).
float3 sampleHitTexture(uint texture, float2 uv, float uvArea, float worldArea, float footprint)
{
    uint width, height, levels;
    bindlessTextures[NonUniformResourceIndex(texture)].GetDimensions(0, width, height, levels);
    const float texelsPerUnit = sqrt(uvArea * float(width) * float(height) / max(worldArea, 1.0e-12));
    const float lod = clamp(log2(max(footprint * texelsPerUnit, 1.0e-6)), 0.0, float(max(levels, 1u) - 1u));
    return bindlessTextures[NonUniformResourceIndex(texture)].SampleLevel(uv, lod).rgb;
}

// Replaces the record's mean albedo and emission with the textures it names, sampled at the committed hit.
void texturedSurface(RayTracedInstance instance, uint primitive, float2 barycentrics, float worldArea, float footprint,
                     inout float3 albedo, inout float3 emission)
{
    const uint64_t vertices = (uint64_t(instance.geometry.y) << 32) | uint64_t(instance.geometry.x);
    const uint64_t indices = (uint64_t(instance.geometry.w) << 32) | uint64_t(instance.geometry.z);
    uint *triangle = (uint *)(indices + uint64_t(instance.surface.x + primitive * 3u) * 4u);
    const uint3 corner = uint3(triangle[0], triangle[1], triangle[2]);
    const float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    const float2 scale = instance.uvScale.xy;
    const float scaleArea = abs(scale.x * scale.y);
    if (instance.surface.y != PLUTO_RT_NO_TEXTURE)
    {
        float uvArea;
        const float2 uv = hitCoordinates(vertices, corner, PLUTO_RT_VERTEX_UV_OFFSET, weights, uvArea) * scale;
        albedo = saturate(sampleHitTexture(instance.surface.y, uv, uvArea * scaleArea, worldArea, footprint) *
                          instance.albedoFactor.rgb);
    }
    if (instance.surface.z != PLUTO_RT_NO_TEXTURE)
    {
        const uint offset = (instance.surface.w & PLUTO_RT_SURFACE_EMISSION_UV2) != 0u ? PLUTO_RT_VERTEX_UV2_OFFSET
                                                                                     : PLUTO_RT_VERTEX_UV_OFFSET;
        float uvArea;
        const float2 uv = hitCoordinates(vertices, corner, offset, weights, uvArea) * scale;
        emission = max(sampleHitTexture(instance.surface.z, uv, uvArea * scaleArea, worldArea, footprint) *
                       instance.emissionFactor.rgb, 0.0);
    }
}
#endif

// Direct light reaching a surface at `position` with `normal`, per unit of diffuse reflectance (times 1 / pi).
float3 rayTracedDirectLight(CloudOcclusionParameters clouds, float3 position, float3 normal)
{
    float3 light = 0.0;
    const float3 towardsSun = sunDirectionIntensity.xyz;
    const float sunCosine = dot(normal, towardsSun);
    if (sunDirectionIntensity.w > 0.0 && sunCosine > 0.0)
    {
        // The clouds first: under a cloud's shadow the shadow ray is not worth tracing.
        const float cloudSun = evaluateCloudLighting(clouds, position, towardsSun).sun;
        if (cloudSun > 1.0 / 1024.0 &&
            (sunColor.w < 0.5 || !occludedThroughFoliage(position + normal * RayOffset, towardsSun, PLUTO_RT_MAX_DISTANCE)))
            light += sunColor.rgb * sunDirectionIntensity.w * sunCosine * cloudSun;
    }
    for (uint index = 0; index < min(localLightCount.x, uint(PLUTO_RT_MAX_LOCAL_LIGHTS)); ++index)
    {
        const float3 offset = localPositionRange[index].xyz - position;
        const float distanceSquared = dot(offset, offset);
        const float range = localPositionRange[index].w;
        if (distanceSquared >= range * range) continue;
        const float distance = sqrt(distanceSquared);
        const float3 l = offset / max(distance, 0.0001);
        const float cosine = dot(normal, l);
        if (cosine <= 0.0) continue;
        float attenuation = (1.0 - smoothstep(range * 0.9, range, distance)) / max(distanceSquared, 0.0001);
        const float type = localDirectionType[index].w;
        if (type > 1.5)
            // A rectangle far from the hit: a cosine emitter at its centre.
            attenuation *= saturate(dot(-l, localDirectionType[index].xyz));
        else if (type > 0.5)
            attenuation *= smoothstep(localCone[index].x, max(localCone[index].y, localCone[index].x + 0.000001),
                                      dot(-l, localDirectionType[index].xyz));
        light += localColorIntensity[index].rgb * localColorIntensity[index].w * attenuation * cosine;
    }
    return light / PI;
}

#endif
