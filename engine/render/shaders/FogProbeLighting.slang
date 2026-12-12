// Volumetric fog lit by the DDGI probes (docs/FOG.md, "Sky occlusion"). The fog's own sky light (FogEnvironment.slang
// fogEnvironmentLighting) is the open sky's mean radiance, the same at every point: under a roof, in an alley or in
// a building's shadow the fog went on scattering full daylight, and a dark area showed through fog brighter than
// without it. The probes trace the scene, so each knows the light that arrives from every direction where it stands:
// the sky its rays reach and the light surfaces bounce (DdgiConfig.h, probe ambient). That mean radiance is what an
// isotropic medium scatters, so where the probes cover a fog point it replaces the fog's sky light there, and the fog
// is as dark as the place it fills.
//
// A lookup interpolates the eight probes around the point in each cascade, finest first, as surfaces do but without a
// normal: probes without data (inactive, fresh) are left out, and with Leak Reduction the probe occlusion volume drops
// probes the point cannot see, so fog in a room is not lit by the probes outside its walls. The fallback lattice fills
// what no cascade covers (open air, where ordinary probes are inactive), and the volume's light fades out toward its
// reach. One texel per probe and one occlusion sub-cell: at most nine loads per cascade.
//
// Requires PI declared as a constant before inclusion. BasicRenderer binds a zero parameter block (no cascades) when no
// DDGI volume ran this frame; the block's ddgiFogSky lane still carries the fog's own settings.
#ifndef PLUTO_FOG_PROBE_LIGHTING
#define PLUTO_FOG_PROBE_LIGHTING

#include "../include/PlutoGE/render/FogMediaConfig.h"
#include "../include/PlutoGE/render/DdgiConfig.h"

[[vk::binding(PLUTO_FOG_PROBE_AMBIENT_SLOT, 0)]] Sampler2D fogProbeAmbient;
[[vk::binding(PLUTO_FOG_PROBE_OCCLUSION_SLOT, 0)]] StructuredBuffer<uint> ddgiOcclusion;

#define PLUTO_DDGI_FOG
#define PLUTO_DDGI_SAMPLING
#define PLUTO_DDGI_LOOKUP_PARAMETERS_BINDING PLUTO_FOG_PROBE_PARAMETERS_SLOT
#include "DDGICommon.slang"

// How far Sky Occlusion lets the probes' light replace the fog's sky light (0 keeps the open sky everywhere).
float fogSkyOcclusion() { return saturate(ddgiFogSky.x); }
// Shadow Sky Occlusion: the share of the fog's own sky light the sun's shadow takes away where no probe covers the fog.
float fogShadowSkyOcclusion() { return saturate(ddgiFogSky.y); }

// A probe's ambient (rgb, and alpha below zero without data).
float4 fogProbeAmbientOf(uint storage) { return fogProbeAmbient.Load(int3(ddgiTile(storage), 0)); }

// The cell of `cascade` holding `position`, without the biases surface lookups need (fog has no surface to leave).
// False outside the cascade. Cheaper than ddgiCell, whose bias reads the ray source's tolerance regions.
bool fogProbeCell(uint cascade, float3 position, out DdgiCell cell)
{
    cell.biasedPosition = position;
    cell.local = (position - ddgiCascadeOrigins[cascade].xyz) / ddgiSpacing(cascade);
    cell.base = clamp(int3(floor(cell.local)), int3(0), ddgiCounts.xyz - 2);
    return all(cell.local >= 0.0) && all(cell.local <= float3(ddgiCounts.xyz - 1));
}

// The global index of the probe `offset` (each axis 0 up to less than the probe counts) from storage coordinate
// `storageBase`: the storage wraps at most once, so a compare replaces ddgiStorageCoordinate's division per probe.
uint fogProbeStorage(uint cascade, int3 storageBase, int3 offset)
{
    int3 storage = storageBase + offset;
    storage -= select(storage >= ddgiCounts.xyz, ddgiCounts.xyz, int3(0));
    return ddgiStorageIndex(cascade, storage);
}

// The visibility (0-1) of each of `cell`'s corner probes from the probe occlusion volume's sub-cell holding the point.
// Surfaces interpolate the eight sub-cells around them (ddgiCornerVisibility); fog takes the nearest, one load instead
// of eight: a sub-cell is a quarter of a probe spacing, finer than the fog's froxels, and the froxels' jitter and history
// smooth the steps. A sub-cell inside a surface's voxels sees no probe and says nothing about the air beside it: every
// probe counts as visible there. Without the volume every probe is visible.
void fogCornerVisibility(uint cascade, DdgiCell cell, out float visibility[8])
{
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        visibility[corner] = 1.0;
    if (ddgiSampling.y < 0.5)
        return;
    const int subdivision = PLUTO_DDGI_OCCLUSION_SUBDIVISION;
    const int3 subcell = clamp(int3(floor((cell.local - float3(cell.base)) * float(subdivision))), int3(0),
                               int3(subdivision - 1));
    const uint packed = ddgiOcclusion[ddgiOcclusionIndex(cascade, cell.base, subcell)];
    if (packed == 0u)
        return;
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        visibility[corner] = float((packed >> ddgiOcclusionShift(uint(corner))) & 15u) / 15.0;
}

// The mean radiance at `position` from one cascade's eight probes around it. `coverage` falls from one to zero
// towards the cascade's edge (ddgiCellCoverage) and while less than a quarter of the interpolation weight lies on probes with data; it is
// zero where none has data, which leaves the point to the next cascade out.
float3 fogCascadeProbeLight(uint cascade, float3 position, out float coverage)
{
    coverage = 0.0;
    DdgiCell cell;
    if (!fogProbeCell(cascade, position, cell))
        return 0.0;
    float visibility[8];
    fogCornerVisibility(cascade, cell, visibility);
    const float3 alpha = saturate(cell.local - float3(cell.base));
    const int3 storageBase = ddgiStorageCoordinate(cascade, cell.base);
    float3 radiance = 0.0;
    float weightSum = 0.0, dataWeight = 0.0;
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
    {
        const int3 offset = int3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
        const float3 trilinear3 = lerp(1.0 - alpha, alpha, float3(offset));
        const float trilinear = trilinear3.x * trilinear3.y * trilinear3.z;
        const float4 ambient = fogProbeAmbientOf(fogProbeStorage(cascade, storageBase, offset));
        if (ambient.a < 0.0)
            continue;
        dataWeight += trilinear;
        const float weight = trilinear * visibility[corner];
        radiance += ambient.rgb * weight;
        weightSum += weight;
    }
    if (dataWeight <= 0.0)
        return 0.0;
    coverage = ddgiCellCoverage(cascade, cell) * saturate(dataWeight * 4.0);
    if (weightSum <= 0.0)
        return 0.0; // probes with data, none of them visible: the point is dark, not uncovered
    // Below Leak Reduction's share of visible weight the light fades with that share, as on surfaces
    // (DDGICommon.slang ddgiConfidence): normalising alone would light a room smaller than the spacing from outside.
    const float confidence = ddgiSampling.x > 0.0 ? saturate(weightSum / (ddgiSampling.x * dataWeight)) : 1.0;
    return radiance / weightSum * confidence;
}

// The fallback lattice's light (DdgiSettings::fallbackProbeStride) where no cascade covers the point: in open air
// ordinary probes are inactive and the lattice alone holds data. As DDGICommon.slang ddgiFallbackSample, without the
// occlusion volume, which describes the fine cells only.
float3 fogFallbackProbeLight(float3 position, out float coverage)
{
    coverage = 0.0;
    const int stride = ddgiFallbackStride();
    if (stride <= 0)
        return 0.0;
    for (uint cascade = 0; cascade < ddgiCascades(); ++cascade)
    {
        DdgiCell cell;
        if (!fogProbeCell(cascade, position, cell))
            continue;
        const int3 cascadeCell = ddgiCascadeCells[cascade].xyz;
        const float3 lattice = (cell.local + float3(cascadeCell)) / float(stride);
        const int3 latticeBase = int3(floor(lattice));
        const int3 base = latticeBase * stride - cascadeCell;
        const float inset = saturate(ddgiCellEdgeDistance(cell) - 1.0);
        if (inset <= 0.0 || any(base < 0) || any(base + stride > ddgiCounts.xyz - 1))
            continue;
        const float3 alpha = saturate(lattice - float3(latticeBase));
        const int3 storageBase = ddgiStorageCoordinate(cascade, base);
        float3 radiance = 0.0;
        float weightSum = 0.0;
        [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        {
            const int3 offset = int3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
            const float3 trilinear3 = lerp(1.0 - alpha, alpha, float3(offset));
            const float4 ambient = fogProbeAmbientOf(fogProbeStorage(cascade, storageBase, offset * stride));
            if (ambient.a < 0.0)
                continue;
            const float weight = trilinear3.x * trilinear3.y * trilinear3.z;
            radiance += ambient.rgb * weight;
            weightSum += weight;
        }
        if (weightSum <= 0.0)
            continue;
        coverage = inset * saturate(weightSum * 4.0);
        return radiance / weightSum;
    }
    return 0.0;
}

// Whether the froxel injection reads the probes' light from the probe light volume (FogFroxels.slang) rather than
// looking it up per froxel: set by the renderer when it drew that volume this frame.
bool fogProbeLightVolumeWritten() { return ddgiFogSky.z > 0.5; }
// Whether the renderer averaged the horizon haze's sky share for the froxel march this frame (FogFroxels.slang).
bool fogHazeShareWritten() { return ddgiFogSky.w > 0.5; }

// Whether the probes light the fog this frame (a DDGI volume ran and Sky Occlusion is on).
bool fogProbesLightFog() { return ddgiCascades() > 0 && fogSkyOcclusion() > 0.0; }

// The probes' light at a fog point, premultiplied so that it filters linearly (the probe light volume): alpha is how
// much of the fog's sky light it replaces (Sky Occlusion times the volume's coverage, which fades toward its reach) and
// rgb the mean radiance arriving there (scaled by the volume's intensity, as surfaces' light is) times alpha. Zero
// without a volume this frame or with Sky Occlusion off.
float4 fogProbeLight(float3 position)
{
    if (ddgiCascades() == 0 || fogSkyOcclusion() <= 0.0)
        return 0.0;
    float3 radiance = 0.0;
    float remaining = 1.0;
    for (uint cascade = 0; cascade < ddgiCascades() && remaining > 0.001; ++cascade)
    {
        float cascadeCoverage;
        const float3 cascadeLight = fogCascadeProbeLight(cascade, position, cascadeCoverage);
        radiance += cascadeLight * cascadeCoverage * remaining;
        remaining *= 1.0 - cascadeCoverage;
    }
    if (remaining > 0.001)
    {
        float fallbackCoverage;
        const float3 fallback = fogFallbackProbeLight(position, fallbackCoverage);
        radiance += fallback * fallbackCoverage * remaining;
        remaining *= 1.0 - fallbackCoverage;
    }
    const float coverage = 1.0 - remaining;
    if (coverage <= 0.0)
        return 0.0;
    const float replaced = ddgiReachFade(position) * fogSkyOcclusion();
    return float4(radiance * (ddgiApply.x * replaced), coverage * replaced);
}

#endif
