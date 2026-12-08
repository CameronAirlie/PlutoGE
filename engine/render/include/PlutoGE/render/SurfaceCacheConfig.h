#pragma once
// Shared C++/Slang layout of the surface cache (docs/dev/surface-cache-plan.md): an atlas of cards, one per face of an
// object's box, holding the surface's material and its lit radiance for GI hits to look up.

// Cards per object: the faces of its local box, +X, -X, +Y, -Y, +Z, -Z. Face f looks along axis f / 2 from its
// positive side when f is even, its negative side when odd, so it captures the surfaces facing that way.
#define PLUTO_SURFACE_CACHE_FACES 6
// Card sizes are multiples of this many texels in both directions, from the minimum to the maximum. The atlas
// allocates in these blocks.
#define PLUTO_SURFACE_CACHE_TEXEL_BLOCK 8
#define PLUTO_SURFACE_CACHE_CARD_MIN 8
#define PLUTO_SURFACE_CACHE_CARD_MAX 192
// Texels at a card's edge kept free of its neighbour, so bilinear reads do not bleed between cards.
#define PLUTO_SURFACE_CACHE_CARD_PADDING 1
// The brightest emission a card stores (RGBM in RGBA8, SurfaceCacheLayers.slang).
#define PLUTO_SURFACE_CACHE_EMISSION_RANGE 64.0

// Lookups (SurfaceCacheSampling.slang, SurfaceCacheBinding): set 0 bindings, clear of the voxel scene's (4, 8-13), the
// VCT relight pass' (0-4, 10-13), DDGI's forward lookup (44-49) and the hit-surface bindings. The RHI's command slots stop
// at 48, so the lookup binds through slots 34-39 (the _SLOT macros), in binding order.
#define PLUTO_SURFACE_CACHE_GRID_PARAMETERS_BINDING 56
#define PLUTO_SURFACE_CACHE_RADIANCE_BINDING 57
#define PLUTO_SURFACE_CACHE_DEPTH_BINDING 58
#define PLUTO_SURFACE_CACHE_EMISSION_BINDING 59
#define PLUTO_SURFACE_CACHE_OBJECTS_BINDING 60
#define PLUTO_SURFACE_CACHE_GRID_BINDING 61
#define PLUTO_SURFACE_CACHE_GRID_PARAMETERS_SLOT 34
#define PLUTO_SURFACE_CACHE_RADIANCE_SLOT 35
#define PLUTO_SURFACE_CACHE_DEPTH_SLOT 36
#define PLUTO_SURFACE_CACHE_EMISSION_SLOT 37
#define PLUTO_SURFACE_CACHE_OBJECTS_SLOT 38
#define PLUTO_SURFACE_CACHE_GRID_SLOT 39
// Objects a lookup walks in its grid chunk at most.
#define PLUTO_SURFACE_CACHE_CHUNK_OBJECTS 32
