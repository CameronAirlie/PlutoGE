#pragma once

// Photometric light profiles on the GPU (render/LightProfile.h, LightProfileSampling.slang), shared by C++ and Slang.
// The atlas stacks PLUTO_LIGHT_PROFILE_CAPACITY tables vertically, each PLUTO_LIGHT_PROFILE_VERTICAL texels wide
// (vertical angle 0..180 degrees, both ends included) and PLUTO_LIGHT_PROFILE_HORIZONTAL rows high (horizontal angle
// 0..360 degrees, both ends included, so bilinear filtering wraps without a seam and never reaches the next table).
#define PLUTO_LIGHT_PROFILE_CAPACITY 16
#define PLUTO_LIGHT_PROFILE_VERTICAL 128
#define PLUTO_LIGHT_PROFILE_HORIZONTAL 33
// Lit surfaces' set 0 binding (BasicLit.slang lightProfileAtlas) and the renderer's texture slot for it.
#define PLUTO_LIGHT_PROFILE_BINDING 50
#define PLUTO_LIGHT_PROFILE_SLOT 0
