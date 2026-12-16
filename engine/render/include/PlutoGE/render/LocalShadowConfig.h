#pragma once

// The local light shadow atlas (docs/LOCAL_LIGHT_SHADOWS.md, render/src/lighting/LocalShadowAtlasLayout.h), shared by C++
// and Slang. One R32F atlas of PLUTO_LOCAL_SHADOW_GRID_X x PLUTO_LOCAL_SHADOW_GRID_Y cells, each half a face across
// (BasicLighting::pointShadowResolution / 2). A point light takes six faces in a row, a spot light without a virtual
// shadow map one face; each face is a full tile (2 x 2 cells) or, when lights compete for room, a half tile (1 cell).
#define PLUTO_LOCAL_SHADOW_GRID_X 12
#define PLUTO_LOCAL_SHADOW_GRID_Y 8
// Most shadowed point lights (16 x 6 half faces fill the atlas) and atlas-shadowed spot lights per view.
#define PLUTO_LOCAL_SHADOW_POINTS 16
#define PLUTO_LOCAL_SHADOW_SPOTS 16
// Face slots: each shadowed point light's six faces, then one per atlas spot.
#define PLUTO_LOCAL_SHADOW_FACES (6 * PLUTO_LOCAL_SHADOW_POINTS + PLUTO_LOCAL_SHADOW_SPOTS)
// A light record's settings.x holds its tile code, or -1 without one: the first cell's index (y * GRID_X + x), plus this
// flag for full-size tiles.
#define PLUTO_LOCAL_SHADOW_FULL_TILE 4096
// The shadow maps' projection starts this far from the light, in metres.
#define PLUTO_LOCAL_SHADOW_NEAR 0.01
