// The layout of the volumes built on the fog's froxel grid (docs/dev/fog-froxels.md): the froxel lighting volume
// (FogFroxels.slang) and the integrated scattering volume read by transparent surfaces (FogScattering.slang).
//
// A grid over the screen (tiles of the view) and over distance along each tile's ray: `size.z` slices spaced
// quadratically over `range`, slice k covering ray distances range (k/N)^2 to range ((k+1)/N)^2. Each volume is a 2D
// atlas with the slices side by side (x = slice * width + column), so it is written by an ordinary fragment pass and
// read with derivative-free fetches on every backend.
//
// Independent of any parameter block: each includer builds the layout from its own lanes. Mirrors FogFroxelGrid and
// FogFroxelSliceDistance in FogFroxels.h.
#ifndef PLUTO_FOG_FROXEL_LAYOUT
#define PLUTO_FOG_FROXEL_LAYOUT

struct FogFroxelLayout
{
    float3 size;  // width, height, slices
    float range;  // the ray distance the slices span
};

FogFroxelLayout makeFogFroxelLayout(float3 size, float range)
{
    FogFroxelLayout layout;
    layout.size = max(size, 1.0);
    layout.range = max(range, 0.001);
    return layout;
}

// Ray distance -> continuous slice coordinate (slice k spans [k, k + 1)), and back.
float fogFroxelLayoutSlice(FogFroxelLayout layout, float distance)
{
    return sqrt(saturate(distance / layout.range)) * layout.size.z;
}

float fogFroxelLayoutDistance(FogFroxelLayout layout, float slice)
{
    const float t = slice / layout.size.z;
    return layout.range * t * t;
}

// Bilinear within slice `slice` (an integer), at texture coordinate `uv` of the view. Columns are clamped to the
// slice's texel centres so filtering never reads the neighbouring slice.
float4 sampleFogFroxelSlice(Sampler2D atlas, FogFroxelLayout layout, float2 uv, float slice)
{
    const float column = clamp(uv.x * layout.size.x, 0.5, layout.size.x - 0.5);
    const float atlasWidth = layout.size.x * layout.size.z;
    return atlas.SampleLevel(float2((slice * layout.size.x + column) / atlasWidth, uv.y), 0.0);
}

// The texel of froxel (column, row) in slice `slice`, unfiltered.
float4 loadFogFroxel(Sampler2D atlas, FogFroxelLayout layout, int slice, int2 cell)
{
    return atlas.Load(int3(slice * int(layout.size.x) + cell.x, cell.y, 0));
}

#endif
