// Distant shadows on surfaces (docs/DISTANT_SHADOWS.md): past the directional shadow maps' reach, the sun occlusion
// layers (SunOcclusion.slang) shade surfaces in a terrain's or a wood's shadow, and distant impostor cards tilt their
// shading with the ground. The frame lanes (SceneLightingParameters.slang distantTerrainShadow, distantCanopyShadow,
// distantShadowParameters) come from render/src/DistantShadowLanes.h; BasicRenderer binds the layers to set 0 bindings 46
// and 47 (SurfaceTerrainOcclusionSlot, SurfaceCanopyOcclusionSlot). The includer first includes SurfaceFeatures.slang
// and SceneLightingParameters.slang.
//
// The layers are read per vertex (distantSunLayers) and only evaluated per fragment (evaluateDistantSunOcclusion): the
// lit fragment stages are at OpenGL's limit of 32 samplers, and triangles interpolate between vertices. The terrain
// layer is read one unfiltered texel at a time, about a terrain cell each, as fine as the distant geometry it shades.
// The canopy layer is blended from four texels: each of its texels averages many crowns, and read unfiltered, trees and
// the ground under them would shade in squares.
#ifndef PLUTO_SURFACE_SUN_OCCLUSION
#define PLUTO_SURFACE_SUN_OCCLUSION
#include "SunOcclusion.slang"

[[vk::binding(46, 0)]] Sampler2D surfaceTerrainOcclusion : register(t46, space0);
[[vk::binding(47, 0)]] Sampler2D surfaceCanopyOcclusion : register(t47, space0);

// How far a layer has taken over at a camera distance: lane w is where its fade starts, `length` how long it lasts.
float distantShadowWeight(float4 layer, float length, float viewDistance)
{
    return layer.z > 0.0 ? saturate((viewDistance - layer.w) / max(length, 1.0e-3)) : 0.0;
}

bool distantTerrainShadowActive()
{
    return distantShadowParameters.w > 0.5 && distantTerrainShadow.z > 0.0;
}

// Terrain sky occlusion (SunOcclusion.slang terrainSkyBlockedShare): its strength, 0 when off or without horizons.
float terrainSkyOcclusionStrength()
{
    return distantTerrainShadow.z > 0.0 ? saturate(distantCanopySky.z) : 0.0;
}

// The terrain shadow band's depth in metres: a tenth of a texel (flat ground clears its own grid by the sun's rise over
// a texel), at least half a metre.
float distantTerrainBand()
{
    return max(distantTerrainShadow.z / max(distantCanopySky.y, 1.0) * 0.1, 0.5);
}

// How far the terrain occluder may rise over or sink under a vertex before it is clamped, so that a vertex with nothing
// sunward of it does not drag its triangle's interpolated rise toward -1e6.
static const float DistantShadowRiseRange = 64.0;

// Whether a vertex `viewDistance` from the camera may need a layer: within its fade's reach, less a margin so a triangle
// straddling the fade's start still interpolates the layer from its nearer vertices.
bool distantLayerReaches(float4 layer, float viewDistance)
{
    return layer.z > 0.0 && viewDistance + max(0.1 * layer.w, 32.0) >= layer.w;
}

// How far the canopy dims sky light at a camera distance: fully past its fade, and by the near sky occlusion
// (distantCanopySky.x) inside the trees' own shadow reach, where shadow maps cover the sun but nothing covers the sky.
float canopySkyWeight(float viewDistance)
{
    if (distantCanopyShadow.z <= 0.0)
        return 0.0;
    return max(distantShadowWeight(distantCanopyShadow, distantShadowParameters.y, viewDistance), saturate(distantCanopySky.x));
}

// Whether a vertex `viewDistance` from the camera reads the canopy layer: within reach of its fade, or anywhere while
// it dims the sky near the camera (distantCanopySky.x).
bool distantCanopyReaches(float viewDistance)
{
    return distantLayerReaches(distantCanopyShadow, viewDistance) || (distantCanopyShadow.z > 0.0 && distantCanopySky.x > 0.0);
}

// The distant layers at a vertex facing `normal`, for the fragment stage to interpolate (VertexOutput.distantSunLayers).
// All zeros leaves a surface clear, so a vertex path that does not call this stays unshadowed:
//   x  how far the terrain occluder rises above the vertex, plus DistantShadowRiseRange (0: far below it);
//   yz the canopy's slab moments (canopySlabMoments);
//   w  1 plus the share of the vertex's sky light the terrain hides (terrainSkyBlockedShare; 1 with no horizons),
//      0 with no terrain layer there.
float4 distantSunLayers(float3 worldPosition, float3 normal)
{
    float4 layers = float4(0.0, 0.0, 0.0, 0.0);
    if (!kSurfaceDistantShadows)
        return layers;
    const float viewDistance = length(cameraPositionAmbient.xyz - worldPosition);
    float4 texel;
    if (distantTerrainShadowActive() && distantLayerReaches(distantTerrainShadow, viewDistance) &&
        sunOcclusionNearest(surfaceTerrainOcclusion, worldPosition.xz, distantTerrainShadow.xy, distantTerrainShadow.z,
                            texel))
    {
        const float rise = clamp(texel.x - worldPosition.y, -DistantShadowRiseRange, DistantShadowRiseRange);
        layers.x = rise + DistantShadowRiseRange;
        layers.w = 1.0;
    }
    // The horizon is read at every distance: near the camera GI replaces the light it shapes where GI covers a surface,
    // and without GI it is the only thing that darkens a valley's sky.
    float4 horizon;
    if (terrainSkyOcclusionStrength() > 0.0 &&
        terrainSkyHorizonTexel(surfaceTerrainOcclusion, worldPosition.xz, distantTerrainShadow.xy, distantTerrainShadow.z,
                               horizon))
    {
        // Without the terrain shadow there, x stays where the band leaves the vertex lit.
        if (layers.w <= 0.0)
            layers.x = 0.0;
        layers.w = 1.0 + terrainSkyBlockedShare(horizon, distantTerrainShadow.z / max(distantCanopySky.y, 1.0),
                                                worldPosition.y, normalize(normal));
    }
    // The canopy is read near the camera too when it dims the sky there.
    float2 moments;
    if (distantCanopyReaches(viewDistance) &&
        canopyMomentsFiltered(surfaceCanopyOcclusion, worldPosition.xz, distantCanopyShadow.xy, distantCanopyShadow.z, moments))
        layers.yz = moments;
    return layers;
}

// distantSunLayers for a tree drawn as one piece (an impostor card), whose surfaces are its crown's outside: the canopy
// is read once, at the tree's centre, and taken as the depth of canopy above the crown's top for the whole tree. Read
// per vertex, the card's corners would sit at different depths in the slab, which shades its lower half as if buried in
// the wood, while a mesh of the same tree shows its sunlit outside. yz then hold (depth, 0): canopyOpticalDepth returns
// the depth at any height.
float4 distantSunLayersForCrown(float3 worldPosition, float3 treeCentre, float crownTop)
{
    // A crown's outside faces every way; its sky is what an upward face sees.
    float4 layers = distantSunLayers(worldPosition, float3(0.0, 1.0, 0.0));
    layers.yz = 0.0;
    if (!kSurfaceDistantShadows)
        return layers;
    float2 moments;
    if (distantCanopyReaches(length(cameraPositionAmbient.xyz - treeCentre)) &&
        canopyMomentsFiltered(surfaceCanopyOcclusion, treeCentre.xz, distantCanopyShadow.xy, distantCanopyShadow.z, moments))
        layers.yz = float2(canopyOpticalDepth(moments, crownTop), 0.0);
    return layers;
}

// What the distant layers leave of the sun and the sky at a surface point `viewDistance` from the camera (1 clear), and
// the share of its sky light the terrain hides (terrainSky; applyTerrainSkyOcclusion).
struct DistantSunOcclusion
{
    float sun;
    float sky;
    float terrainSky;
};

// `layers` is the interpolated distantSunLayers of the point's triangle.
DistantSunOcclusion evaluateDistantSunOcclusion(float4 layers, float3 position, float viewDistance, float3 toSun)
{
    DistantSunOcclusion result;
    result.sun = 1.0;
    result.sky = 1.0;
    result.terrainSky = 0.0;
    if (!kSurfaceDistantShadows)
        return result;
    result.terrainSky = saturate(layers.w - 1.0) * terrainSkyOcclusionStrength();
    // Sky light is taken straight down through the slab, whatever the sun does.
    const float skyWeight = canopySkyWeight(viewDistance);
    const float depth = skyWeight > 0.0 ? canopyOpticalDepth(layers.yz, position.y) : 0.0;
    result.sky = lerp(1.0, exp(-depth), skyWeight);
    if (toSun.y <= 0.0)
        return result;
    const float terrainWeight = distantTerrainShadowActive()
        ? distantShadowWeight(distantTerrainShadow, distantShadowParameters.x, viewDistance) : 0.0;
    if (terrainWeight > 0.0 && layers.w > 0.0)
    {
        const float visibility = saturate(0.5 - (layers.x - DistantShadowRiseRange) / distantTerrainBand());
        result.sun *= lerp(1.0, visibility, terrainWeight);
    }
    // Sunlight crosses the slab slanted by the sun's elevation, only past the trees' own shadows.
    const float canopyWeight = distantShadowWeight(distantCanopyShadow, distantShadowParameters.y, viewDistance);
    if (canopyWeight > 0.0)
        result.sun *= lerp(1.0, exp(-canopyOpticalDepth(layers.yz, position.y) / max(toSun.y, 0.05)), canopyWeight);
    return result;
}

// The up axis a distant impostor card shades around (BasicLitImpostor.slang, per vertex): +Y tilted toward the ground's
// normal under the tree by distantShadowParameters.z, faded in with the canopy (else the terrain) layer, so woods on a
// slope turned from the sun darken with it while nearby trees stay upright like their meshes.
float3 impostorShadingUp(float3 treeCentre)
{
    const float3 upright = float3(0.0, 1.0, 0.0);
    if (!kSurfaceDistantShadows || distantShadowParameters.z <= 0.0 || distantTerrainShadow.z <= 0.0)
        return upright;
    const float viewDistance = length(cameraPositionAmbient.xyz - treeCentre);
    const float fade = distantCanopyShadow.z > 0.0
        ? distantShadowWeight(distantCanopyShadow, distantShadowParameters.y, viewDistance)
        : distantShadowWeight(distantTerrainShadow, distantShadowParameters.x, viewDistance);
    float3 ground;
    if (fade <= 0.0 || !terrainGroundNormal(surfaceTerrainOcclusion, treeCentre.xz, distantTerrainShadow.xy,
                                            distantTerrainShadow.z, ground))
        return upright;
    return normalize(lerp(upright, ground, distantShadowParameters.z * fade));
}

// Terrain sky occlusion on a surface's sky ambient light: `skyAmbient` (the sky's light times the surface's diffuse
// response) loses the `blocked` share the terrain hides, and the terrain there reflects that sky's light instead. That
// terrain is taken to share the receiver's albedo (walls of a grassy valley are grassy), so a green valley's floor
// keeps a green tint. Sunlight the terrain reflects is left out: compared with DDGI in a valley (docs/DISTANT_SHADOWS.md),
// even this much is lighter than the probes' result, and walls facing a receiver are as often shaded as lit.
float3 applyTerrainSkyOcclusion(float3 skyAmbient, float blocked, float3 albedo)
{
    if (blocked <= 0.0)
        return skyAmbient;
    return skyAmbient * (1.0 - blocked * (1.0 - min(albedo, 0.6)));
}

#endif
