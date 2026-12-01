// Local light shadows for fog (FogMedia.slang's FOG_MEDIA_LIGHT_SHADOW): a point light's cube shadow map and a spot
// light's virtual shadow map, sampled at a point of fog. Fog points have no surface, so each is one comparison of the
// point's distance with the occluder's, filtered by the froxels' averaging rather than by a kernel. Lights without a
// shadow map are unshadowed.
//
// Requires FogLightingParameters.slang (the frame's local lights and point shadow matrices) and
// DirectionalVolumeShadow.slang (the virtual shadow maps: vsm, virtualShadowAtlas, virtualShadowTable).
#ifndef PLUTO_FOG_LIGHT_SHADOWS
#define PLUTO_FOG_LIGHT_SHADOWS
#include "../include/PlutoGE/render/FogMediaConfig.h"

[[vk::binding(PLUTO_FOG_POINT_SHADOW_SLOT, 0)]] Sampler2D fogPointShadowAtlas;

// The cube face a ray from the light leaves through, and where (BasicLit.slang pointShadowFace and pointShadowUv).
float fogPointShadowVisibility(uint light, float3 position)
{
    const float4 settings = fogPointSettings[light];
    const uint row = uint(settings.x);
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
    const float resolution = max(fogPointParameters.z, 1.0);
    uv = (clamp(floor(uv * resolution), 0.0, resolution - 1.0) + 0.5) / resolution;
    const float stored = fogPointShadowAtlas.SampleLevel((uv + float2(face, row)) / float2(6, 4), 0).r;
    // The atlas holds the occluder's projected depth along the face axis (a 90 degree perspective from 0.01 m to the
    // light's range, then settings.yz's depth transform). Back to a distance along that axis.
    const float nearPlane = 0.01, farPlane = max(fogPointPositionRange[light].w, 0.02);
    const float ndc = (stored - settings.z) / max(settings.y, 1e-6);
    const float occluder = farPlane * nearPlane / max(farPlane - ndc * (farPlane - nearPlane), 1e-6);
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

float fogLocalLightShadow(uint light, float3 position)
{
    const uint type = uint(fogPointDirectionSpot[light].w + 0.5);
    if (type == 0u && fogPointSettings[light].x >= 0.0)
        return fogPointShadowVisibility(light, position);
    if (type == 1u && fogPointSettings[light].y >= 0.0)
        return fogSpotShadowVisibility(light, position);
    return 1.0;
}
#define FOG_MEDIA_LIGHT_SHADOW(light, position) fogLocalLightShadow(light, position)
#endif
