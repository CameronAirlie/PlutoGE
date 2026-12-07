// Local fog media (docs/FOG.md): fog volumes and the glow of local lights in the fog. BasicRenderer packs the view's
// media into FogMediaParameters (render/src/atmosphere/FogMedia.h). The fog pass (VolumetricFog.slang), glass
// (BasicLit.slang glassAtmosphere) and particles (Particles.slang) all evaluate them here, so the three agree.
//
// Volumes are boxes or ellipsoids placed by a world-to-unit-volume transform. Add volumes contribute medium: extinction
// (density), scattering (density times albedo), glow (emission) and a forward-scattering anisotropy, which overlapping
// volumes mix by density. Multiply volumes scale the density of every fog inside them, the height fog included.
//
// Two ways to evaluate them along a ray:
//   - at points (sampleFogLocalMaterial, evaluateFogLocalMedium), for the fog's froxels and the glass's march, with
//     noise and shadowed light;
//   - analytically over a segment (fogSegmentVolumes, fogSegmentClearing, fogSegmentLightGlow), for the rest of the
//     ray beyond the volumetric distance and for particles: each volume's span, its density at three points, and the
//     closed-form glow of a point light in an even medium. Unshadowed and without noise.
//
// Includers provide, before including this file:
//   - FogEnvironment.slang and FogIntegration.slang (FogMedium, heightFogOpticalDepth, heightFogDensityAt);
//   - the frame's local lights, named by FOG_MEDIA_LIGHT_* (the fog lighting prefix's by default);
//   - optionally FOG_MEDIA_LIGHT_SHADOW(light, position), a light's shadow visibility at a point (1 without it);
//   - optionally PLUTO_CLOUD_NOISE_VOLUME and CloudNoise.slang, for volume noise (point evaluation only);
//   - optionally PLUTO_FOG_MEDIA_BINDING, the block's binding (PLUTO_FOG_MEDIA_SLOT by default).
#ifndef PLUTO_FOG_MEDIA
#define PLUTO_FOG_MEDIA
#include "../include/PlutoGE/render/FogMediaConfig.h"

#ifndef FOG_MEDIA_LIGHT_POSITION_RANGE
#define FOG_MEDIA_LIGHT_POSITION_RANGE fogPointPositionRange
#define FOG_MEDIA_LIGHT_COLOR_INTENSITY fogPointColorIntensity
#define FOG_MEDIA_LIGHT_SETTINGS fogPointSettings
#define FOG_MEDIA_LIGHT_DIRECTION_SPOT fogPointDirectionSpot
#endif
#ifndef FOG_MEDIA_LIGHT_SHADOW
#define FOG_MEDIA_LIGHT_SHADOW(light, position) 1.0
#endif
#ifndef PLUTO_FOG_MEDIA_BINDING
#define PLUTO_FOG_MEDIA_BINDING PLUTO_FOG_MEDIA_SLOT
#endif

struct FogMediaVolume
{
    float4 worldToVolume[3];
    float4 shape;            // x shape (0 box, 1 ellipsoid), y blend (0 add, 1 multiply), z edge fade, w density
    float4 albedoAnisotropy; // rgb albedo, w anisotropy
    float4 emissionFalloff;  // rgb emission per metre, w height falloff per metre
    float4 noise;            // x strength, y frequency per metre, z world height
};

[[vk::binding(PLUTO_FOG_MEDIA_BINDING, 0)]]
cbuffer FogMediaParameters
{
    // x volume count, y local light contribution, z local light count, w 1 when there is anything local.
    float4 fogMediaHeader;
    // x the froxel medium's history weight (0 without usable history); y, z the ray distances the media span near the
    // camera (within the volumetric distance); w the count of moved media (fogMediaMotion).
    float4 fogMediaFroxels;
    // x the farthest distance from the camera any medium reaches: segments starting beyond it hold none.
    float4 fogMediaReach;
    // Forest haze (render/src/atmosphere/FogMedia.h ApplyForestHaze; VolumetricFog.slang forestHaze): the canopy layer's
    // grid (xy origin, z extent, 0 without haze), and x the haze's share of the canopy's extinction, y the metres below
    // the canopy's top over which it thins, z its reach (it thins out over the last 30%).
    float4 fogMediaCanopyGrid;
    float4 fogMediaForestHaze;
    float4 fogLightScattering[PLUTO_FOG_LIGHT_SCATTERING_ROWS];
    FogMediaVolume fogMediaVolumes[PLUTO_FOG_MAX_VOLUMES];
    // Bounding spheres (xyz centre, w radius) of media that moved, appeared or went away since the previous frame:
    // froxels inside them drop the medium's history rather than trail.
    float4 fogMediaMotion[PLUTO_FOG_MAX_MOTION];
};

bool fogMediaActive() { return fogMediaHeader.w > 0.5; }
// Whether a ray segment from the camera starting at `tStart` can meet any medium (the analytic segments' early-out).
bool fogMediaBeyond(float tStart) { return fogMediaActive() && tStart < fogMediaReach.x; }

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

float3 fogVolumeLocal(FogMediaVolume volume, float3 position)
{
    const float4 world = float4(position, 1.0);
    return float3(dot(volume.worldToVolume[0], world), dot(volume.worldToVolume[1], world),
                  dot(volume.worldToVolume[2], world));
}

// 1 at the core, fading to 0 on the surface over the edge fade (FogVolume.cpp FogVolumeShapeWeight).
float fogVolumeShapeWeight(FogMediaVolume volume, float3 local)
{
    const float3 a = abs(local) * 2.0;
    const float inside = volume.shape.x > 0.5 ? 1.0 - length(a) : 1.0 - max(a.x, max(a.y, a.z));
    if (inside <= 0.0)
        return 0.0;
    return volume.shape.z > 0.0 ? saturate(inside / volume.shape.z) : 1.0;
}

// An Add volume's density at a point, noise aside.
float fogVolumeDensity(FogMediaVolume volume, float3 local, float weight)
{
    float density = max(volume.shape.w, 0.0) * weight;
    if (volume.emissionFalloff.w > 0.0)
        density *= exp(-volume.emissionFalloff.w * (local.y + 0.5) * volume.noise.z);
    return density;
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
    for (int index = 0; index < count; ++index)
    {
        const FogMediaVolume volume = fogMediaVolumes[index];
        const float3 local = fogVolumeLocal(volume, position);
        const float weight = fogVolumeShapeWeight(volume, local);
        if (weight <= 0.0)
            continue;
        if (volume.shape.y > 0.5)
        {
            material.multiplier *= lerp(1.0, max(volume.shape.w, 0.0), weight);
            continue;
        }
        float density = fogVolumeDensity(volume, local, weight);
#ifdef PLUTO_CLOUD_NOISE_VOLUME
        if (volume.noise.x > 0.0 && volume.noise.y > 0.0)
        {
            const float3 p = (position + windOffset) * volume.noise.y * float3(1.0, 2.0, 1.0);
            const float noise = cloudNoise(p) * 0.65 + cloudNoise(p * 2.03 + float3(17.1, 9.2, 13.7)) * 0.35;
            density *= 1.0 + saturate(volume.noise.x) * clamp((noise - 0.5) * 4.0, -1.0, 1.0);
        }
#endif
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

float fogLightScatteringOf(int light) { return fogLightScattering[light / 4][light % 4]; }
uint fogLightType(int light) { return uint(FOG_MEDIA_LIGHT_DIRECTION_SPOT[light].w + 0.5); }

// The cone and emitter facing of a light seen from `toLight` (unit, from the point toward the light): spots as
// BasicLit.slang applies them, rectangles as cosine emitters along their forward axis.
float fogLightDirectionality(int light, float3 toLight)
{
    const uint type = fogLightType(light);
    if (type == 1u)
        return smoothstep(FOG_MEDIA_LIGHT_SETTINGS[light].z,
                          max(FOG_MEDIA_LIGHT_SETTINGS[light].w, FOG_MEDIA_LIGHT_SETTINGS[light].z + 0.000001),
                          dot(-toLight, FOG_MEDIA_LIGHT_DIRECTION_SPOT[light].xyz));
    if (type == 2u)
        return saturate(dot(-toLight, FOG_MEDIA_LIGHT_DIRECTION_SPOT[light].xyz));
    return 1.0;
}

// Light from the frame's local lights scattered toward the camera per unit of scattering at `position`, for a medium
// of anisotropy `g`, times each light's volumetric scattering and the Local Light Contribution, and its shadow when
// `shadowed` (a compile-time constant: the analytic segments leave shadows out, which keeps the shadow lookups out of
// the shaders that only march).
// As fogLocalLightRadiance for two media at the point at once (the height fog and the fog volumes, of anisotropies g0
// and g1): one pass over the lights, one shadow lookup each.
[ForceInline]
void fogLocalLightRadiances(float3 position, float3 rayDirection, float g0, float g1, bool shadowed,
                            out float3 radiance0, out float3 radiance1)
{
    radiance0 = 0.0;
    radiance1 = 0.0;
    const int count = min(int(fogMediaHeader.z), PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4);
    for (int light = 0; light < count; ++light)
    {
        const float scattering = fogLightScatteringOf(light);
        if (scattering <= 0.0)
            continue;
        const float range = FOG_MEDIA_LIGHT_POSITION_RANGE[light].w;
        const float3 offset = FOG_MEDIA_LIGHT_POSITION_RANGE[light].xyz - position;
        const float distance = length(offset);
        if (range <= 0.0 || distance >= range)
            continue;
        const float3 toLight = offset / max(distance, 0.0001);
        // Fog has no surface to protect from the light's singularity; a 0.2 m core keeps the glow finite near it.
        float attenuation = (1.0 - smoothstep(range * 0.9, range, distance)) / max(distance * distance, 0.04) *
                            fogLightDirectionality(light, toLight);
        if (attenuation <= 0.0)
            continue;
        if (shadowed)
            attenuation *= FOG_MEDIA_LIGHT_SHADOW(uint(light), position);
        const float3 incoming = FOG_MEDIA_LIGHT_COLOR_INTENSITY[light].rgb * FOG_MEDIA_LIGHT_COLOR_INTENSITY[light].w *
                                attenuation * scattering;
        const float cosine = dot(rayDirection, toLight);
        radiance0 += incoming * fogPhase(g0, cosine);
        radiance1 += incoming * fogPhase(g1, cosine);
    }
    const float contribution = max(fogMediaHeader.y, 0.0);
    radiance0 *= contribution;
    radiance1 *= contribution;
}

[ForceInline]
float3 fogLocalLightRadiance(float3 position, float3 rayDirection, float g, bool shadowed)
{
    float3 radiance, unused;
    fogLocalLightRadiances(position, rayDirection, g, g, shadowed, radiance, unused);
    return radiance;
}

// The light reaching a point of fog, before any medium's albedo or phase: the sky times the Ambient Contribution,
// and the sun times the Directional Contribution and its visibility there.
struct FogMediaIncident
{
    float3 ambient;
    float3 sun;
    float3 sunDirection;
};

// The height fog at a point, for its own glow around local lights: its extinction there (density variation
// included, Multiply volumes not), albedo and anisotropy.
struct FogMediaHeightFog
{
    float extinction;
    float3 albedo;
    float anisotropy;
};

// The local medium at a point (FogCell.medium): rgb the light it adds per metre, alpha its extinction per metre, both
// times `weight`; and the Multiply volumes' factor on every fog there, toward 1 as `weight` falls.
float4 evaluateFogLocalMedium(float3 position, float3 rayDirection, float3 windOffset, FogMediaIncident incident,
                              FogMediaHeightFog heightFog, float weight, out float multiplier)
{
    const FogLocalMaterial material = sampleFogLocalMaterial(position, windOffset);
    multiplier = lerp(1.0, material.multiplier, weight);
    float3 source = 0.0;
    const float heightFogScattering = heightFog.extinction * multiplier;
    // Local lights for both media in one pass: the height fog's own glow around them, and the volumes'.
    float3 heightFogLights = 0.0, volumeLights = 0.0;
    if ((heightFogScattering > 0.0 || material.extinction > 0.0) && fogMediaHeader.y > 0.0)
        fogLocalLightRadiances(position, rayDirection, heightFog.anisotropy, material.anisotropy, true, heightFogLights,
                               volumeLights);
    source += heightFogScattering * heightFog.albedo * heightFogLights;
    if (material.extinction > 0.0)
    {
        // Volumes take the height fog's sky, sun and local light, with their own albedo and phase.
        const float3 incoming = incident.ambient +
                                incident.sun * fogPhase(material.anisotropy, dot(rayDirection, incident.sunDirection)) +
                                volumeLights;
        source += material.scattering * incoming;
    }
    source += material.emission;
    return float4(source, material.extinction) * weight;
}

// ---- analytic segments ------------------------------------------------------------------------------------------

// The ray distances [t0, t1] inside a volume (its unit box or sphere), false when the ray misses it.
bool fogVolumeSpan(FogMediaVolume volume, float3 origin, float3 direction, out float t0, out float t1)
{
    const float3 o = fogVolumeLocal(volume, origin);
    const float3 d = float3(dot(volume.worldToVolume[0].xyz, direction), dot(volume.worldToVolume[1].xyz, direction),
                            dot(volume.worldToVolume[2].xyz, direction));
    t0 = 0.0;
    t1 = 0.0;
    if (volume.shape.x > 0.5)
    {
        // |o + t d| = 0.5
        const float a = dot(d, d);
        if (a <= 1e-12) return false;
        const float b = dot(o, d), c = dot(o, o) - 0.25;
        const float discriminant = b * b - a * c;
        if (discriminant <= 0.0) return false;
        const float root = sqrt(discriminant);
        t0 = (-b - root) / a;
        t1 = (-b + root) / a;
        return t1 > t0;
    }
    const float3 inverse = 1.0 / select(abs(d) > 1e-12, d, float3(1e-12));
    const float3 a = (-0.5 - o) * inverse, b = (0.5 - o) * inverse;
    const float3 near = min(a, b), far = max(a, b);
    t0 = max(near.x, max(near.y, near.z));
    t1 = min(far.x, min(far.y, far.z));
    return t1 > t0;
}

// Add volumes along the ray between tStart and tEnd, composited front to back in volume order (nearest first):
// rgb the light they send toward the origin, alpha their transmittance. `incident` lights them all (unshadowed);
// `localLights` adds the frame's local lights at each span's midpoint.
float4 fogSegmentVolumes(float3 origin, float3 direction, float tStart, float tEnd, FogMediaIncident incident,
                         bool localLights)
{
    float3 light = 0.0;
    float transmittance = 1.0;
    const int count = min(int(fogMediaHeader.x), PLUTO_FOG_MAX_VOLUMES);
    for (int index = 0; index < count && transmittance > 0.001; ++index)
    {
        const FogMediaVolume volume = fogMediaVolumes[index];
        if (volume.shape.y > 0.5)
            continue;
        float t0, t1;
        if (!fogVolumeSpan(volume, origin, direction, t0, t1))
            continue;
        t0 = max(t0, tStart);
        t1 = min(t1, tEnd);
        if (t1 <= t0)
            continue;
        const float length = t1 - t0;
        // Density and glow at three points across the span (edge fade and height falloff vary along it).
        float density = 0.0, glow = 0.0;
        [ForceUnroll] for (int k = 0; k < 3; ++k)
        {
            const float3 position = origin + direction * (t0 + length * (float(k) + 0.5) / 3.0);
            const float3 local = fogVolumeLocal(volume, position);
            const float weight = fogVolumeShapeWeight(volume, local);
            density += fogVolumeDensity(volume, local, weight) / 3.0;
            glow += weight / 3.0;
        }
        const float g = volume.albedoAnisotropy.w;
        float3 incoming = incident.ambient + incident.sun * fogPhase(g, dot(direction, incident.sunDirection));
        if (localLights)
            incoming += fogLocalLightRadiance(origin + direction * (t0 + 0.5 * length), direction, g, false);
        const float3 source = (density * saturate(volume.albedoAnisotropy.rgb) * incoming +
                               max(volume.emissionFalloff.rgb, 0.0) * glow) * length;
        const float depth = density * length;
        const float segment = exp(-depth);
        light += transmittance * (depth > 1e-6 ? source * ((1.0 - segment) / depth) : source);
        transmittance *= segment;
    }
    return float4(light, transmittance);
}

// The height fog optical depth that Multiply volumes remove between tStart and tEnd (subtract it from the height
// fog's depth over that segment).
float fogSegmentClearing(float3 origin, float3 direction, float tStart, float tEnd, FogMedium medium)
{
    if (medium.density <= 0.0) return 0.0;
    float removed = 0.0;
    const int count = min(int(fogMediaHeader.x), PLUTO_FOG_MAX_VOLUMES);
    for (int index = 0; index < count; ++index)
    {
        const FogMediaVolume volume = fogMediaVolumes[index];
        if (volume.shape.y < 0.5)
            continue;
        float t0, t1;
        if (!fogVolumeSpan(volume, origin, direction, t0, t1))
            continue;
        t0 = max(t0, tStart);
        t1 = min(t1, tEnd);
        if (t1 <= t0)
            continue;
        float weight = 0.0;
        [ForceUnroll] for (int k = 0; k < 3; ++k)
            weight += fogVolumeShapeWeight(volume, fogVolumeLocal(volume, origin + direction * (t0 + (t1 - t0) * (float(k) + 0.5) / 3.0))) / 3.0;
        const float factor = lerp(1.0, max(volume.shape.w, 0.0), weight);
        removed += (1.0 - factor) * heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset,
                                                          origin.y + direction.y * t0, direction.y, t1 - t0);
    }
    return removed;
}

// Local lights glowing in the height fog between tStart and tEnd, seen from the origin: for each light, the closed
// form of an inverse-square source in an even medium over the part of the ray within its range, the medium taken at
// the ray's closest approach to the light, attenuated by the height fog between tStart and there. `albedo` and `g`
// are the height fog's.
float3 fogSegmentLightGlow(float3 origin, float3 direction, float tStart, float tEnd, FogMedium medium, float3 albedo,
                           float g)
{
    if (fogMediaHeader.y <= 0.0 || medium.density <= 0.0)
        return 0.0;
    float3 glow = 0.0;
    const int count = min(int(fogMediaHeader.z), PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4);
    for (int light = 0; light < count; ++light)
    {
        const float scattering = fogLightScatteringOf(light);
        const float range = FOG_MEDIA_LIGHT_POSITION_RANGE[light].w;
        if (scattering <= 0.0 || range <= 0.0)
            continue;
        const float3 centre = FOG_MEDIA_LIGHT_POSITION_RANGE[light].xyz;
        const float along = dot(centre - origin, direction);
        const float3 closest = origin + direction * along;
        const float miss = length(centre - closest);
        if (miss >= range)
            continue;
        const float halfChord = sqrt(range * range - miss * miss);
        const float a = max(along - halfChord, tStart), b = min(along + halfChord, tEnd);
        if (b <= a)
            continue;
        const float h = max(miss, 0.2);
        const float angle = atan((b - along) / h) - atan((a - along) / h);
        const float t = clamp(along, a, b);
        const float3 position = origin + direction * t;
        const float3 toLight = normalize(centre - position + float3(0.0, 1e-4, 0.0));
        const float facing = fogLightDirectionality(light, toLight);
        if (facing <= 0.0)
            continue;
        const float before = heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset,
                                                   origin.y + direction.y * tStart, direction.y, max(t - tStart, 0.0));
        glow += FOG_MEDIA_LIGHT_COLOR_INTENSITY[light].rgb * FOG_MEDIA_LIGHT_COLOR_INTENSITY[light].w * scattering *
                facing * fogPhase(g, dot(direction, toLight)) *
                heightFogDensityAt(medium, position.y) * exp(-before) * angle / h;
    }
    return glow * albedo * max(fogMediaHeader.y, 0.0);
}

// Whether a point lies in media that moved since the previous frame (fogMediaMotion).
bool fogMediaMoved(float3 position)
{
    const int count = min(int(fogMediaFroxels.w), PLUTO_FOG_MAX_MOTION);
    for (int index = 0; index < count; ++index)
    {
        const float3 offset = position - fogMediaMotion[index].xyz;
        if (dot(offset, offset) <= fogMediaMotion[index].w * fogMediaMotion[index].w)
            return true;
    }
    return false;
}
#endif
