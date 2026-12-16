#pragma once

// The decal buffer (docs/DECALS.md): decals drawn after the coverage depth and before surfaces shade, which lit surfaces
// blend into their albedo, normal, roughness and metallic before lighting (BasicLit.slang applyDecalBuffer). Shared by
// C++ and Slang.
//
// Each target holds a premultiplied composite: rgb the decals' values times their coverage, a the coverage, so a
// surface's value becomes value * (1 - a) + rgb.
// Albedo (sRGB), the encoded world normal (n * 0.5 + 0.5), and roughness / metallic in r / g.
#define PLUTO_DECAL_BUFFER_ALBEDO_BINDING 53
#define PLUTO_DECAL_BUFFER_NORMAL_BINDING 54
#define PLUTO_DECAL_BUFFER_SURFACE_BINDING 55
#define PLUTO_DECAL_BUFFER_ALBEDO_SLOT 49
#define PLUTO_DECAL_BUFFER_NORMAL_SLOT 50
#define PLUTO_DECAL_BUFFER_SURFACE_SLOT 51
// BasicDecalParameters::surface.w bits: what a decal changes, and whether it has a normal texture.
#define PLUTO_DECAL_AFFECTS_ALBEDO 1u
#define PLUTO_DECAL_AFFECTS_NORMAL 2u
#define PLUTO_DECAL_AFFECTS_SURFACE 4u
#define PLUTO_DECAL_NORMAL_TEXTURE 8u
