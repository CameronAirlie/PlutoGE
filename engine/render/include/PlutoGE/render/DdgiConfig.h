#pragma once
// Shared C++/Slang layout of the dynamic diffuse GI probe volume (DdgiVolume, DDGICommon.slang).
//
// Every probe owns one square tile in each atlas: an octahedral interior surrounded by a one-texel border that
// mirrors the opposite interior edge, so hardware bilinear filtering never blends neighbouring probes.

// Irradiance: 6 x 6 interior texels (cosine-weighted mean radiance, rgb).
#define PLUTO_DDGI_IRRADIANCE_INTERIOR 6
#define PLUTO_DDGI_IRRADIANCE_TILE 8
// Visibility: 14 x 14 interior texels (mean and mean square of the hit distance, rg; share of rays that reached the
// sky, b).
#define PLUTO_DDGI_DISTANCE_INTERIOR 14
#define PLUTO_DDGI_DISTANCE_TILE 16
// Radiance (DdgiSettings::glossyReflections): 14 x 14 interior texels of the mean radiance of the rays that hit
// geometry around each direction, in a narrow lobe (rgb). Rays that reached the sky are left out: the visibility atlas'
// sky share measures them. Glossy reflections read it where SSR misses (DDGIReflection.slang). The tile matches the
// visibility atlas', so both share the atlas size and addressing.
#define PLUTO_DDGI_RADIANCE_INTERIOR PLUTO_DDGI_DISTANCE_INTERIOR
#define PLUTO_DDGI_RADIANCE_TILE PLUTO_DDGI_DISTANCE_TILE

// Probe ambient: one texel per probe, addressed like the probe states (DdgiVolume::FogResources). rgb is the mean
// radiance of all the probe's blended rays: the light arriving from every direction, the sky its rays reach (with the
// clouds' overcast) and the surfaces they hit. That is what an isotropic medium scatters, so volumetric fog lights
// itself with it (FogProbeLighting.slang) and is dark where the probes see neither sky nor lit surfaces. alpha is the
// share of those rays that reached the sky, or PLUTO_DDGI_AMBIENT_INVALID while the probe holds no data (inactive, or
// reset and not yet blended), so lookups need not read the probe states.
#define PLUTO_DDGI_AMBIENT_INVALID -1.0

// Nested probe cascades (DdgiProbeGrid.h), each this many times the spacing of the one inside it.
#define PLUTO_DDGI_MAX_CASCADES 4

// The volume's far edge (DDGICommon.slang ddgiReachFade). The widest cascade is a box, and fading over its outermost
// cell alone drew that box on open ground as a line between probe light and the geometry pass's ambient light. Its
// light instead fades with the distance from the camera, over this share of the horizontal reach and, separately, of
// the vertical reach. Each reach ends one cell inside the box's half-extent: the camera is never more than a cell from
// a cascade's centre (DdgiProbeGrid::Recenter), so the fade always fits inside it. Only volumes of two or more cascades
// fade so: a single cascade is a local volume, which a fade by distance would leave lit only in its middle.
#define PLUTO_DDGI_REACH_FADE 0.35

// Where a cascade hands over to the next one out (DDGICommon.slang ddgiCellCoverage): the outer share, per axis, of the
// half-extent it always keeps around the camera, at least one cell.
#define PLUTO_DDGI_CASCADE_FADE 0.35

// Rays traced in fixed (unrotated) directions, used only for probe relocation and classification. Inactive probes
// trace just these; the blended rays follow them in the ray buffer.
#define PLUTO_DDGI_FIXED_RAYS 16
// Classification deactivates a probe with no surface within this many probe spacings (DDGIProbeUpdate.slang). Fixed
// rays serve only relocation and classification, so ray sources stop them at this reach (or the minimum frontface
// distance, if larger): anything farther is as good as no surface.
#define PLUTO_DDGI_CLASSIFICATION_REACH 2.0
#define PLUTO_DDGI_MAX_BLENDED_RAYS 256
#define PLUTO_DDGI_MAX_RAYS (PLUTO_DDGI_FIXED_RAYS + PLUTO_DDGI_MAX_BLENDED_RAYS)
// Hit distance a ray source reports for a ray that left the scene and saw the sky (IDdgiRaySource).
#define PLUTO_DDGI_MISS_DISTANCE 10000.0

// Probe state texel: xyz relocation offset in units of probe spacing, w flags.
#define PLUTO_DDGI_PROBE_INACTIVE 1
// History is invalid (new, or entered the volume by scrolling): the next blend replaces it.
#define PLUTO_DDGI_PROBE_FRESH 2
// Relocation moves made since the probe was last reset, in the flags above these bits (state is half precision, so
// the flags stay small integers). Relocation stops at the maximum, which is also the count's mask.
#define PLUTO_DDGI_RELOCATION_SHIFT 2
#define PLUTO_DDGI_MAX_RELOCATIONS 7
// This update traced only the fixed rays (the probe was inactive when traced), so its blended rays hold no data even if
// classification has just reactivated it: the blends skip it until its next update.
#define PLUTO_DDGI_PROBE_PARTIAL_RAYS 32
// Updates blended since the probe's history was last replaced, in the flags above these bits, counting up to the
// maximum (also the count's mask). The first updates average evenly rather than by hysteresis, so a new probe's first
// noisy estimate does not linger. The highest flag value stays below 2048, which half precision holds exactly.
#define PLUTO_DDGI_HISTORY_SHIFT 6
#define PLUTO_DDGI_MAX_HISTORY 15
// Updates after which a probe counts fully in lookups: until then the next cascade out supplies the rest (DDGICommon.slang
// DdgiCascadeWalk). Probes that scroll in are updated this many times as soon as the budget allows, rather than once per
// sweep (DdgiProbeScheduler).
#define PLUTO_DDGI_MATURE_UPDATES 8
// A fallback probe (DdgiSettings::fallbackProbeStride) that is active only because it lies on the fallback lattice:
// nothing is near enough to classify it active. Ordinary lookups skip it, so coverage near surfaces is exactly what it
// was without fallbacks; ddgiFallbackSample reads it where no cascade covers a lookup. With it the flags reach 2047.
#define PLUTO_DDGI_PROBE_FALLBACK 1024

// DDGI for forward-shaded surfaces (DDGIForward.slang; DdgiVolume::ForwardResources): the transparent BasicLit
// pipelines' set 0 bindings, clear of everything else those pipelines bind. Texture slots equal their bindings except
// the distance atlas, whose binding 48 lies beyond the RHI's 48 texture slots (slot 40 is free in that layout).
#define PLUTO_DDGI_FORWARD_PARAMETERS_BINDING 49
#define PLUTO_DDGI_FORWARD_PARAMETERS_SLOT 44
#define PLUTO_DDGI_FORWARD_STATE_BINDING 44
#define PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING 45
#define PLUTO_DDGI_FORWARD_DISTANCE_BINDING 48
#define PLUTO_DDGI_FORWARD_DISTANCE_SLOT 40

// The voxel scene in the screen-space DDGI passes (DDGIApply.slang; DdgiVolume::Apply), which lookups read to clear
// inside corners (DDGICommon.slang ddgiClearOfSurfaces): its parameters and the first of its six atlases, clear of the
// passes' own bindings. Slots equal the bindings.
#define PLUTO_DDGI_APPLY_VOXEL_PARAMETERS_BINDING 18
#define PLUTO_DDGI_APPLY_VOXEL_ATLAS_BINDING 19

// Probe occlusion volume (DdgiVolume, DDGICommon.slang): each probe cell is divided into this many sub-cells per axis,
// and each sub-cell holds the visibility of the cell's eight corner probes from its centre, four bits each (R32UI).
// Visibility group: one thread per sub-cell of one cell.
#define PLUTO_DDGI_OCCLUSION_SUBDIVISION 4
#define PLUTO_DDGI_VISIBILITY_GROUP (PLUTO_DDGI_OCCLUSION_SUBDIVISION * PLUTO_DDGI_OCCLUSION_SUBDIVISION * PLUTO_DDGI_OCCLUSION_SUBDIVISION)

// Compute group sizes.
#define PLUTO_DDGI_TRACE_GROUP 64
#define PLUTO_DDGI_STATE_GROUP 64

// Apply and debug views (DDGIEffect "Debug View").
#define PLUTO_DDGI_VIEW_NONE 0
#define PLUTO_DDGI_VIEW_IRRADIANCE 1
#define PLUTO_DDGI_VIEW_INDIRECT 2
#define PLUTO_DDGI_VIEW_PROBES 3
// Probe sky visibility along each pixel's reflection, and the environment reflection after occlusion.
#define PLUTO_DDGI_VIEW_SKY_VISIBILITY 4
#define PLUTO_DDGI_VIEW_REFLECTIONS 5
// The surface cache (DdgiSurfaceCacheSettings): its radiance atlas; where on screen the cache holds the surface (pink
// where it does not); and the cache's radiance at each pixel's surface.
#define PLUTO_DDGI_VIEW_SURFACE_CACHE_ATLAS 6
#define PLUTO_DDGI_VIEW_SURFACE_CACHE_COVERAGE 7
#define PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE 8
