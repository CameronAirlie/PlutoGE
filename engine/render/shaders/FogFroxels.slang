// The volumetric fog's froxel lighting volume (render/src/atmosphere/FogFroxelVolume.h, docs/dev/fog-froxels.md).
//
// A grid over the screen (tiles of the view) and over distance along each tile's ray: `slices` slices spaced
// quadratically over the Shadow Detail Distance D, slice k covering ray distances D (k/N)^2 to D ((k+1)/N)^2. Each
// froxel holds what the march would evaluate at a cell there (evaluateFogCell): the light the medium scatters toward
// the camera in rgb, the density variation in alpha. The march then reads two bilinear texels per step instead of
// filtering the shadow map and the noise volume.
//
// The volume is a 2D atlas, the slices side by side (x = slice * width + column), so it is written by an ordinary
// fragment pass and sampled with derivative-free fetches on every backend.
//
// A second atlas of the same layout holds the local medium (fog volumes and light glow, FogMedia.slang): rgb the light
// it adds per metre, alpha its extinction per metre. It is written in the same injection and kept with a shorter
// history, since lights and volumes move.
//
// Each frame lights every froxel at one jittered point (lane 7.xyz, a low-discrepancy sequence over the froxel) and
// blends it with the previous frame's volume reprojected to the froxel's centre, which converges to the froxel's
// average and removes the jitter's noise. Lanes, set by FogFroxelVolume:
//   6: grid width, grid height, slices, history weight (0 when there is no usable history)
//   7: jitter within the froxel (xyz, [0, 1)), unused
// worldToLocal: the previous frame's view matrix.
//
// The layout is shared with the integrated scattering volume (FogFroxelLayout.slang, FogScattering.slang), which
// integrateFogScattering below builds from this volume for transparent surfaces.
#ifndef PLUTO_FOG_FROXELS
#define PLUTO_FOG_FROXELS

#include "FogFroxelLayout.slang"

// This pass's grid (lane 6.xyz), its slices spread over the Volumetric Distance (lane 1.z).
FogFroxelLayout fogFroxelLayout()
{
    return makeFogFroxelLayout(pass.parameters[6].xyz, pass.parameters[1].z);
}

float fogFroxelRange() { return fogFroxelLayout().range; }

// Bilinear within a slice, linear between the two nearest slices' centres.
float4 sampleFogFroxelAtlas(Sampler2D atlas, float2 uv, float distance, FogFroxelLayout grid)
{
    const float slice = clamp(fogFroxelLayoutSlice(grid, distance) - 0.5, 0.0, grid.size.z - 1.0);
    const float first = floor(slice);
    const float second = min(first + 1.0, grid.size.z - 1.0);
    return lerp(sampleFogFroxelSlice(atlas, grid, uv, first), sampleFogFroxelSlice(atlas, grid, uv, second),
                slice - first);
}

// A cell read back from the volume: the height fog's lighting and density from `atlas`, and the local medium from the
// medium atlas (fogFroxelMedium) when the view has fog media.
FogCell sampleFogFroxels(Sampler2D atlas, float2 uv, float distance, bool media)
{
    const FogFroxelLayout grid = fogFroxelLayout();
    const float4 texel = sampleFogFroxelAtlas(atlas, uv, distance, grid);
    FogCell cell;
    cell.radiance = texel.rgb;
    cell.densityScale = texel.a;
    cell.medium = fogMediaWeight(distance, media) > 0.0 && distance < fogFroxelRange()
        ? max(sampleFogFroxelAtlas(fogFroxelMedium, uv, distance, grid), 0.0)
        : float4(0.0);
    return cell;
}

// The texture coordinate of a world position in the previous frame's view, and its ray distance there. False when it
// was outside that view. The projection's scale is this frame's (reconstructWorldRay's inverse).
bool previousFroxelCoordinate(float3 world, out float2 uv, out float distance)
{
    const float3 previous = mul(pass.worldToLocal, float4(world, 1.0)).xyz;
    distance = length(previous);
    uv = 0.0;
    if (previous.z >= -0.0001)
        return false;
    const float2 projectionScale = max(abs(float2(pass.projection[0][0], pass.projection[1][1])), 0.000001);
    float2 ndc = previous.xy * projectionScale / -previous.z;
    if (pass.flipY != 0) ndc.y = -ndc.y;
    uv = ndc * 0.5 + 0.5;
    return all(uv >= 0.0) && all(uv <= 1.0) && distance <= fogFroxelRange();
}

// The injection's two targets: the height fog's lighting and density scale, and the local medium (FogCell.medium).
struct FogFroxelTexels
{
    float4 lighting : SV_Target0;
    float4 medium : SV_Target1;
};

FogFroxelTexels injectFogFroxel(int2 texel, bool media)
{
    const FogFroxelLayout grid = fogFroxelLayout();
    const float width = grid.size.x;
    const float slice = floor((float)texel.x / width);
    const float2 cell = float2((float)texel.x - slice * width, (float)texel.y);
    const float3 jitter = saturate(pass.parameters[7].xyz);

    // This frame's sample: one jittered point within the froxel, lit along its own ray.
    const float2 uv = (cell + jitter.xy) / grid.size.xy;
    const float3 rayDirection = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);
    const float distance = fogFroxelLayoutDistance(grid, slice + jitter.z);
    const float3 position = pass.cameraPosition.xyz + rayDirection * distance;
    const FogRayLighting ray = fogRayLighting(rayDirection);
    const float detailWeight = fogShadowWeight(distance, fogDetailDistance(rayDirection));
    const FogCell current = evaluateFogCell(ray, position, detailWeight, fogMediaWeight(distance, media), true,
                                            fogCellLight(ray, position, detailWeight), media);
    FogFroxelTexels result;
    result.lighting = float4(current.radiance, current.densityScale);
    result.medium = current.medium;

    const float2 centreUv = (cell + 0.5) / grid.size.xy;
    const float3 centreDirection = reconstructWorldRay(centreUv, pass.view, pass.projection, pass.flipY);
    const float centreDistance = fogFroxelLayoutDistance(grid, slice + 0.5);
    const float3 centre = pass.cameraPosition.xyz + centreDirection * centreDistance;
    // Inside media that moved since the previous frame (a carried torch, a drifting bank), the history describes where
    // they were: light the froxel's centre afresh, without history, so nothing trails. Multiply volumes scale the
    // height fog's density, so both targets start over there.
    if (media && fogMediaActive() && fogMediaMoved(centre))
    {
        const FogRayLighting centreRay = fogRayLighting(centreDirection);
        const float centreDetail = fogShadowWeight(centreDistance, fogDetailDistance(centreDirection));
        const FogCell fresh = evaluateFogCell(centreRay, centre, centreDetail, fogMediaWeight(centreDistance, media), true,
                                              fogCellLight(centreRay, centre, centreDetail), media);
        result.lighting = float4(fresh.radiance, fresh.densityScale);
        result.medium = fresh.medium;
        return result;
    }

    // The previous frame's average over the froxel, at the froxel centre's position then. The local medium keeps a
    // shorter history (lights and volumes move), which the renderer sets in fogMediaFroxels.x.
    const float historyWeight = saturate(pass.parameters[6].w);
    const float mediumHistoryWeight = media && fogMediaActive() ? saturate(fogMediaFroxels.x) : 0.0;
    if (historyWeight > 0.0 || mediumHistoryWeight > 0.0)
    {
        float2 previousUv;
        float previousDistance;
        if (previousFroxelCoordinate(centre, previousUv, previousDistance))
        {
            if (historyWeight > 0.0)
                result.lighting = lerp(result.lighting,
                                       sampleFogFroxelAtlas(fogFroxelHistory, previousUv, previousDistance, grid),
                                       historyWeight);
            if (mediumHistoryWeight > 0.0)
                result.medium = lerp(result.medium,
                                     sampleFogFroxelAtlas(fogFroxelMediumHistory, previousUv, previousDistance, grid),
                                     mediumHistoryWeight);
        }
    }
    return result;
}

// The integrated scattering volume (FogScattering.slang): texel (slice k, column, row) holds what the march would have
// gathered from the camera to the far end of slice k along the froxel column's centre ray. rgb is the light scattered
// toward the camera and alpha the optical depth, both before Max Opacity, the tail beyond the volume and the horizon
// haze, which each reader composes as the march does. Each segment is the march's: the height fog's exact optical
// depth over the slice, scaled by the froxel's density variation, plus the local medium's, and both sources spread
// over the segment's opacity (docs/dev/fog-froxels.md).
//
// Reads this frame's volume and medium unfiltered (froxel centres), the same slots the froxel march reads.
float4 integrateFogScattering(int2 texel, bool media)
{
    const FogFroxelLayout grid = fogFroxelLayout();
    const int width = int(grid.size.x);
    const int lastSlice = texel.x / width;
    const int2 cell = int2(texel.x - lastSlice * width, texel.y);
    const float2 uv = (float2(cell) + 0.5) / grid.size.xy;
    const float3 rayDirection = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);
    const FogMedium medium = makeFogMedium(pass.parameters[0].w, pass.parameters[1].x, pass.parameters[1].y);
    const bool mediaVariant = media && fogMediaActive();

    float3 light = 0.0;
    float opticalDepth = 0.0;
    for (int slice = 0; slice <= lastSlice; ++slice)
    {
        const float start = fogFroxelLayoutDistance(grid, float(slice));
        const float span = fogFroxelLayoutDistance(grid, float(slice + 1)) - start;
        const float4 lighting = loadFogFroxel(fogFroxels, grid, slice, cell);
        float4 local = 0.0;
        if (mediaVariant && fogMediaWeight(start + 0.5 * span, true) > 0.0)
            local = max(loadFogFroxel(fogFroxelMedium, grid, slice, cell), 0.0);
        const float heightFogDepth = heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset,
            pass.cameraPosition.y + rayDirection.y * start, rayDirection.y, span) * lighting.a;
        const float segmentDepth = heightFogDepth + local.a * span;
        const float segmentTransmittance = exp(-segmentDepth);
        const float3 segmentSource = lighting.rgb * heightFogDepth + local.rgb * span;
        const float3 segmentLight = segmentDepth > 1e-6
            ? segmentSource * ((1.0 - segmentTransmittance) / segmentDepth)
            : segmentSource;
        light += exp(-opticalDepth) * segmentLight;
        opticalDepth += segmentDepth;
    }
    return float4(light, opticalDepth);
}

#endif
