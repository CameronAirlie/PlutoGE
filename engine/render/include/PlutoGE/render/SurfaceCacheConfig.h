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
