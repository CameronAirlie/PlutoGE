// Dynamic diffuse global illumination: the probe volume's parameters, addressing, ray directions and irradiance
// lookup, shared by every DDGI stage (DDGIVoxelTrace, DDGIProbeUpdate, DDGIApply). After Majercik et al., "Dynamic
// Diffuse Global Illumination with Ray-Traced Irradiance Fields" (JCGT 2019) and NVIDIA RTXGI.
//
// Conventions match the rest of the renderer's ambient lighting: irradiance texels hold the cosine-weighted mean
// radiance (irradiance / pi, as samplePhysicalSkyIrradiance and the baked probe grid), and a receiver's diffuse
// light is that value times albedo (1 - F)(1 - metallic): Lambert's albedo / pi times irradiance.
//
// The volume is a set of nested, camera-centred cascades (DdgiProbeGrid.h), each three times the spacing of the one
// inside it. Grid coordinate g (0..counts-1) of cascade c is that cascade's probe g in its current placement; its data
// lives at storage coordinate (originCell[c] + g) mod counts, so scrolling never moves data. Its global index is
// c * probesPerCascade + storage index, which owns tile (index mod tilesPerRow, index / tilesPerRow) of the atlases
// and one texel of the probe state texture.
#ifndef PLUTO_DDGI_COMMON
#define PLUTO_DDGI_COMMON

#include "../include/PlutoGE/render/DdgiConfig.h"
#include "../include/PlutoGE/render/PhysicalSkyLayout.h"
#include "CloudOcclusion.slang"

// Forward-shaded includers (BasicLit) and volumetric fog declare PI as a constant, so the macro is only for the DDGI
// passes.
#if !defined(PI) && !defined(PLUTO_DDGI_FORWARD) && !defined(PLUTO_DDGI_FOG)
#define PI 3.14159265358979
#endif

// Readers outside the DDGI passes: forward-shaded surfaces (PLUTO_DDGI_FORWARD) and volumetric fog (PLUTO_DDGI_FOG,
// FogProbeLighting.slang).
#if defined(PLUTO_DDGI_FORWARD) || defined(PLUTO_DDGI_FOG)
#define PLUTO_DDGI_LOOKUP_ONLY
#endif

#ifdef PLUTO_DDGI_LOOKUP_ONLY
#ifndef PLUTO_DDGI_LOOKUP_PARAMETERS_BINDING
#define PLUTO_DDGI_LOOKUP_PARAMETERS_BINDING PLUTO_DDGI_FORWARD_PARAMETERS_BINDING
#endif
// Forward-shaded surfaces (DDGIForward.slang) and fog read only what lookups need, under the same names, so the
// sampling code below serves them all. Mirrors DdgiForwardGpuParameters (DdgiVolume.h); fog's block (FogDdgiGpuParameters)
// adds its own lane after it. Without a volume this frame every lane is zero: no cascades, so lookups return no coverage.
[[vk::binding(PLUTO_DDGI_LOOKUP_PARAMETERS_BINDING, 0)]] cbuffer DdgiForwardParameters
{
    float4 ddgiCascadeOrigins[PLUTO_DDGI_MAX_CASCADES];
    int4 ddgiCascadeCells[PLUTO_DDGI_MAX_CASCADES];
    int4 ddgiCounts;
    uint4 ddgiVolume;
    float4 ddgiBias;
    float4 ddgiSurfaceRegions[3];
    float4 ddgiSurface;
    float4 ddgiApply;
    float4 ddgiSampling;      // y: 1 while fog reads the probe occlusion volume; always 0 for forward lookups
    uint4 ddgiAtlas;
    float4 ddgiReach;
    float4 ddgiReflection;    // the volume's reflection lanes: forward surfaces occlude their sky reflections with them
#ifdef PLUTO_DDGI_FOG
    // x Sky Occlusion, y Shadow Sky Occlusion (HeightFogSettings), z the probe light volume drawn, w the haze's sky
    // share averaged (FogProbeLighting.slang).
    float4 ddgiFogSky;
#endif
};
#else
// Mirrors DdgiGpuParameters (DdgiVolume.cpp). The physical-sky lanes keep the names PhysicalSkyEnvironment.slang
// expects, so ray misses evaluate exactly the sky the geometry pass lit with.
[[vk::binding(0, 0)]] cbuffer DdgiParameters : register(b0, space0)
{
    float4 ddgiCascadeOrigins[PLUTO_DDGI_MAX_CASCADES]; // xyz position of grid coordinate 0, w probe spacing
    int4 ddgiCascadeCells[PLUTO_DDGI_MAX_CASCADES];     // xyz absolute cell of grid coordinate 0
    int4 ddgiCounts;          // xyz probes per axis, w atlas tiles per row
    uint4 ddgiVolume;         // x cascades, y probes per cascade, z probes in all cascades
    uint4 ddgiRays;           // x fixed rays, y blended rays, z probes listed this frame, w traced rays per probe
    float4 ddgiRotation[3];   // rows of this frame's rotation of the blended ray directions
    float4 ddgiBlend;         // x hysteresis, y brightness clamp, z visibility sharpness exponent,
                              // w visibility range (spacing units)
    float4 ddgiBias;          // x normal bias (spacing units), y unused, z minimum normal bias (world units), w unused
    float4 ddgiSurfaceRegions[3]; // where the ray source's tolerance is coarser: xyz origin, w size, finest first
    float4 ddgiSurface;       // x regions, y tolerances across each region (ddgiMinimumBias)
    float4 ddgiState;         // x relocation (0 off, 1 on, 2 also out of thin surfaces), y classification, z min frontface distance (spacing units),
                              // w multiple-bounce gain (hits reflect the volume's irradiance)
    float4 ddgiApply;         // x intensity, y debug view, z debug probe radius (spacing units), w probes to reset
                              // after the listed ones (negative: every probe)
    float4 ddgiReflection;    // x reflection occlusion strength (0: off), y minimum sine of the visibility lookup's
                              // elevation above the receiver's tangent plane, z sky visibility lobe exponent, w hit
                              // radiance lobe exponent (blendRadianceMain)
    float4 ddgiTemporal;      // x stable hysteresis (changes within the update's ray noise), yz the change, in standard
                              // errors of that noise, below which the stable hysteresis applies fully and above which
                              // the hysteresis (ddgiBlend.x) does
    float4 ddgiSampling;      // x leak reduction: below this share of visible probe weight a lookup fades (ddgiConfidence),
                              // y 1 while the probe occlusion volume is traced and read, z 1 while the radiance atlas
                              // is blended and read (glossy reflections), w the fallback probe lattice's stride in cells
                              // (0 none; ddgiIsFallbackProbe)
    uint4 ddgiAtlas;         // xy irradiance atlas size, zw distance atlas size
    float4 ddgiSky;           // x physical sky enabled, y flat ambient radiance, z reflection trace roughness (0 off)
    float4 ddgiReach;         // xyz the camera's position (ddgiReachFade), w 1 while the volume has two or more cascades
    float4 physicalSkyParameters[PLUTO_SKY_LANE_COUNT];
    float4 physicalSkySettings;
    // The geometry pass's cloud state, so rays that reach the sky see the same overcast (CloudOcclusion.slang).
    CloudOcclusionParameters ddgiClouds;
};

// Sky radiance a ray from origin meets along direction, with the cloud base replacing the sky the clouds block.
float3 ddgiCloudySky(float3 clearSky, float3 origin, float3 direction)
{
    const CloudLighting cloud = evaluateCloudLighting(ddgiClouds, origin, float3(0.0, 1.0, 0.0));
    return cloudySky(clearSky, cloudOvercastRadiance(cloud.overcast, direction), cloud);
}

// How far a fixed ray of a probe in `cascade` must look (PLUTO_DDGI_CLASSIFICATION_REACH): relocation and
// classification read no distance beyond it.
float ddgiFixedRayReach(uint cascade)
{
    return max(PLUTO_DDGI_CLASSIFICATION_REACH, ddgiState.z) * ddgiCascadeOrigins[cascade].w;
}
#endif

uint ddgiCascades() { return ddgiVolume.x; }
float ddgiSpacing(uint cascade) { return ddgiCascadeOrigins[cascade].w; }

// The least offset that separates the two sides of a surface at `position`: one and a half times the ray source's
// surface tolerance there (ddgiBias.z where it is the same everywhere). The voxel scene's cascades coarsen outwards, and
// a floor in an outer one is a slab of its voxels: lookups biased by the finest voxel stayed inside that slab, where its
// probes see them as occluded, and open ground in the coarser probe cascades went dark.
float ddgiMinimumBias(float3 position)
{
    const uint regions = uint(ddgiSurface.x + 0.5);
    for (uint region = 0; region < regions; ++region)
    {
        const float4 box = ddgiSurfaceRegions[region];
        const float3 local = (position - box.xyz) / box.w;
        // Beyond every region the coarsest one's tolerance still holds.
        if ((all(local >= 0.0) && all(local < 1.0)) || region + 1 == regions)
            return max(ddgiBias.z, 1.5 * box.w / max(ddgiSurface.y, 1.0));
    }
    return ddgiBias.z;
}

// Probes in all cascades.
uint ddgiProbeCount() { return ddgiVolume.z; }
uint ddgiCascadeOf(uint index) { return index / ddgiVolume.y; }

// GLSL leaves % undefined for negative operands, and grid cells left of the world origin are negative, so the quotient
// comes from float division. GPUs divide by multiplying with an approximate reciprocal, which puts exact multiples just
// below the integer (28 / 28 = 0.99999994): the result was then the divisor itself, an out-of-range storage coordinate
// whose occlusion volume entry aliased another cell's, so two probes overwrote each other's visibility and lit surfaces
// flashed at every probe update. The integer remainder is corrected into [0, divisor) exactly.
int3 ddgiPositiveModulo(int3 value, int3 divisor)
{
    int3 remainder = value - divisor * int3(floor(float3(value) / float3(divisor)));
    remainder += select(remainder < 0, divisor, int3(0));
    remainder -= select(remainder >= divisor, divisor, int3(0));
    return remainder;
}

int3 ddgiStorageCoordinate(uint cascade, int3 gridCoordinate)
{
    return ddgiPositiveModulo(ddgiCascadeCells[cascade].xyz + gridCoordinate, ddgiCounts.xyz);
}

// Global index of a cascade's storage coordinate.
uint ddgiStorageIndex(uint cascade, int3 storage)
{
    return cascade * ddgiVolume.y + uint(storage.x + ddgiCounts.x * (storage.y + ddgiCounts.y * storage.z));
}

// Storage coordinate of a global index within its cascade.
int3 ddgiStorageFromIndex(uint index)
{
    const uint local = index % ddgiVolume.y;
    const uint layer = uint(ddgiCounts.x * ddgiCounts.y);
    return int3(int(local % uint(ddgiCounts.x)), int((local % layer) / uint(ddgiCounts.x)), int(local / layer));
}

int3 ddgiGridFromStorage(uint cascade, int3 storage)
{
    return ddgiPositiveModulo(storage - ddgiCascadeCells[cascade].xyz, ddgiCounts.xyz);
}

// Probe occlusion volume (DdgiVisibilityInputs): PLUTO_DDGI_OCCLUSION_SUBDIVISION sub-cells per axis for each probe
// cell, stored like the cell's base corner probe (so scrolling moves no data), cascades stacked along z, one uint per
// sub-cell holding the visibility of the cell's eight corner probes from its centre, four bits each.
uint ddgiOcclusionIndex(uint cascade, int3 cellBase, int3 subcell)
{
    const int subdivision = PLUTO_DDGI_OCCLUSION_SUBDIVISION;
    const int3 size = ddgiCounts.xyz * subdivision;
    const int3 texel = ddgiStorageCoordinate(cascade, cellBase) * subdivision + subcell;
    return uint(texel.x + size.x * (texel.y + size.y * (texel.z + size.z * int(cascade))));
}

// The nibble of corner `corner` (0-7, bits x, y, z of its offset from the cell's base) in an occlusion texel.
uint ddgiOcclusionShift(uint corner) { return corner * 4u; }

int2 ddgiTile(uint storageIndex)
{
    const uint perRow = uint(ddgiCounts.w);
    return int2(int(storageIndex % perRow), int(storageIndex / perRow));
}

// A traced ray that left the scene (IDdgiRaySource reports PLUTO_DDGI_MISS_DISTANCE; half of it is still far beyond
// any distance a ray source traces, and survives the ray buffer's half precision).
bool ddgiIsMiss(float hitDistance) { return hitDistance >= PLUTO_DDGI_MISS_DISTANCE * 0.5; }

// Probe state: xyz relocation offset in spacing units, w PLUTO_DDGI_PROBE_* flags.
uint ddgiFlags(float4 state) { return uint(state.w + 0.5); }
bool ddgiHasFlag(float4 state, uint flag) { return (ddgiFlags(state) & flag) != 0; }

// Updates blended into the probe's history since it was last replaced (saturating at PLUTO_DDGI_MAX_HISTORY).
uint ddgiHistory(float4 state) { return (ddgiFlags(state) >> PLUTO_DDGI_HISTORY_SHIFT) & PLUTO_DDGI_MAX_HISTORY; }

// The most history an update may keep: an even average over the updates so far, until the count saturates.
float ddgiHistoryLimit(float4 state)
{
    const uint history = ddgiHistory(state);
    return history >= PLUTO_DDGI_MAX_HISTORY ? 1.0 : float(history) / float(history + 1);
}

float3 ddgiProbePosition(uint cascade, int3 gridCoordinate, float4 state)
{
    return ddgiCascadeOrigins[cascade].xyz + (float3(gridCoordinate) + state.xyz) * ddgiSpacing(cascade);
}

// The world position of the probe with global index `index`.
float3 ddgiProbePositionOf(uint index, float4 state)
{
    const uint cascade = ddgiCascadeOf(index);
    return ddgiProbePosition(cascade, ddgiGridFromStorage(cascade, ddgiStorageFromIndex(index)), state);
}

float2 ddgiSignNotZero(float2 value) { return float2(value.x >= 0.0 ? 1.0 : -1.0, value.y >= 0.0 ? 1.0 : -1.0); }

// Octahedral mapping of a unit direction to [-1, 1]^2 and back.
float2 ddgiOctEncode(float3 direction)
{
    const float3 n = direction / (abs(direction.x) + abs(direction.y) + abs(direction.z));
    return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * ddgiSignNotZero(n.xy);
}

float3 ddgiOctDecode(float2 coordinate)
{
    float3 direction = float3(coordinate, 1.0 - abs(coordinate.x) - abs(coordinate.y));
    if (direction.z < 0.0)
        direction.xy = (1.0 - abs(direction.yx)) * ddgiSignNotZero(direction.xy);
    return normalize(direction);
}

// The direction an interior texel of a tile represents.
float3 ddgiTexelDirection(int2 interiorTexel, int interior)
{
    return ddgiOctDecode((float2(interiorTexel) + 0.5) / float(interior) * 2.0 - 1.0);
}

// Atlas UV of `direction` in a probe's tile, inside its interior so bilinear filtering stays within the tile.
float2 ddgiAtlasUv(uint storageIndex, float3 direction, int interior, int tile, float2 atlasSize)
{
    const float2 interiorUv = ddgiOctEncode(direction) * 0.5 + 0.5;
    const float2 texel = float2(ddgiTile(storageIndex) * tile) + 1.0 + interiorUv * float(interior);
    return texel / atlasSize;
}

float3 ddgiSphericalFibonacci(float index, float count)
{
    const float goldenFraction = 0.61803398875;
    const float phi = 6.28318530717959 * frac(index * goldenFraction);
    const float cosTheta = 1.0 - (2.0 * index + 1.0) / count;
    const float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

#ifndef PLUTO_DDGI_LOOKUP_ONLY
// Ray r of a probe update: the fixed rays come first, unrotated, so classification and relocation compare the same
// directions every frame; the blended rays follow, rotated by this frame's rotation.
float3 ddgiRayDirection(uint ray)
{
    if (ray < ddgiRays.x)
        return ddgiSphericalFibonacci(float(ray), float(ddgiRays.x));
    const float3 direction = ddgiSphericalFibonacci(float(ray - ddgiRays.x), float(ddgiRays.y));
    return float3(dot(ddgiRotation[0].xyz, direction), dot(ddgiRotation[1].xyz, direction),
                  dot(ddgiRotation[2].xyz, direction));
}
#endif

// The fallback lattice's stride in cells (DdgiSettings::fallbackProbeStride; 0 without fallback probes).
int ddgiFallbackStride() { return int(ddgiSampling.w + 0.5); }

// Whether grid coordinate `gridCoordinate` of `cascade` lies on the fallback lattice: every stride-th absolute cell per
// axis, so the lattice stays put as the cascade scrolls and a lattice probe keeps its history.
bool ddgiIsFallbackProbe(uint cascade, int3 gridCoordinate)
{
    const int stride = ddgiFallbackStride();
    return stride > 0 && all(ddgiPositiveModulo(ddgiCascadeCells[cascade].xyz + gridCoordinate, int3(stride)) == 0);
}

#ifdef PLUTO_DDGI_SAMPLING
// The cell of a cascade's probe grid that holds a surface lookup, offset off the surface along its normal. Never towards
// the camera: a lookup that followed the viewpoint gave a surface different light from each place it was seen from.
struct DdgiCell
{
    float3 biasedPosition;
    // The biased position in grid coordinates, and the grid coordinate of the cell's lowest corner.
    float3 local;
    int3 base;
};

#ifdef PLUTO_DDGI_VOXEL_CLEARANCE
// The voxel scene's opacity at `position` (its +x, +y and +z atlases alike), and the size of its voxels there.
float ddgiVoxelOpacity(float3 position, out float voxelSize)
{
    float covered;
    return sampleScene(position, float3(0.57735, 0.57735, 0.57735), 0.0, covered, voxelSize).a;
}
#endif

// Moves a lookup, already offset along `normal`, clear of the other surfaces beside it. The normal offset clears the
// surface the lookup is on, but at an inside corner (a wall's foot, where a wall meets a ceiling) the lookup still lies
// within the adjacent surface's layer of voxels, which are as coarse as the voxel scene places surfaces: its probes see
// it as behind that surface and the occlusion sub-cells there see few of them, so the corner went dark, in steps of a
// sub-cell along a wall's foot. The former view offset hid this by moving lookups towards the camera, which made a
// surface's light depend on where it was seen from. This follows the voxel scene's opacity instead: where the lookup
// is in voxels, it moves down their slope across the surface (along the normal the offset already holds) by the
// opacity times a voxel, and only as far as the opacity falls there, so a lookup never climbs over a wall's voxels to
// its far side. The move shrinks as the lookup leaves the voxels, so neighbouring lookups keep their order: a move that
// grew faster than the distance it corrects folded them past each other and piled them up, in bands and blobs on curved
// ceilings. It depends on the surface and the scene alone. Lookups without the voxel scene (forward, hardware rays)
// keep the normal offset alone.
float3 ddgiClearOfSurfaces(float3 lookup, float3 normal)
{
#ifndef PLUTO_DDGI_VOXEL_CLEARANCE
    return lookup;
#else
    if (voxelCounts.x == 0u)
        return lookup;
    float voxel;
    const float opacity = ddgiVoxelOpacity(lookup, voxel);
    // Filtered opacity reaches zero a voxel from a layer: below this the lookup is beside one, not in it. Every limit
    // below fades the move in rather than switching it, so neighbouring pixels never jump between two lookups.
    if (opacity <= 0.05)
        return lookup;
    // The slope across the surface, over one voxel along two directions in its plane.
    const float3 tangent = normalize(abs(normal.y) < 0.9 ? cross(normal, float3(0.0, 1.0, 0.0))
                                                          : cross(normal, float3(1.0, 0.0, 0.0)));
    const float3 bitangent = cross(normal, tangent);
    const float h = 0.5 * voxel;
    float unused;
    const float2 slope = float2(
        ddgiVoxelOpacity(lookup + tangent * h, unused) - ddgiVoxelOpacity(lookup - tangent * h, unused),
        ddgiVoxelOpacity(lookup + bitangent * h, unused) - ddgiVoxelOpacity(lookup - bitangent * h, unused));
    // Opacity change per voxel: on a layer's crest, or beside a flat one, there is no way out to follow.
    const float steepness = length(slope);
    if (steepness < 0.0001)
        return lookup;
    const float3 down = -(tangent * slope.x + bitangent * slope.y) / steepness;
    // At most a voxel, less than the one-and-a-half-voxel minimum offset; fading in over the first half of a full slope.
    const float3 move = down * (voxel * opacity * saturate(steepness * 2.0));
    // Kept only as far as the opacity falls along it.
    return lookup + move * saturate((opacity - ddgiVoxelOpacity(lookup + move, unused)) * 4.0);
#endif
}

// False when the biased lookup lies outside the cascade.
bool ddgiCell(uint cascade, float3 position, float3 normal, out DdgiCell cell)
{
    const float spacing = ddgiSpacing(cascade);
    const float minimumBias = ddgiMinimumBias(position);
    cell.biasedPosition = ddgiClearOfSurfaces(position + normal * max(ddgiBias.x * spacing, minimumBias), normal);
    cell.local = (cell.biasedPosition - ddgiCascadeOrigins[cascade].xyz) / spacing;
    cell.base = clamp(int3(floor(cell.local)), int3(0), ddgiCounts.xyz - 2);
    return all(cell.local >= 0.0) && all(cell.local <= float3(ddgiCounts.xyz - 1));
}

// How many cells the lookup lies inside its cascade's outer face.
float ddgiCellEdgeDistance(DdgiCell cell)
{
    const float3 edge = min(cell.local, float3(ddgiCounts.xyz - 1) - cell.local);
    return min(min(edge.x, edge.y), edge.z);
}

// How much of `cascade` a lookup reads, the rest coming from the next one out. It falls over the outer share
// (PLUTO_DDGI_CASCADE_FADE) of the half-extent the cascade always keeps around the camera, by the distance from the
// camera itself. The grid follows the camera in whole cells, so a fade measured from its faces moved a cell at a time:
// the band at the edge went from the coarse cascade to the fine one within a frame at every step, which popped across
// the view at speed. A wide fade by the camera's distance changes a surface's light gradually, and by the time a probe
// that has just scrolled in counts for much, its history has settled. The widest cascade has nothing to blend into: its
// light ends with the reach fade, or over its outermost cell when it is the only one.
float ddgiCellCoverage(uint cascade, DdgiCell cell)
{
    if (ddgiReach.w <= 0.0 || cascade + 1 >= ddgiCascades())
        return saturate(ddgiCellEdgeDistance(cell));
    // The camera is at most a cell from the grid's centre (DdgiProbeGrid::Recenter).
    const float3 reach = max(float3(ddgiCounts.xyz - 1) * 0.5 - 1.0, 1.0);
    const float3 edge = reach - abs(cell.biasedPosition - ddgiReach.xyz) / ddgiSpacing(cascade);
    const float3 inside = saturate(edge / max(reach * PLUTO_DDGI_CASCADE_FADE, 1.0));
    const float coverage = min(min(inside.x, inside.y), inside.z);
    return coverage * coverage * (3.0 - 2.0 * coverage);
}

// How much of the volume's light a receiver at `position` keeps at its far edge (1 inside, 0 beyond): a smooth fade
// with the horizontal distance from the camera and, separately, the height above or below it, each ending one cell
// inside the widest cascade's half-extent (PLUTO_DDGI_REACH_FADE). A box edge drawn on open ground showed where probe
// light ended; a wide fade by distance turns that line into a gradient, which aerial perspective hides further. Only
// receivers fade: multiple-bounce hits (PLUTO_DDGI_HIT_LOOKUPS) keep every probe the cascades hold.
float ddgiReachFade(float3 position)
{
    if (ddgiReach.w <= 0.0 || ddgiCascades() == 0)
        return 1.0;
    const uint outer = ddgiCascades() - 1;
    const float spacing = ddgiSpacing(outer);
    const float3 reach = max((float3(ddgiCounts.xyz - 1) * 0.5 - 1.0) * spacing, spacing);
    const float3 offset = abs(position - ddgiReach.xyz);
    const float horizontal = length(offset.xz) / min(reach.x, reach.z);
    const float vertical = offset.y / reach.y;
    return (1.0 - smoothstep(1.0 - PLUTO_DDGI_REACH_FADE, 1.0, horizontal)) *
           (1.0 - smoothstep(1.0 - PLUTO_DDGI_REACH_FADE, 1.0, vertical));
}

// The visibility (0-1) of each of `cell`'s corner probes from its lookup, from the probe occlusion volume: the eight
// sub-cells around the lookup within the cell, interpolated (each holds all eight corners, so eight reads serve every
// corner). A sub-cell that sees none of its probes lies inside a surface's voxels (DDGIVoxelTrace.slang
// segmentVisibility) and says nothing about the open space beside it, so it is left out and the others renormalised;
// only where all eight are inside is nothing visible. Without the volume every probe is visible.
void ddgiCornerVisibility(uint cascade, DdgiCell cell, out float visibility[8])
{
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        visibility[corner] = 1.0;
#ifdef PLUTO_DDGI_FORWARD
    return;
#else
    if (ddgiSampling.y < 0.5)
        return;
    const int subdivision = PLUTO_DDGI_OCCLUSION_SUBDIVISION;
    // Sub-cell centres sit at half-integers of this coordinate; lookups nearer a face than the first centre take it.
    const float3 coordinate = (cell.local - float3(cell.base)) * float(subdivision) - 0.5;
    const int3 first = clamp(int3(floor(coordinate)), int3(0), int3(subdivision - 2));
    const float3 blend = saturate(coordinate - float3(first));
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        visibility[corner] = 0.0;
    float weightSum = 0.0;
    [ForceUnroll] for (int neighbour = 0; neighbour < 8; ++neighbour)
    {
        const uint packed = ddgiOcclusion[ddgiOcclusionIndex(cascade, cell.base, first + int3(neighbour & 1,
                                                             (neighbour >> 1) & 1, (neighbour >> 2) & 1))];
        if (packed == 0u)
            continue;
        const float3 axes = lerp(1.0 - blend, blend, float3(neighbour & 1, (neighbour >> 1) & 1, (neighbour >> 2) & 1));
        const float weight = axes.x * axes.y * axes.z;
        weightSum += weight;
        [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
            visibility[corner] += weight * float((packed >> ddgiOcclusionShift(uint(corner))) & 15u) / 15.0;
    }
    if (weightSum > 0.0)
        [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
            visibility[corner] /= weightSum;
#endif
}

#ifndef PLUTO_DDGI_FOG
// The weight of probe `gridCoordinate` of `cascade` for a surface at `position` facing `normal`, looked up from
// `biasedPosition` with interpolation weight `trilinear`: that, a smooth backface term, the probe's `visibility` from
// the occlusion volume and Chebyshev visibility from its distance moments. Zero for probes without data and for those
// carrying any of `skippedFlags`; `storage` returns the probe's global index and `unoccluded` the weight from position
// and orientation alone (trilinear and backface), which ddgiConfidence compares with what is visible. `maturity` is how
// far the probe's history has settled: 0 before its first update, 1 after PLUTO_DDGI_MATURE_UPDATES.
float ddgiProbeWeight(uint cascade, int3 gridCoordinate, float trilinear, float3 biasedPosition, float3 position,
                      float3 normal, float visibility, uint skippedFlags, out uint storage, out float unoccluded,
                      out float maturity)
{
    unoccluded = 0.0;
    maturity = 0.0;
    storage = ddgiStorageIndex(cascade, ddgiStorageCoordinate(cascade, gridCoordinate));
    const float4 state = probeStateTexture.Load(int3(ddgiTile(storage), 0));
    if (ddgiHasFlag(state, PLUTO_DDGI_PROBE_INACTIVE | PLUTO_DDGI_PROBE_FRESH | skippedFlags))
        return 0.0;
    maturity = saturate(float(ddgiHistory(state)) / float(PLUTO_DDGI_MATURE_UPDATES));
    const float3 probePosition = ddgiProbePosition(cascade, gridCoordinate, state);
    // Smooth backface: probes behind the surface contribute little but never exactly zero.
    const float3 toProbe = normalize(probePosition - position);
    const float wrap = (dot(toProbe, normal) + 1.0) * 0.5;
    float weight = wrap * wrap + 0.2;
    unoccluded = weight * trilinear;
    // Chebyshev visibility from the biased point.
    const float3 probeToPoint = biasedPosition - probePosition;
    const float distance = length(probeToPoint);
    const float2 moments = distanceAtlas.SampleLevel(
        ddgiAtlasUv(storage, probeToPoint / max(distance, 0.0001), PLUTO_DDGI_DISTANCE_INTERIOR,
                    PLUTO_DDGI_DISTANCE_TILE, float2(ddgiAtlas.zw)), 0.0).rg;
    if (distance > moments.x)
    {
        const float variance = abs(moments.y - moments.x * moments.x);
        const float excess = distance - moments.x;
        float chebyshev = variance / (variance + excess * excess);
        chebyshev = chebyshev * chebyshev * chebyshev;
        weight *= max(chebyshev, 0.05);
    }
    weight = max(weight, 0.000001);
    // Crush tiny weights so a probe seen only through leaks cannot tint the result.
    const float crush = 0.2;
    if (weight < crush)
        weight *= weight * weight / (crush * crush);
    return weight * visibility * trilinear;
}

// The weight of corner probe `corner` (0-7) of `cell` (ddgiProbeWeight). Fallback-only probes are left to
// ddgiFallbackSample: within the cascades, lookups see exactly the probes they would without fallbacks.
float ddgiCornerWeight(uint cascade, DdgiCell cell, int corner, float3 position, float3 normal, float visibility,
                       out uint storage, out float unoccluded, out float maturity)
{
    const int3 offset = int3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
    const float3 alpha = saturate(cell.local - float3(cell.base));
    const float3 trilinear3 = lerp(1.0 - alpha, alpha, float3(offset));
    return ddgiProbeWeight(cascade, cell.base + offset, max(0.001, trilinear3.x * trilinear3.y * trilinear3.z),
                           cell.biasedPosition, position, normal, visibility, PLUTO_DDGI_PROBE_FALLBACK, storage,
                           unoccluded, maturity);
}

// How much of a lookup's weighted mean to keep, given the share of its probes' unoccluded weight that the occlusion
// volume finds visible. Normalising by the weights makes a lookup independent of how many probes it sees, which is
// right while some see it; where none do (every probe around a room smaller than the probe spacing is outside it),
// the same normalisation would scale the occluded probes' tiny weights back up to their full light and light the room
// from outside. Below `ddgiSampling.x` of visible weight the light fades with that share instead (normalised
// convolution with a certainty floor). The share must come from exact visibility: Chebyshev rejects every probe
// beside a wall at grazing angles, where normalisation is what keeps the wall lit.
float ddgiConfidence(float visibleSum, float unoccludedSum)
{
    return ddgiSampling.x > 0.0 ? saturate(visibleSum / (ddgiSampling.x * unoccludedSum)) : 1.0;
}

// A probe's cosine-weighted mean radiance arriving from around `direction`.
float3 ddgiProbeIrradiance(uint storage, float3 direction)
{
    return irradianceAtlas.SampleLevel(ddgiAtlasUv(storage, direction, PLUTO_DDGI_IRRADIANCE_INTERIOR,
                                                   PLUTO_DDGI_IRRADIANCE_TILE, float2(ddgiAtlas.xy)), 0.0).rgb;
}

// The light a probe's surroundings send towards it from around `direction`, for reflections. With the radiance atlas
// (glossy reflections; a shader that reads it defines PLUTO_DDGI_RADIANCE_ATLAS and declares radianceAtlas): the mean
// radiance of the geometry its rays hit there, in a narrow lobe, without the sky. Otherwise its irradiance around
// `direction`: a cosine lobe, which also holds whatever sky that lobe sees.
float3 ddgiProbeReflectionRadiance(uint storage, float3 direction)
{
#ifdef PLUTO_DDGI_RADIANCE_ATLAS
    if (ddgiSampling.z > 0.5)
        return radianceAtlas.SampleLevel(ddgiAtlasUv(storage, direction, PLUTO_DDGI_RADIANCE_INTERIOR,
                                                     PLUTO_DDGI_RADIANCE_TILE, float2(ddgiAtlas.zw)), 0.0).rgb;
#endif
    return ddgiProbeIrradiance(storage, direction);
}

// The share of a probe's rays around `direction` that reached the sky.
float ddgiProbeSkyVisibility(uint storage, float3 direction)
{
    return distanceAtlas.SampleLevel(ddgiAtlasUv(storage, direction, PLUTO_DDGI_DISTANCE_INTERIOR,
                                                 PLUTO_DDGI_DISTANCE_TILE, float2(ddgiAtlas.zw)), 0.0).b;
}

// Irradiance at a surface (cosine-weighted mean radiance) from one cascade's eight surrounding probes, arriving around
// `lightDirection`: the surface's normal, or the opposite for the far side of a thin surface (ddgiIrradianceToward).
// `coverage` falls from one to zero towards the cascade's edge (ddgiCellCoverage) and is zero where no surrounding probe
// has data. `maturity` is the mean maturity of the probes read, by their weight from position and orientation.
float3 ddgiCascadeIrradiance(uint cascade, float3 position, float3 normal, float3 viewDirection, float3 lightDirection,
                             out float coverage, out float maturity)
{
    coverage = 0.0;
    maturity = 0.0;
    DdgiCell cell;
    if (!ddgiCell(cascade, position, normal, cell))
        return 0.0;
    float visibility[8];
    ddgiCornerVisibility(cascade, cell, visibility);
    float3 irradiance = 0.0;
    float weightSum = 0.0, unoccludedSum = 0.0, visibleSum = 0.0;
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
    {
        uint storage;
        float unoccluded, probeMaturity;
        const float weight = ddgiCornerWeight(cascade, cell, corner, position, normal, visibility[corner], storage,
                                              unoccluded, probeMaturity);
        unoccludedSum += unoccluded;
        maturity += unoccluded * probeMaturity;
        visibleSum += unoccluded * visibility[corner];
        if (weight <= 0.0)
            continue;
        irradiance += weight * ddgiProbeIrradiance(storage, lightDirection);
        weightSum += weight;
    }
    // No probe here has data yet: leave the lookup to the next cascade out.
    if (unoccludedSum <= 0.0)
        return 0.0;
    maturity /= unoccludedSum;
    // Probes with data that none can see: the surface is dark, not uncovered.
    coverage = ddgiCellCoverage(cascade, cell);
    if (weightSum <= 0.0)
        return 0.0;
    return irradiance / weightSum * ddgiConfidence(visibleSum, unoccludedSum);
}

// Irradiance plus what reflection occlusion (DDGIReflection.slang) reads along a second direction, gathered with the
// same probe weights. Diffuse-only lookups (multiple-bounce hits) use ddgiIrradiance and pay nothing for it.
struct DdgiSample
{
    // Cosine-weighted mean radiance arriving at the surface along its normal.
    float3 irradiance;
    // The light of the surroundings along the reflection lookup direction (ddgiProbeReflectionRadiance): the radiance of
    // the geometry the probes' rays hit there, or their irradiance in that direction without the radiance atlas.
    float3 radiance;
    // Share of the probes' rays along the reflection lookup direction that reached the sky.
    float skyVisibility;
};

DdgiSample ddgiZeroSample()
{
    DdgiSample result;
    result.irradiance = 0.0;
    result.radiance = 0.0;
    result.skyVisibility = 0.0;
    return result;
}

// A sample with `irradiance` and nothing known along the reflection: no light, nothing occluding the sky.
DdgiSample ddgiIrradianceOnly(float3 irradiance)
{
    DdgiSample result = ddgiZeroSample();
    result.irradiance = irradiance;
    result.skyVisibility = 1.0;
    return result;
}

// accumulated + value * weight, field by field.
DdgiSample ddgiAccumulate(DdgiSample accumulated, DdgiSample value, float weight)
{
    accumulated.irradiance += value.irradiance * weight;
    accumulated.radiance += value.radiance * weight;
    accumulated.skyVisibility += value.skyVisibility * weight;
    return accumulated;
}

// Fallback probes (DdgiSettings::fallbackProbeStride): what lookups no cascade covers read. The finest cascade whose
// fallback lattice cell around the lookup lies inside it interpolates that cell's eight lattice probes (stride cells
// apart) with the usual weights, without the occlusion volume, which describes the fine cells only. `coverage` is 0
// without a lattice or where none of its probes there is active yet; otherwise it rises from 0 to 1 over the cascade's
// second cell in from its edge, so the lattice never fills the cascade's own fade over its outermost cell (where it
// would read the same probes and turn the volume's soft edge into a hard one). Reads the reflection direction only
// when `withReflection`.
DdgiSample ddgiFallbackSample(float3 position, float3 normal, float3 viewDirection, float3 lightDirection,
                              float3 reflection, bool withReflection, out float coverage)
{
    coverage = 0.0;
    const int stride = ddgiFallbackStride();
    if (stride <= 0)
        return ddgiZeroSample();
    for (uint cascade = 0; cascade < ddgiCascades(); ++cascade)
    {
        DdgiCell cell;
        if (!ddgiCell(cascade, position, normal, cell))
            continue;
        // The lattice cell in this cascade's grid coordinates.
        const int3 cascadeCell = ddgiCascadeCells[cascade].xyz;
        const float3 lattice = (cell.local + float3(cascadeCell)) / float(stride);
        const int3 latticeBase = int3(floor(lattice));
        const int3 base = latticeBase * stride - cascadeCell;
        const float inset = saturate(ddgiCellEdgeDistance(cell) - 1.0);
        if (inset <= 0.0 || any(base < 0) || any(base + stride > ddgiCounts.xyz - 1))
            continue;
        const float3 alpha = saturate(lattice - float3(latticeBase));
        DdgiSample result = ddgiZeroSample();
        float weightSum = 0.0;
        [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
        {
            const int3 offset = int3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
            const float3 trilinear3 = lerp(1.0 - alpha, alpha, float3(offset));
            uint storage;
            float unoccluded, maturity;
            const float weight = ddgiProbeWeight(cascade, base + offset * stride,
                                                 max(0.001, trilinear3.x * trilinear3.y * trilinear3.z),
                                                 cell.biasedPosition, position, normal, 1.0, 0u, storage, unoccluded,
                                                 maturity);
            if (weight <= 0.0)
                continue;
            DdgiSample probe = ddgiIrradianceOnly(ddgiProbeIrradiance(storage, lightDirection));
            if (withReflection)
            {
                probe.radiance = ddgiProbeReflectionRadiance(storage, reflection);
                probe.skyVisibility = ddgiProbeSkyVisibility(storage, reflection);
            }
            result = ddgiAccumulate(result, probe, weight);
            weightSum += weight;
        }
        if (weightSum <= 0.0)
            continue;
        coverage = inset;
        return ddgiAccumulate(ddgiZeroSample(), result, 1.0 / weightSum);
    }
    return ddgiZeroSample();
}

// The walk over the cascades, finest first. Each takes its coverage of what the finer ones left, scaled by its probes'
// maturity: a probe that has just scrolled in (or been reactivated) holds a first noisy estimate, so until its history
// settles the next cascade out, whose probes have been in range much longer, supplies the difference. `uncovered` ignores
// maturity: young probes shift weight between cascades and never let the geometry pass's unoccluded ambient light in.
struct DdgiCascadeWalk
{
    float remaining;   // weight left for the next cascade
    float uncovered;   // share of the lookup outside every cascade so far
    float weightSum;
};

DdgiCascadeWalk ddgiBeginWalk()
{
    DdgiCascadeWalk walk;
    walk.remaining = 1.0;
    walk.uncovered = 1.0;
    walk.weightSum = 0.0;
    return walk;
}

// The weight of a cascade's light, after which the walk has moved past it.
float ddgiWalkWeight(inout DdgiCascadeWalk walk, float coverage, float maturity)
{
    const float weight = walk.remaining * coverage * max(maturity, 0.001);
    walk.remaining -= weight;
    walk.uncovered *= 1.0 - coverage;
    walk.weightSum += weight;
    return weight;
}

// Scales the walk's weighted sum to the share of the lookup the cascades cover.
float ddgiWalkScale(DdgiCascadeWalk walk) { return walk.weightSum > 0.0 ? (1.0 - walk.uncovered) / walk.weightSum : 0.0; }

// Irradiance arriving around `lightDirection` at a surface placed and facing as `position`, `normal` and
// `viewDirection` describe. The far side of a thin surface (leaves) reads -normal here while keeping its near side's
// lookup: the probes the near side sees, in the air on the viewer's side. Looking up from the far side instead pushes
// the lookup behind the surface and weighs the probes there, which for plants on the ground are buried in it and see
// the open sky below the terrain.
float3 ddgiIrradianceToward(float3 position, float3 normal, float3 viewDirection, float3 lightDirection, out float coverage)
{
    float3 irradiance = 0.0;
    DdgiCascadeWalk walk = ddgiBeginWalk();
    for (uint cascade = 0; cascade < ddgiCascades() && walk.remaining > 0.001; ++cascade)
    {
        float cascadeCoverage, maturity;
        const float3 cascadeIrradiance = ddgiCascadeIrradiance(cascade, position, normal, viewDirection, lightDirection,
                                                               cascadeCoverage, maturity);
        irradiance += cascadeIrradiance * ddgiWalkWeight(walk, cascadeCoverage, maturity);
    }
    irradiance *= ddgiWalkScale(walk);
    float remaining = walk.uncovered;
#ifndef PLUTO_DDGI_HIT_LOOKUPS
    if (remaining > 0.001)
    {
        float fallbackCoverage;
        const DdgiSample fallback = ddgiFallbackSample(position, normal, viewDirection, lightDirection, normal, false,
                                                       fallbackCoverage);
        irradiance += fallback.irradiance * fallbackCoverage * remaining;
        remaining *= 1.0 - fallbackCoverage;
    }
#endif
    coverage = 1.0 - remaining;
    irradiance = coverage > 0.0 ? irradiance / coverage : 0.0;
#ifndef PLUTO_DDGI_HIT_LOOKUPS
    coverage *= ddgiReachFade(position);
#endif
    return irradiance;
}

// Irradiance from the finest cascade that covers the surface, blending into the next one out where the finer fades
// towards its edge; the fallback lattice fills what they leave. `coverage` is how much of the result the volume
// supplies (zero beyond the widest cascade, and where no probe covers the lookup).
float3 ddgiIrradiance(float3 position, float3 normal, float3 viewDirection, out float coverage)
{
    return ddgiIrradianceToward(position, normal, viewDirection, normal, coverage);
}

// ddgiCascadeIrradiance, also reading each probe along `reflection`.
DdgiSample ddgiCascadeSample(uint cascade, float3 position, float3 normal, float3 viewDirection, float3 reflection,
                             out float coverage, out float maturity)
{
    coverage = 0.0;
    maturity = 0.0;
    DdgiCell cell;
    if (!ddgiCell(cascade, position, normal, cell))
        return ddgiZeroSample();
    float visibility[8];
    ddgiCornerVisibility(cascade, cell, visibility);
    DdgiSample result = ddgiZeroSample();
    float weightSum = 0.0, unoccludedSum = 0.0, visibleSum = 0.0;
    [ForceUnroll] for (int corner = 0; corner < 8; ++corner)
    {
        uint storage;
        float unoccluded, probeMaturity;
        const float weight = ddgiCornerWeight(cascade, cell, corner, position, normal, visibility[corner], storage,
                                              unoccluded, probeMaturity);
        unoccludedSum += unoccluded;
        maturity += unoccluded * probeMaturity;
        visibleSum += unoccluded * visibility[corner];
        if (weight <= 0.0)
            continue;
        DdgiSample probe;
        probe.irradiance = ddgiProbeIrradiance(storage, normal);
        probe.radiance = ddgiProbeReflectionRadiance(storage, reflection);
        probe.skyVisibility = ddgiProbeSkyVisibility(storage, reflection);
        result = ddgiAccumulate(result, probe, weight);
        weightSum += weight;
    }
    if (unoccludedSum <= 0.0)
        return ddgiZeroSample();
    maturity /= unoccludedSum;
    // Dark and without sky where no probe sees the surface (ddgiCascadeIrradiance).
    coverage = ddgiCellCoverage(cascade, cell);
    if (weightSum <= 0.0)
        return ddgiZeroSample();
    return ddgiAccumulate(ddgiZeroSample(), result, ddgiConfidence(visibleSum, unoccludedSum) / weightSum);
}

// ddgiIrradiance, also reading the probes along `reflection`.
DdgiSample ddgiSample(float3 position, float3 normal, float3 viewDirection, float3 reflection, out float coverage)
{
    DdgiSample result = ddgiZeroSample();
    DdgiCascadeWalk walk = ddgiBeginWalk();
    for (uint cascade = 0; cascade < ddgiCascades() && walk.remaining > 0.001; ++cascade)
    {
        float cascadeCoverage, maturity;
        const DdgiSample cascadeSample = ddgiCascadeSample(cascade, position, normal, viewDirection, reflection,
                                                           cascadeCoverage, maturity);
        result = ddgiAccumulate(result, cascadeSample, ddgiWalkWeight(walk, cascadeCoverage, maturity));
    }
    result = ddgiAccumulate(ddgiZeroSample(), result, ddgiWalkScale(walk));
    float remaining = walk.uncovered;
    if (remaining > 0.001)
    {
        float fallbackCoverage;
        const DdgiSample fallback = ddgiFallbackSample(position, normal, viewDirection, normal, reflection, true,
                                                       fallbackCoverage);
        result = ddgiAccumulate(result, fallback, fallbackCoverage * remaining);
        remaining *= 1.0 - fallbackCoverage;
    }
    coverage = 1.0 - remaining;
    result = coverage > 0.0 ? ddgiAccumulate(ddgiZeroSample(), result, 1.0 / coverage) : ddgiZeroSample();
    coverage *= ddgiReachFade(position);
    return result;
}
#endif // !PLUTO_DDGI_FOG
#endif

#endif
