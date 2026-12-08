// VCTRelight with its direct light taken from the surface cache where the cache holds the voxel's surface
// (docs/dev/surface-cache-plan.md, step 4). BasicRenderer uses it while the cache runs.
#define PLUTO_VCT_SURFACE_CACHE
#include "VCTRelight.slang"
