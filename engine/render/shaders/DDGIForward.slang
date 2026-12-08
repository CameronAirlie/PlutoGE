// DDGI for forward-shaded surfaces: the transparent BasicLit pipelines (Glass.slang) read the probe volume in their own
// shader, as DDGIApply.slang lights opaque surfaces from the G-buffer (docs/DDGI.md, "Transparent surfaces").
//
// The volume binds a small parameter block (DdgiForwardGpuParameters) and its probe states, irradiance and visibility
// atlases at bindings no other transparent resource uses (DdgiConfig.h PLUTO_DDGI_FORWARD_*); BasicRenderer binds
// placeholders and a zero block when no volume ran this frame, so every lookup then reports no coverage. Lookups are the
// irradiance-only ones opaque surfaces use, fallback probes included, without the probe occlusion volume.
#ifndef PLUTO_DDGI_FORWARD_SLANG
#define PLUTO_DDGI_FORWARD_SLANG

#include "../include/PlutoGE/render/DdgiConfig.h"

[[vk::binding(PLUTO_DDGI_FORWARD_STATE_BINDING, 0)]] Sampler2D probeStateTexture;
[[vk::binding(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, 0)]] Sampler2D irradianceAtlas;
[[vk::binding(PLUTO_DDGI_FORWARD_DISTANCE_BINDING, 0)]] Sampler2D distanceAtlas;

#define PLUTO_DDGI_FORWARD
#define PLUTO_DDGI_SAMPLING
#include "DDGICommon.slang"

// The volume's diffuse light at a forward-shaded surface: cosine-weighted mean radiance (the irradiance / pi convention
// every ambient term multiplies by the diffuse response), scaled by the volume's intensity. `coverage` is how much of
// the surface's ambient light it replaces (0 without a volume this frame).
float3 ddgiForwardIrradiance(float3 position, float3 normal, float3 viewDirection, out float coverage)
{
    coverage = 0.0;
    if (ddgiCascades() == 0)
        return 0.0;
    return ddgiIrradiance(position, normal, viewDirection, coverage) * ddgiApply.x;
}

#endif
