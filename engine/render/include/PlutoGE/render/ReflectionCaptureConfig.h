#pragma once
// Reflection captures resident in one frame (docs/BAKED_ENVIRONMENT_LIGHTING.md): the frame parameters' capture arrays
// (SceneLightingParameters.slang) and the layers of BasicRenderer's capture texture array. Shared by C++ and Slang.
#define PLUTO_MAX_IBL_CAPTURES 32
