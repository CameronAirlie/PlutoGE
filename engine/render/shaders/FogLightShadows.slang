// Local light shadows for fog (FogMedia.slang's FOG_MEDIA_LIGHT_SHADOW): a point light's cube shadow map and a spot
// light's virtual shadow map, sampled at a point of fog. Fog points have no surface, so each is one comparison of the
// point's distance with the occluder's, filtered by the froxels' averaging rather than by a kernel. Lights without a
// shadow map are unshadowed.
//
// Requires FogLightingParameters.slang (the frame's local lights) and
// DirectionalVolumeShadow.slang (the virtual shadow maps: vsm, virtualShadowAtlas, virtualShadowTable).
#ifndef PLUTO_FOG_LIGHT_SHADOWS
#define PLUTO_FOG_LIGHT_SHADOWS
#include "../include/PlutoGE/render/FogMediaConfig.h"
#include "../include/PlutoGE/render/LocalShadowConfig.h"

[[vk::binding(PLUTO_FOG_POINT_SHADOW_SLOT, 0)]] Sampler2D fogPointShadowAtlas;

// The local shadow atlas texel `texel` of face `face` of the tile `code` (BasicLit.slang localShadowTile), as a
// texture coordinate; `faceSize` receives the face's size in texels.
float2 fogLocalShadowUv(uint code, uint face, float2 uv, out float faceSize)
{
    const float cell = max(fogPointParameters.z, 2.0) * 0.5;
    const uint index = code & (PLUTO_LOCAL_SHADOW_FULL_TILE - 1u);
    faceSize = code >= PLUTO_LOCAL_SHADOW_FULL_TILE ? 2.0 * cell : cell;
    const float2 origin = float2(index % PLUTO_LOCAL_SHADOW_GRID_X, index / PLUTO_LOCAL_SHADOW_GRID_X) * cell;
    const float2 texel = (clamp(floor(uv * faceSize), 0.0, faceSize - 1.0) + 0.5);
    return (origin + float2(face * faceSize, 0.0) + texel) /
           (float2(PLUTO_LOCAL_SHADOW_GRID_X, PLUTO_LOCAL_SHADOW_GRID_Y) * cell);
}
// The distance along a face's axis that the atlas's stored projected depth stands for (settings.yz's transform first).
float fogLocalShadowDistance(float stored, float2 depthTransform, float range)
{
    const float nearPlane = PLUTO_LOCAL_SHADOW_NEAR, farPlane = max(range, 0.02);
    const float ndc = (stored - depthTransform.y) / max(depthTransform.x, 1e-6);
    return farPlane * nearPlane / max(farPlane - ndc * (farPlane - nearPlane), 1e-6);
}

// The cube face a ray from the light leaves through, and where (BasicLit.slang pointShadowFace and pointShadowUv).
float fogPointShadowVisibility(uint light, float3 position)
{
    const float4 settings = fogPointSettings[light];
    const float3 ray = position - fogPointPositionRange[light].xyz;
    const float3 axis = abs(ray);
    uint face;
    float2 p;
    if (axis.x >= axis.y && axis.x >= axis.z)
    {
        face = ray.x >= 0 ? 0u : 1u;
        p = ray.x >= 0 ? float2(-ray.z, -ray.y) / ray.x : float2(ray.z, -ray.y) / -ray.x;
    }
    else if (axis.y >= axis.z)
    {
        face = ray.y >= 0 ? 2u : 3u;
        p = ray.y >= 0 ? float2(ray.x, ray.z) / ray.y : float2(ray.x, -ray.z) / -ray.y;
    }
    else
    {
        face = ray.z >= 0 ? 4u : 5u;
        p = ray.z >= 0 ? float2(ray.x, -ray.y) / ray.z : float2(-ray.x, -ray.y) / -ray.z;
    }
    float2 uv = p * 0.5 + 0.5;
    if (fogPointParameters.y > 0.5) uv.y = 1.0 - uv.y;
    float faceSize;
    const float stored = fogPointShadowAtlas.SampleLevel(fogLocalShadowUv(uint(settings.x), face, uv, faceSize), 0).r;
    // The atlas holds the occluder's projected depth along the face axis (a 90 degree perspective from
    // PLUTO_LOCAL_SHADOW_NEAR to the light's range, then settings.yz's depth transform). Back to a distance along that axis.
    const float occluder = fogLocalShadowDistance(stored, settings.yz, fogPointPositionRange[light].w);
    const float receiver = max(axis.x, max(axis.y, axis.z));
    return receiver <= occluder * 1.02 + 0.05 ? 1.0 : 0.0;
}

float fogSpotShadowVisibility(uint light, float3 position)
{
    const uint level = uint(fogPointSettings[light].y);
    for (uint attempt = 0; attempt < 2; ++attempt)
    {
        const uint sampleLevel = level + attempt * PLUTO_VSM_SPOT_COUNT;
        const float3 coordinate = virtualCoordinate(vsm, sampleLevel, position);
        if (any(coordinate.xy <= 0.0) || any(coordinate.xy >= 1.0) || coordinate.z < 0.0 || coordinate.z > 1.0)
            return 1.0;
        float visibility;
        if (filterVirtualShadow(vsm, virtualShadowAtlas, virtualShadowTable, sampleLevel, coordinate, float2(0.0),
                                0.0005, 1.0, visibility))
            return visibility;
    }
    return 1.0;
}

// A spot light's face in the local shadow atlas (BasicLit.slang evaluateSpotAtlasShadow), one comparison.
float fogSpotAtlasShadowVisibility(uint light, float3 position)
{
    const float3 forward = fogPointDirectionSpot[light].xyz;
    const float3 worldUp = abs(forward.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 side = normalize(cross(forward, worldUp));
    const float3 up = cross(side, forward);
    const float outerCos = clamp(fogPointSettings[light].z, 0.01, 0.9999);
    const float tanHalf = sqrt(1.0 - outerCos * outerCos) / outerCos;
    const float3 offset = position - fogPointPositionRange[light].xyz;
    const float along = dot(offset, forward);
    if (along <= PLUTO_LOCAL_SHADOW_NEAR) return 1.0;
    float2 uv = float2(dot(offset, side), dot(offset, up)) / (along * tanHalf) * 0.5 + 0.5;
    if (fogPointParameters.y > 0.5) uv.y = 1.0 - uv.y;
    if (any(uv <= 0.0) || any(uv >= 1.0)) return 1.0;
    float faceSize;
    const float stored = fogPointShadowAtlas.SampleLevel(fogLocalShadowUv(uint(fogPointSettings[light].x), 0, uv, faceSize), 0).r;
    const float occluder = fogLocalShadowDistance(stored, float2(1.0, 0.0), fogPointPositionRange[light].w);
    return along <= occluder * 1.02 + 0.05 ? 1.0 : 0.0;
}

float fogLocalLightShadow(uint light, float3 position)
{
    const uint type = uint(fogPointDirectionSpot[light].w + 0.5);
    if (type == 0u && fogPointSettings[light].x >= 0.0)
        return fogPointShadowVisibility(light, position);
    if (type == 1u && fogPointSettings[light].y >= 0.0)
        return fogSpotShadowVisibility(light, position);
    if (type == 1u && fogPointSettings[light].x >= 0.0)
        return fogSpotAtlasShadowVisibility(light, position);
    return 1.0;
}
#define FOG_MEDIA_LIGHT_SHADOW(light, position) fogLocalLightShadow(light, position)
#endif
