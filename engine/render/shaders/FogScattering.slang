// The fog's integrated scattering volume, as forward-shaded surfaces read it (docs/dev/fog-froxels.md, "Scattering
// volume"). Built from the froxel lighting volume by integrateFogScattering (FogFroxels.slang) on frames that draw
// transparent surfaces; a surface reads the fog between the camera and itself with one filtered lookup instead of
// marching the fog per pixel.
//
// The volume shares the froxel grid's layout (FogFroxelLayout.slang). Texel (slice k, column, row) holds the light
// scattered toward the camera (rgb) and the optical depth (alpha) from the camera to the far end of slice k, before
// Max Opacity, the tail beyond the volume and the horizon haze: readers compose those as the fog march does.
//
// Readers provide the volume's lanes (BasicRenderer: FogScatteringLayout::Lanes): grid width, height and slices, and
// the ray distance it spans; a range of 0 means the frame has no volume and the reader falls back to its own march.
#ifndef PLUTO_FOG_SCATTERING
#define PLUTO_FOG_SCATTERING

#include "FogFroxelLayout.slang"

bool fogScatteringPresent(float4 lanes) { return lanes.w > 0.0 && all(lanes.xyz >= 1.0); }

FogFroxelLayout fogScatteringLayout(float4 lanes) { return makeFogFroxelLayout(lanes.xyz, lanes.w); }

// The fog between the camera and a point on the view's ray.
struct FogScatteringSample
{
    float3 radiance;      // light scattered toward the camera
    float opticalDepth;   // extinction along the ray (transmittance exp(-opticalDepth))
    float distance;       // how far along the ray the sample reaches: the point's distance, at most the range
};

// The volume at slice boundary `boundary` (0 at the camera, k at the far end of slice k - 1).
float4 fogScatteringBoundary(Sampler2D volume, FogFroxelLayout layout, float2 uv, float boundary)
{
    return boundary < 0.5 ? float4(0.0) : sampleFogFroxelSlice(volume, layout, uv, boundary - 1.0);
}

// The fog from the camera to `distance` along the ray through texture coordinate `uv` of the view, up to the volume's
// range; the reader adds what lies beyond. Bilinear across columns, linear in distance between slice boundaries.
FogScatteringSample sampleFogScattering(Sampler2D volume, FogFroxelLayout layout, float2 uv, float distance)
{
    FogScatteringSample result;
    result.distance = clamp(distance, 0.0, layout.range);
    const float first = min(floor(fogFroxelLayoutSlice(layout, result.distance)), layout.size.z - 1.0);
    const float start = fogFroxelLayoutDistance(layout, first);
    const float end = fogFroxelLayoutDistance(layout, first + 1.0);
    const float4 near = fogScatteringBoundary(volume, layout, uv, first);
    const float4 far = fogScatteringBoundary(volume, layout, uv, first + 1.0);
    const float4 value = lerp(near, far, saturate((result.distance - start) / max(end - start, 1e-6)));
    result.radiance = max(value.rgb, 0.0);
    result.opticalDepth = max(value.a, 0.0);
    return result;
}

#endif
