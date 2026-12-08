// Sun occlusion layers past the shadow maps (render/SunOcclusion.h, docs/DISTANT_SHADOWS.md): the layer math shared by
// surfaces (SurfaceSunOcclusion.slang) and media in the air (DirectionalVolumeShadow.slang). Each layer is a 32-bit float
// texture (terrain RGBA, canopy RG) over a square world-space grid, `origin` its world XZ corner and `extent` its size
// (0: off). Texels are fetched and filtered by hand: 32-bit floats need no filtering support, and surfaces read them in
// vertex stages. The terrain layer's texture may be twice as wide as it is high: its right half then holds the sky
// horizons (terrainSkyHorizonTexel), so every lookup sizes the grid by the texture's height.
#ifndef PLUTO_SUN_OCCLUSION
#define PLUTO_SUN_OCCLUSION

// Heights below this mean "nothing here" (render kSunOcclusionNoHeight is -1e6).
static const float SunOcclusionNothing = -1.0e5;

// The four texels around a world XZ position and its bilinear weights.
struct SunOcclusionTexels
{
    int2 base;
    float2 weight;
    int last;
    float texelSize; // world size of a texel
    bool inside;
};

SunOcclusionTexels sunOcclusionTexels(Sampler2D layer, float2 worldXz, float2 origin, float extent)
{
    SunOcclusionTexels texels = (SunOcclusionTexels)0;
    if (extent <= 0.0)
        return texels;
    uint width, height;
    layer.GetDimensions(width, height);
    const float size = (float)max(height, 1u);
    const float2 texel = (worldXz - origin) / extent * size - 0.5;
    texels.inside = all(texel >= -0.5) && all(texel <= size - 0.5);
    texels.base = int2(floor(texel));
    texels.weight = texel - float2(texels.base);
    texels.last = (int)height - 1;
    texels.texelSize = extent / size;
    return texels;
}

float2 sunOcclusionTexel(Sampler2D layer, SunOcclusionTexels texels, int2 offset)
{
    return layer.Load(int3(clamp(texels.base + offset, 0, texels.last), 0)).rg;
}

// The texel holding a world XZ position, unfiltered: for vertex stages, whose triangles already interpolate between
// vertices. False off the layer.
bool sunOcclusionNearest(Sampler2D layer, float2 worldXz, float2 origin, float extent, out float4 texel)
{
    texel = float4(SunOcclusionNothing, 0.0, 0.0, 0.0);
    if (extent <= 0.0)
        return false;
    uint width, height;
    layer.GetDimensions(width, height);
    const float2 coordinate = (worldXz - origin) / extent * (float)height;
    if (any(coordinate < 0.0) || any(coordinate >= (float)height))
        return false;
    texel = layer.Load(int3(int2(coordinate), 0));
    return true;
}

// The terrain layer's sky horizon (render EncodeSkyHorizon) for the texel holding a world XZ position, unfiltered, from
// the texture's right half. False off the layer or when the texture has no horizons (no wider than high).
bool terrainSkyHorizonTexel(Sampler2D layer, float2 worldXz, float2 origin, float extent, out float4 texel)
{
    texel = float4(0.0, 0.0, 0.0, SunOcclusionNothing);
    if (extent <= 0.0)
        return false;
    uint width, height;
    layer.GetDimensions(width, height);
    if (width < 2u * height)
        return false;
    const float2 coordinate = (worldXz - origin) / extent * (float)height;
    if (any(coordinate < 0.0) || any(coordinate >= (float)height))
        return false;
    texel = layer.Load(int3(int2(coordinate) + int2((int)height, 0), 0));
    return true;
}

// The share (0..1) of a surface's cosine-weighted sky light that the terrain's horizon hides (render
// SkyHorizonBlockedShare, its CPU mirror): `horizon` a terrainSkyHorizonTexel, `texelSize` the layer's texel size,
// `height` the receiver's world height and `normal` its unit normal. Each of the eight directions stands for a 45-degree
// sector whose sky is hidden from the horizon down; a receiver above the texel's base sees over a horizon that rises
// `rise` above it on average, as if every occluder were lower by its height.
float terrainSkyBlockedShare(float4 horizon, float texelSize, float height, float3 normal)
{
    if (horizon.w <= SunOcclusionNothing)
        return 0.0;
    // Lanes hold whole numbers up to 2^24, where floats are a unit apart: round, never add a half.
    const uint3 packed = uint3(round(max(horizon.xyz, 0.0)));
    const float riseCode = (float)((packed.z >> 16) & 255u) * 0.25;
    const float rise = riseCode * riseCode * texelSize;
    const float above = height - horizon.w;
    const float scale = above <= 0.0 ? 1.0 : (rise > 0.0 ? saturate(1.0 - above / rise) : 0.0);
    if (scale <= 0.0)
        return 0.0;
    float blocked = 0.0;
    [unroll] for (int k = 0; k < 8; ++k)
    {
        const uint lane = k < 3 ? packed.x : (k < 6 ? packed.y : packed.z);
        const float sine = (float)((lane >> (8u * (uint)(k % 3))) & 255u) / 255.0;
        if (sine <= 0.0)
            continue;
        const float elevation = atan(sine * rsqrt(max(1.0 - sine * sine, 1.0e-4)) * scale);
        const float angle = (float)k * 0.785398163;
        const float along = normal.x * cos(angle) + normal.z * sin(angle);
        const float sineElevation = sin(elevation);
        blocked += max(along * (0.5 * elevation + 0.25 * sin(2.0 * elevation)) +
                       normal.y * 0.5 * sineElevation * sineElevation, 0.0);
    }
    return saturate(blocked * 0.25);
}

// The filtered occluder height (x) at a world XZ position: below it, terrain sunward hides the sun. Very low where
// nothing does (SunOcclusionNothing); false off the layer.
bool terrainOccluderHeight(Sampler2D layer, float2 worldXz, float2 origin, float extent, out float occluder)
{
    occluder = SunOcclusionNothing;
    const SunOcclusionTexels texels = sunOcclusionTexels(layer, worldXz, origin, extent);
    if (!texels.inside)
        return false;
    const float h00 = sunOcclusionTexel(layer, texels, int2(0, 0)).x;
    const float h10 = sunOcclusionTexel(layer, texels, int2(1, 0)).x;
    const float h01 = sunOcclusionTexel(layer, texels, int2(0, 1)).x;
    const float h11 = sunOcclusionTexel(layer, texels, int2(1, 1)).x;
    occluder = lerp(lerp(h00, h10, texels.weight.x), lerp(h01, h11, texels.weight.x), texels.weight.y);
    return true;
}

// Sunlight left at `position` by what rises sunward of it in the terrain layer (1 lit, 0 in shadow): receivers below
// the occluder height are shaded, across a band `softness` metres deep that hides the grid.
float terrainOccluderVisibility(Sampler2D layer, float3 position, float2 origin, float extent, float softness)
{
    float occluder;
    if (!terrainOccluderHeight(layer, position.xz, origin, extent, occluder))
        return 1.0;
    return saturate((position.y - occluder) / max(softness, 1.0e-3) + 0.5);
}

// The ground's normal under a world XZ position from the terrain layer's slopes (z, w). False off the terrain.
bool terrainGroundNormal(Sampler2D layer, float2 worldXz, float2 origin, float extent, out float3 normal)
{
    normal = float3(0.0, 1.0, 0.0);
    float4 texel;
    if (!sunOcclusionNearest(layer, worldXz, origin, extent, texel) || texel.y <= SunOcclusionNothing)
        return false;
    normal = normalize(float3(-texel.z, 1.0, -texel.w));
    return true;
}

// A canopy texel (x the slab's top, y its extinction per metre) as moments: x = extinction * top, y = extinction. The
// optical depth above a point at height h, canopyOpticalDepth, is linear in both, so moments interpolate across a
// triangle (or filter across texels), and empty texels add nothing.
float2 canopySlabMoments(float2 slab)
{
    return slab.y > 0.0 ? float2(slab.y * slab.x, slab.y) : float2(0.0, 0.0);
}

// The canopy layer's slab moments at a world XZ position, blended from its four nearest texels (moments blend
// linearly, and empty texels add nothing, so woods' edges fade over a texel instead of stepping). Read unfiltered, the
// layer's texels, each averaging many crowns, show as squares of lighter and darker wood. False off the layer.
bool canopyMomentsFiltered(Sampler2D layer, float2 worldXz, float2 origin, float extent, out float2 moments)
{
    moments = 0.0;
    const SunOcclusionTexels texels = sunOcclusionTexels(layer, worldXz, origin, extent);
    if (!texels.inside)
        return false;
    [unroll] for (int corner = 0; corner < 4; ++corner)
    {
        const int2 offset = int2(corner & 1, corner >> 1);
        const float weight = (offset.x == 1 ? texels.weight.x : 1.0 - texels.weight.x) *
                             (offset.y == 1 ? texels.weight.y : 1.0 - texels.weight.y);
        moments += weight * canopySlabMoments(sunOcclusionTexel(layer, texels, offset));
    }
    return true;
}

// Vertical optical depth of canopy above height `height` from canopySlabMoments: exact under a closed canopy, and 0
// above its top.
float canopyOpticalDepth(float2 moments, float height)
{
    return max(moments.x - height * moments.y, 0.0);
}

// The rotation taking +Y to the unit vector `up`, applied to `v` (Rodrigues' formula with the unnormalised axis
// +Y x up, whose length is the angle's sine).
float3 rotateFromUp(float3 v, float3 up)
{
    const float3 axis = float3(up.z, 0.0, -up.x);
    return v * up.y + cross(axis, v) + axis * (dot(axis, v) / max(1.0 + up.y, 1.0e-4));
}

#endif
