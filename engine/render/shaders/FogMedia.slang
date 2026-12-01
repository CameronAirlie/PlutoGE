// Local fog media (docs/FOG.md): fog volumes and the glow of local lights in the fog. BasicRenderer packs the view's
// media into FogMediaParameters (render/src/atmosphere/FogMedia.h) at PLUTO_FOG_MEDIA_SLOT.
//
// Volumes are boxes or ellipsoids placed by a world-to-unit-volume transform. Add volumes contribute medium: extinction
// (density), scattering (density times albedo), glow (emission) and a forward-scattering anisotropy, which overlapping
// volumes mix by density. Multiply volumes scale the density of every fog inside them, the height fog included.
//
// Requires FogLightingParameters.slang (the frame's local lights) and CloudNoise.slang (density noise).
#ifndef PLUTO_FOG_MEDIA
#define PLUTO_FOG_MEDIA
#include "../include/PlutoGE/render/FogMediaConfig.h"

struct FogMediaVolume
{
    float4 worldToVolume[3];
    float4 shape;            // x shape (0 box, 1 ellipsoid), y blend (0 add, 1 multiply), z edge fade, w density
    float4 albedoAnisotropy; // rgb albedo, w anisotropy
    float4 emissionFalloff;  // rgb emission per metre, w height falloff per metre
    float4 noise;            // x strength, y frequency per metre, z world height
};

[[vk::binding(PLUTO_FOG_MEDIA_SLOT, 0)]]
cbuffer FogMediaParameters : register(b18, space0)
{
    // x volume count, y local light contribution, z local light count, w 1 when there is anything local.
    float4 fogMediaHeader;
    // x the froxel medium's history weight (0 without usable history).
    float4 fogMediaFroxels;
    float4 fogLightScattering[PLUTO_FOG_LIGHT_SCATTERING_ROWS];
    FogMediaVolume fogMediaVolumes[PLUTO_FOG_MAX_VOLUMES];
};

bool fogMediaActive() { return fogMediaHeader.w > 0.5; }

static const float FOG_MEDIA_FOUR_PI = 12.566370614359172;

// Henyey-Greenstein phase for anisotropy g; `cosine` is between the view ray and the direction toward the light.
float fogPhase(float g, float cosine)
{
    g = clamp(g, -0.85, 0.85);
    const float denominator = max(1.0 + g * g - 2.0 * g * cosine, 0.0001);
    return (1.0 - g * g) / (FOG_MEDIA_FOUR_PI * pow(denominator, 1.5));
}

// The medium of the fog volumes at a point, before lighting.
struct FogLocalMaterial
{
    float3 scattering; // per metre, coloured by albedo
    float extinction;  // per metre
    float3 emission;   // per metre
    float anisotropy;  // density-weighted mean
    float multiplier;  // product of Multiply volumes, applied to every fog (height fog included) at the point
};

// 1 at the core, fading to 0 on the surface over the edge fade (FogVolume.cpp FogVolumeShapeWeight).
float fogVolumeShapeWeight(FogMediaVolume volume, float3 local)
{
    const float3 a = abs(local) * 2.0;
    const float inside = volume.shape.x > 0.5 ? 1.0 - length(a) : 1.0 - max(a.x, max(a.y, a.z));
    if (inside <= 0.0)
        return 0.0;
    return volume.shape.z > 0.0 ? saturate(inside / volume.shape.z) : 1.0;
}

// `windOffset` drifts the volumes' noise with the height fog's (lane 5.xyz of the fog pass).
FogLocalMaterial sampleFogLocalMaterial(float3 position, float3 windOffset)
{
    FogLocalMaterial material;
    material.scattering = 0.0;
    material.extinction = 0.0;
    material.emission = 0.0;
    material.anisotropy = 0.0;
    material.multiplier = 1.0;
    float weightedAnisotropy = 0.0;
    const int count = min(int(fogMediaHeader.x), PLUTO_FOG_MAX_VOLUMES);
    const float4 world = float4(position, 1.0);
    for (int index = 0; index < count; ++index)
    {
        const FogMediaVolume volume = fogMediaVolumes[index];
        const float3 local = float3(dot(volume.worldToVolume[0], world), dot(volume.worldToVolume[1], world),
                                    dot(volume.worldToVolume[2], world));
        const float weight = fogVolumeShapeWeight(volume, local);
        if (weight <= 0.0)
            continue;
        if (volume.shape.y > 0.5)
        {
            material.multiplier *= lerp(1.0, max(volume.shape.w, 0.0), weight);
            continue;
        }
        float density = max(volume.shape.w, 0.0) * weight;
        if (volume.emissionFalloff.w > 0.0)
            density *= exp(-volume.emissionFalloff.w * (local.y + 0.5) * volume.noise.z);
        if (volume.noise.x > 0.0 && volume.noise.y > 0.0)
        {
            const float3 p = (position + windOffset) * volume.noise.y * float3(1.0, 2.0, 1.0);
            const float noise = cloudNoise(p) * 0.65 + cloudNoise(p * 2.03 + float3(17.1, 9.2, 13.7)) * 0.35;
            density *= 1.0 + saturate(volume.noise.x) * clamp((noise - 0.5) * 4.0, -1.0, 1.0);
        }
        material.extinction += density;
        material.scattering += density * saturate(volume.albedoAnisotropy.rgb);
        material.emission += max(volume.emissionFalloff.rgb, 0.0) * weight;
        weightedAnisotropy += density * volume.albedoAnisotropy.w;
    }
    material.anisotropy = material.extinction > 0.0 ? weightedAnisotropy / material.extinction : 0.0;
    material.extinction *= material.multiplier;
    material.scattering *= material.multiplier;
    material.emission *= material.multiplier;
    return material;
}

// Light from the frame's local lights scattered toward the camera per unit of scattering at `position`, for a medium
// of anisotropy `g`, times each light's volumetric scattering and the Local Light Contribution. Unshadowed: lights
// glow through walls that stand between the light and the fog, but only within their range.
float3 fogLocalLightRadiance(float3 position, float3 rayDirection, float g)
{
    float3 radiance = 0.0;
    const int count = min(int(fogMediaHeader.z), PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4);
    for (int light = 0; light < count; ++light)
    {
        const float scattering = fogLightScattering[light / 4][light % 4];
        if (scattering <= 0.0)
            continue;
        const float range = fogPointPositionRange[light].w;
        const float3 offset = fogPointPositionRange[light].xyz - position;
        const float distance = length(offset);
        if (range <= 0.0 || distance >= range)
            continue;
        const float3 toLight = offset / max(distance, 0.0001);
        // Fog has no surface to protect from the light's singularity; a 0.2 m core keeps the glow finite near it.
        float attenuation = (1.0 - smoothstep(range * 0.9, range, distance)) / max(distance * distance, 0.04);
        const uint type = uint(fogPointDirectionSpot[light].w + 0.5);
        if (type == 1u) // spot: the cone, as BasicLit.slang applies it
            attenuation *= smoothstep(fogPointSettings[light].z,
                                      max(fogPointSettings[light].w, fogPointSettings[light].z + 0.000001),
                                      dot(-toLight, fogPointDirectionSpot[light].xyz));
        else if (type == 2u) // rectangle: a cosine emitter along its forward axis
            attenuation *= saturate(dot(-toLight, fogPointDirectionSpot[light].xyz));
        if (attenuation <= 0.0)
            continue;
        radiance += fogPointColorIntensity[light].rgb * fogPointColorIntensity[light].w * attenuation * scattering *
                    fogPhase(g, dot(rayDirection, toLight));
    }
    return radiance * max(fogMediaHeader.y, 0.0);
}
#endif
