// Encodings of the surface cache atlas' material layers (SurfaceCacheCapture.slang writes them; lighting and lookups
// read them). The RHI has no packed float formats, so emission is RGBM in RGBA8.
#ifndef PLUTO_SURFACE_CACHE_LAYERS
#define PLUTO_SURFACE_CACHE_LAYERS

#include "../include/PlutoGE/render/SurfaceCacheConfig.h"

float4 surfaceCacheEncodeEmission(float3 emission)
{
    const float3 clamped = clamp(emission, 0.0, PLUTO_SURFACE_CACHE_EMISSION_RANGE);
    const float peak = max(max(clamped.r, clamped.g), clamped.b) / PLUTO_SURFACE_CACHE_EMISSION_RANGE;
    // The multiplier rounds up to the next 8-bit step, so the colour never needs more than 1.
    const float multiplier = ceil(max(peak, 1.0 / 255.0) * 255.0) / 255.0;
    return float4(clamped / (multiplier * PLUTO_SURFACE_CACHE_EMISSION_RANGE), multiplier);
}

float3 surfaceCacheDecodeEmission(float4 encoded)
{
    return encoded.rgb * encoded.a * PLUTO_SURFACE_CACHE_EMISSION_RANGE;
}

float3 surfaceCacheDecodeNormal(float4 encoded)
{
    return normalize(encoded.rgb * 2.0 - 1.0);
}

#endif
