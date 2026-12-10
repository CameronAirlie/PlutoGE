// The sky lighting atlas: its cloud shadow map lets sunlight through cloud gaps
// as shafts (CloudOcclusion.slang). Declared before any cloud lighting include.
[[vk::binding(16, 0)]] Sampler2D cloudShadowAtlas : register(t16, space0);
#define PLUTO_CLOUD_SHADOW_ATLAS cloudShadowAtlas
#define PLUTO_SKY_LIGHTING_ATLAS cloudShadowAtlas

#include "Fullscreen.slang"
#include "FogIntegration.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "VirtualShadowCommon.slang"
#include "VirtualShadowSampling.slang"

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(1, 0)]] Sampler2D sceneTexture : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D depthTexture : register(t2, space0);

#include "FogLightingParameters.slang"
#include "FogAmbientVolumes.slang"

// Shadow cascades, virtual shadow maps and terrain sun occlusion (slots 8-14 and 17).
#include "DirectionalVolumeShadow.slang"
// The froxel lighting volume (FogFroxels.slang): this frame's, and the previous frame's for the injection's
// temporal reuse. Bound only by the froxel pipelines.
[[vk::binding(3, 0)]] Sampler2D fogFroxels : register(t3, space0);
[[vk::binding(4, 0)]] Sampler2D fogFroxelHistory : register(t4, space0);
// The froxel volume's local medium (fog volumes and light glow): this frame's and the previous frame's.
[[vk::binding(5, 0)]] Sampler2D fogFroxelMedium : register(t5, space0);
[[vk::binding(6, 0)]] Sampler2D fogFroxelMediumHistory : register(t6, space0);
// The DDGI probes' light on the froxel grid at half resolution, which the injection reads (FogFroxels.slang).
[[vk::binding(24, 0)]] Sampler2D fogProbeLightVolume : register(t24, space0);
// The horizon haze's sky share on the same grid (FogFroxels.slang): per cell, which the averaging pass reads, and
// averaged from the camera, which the froxel march reads.
[[vk::binding(25, 0)]] Sampler2D fogHazeShareCells : register(t25, space0);
[[vk::binding(26, 0)]] Sampler2D fogHazeShareVolume : register(t26, space0);

static const float PI = 3.14159265359;
#include "PhysicalSkyEnvironment.slang"
#include "FogEnvironment.slang"
// The DDGI probes' light, which replaces the open sky's where they cover the fog (slots 20, 22 and 23).
#include "FogProbeLighting.slang"

#define PLUTO_CLOUD_NOISE_VOLUME 1
#include "CloudNoise.slang"
// Local lights' shadow maps in the fog (slot 21), then fog volumes and local light glow (slot 18).
#include "FogLightShadows.slang"
#include "FogMedia.slang"

static const float FOUR_PI = 12.566370614359172;

// Mean-preserving density variation. Lane 4.y is strength, 4.z the noise
// frequency per world unit and 5.xyz the wind offset. Lattice noise is
// symmetric about its 0.5 mean; centring and symmetric clamping keep that
// mean, so the analytic tail and the unvaried glass and particle fog still
// integrate the same average medium. Features are flattened vertically.
float fogDensityScale(float3 position, float fade)
{
    const float strength = saturate(pass.parameters[4].y) * fade;
    if (strength <= 0.0 || pass.parameters[4].z <= 0.0)
        return 1.0;
    const float3 p = (position + pass.parameters[5].xyz) * pass.parameters[4].z * float3(1.0, 2.0, 1.0);
    const float noise = cloudNoise(p) * 0.65 + cloudNoise(p * 2.03 + float3(17.1, 9.2, 13.7)) * 0.35;
    return 1.0 + strength * clamp((noise - 0.5) * 4.0, -1.0, 1.0);
}

// The canopy layer of the distant shadows (SunOcclusion.h CanopySunOcclusion: x the slab's top, y its extinction per
// metre), for forest haze. Bound only to fog pipelines.
[[vk::binding(19, 0)]] Sampler2D fogCanopyOcclusion : register(t19, space0);

// Terrain sun occlusion (DirectionalVolumeShadow.slang): lanes 4.w and 5.w hold the grid's world XZ origin, 7.w its
// extent (0 = off).
float fogTerrainSunVisibility(float3 position)
{
    return terrainSunVisibility(position, float2(pass.parameters[4].w, pass.parameters[5].w), pass.parameters[7].w);
}

float interleavedGradientNoise(float2 pixel, float frame)
{
    const float noise = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    return frac(noise + frame * 0.61803398875);
}

float henyeyGreenstein(float cosine)
{
    const float anisotropy = clamp(pass.parameters[2].x, -0.85, 0.85);
    const float denominator = max(1.0 + anisotropy * anisotropy -
                                  2.0 * anisotropy * cosine, 0.0001);
    return (1.0 - anisotropy * anisotropy) /
           (FOUR_PI * pow(denominator, 1.5));
}

[shader("vertex")] FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

// Distance along `rayDirection` over which fog lighting has shadow and density detail: Shadow Detail Distance, cut
// to the cascades' reach (virtual shadow maps reach any distance).
float fogDetailDistance(float3 rayDirection)
{
    float detailDistance = max(pass.parameters[1].z, 0.001);
    if (fogShadowsEnabled != 0 && fogShadowCascadeParameters.w <= 0.5)
    {
        const int count = clamp((int)fogShadowCascadeParameters.x, 1, 4);
        const float viewScale = max(-mul((float3x3)fogView, rayDirection).z, 0.0001);
        detailDistance = min(detailDistance, max(fogShadowCascadeSplits[count - 1], 0.001) / viewScale);
    }
    return detailDistance;
}

// The medium's lighting along one ray.
struct FogRayLighting
{
    FogMedium medium;
    FogLighting lighting;
    float3 rayDirection;
    float3 lightDirection;
    bool hasDirectionalLight;
    // For the local media (FogMedia.slang), which take the height fog's contributions but their own albedo and
    // phase: the height fog's albedo (Color times Scattering) and anisotropy, the Ambient Contribution, and the
    // sunlight times the Directional Contribution before any albedo or phase.
    float3 albedo;
    float anisotropy;
    float ambientContribution;
    float3 sunIncident;
};

FogRayLighting fogRayLighting(float3 rayDirection)
{
    FogRayLighting result;
    result.rayDirection = rayDirection;
    result.lightDirection = normalize(-fogDirectionalDirectionIntensity.xyz);
    // Keep the phase normalized: multiplying by 4 PI creates excess radiance.
    const float phase = henyeyGreenstein(dot(rayDirection, result.lightDirection));
    const float scattering = max(pass.parameters[1].w, 0.0);
    const float3 fogColor = max(pass.parameters[0].rgb, 0.0);
    result.hasDirectionalLight = fogDirectionalDirectionIntensity.w > 0.0 &&
                                 any(fogDirectionalColor.rgb > 0.0) &&
                                 pass.parameters[2].z > 0.0;
    result.medium = makeFogMedium(pass.parameters[0].w, pass.parameters[1].x, pass.parameters[1].y);
    result.albedo = fogColor * scattering;
    result.anisotropy = pass.parameters[2].x;
    result.ambientContribution = max(pass.parameters[2].y, 0.0);
    result.sunIncident = result.hasDirectionalLight
        ? max(fogDirectionalColor.rgb, 0.0) * fogDirectionalDirectionIntensity.w * pass.parameters[2].z
        : 0.0;
    result.lighting.ambientAlbedo = result.albedo * result.ambientContribution;
    result.lighting.environment = fogEnvironmentLighting(fogCameraPositionAmbient.w);
    result.lighting.sunRadiance = result.albedo * result.sunIncident * phase;
    return result;
}

// Distance from the camera within which the fog has detail: shadows, noise, fog volumes and light glow (the height
// fog's Volumetric Distance, lane 1.z).
//
// `media` parameters below are compile-time constants at each entry point: the media entry points (fragmentMediaMain
// and the rest) draw fog volumes and light glow, the others compile every trace of them away, so views without local
// media pay nothing for them.
float fogVolumetricRange() { return max(pass.parameters[1].z, 0.001); }
// Whether there is local medium at a ray distance within the volumetric range: none without media or outside the
// span of distances they reach near the camera (fogMediaFroxels.yz, widened for the froxels' filtering and jitter).
// Cells it gives 0 skip the medium entirely. Beyond the range the analytic tail carries the media on
// (fogSegmentVolumes and the rest), so they do not fade out at its end.
float fogMediaWeight(float distance, bool media)
{
    if (!media || !fogMediaActive() || fogMediaFroxels.y > fogMediaFroxels.z)
        return 0.0;
    const float margin = 1.0 + 0.1 * distance;
    if (distance < fogMediaFroxels.y - margin || distance > fogMediaFroxels.z + margin)
        return 0.0;
    return 1.0;
}

// Haze under forest canopies (docs/FOG.md, Forest haze) at a point: its extinction per metre, a share of the canopy's
// own (fogMediaForestHaze.x) that thins over the metres below the canopy's top (y) and over the last part of its reach
// (z), and the share of the sky (`canopySky`) and of the sun toward `toSun` (`canopySun`) the canopy lets down to the
// point, so haze inside the woods lies in their shade. The layer's four texels are blended, so the haze has no steps.
float forestHaze(float3 position, float3 toSun, out float canopySky, out float canopySun)
{
    canopySky = 1.0;
    canopySun = 1.0;
    if (fogMediaForestHaze.x <= 0.0 || fogMediaCanopyGrid.z <= 0.0)
        return 0.0;
    // The haze has no distant model, so it thins out over the last 30% of its reach instead of ending in a line.
    const float reach = fogMediaForestHaze.z;
    const float reachFade = reach > 0.0 ? saturate((reach - length(position - pass.cameraPosition.xyz)) / (0.3 * reach)) : 1.0;
    if (reachFade <= 0.0)
        return 0.0;
    const SunOcclusionTexels texels = sunOcclusionTexels(fogCanopyOcclusion, position.xz, fogMediaCanopyGrid.xy,
                                                         fogMediaCanopyGrid.z);
    if (!texels.inside)
        return 0.0;
    const float fade = max(fogMediaForestHaze.y, 0.01);
    float density = 0.0;
    float2 moments = 0.0;
    [unroll] for (int corner = 0; corner < 4; ++corner)
    {
        const int2 offset = int2(corner & 1, corner >> 1);
        const float2 slab = sunOcclusionTexel(fogCanopyOcclusion, texels, offset);
        const float weight = (offset.x == 1 ? texels.weight.x : 1.0 - texels.weight.x) *
                             (offset.y == 1 ? texels.weight.y : 1.0 - texels.weight.y);
        if (slab.y <= 0.0)
            continue;
        density += weight * slab.y * saturate((slab.x - position.y) / fade);
        moments += weight * canopySlabMoments(slab);
    }
    const float depth = canopyOpticalDepth(moments, position.y);
    canopySky = exp(-depth);
    // The slant path toward the sun crosses the same layer over 1 / sin(elevation) times the depth.
    canopySun = exp(-depth / max(toSun.y, 0.2));
    return fogMediaForestHaze.x * density * reachFade;
}

// One cell of the march: the light the height fog scatters toward the camera per unit opacity and its density
// variation, both faded by `detailWeight` toward the distant model (mean density, shadowed only by terrain); and the
// local medium there (fog volumes and the glow of local lights, FogMedia.slang), faded by `mediaWeight`: rgb the
// light it adds per metre, alpha its extinction per metre.
struct FogCell
{
    float3 radiance;
    float densityScale;
    float4 medium;
};

// The light reaching a cell, kept between the march steps that evaluate shadows (every shadowStepStride steps).
struct FogCellLight
{
    float sun; // shadow and terrain visibility of the sun
    float sky; // share of the sky the ambient volumes let through
    float4 probe; // the DDGI probes' light, premultiplied by how much of the sky light it replaces (fogProbeLight)
};

// The sun and the ambient volumes' sky (fogCellLight), without the probes' light.
FogCellLight fogCellLightWithoutProbes(FogRayLighting ray, float3 position, float detailWeight)
{
    FogCellLight light;
    // Enclosed by baked ambient volumes (a cave, a closed room), the fog sees only part of the sky.
    light.sky = fogAmbientSkyVisibility(position);
    light.sun = ray.hasDirectionalLight
        ? lerp(1.0, directionalVisibility(position), detailWeight) * fogTerrainSunVisibility(position)
        : 1.0;
    light.probe = 0.0;
    return light;
}

FogCellLight fogCellLight(FogRayLighting ray, float3 position, float detailWeight)
{
    FogCellLight light = fogCellLightWithoutProbes(ray, position, detailWeight);
    light.probe = fogProbeLight(position);
    return light;
}

// The light of a point beyond the shadow detail: terrain occludes its sun, and nothing else does. `probe` is the probes'
// light there (fogProbeLight), which the distant tail looks up once for its three points.
FogCellLight fogDistantLight(FogRayLighting ray, float3 position, float4 probe)
{
    FogCellLight light;
    light.sky = fogAmbientSkyVisibility(position);
    light.sun = ray.hasDirectionalLight ? fogTerrainSunVisibility(position) : 1.0;
    light.probe = probe;
    return light;
}

// The sky light a fog point scatters (docs/FOG.md, "Sky occlusion"): the probes' light where they cover the point,
// which holds the sky they see and the light surfaces bounce; elsewhere the open sky's, less Shadow Sky Occlusion's
// share in the sun's shadow (an approximation for views without probes: shadowed places tend to see less sky).
float3 fogOccludedSky(float3 sky, FogCellLight light)
{
    const float shadowed = 1.0 - fogShadowSkyOcclusion() * (1.0 - light.sun);
    return sky * (shadowed * (1.0 - light.probe.a)) + light.probe.rgb;
}

// The share of the open sky's light that reaches the horizon haze at a point (docs/FOG.md, "Horizon haze"), 0 to 1:
// where the probes cover it, their light relative to the open sky's mean (the fog's sky light, ray.lighting), and
// elsewhere what the ambient volumes let through. The haze's own light is the horizon's, the in-scattering of open air,
// so in a hall or an alley it must dim as the fog's sky light does. Never above 1: bounce light brighter than the sky
// does not make the haze brighter than open air's.
float fogHazeSkyShare(FogRayLighting ray, float skyVisibility, float4 probe)
{
    static const float3 luminance = float3(0.2126, 0.7152, 0.0722);
    const float openSky = max(dot(ray.lighting.environment, luminance), 1e-6);
    return saturate(skyVisibility * (1.0 - probe.a) + dot(probe.rgb, luminance) / openSky);
}

// The light reaching a fog point: the sky (occluded, fogOccludedSky) and the sun.
FogIncident fogCellIncident(FogRayLighting ray, float3 position, FogCellLight light)
{
    FogIncident incident = fogIncident(ray.lighting.environment * light.sky, ray.medium, fogCloudOcclusion, position,
                                       ray.lightDirection, light.sun);
    incident.sky = fogOccludedSky(incident.sky, light);
    return incident;
}

// The light reaching a point as the local media take it (FogMedia.slang), from the light the height fog sees there.
FogMediaIncident fogMediaIncident(FogRayLighting ray, FogIncident incident)
{
    FogMediaIncident result;
    result.ambient = ray.ambientContribution * incident.sky;
    result.sun = ray.sunIncident * incident.sun;
    result.sunDirection = ray.lightDirection;
    return result;
}

FogMediaHeightFog fogMediaHeightFog(FogRayLighting ray, float3 position, float densityScale)
{
    FogMediaHeightFog heightFog;
    heightFog.extinction = heightFogDensityAt(ray.medium, position.y) * densityScale;
    heightFog.albedo = ray.albedo;
    heightFog.anisotropy = ray.anisotropy;
    return heightFog;
}

// `lit`: evaluate the height fog's lighting at this cell; otherwise its radiance is 0 (the march reuses the last lit
// cell's) and the local medium is lit with `light`, the last lit cell's light.
FogCell evaluateFogCell(FogRayLighting ray, float3 position, float detailWeight, float mediaWeight, bool lit,
                        FogCellLight light, bool mediaVariant)
{
    FogCell cell;
    cell.radiance = 0.0;
    cell.medium = 0.0;
    FogIncident incident;
    incident.sky = 0.0;
    incident.sun = 0.0;
    const bool media = mediaVariant && fogMediaActive() && mediaWeight > 0.0;
    if (lit || media)
        incident = fogCellIncident(ray, position, light);
    if (lit)
        cell.radiance = ray.lighting.ambientAlbedo * incident.sky + ray.lighting.sunRadiance * incident.sun;
    cell.densityScale = fogDensityScale(position, detailWeight);
    if (!media)
        return cell;

    float multiplier;
    cell.medium = evaluateFogLocalMedium(position, ray.rayDirection, pass.parameters[5].xyz,
                                         fogMediaIncident(ray, incident), fogMediaHeightFog(ray, position, cell.densityScale),
                                         mediaWeight, multiplier);
    cell.densityScale *= multiplier;
    // Forest haze: lit as the height fog is, with the sky and sun the canopy lets down, and cleared by Multiply volumes
    // as every fog is.
    float canopySky, canopySun;
    const float haze = forestHaze(position, ray.lightDirection, canopySky, canopySun) * mediaWeight * multiplier;
    if (haze > 0.0)
        cell.medium += float4(haze * (ray.lighting.ambientAlbedo * incident.sky * canopySky +
                                      ray.lighting.sunRadiance * incident.sun * canopySun), haze);
    return cell;
}

#include "FogFroxels.slang"

// `froxels`: read each cell's lighting and density from the froxel volume (FogFroxels.slang) rather than evaluating
// shadows and noise per step. A compile-time constant at each entry point.
float4 integrateFog(FullscreenVertexOutput input, bool froxels, bool mediaVariant)
{
    // Depth is fetched with nearest filtering at full resolution. Reconstruct
    // its ray from that texel's centre, not the half-resolution sample location.
    // A half-pixel angular mismatch at altitude moves the inferred water hit
    // vertically by metres and creates bands in exponential height density.
    const float2 uv = (floor(orientFullscreenUv(input.uv, pass.flipY) / pass.inverseResolution) + 0.5) *
                      pass.inverseResolution;
    const float sceneDepth = depthTexture.Sample(uv).r;
    const float3 rayDirection = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);

    bool sky = sceneDepth <= 0.0;
    float surfaceDistance = 0.0;
    if (sky)
    {
        // The cloud pass has already drawn the clouds over the sky. A sky ray that meets a cloud volume ends there:
        // fog and haze beyond the deck lie behind its clouds, not over them.
        const float cloudEntry = cloudVolumeEntryDistance(fogCloudOcclusion, pass.cameraPosition.xyz, rayDirection);
        if (cloudEntry > 0.0)
        {
            sky = false;
            surfaceDistance = cloudEntry;
        }
    }
    else
    {
        // Ocean fog depth includes the nearest opaque/water surface and stores
        // reciprocal ray distance, independently of the camera clip planes.
        if (pass.parameters[4].x > .5)
            surfaceDistance = max(1.0/sceneDepth-1.0, 0.0);
        else
        {
            const float3 surfacePosition = reconstructWorldPosition(
                uv, sceneDepth, pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
            surfaceDistance = length(surfacePosition - pass.cameraPosition.xyz);
        }
    }
    const float detailDistance = fogDetailDistance(rayDirection);
    // Local media reach the whole volumetric distance even where cascaded shadows end sooner.
    const bool media = mediaVariant && fogMediaActive();
    const float marchRange = media ? max(detailDistance, fogVolumetricRange()) : detailDistance;
    const float marchDistance = sky ? marchRange : min(surfaceDistance, marchRange);
    if ((!sky && surfaceDistance <= 0.0001) ||
        (pass.parameters[0].w <= 0.0 && pass.parameters[3].y <= 0.0 && !media))
        return float4(0, 0, 0, 1);

    const int stepCount = clamp((int)pass.quality, 1, 64);
    const int shadowStepStride = clamp((int)pass.parameters[3].x, 1, 4);
    const float stepLength = marchDistance / (float)stepCount;
    const float jitter = interleavedGradientNoise(input.position.xy, pass.time * 60.0);
    const FogRayLighting ray = fogRayLighting(rayDirection);
    const FogMedium medium = ray.medium;
    const FogLighting lighting = ray.lighting;
    const float3 lightDirection = ray.lightDirection;

    float transmittance = 1.0;
    float3 accumulatedLight = 0.0;
    float3 pointRadiance = 0.0;
    FogCellLight cellLight;
    cellLight.sun = 1.0;
    cellLight.sky = 1.0;
    cellLight.probe = 0.0;
    // Opacity-weighted scattering distance, which places the fog within the haze.
    float scatterDistance = 0.0;
    float scatterWeight = 0.0;
    // The haze's sky share over the march (fogHazeSkyShare), where the probes light the fog: the froxel march reads it
    // averaged from the camera (FogFroxels.slang), the march without froxels averages its own lit cells.
    const bool hazeShared = pass.parameters[3].y > 0.0 && fogProbesLightFog();
    float hazeShare = 0.0;
    float hazeSharePoints = 0.0;
    if (froxels && hazeShared && fogHazeShareWritten())
    {
        hazeShare = sampleFogFroxelAtlas(fogHazeShareVolume, uv, marchDistance, fogProbeLightLayout()).r;
        hazeSharePoints = 1.0;
    }
    for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        const float sampleDistance = (float)stepIndex * stepLength;
        const float3 samplePosition = pass.cameraPosition.xyz + rayDirection * sampleDistance;
        // One stratified point per cell carries the cell's lighting and
        // density variation. Lighting is reused across the shadow stride.
        const float cellDistance = ((float)stepIndex +
            frac(jitter + (float)stepIndex * 0.61803398875)) * stepLength;
        const float3 cellPosition = pass.cameraPosition.xyz + rayDirection * cellDistance;
        const float detailWeight = fogShadowWeight(cellDistance, detailDistance);
        // Density variation fades with shadow detail so the march meets the
        // analytic mean-density tail without a visible boundary.
        FogCell cell;
        const bool lit = froxels || (stepIndex % shadowStepStride) == 0;
        if (froxels)
            cell = sampleFogFroxels(fogFroxels, uv, cellDistance, mediaVariant);
        else
        {
            if (lit)
            {
                cellLight = fogCellLight(ray, cellPosition, detailWeight);
                if (hazeShared)
                {
                    hazeShare += fogHazeSkyShare(ray, cellLight.sky, cellLight.probe);
                    hazeSharePoints += 1.0;
                }
            }
            cell = evaluateFogCell(ray, cellPosition, detailWeight, fogMediaWeight(cellDistance, mediaVariant), lit,
                                   cellLight, mediaVariant);
        }
        if (lit)
            pointRadiance = cell.radiance;
        // The height fog's exact optical depth over the segment, plus the local medium's at the cell. Their light is
        // spread over the segment's opacity in proportion to each one's sources (the height fog's radiance per unit
        // opacity, the local medium's per metre); without local medium this is the height fog's segment alone.
        const float heightFogDepth = heightFogOpticalDepth(medium.density, medium.falloff,
            medium.heightOffset, samplePosition.y, rayDirection.y, stepLength) * cell.densityScale;
        const float segmentDepth = heightFogDepth + cell.medium.a * stepLength;
        const float segmentTransmittance = exp(-segmentDepth);
        const float3 segmentSource = pointRadiance * heightFogDepth + cell.medium.rgb * stepLength;
        const float3 segmentLight = segmentDepth > 1e-6
            ? segmentSource * ((1.0 - segmentTransmittance) / segmentDepth)
            : segmentSource;
        const float segmentWeight = transmittance * (1.0 - segmentTransmittance);
        accumulatedLight += transmittance * segmentLight;
        scatterDistance += segmentWeight * cellDistance;
        scatterWeight += segmentWeight;
        transmittance *= segmentTransmittance;
        if (transmittance <= 0.000001)
        {
            transmittance = 0.0;
            break;
        }
    }

    // Compose the distant integral behind the near volume with its remaining
    // transmittance. Surface rays stop at the actual opaque/water hit, and sky
    // rays at a cloud deck. The tail lies beyond shadow coverage.
    const float tailHeight = pass.cameraPosition.y + rayDirection.y * marchDistance;
    const float tailLength = sky ? 1e30 : max(surfaceDistance - marchDistance, 0.0);
    float tailDepth = sky
        ? infiniteHeightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset, tailHeight, rayDirection.y)
        : heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset, tailHeight, rayDirection.y, tailLength);
    // Local media beyond the march (FogMedia.slang's analytic segments): Multiply volumes clear their share of the
    // height fog's tail; Add volumes and local lights' glow lie in front of it, lit at the tail's start.
    if (media && transmittance > 0.0 && tailLength > 0.001 && fogMediaBeyond(marchDistance))
    {
        const float tailEnd = marchDistance + min(tailLength, 100000.0);
        tailDepth = max(tailDepth - fogSegmentClearing(pass.cameraPosition.xyz, rayDirection, marchDistance, tailEnd,
                                                       medium), 0.0);
        const float3 tailStart = pass.cameraPosition.xyz + rayDirection * marchDistance;
        const FogIncident distantIncident = fogCellIncident(ray, tailStart,
                                                            fogDistantLight(ray, tailStart, fogProbeLight(tailStart)));
        const float4 distantVolumes = fogSegmentVolumes(pass.cameraPosition.xyz, rayDirection, marchDistance, tailEnd,
                                                        fogMediaIncident(ray, distantIncident), true);
        accumulatedLight += transmittance * (distantVolumes.rgb +
            fogSegmentLightGlow(pass.cameraPosition.xyz, rayDirection, marchDistance, tailEnd, medium, ray.albedo,
                                ray.anisotropy));
        transmittance *= distantVolumes.a;
    }
    const float tailTransmittance = exp(-tailDepth);
    if (transmittance > 0.0 && tailTransmittance < 1.0)
    {
        // The tail can be kilometres long and crosses cloud and terrain shadows. It is lit at three points that split
        // its scattering into thirds, so its light averages those shadows. One point would flip the whole tail between
        // lit and shadowed, and print the shadows' shapes over the scene behind it.
        const float tailWeight = transmittance * (1.0 - tailTransmittance);
        float3 tailRadiance = 0.0;
        float tailAlong[3];
        [unroll] for (int third = 0; third < 3; ++third)
        {
            const float share = (float(third) + 0.5) / 3.0;
            const float depth = -log(1.0 - share * (1.0 - tailTransmittance));
            tailAlong[third] = min(heightFogDistanceAtOpticalDepth(medium.density, medium.falloff,
                                                                   medium.heightOffset, tailHeight, rayDirection.y,
                                                                   depth),
                                   tailLength);
        }
        const float tailMidpoint = tailAlong[1];
        // The probes' light is looked up once, at the middle point: it changes over a probe spacing, slowly beside the
        // tail's length and the volume's fade toward its reach, and three lookups per pixel cost more than the froxels'.
        const float4 tailProbe = fogProbeLight(pass.cameraPosition.xyz + rayDirection * (marchDistance + tailMidpoint));
        [unroll] for (int third = 0; third < 3; ++third)
        {
            const float3 tailPosition = pass.cameraPosition.xyz + rayDirection * (marchDistance + tailAlong[third]);
            const FogIncident tailIncident = fogCellIncident(ray, tailPosition,
                                                             fogDistantLight(ray, tailPosition, tailProbe));
            tailRadiance += lighting.ambientAlbedo * tailIncident.sky + lighting.sunRadiance * tailIncident.sun;
        }
        accumulatedLight += tailWeight * tailRadiance / 3.0;
        scatterDistance += tailWeight * (marchDistance + tailMidpoint);
        scatterWeight += tailWeight;
    }
    transmittance *= tailTransmittance;

    // Max Opacity scales the layer instead of clamping it, so contrast keeps
    // falling with distance rather than flattening behind a constant veil.
    const float opacityScale = saturate(pass.parameters[2].w);
    accumulatedLight *= opacityScale;
    transmittance = 1.0 - opacityScale * (1.0 - transmittance);
    // The opacity scale does not limit the separate, more distant haze; the colour tints it (composeHorizonHaze).
    float4 fog = float4(accumulatedLight, transmittance);
    if (pass.parameters[3].y > 0.0)
    {
        const float3 hazeLighting = horizonHazeLighting(rayDirection, fogCameraPositionAmbient.w,
            fogDirectionalColor.rgb * max(fogDirectionalDirectionIntensity.w, 0.0),
            hazeCloudLighting(fogCloudOcclusion, pass.cameraPosition.xyz, medium.heightOffset));
        fog = composeHorizonHazeNear(fog, scatterWeight > 0.0 ? scatterDistance / scatterWeight : 0.0,
                                     pass.cameraPosition.y, medium.heightOffset, rayDirection.y, surfaceDistance, sky,
                                     pass.parameters[3], hazeLighting, pass.parameters[0].rgb, marchDistance,
                                     hazeSharePoints > 0.0 ? hazeShare / hazeSharePoints : 1.0);
    }
    return fog;
}

// Entry points without and with local fog media (FogMedia.slang); BasicRenderer picks the media ones only for views
// that have fog volumes or glowing lights.
[shader("fragment")]
float4 traceMain(FullscreenVertexOutput input) : SV_Target { return integrateFog(input, false, false); }
[shader("fragment")]
float4 traceMediaMain(FullscreenVertexOutput input) : SV_Target { return integrateFog(input, false, true); }

[shader("fragment")]
float4 traceFroxelMain(FullscreenVertexOutput input) : SV_Target { return integrateFog(input, true, false); }
[shader("fragment")]
float4 traceFroxelMediaMain(FullscreenVertexOutput input) : SV_Target { return integrateFog(input, true, true); }

float4 composeFog(FullscreenVertexOutput input, bool froxels, bool media)
{
    const float4 scene = sceneTexture.Sample(orientFullscreenUv(input.uv, pass.flipY));
    const float4 volume = integrateFog(input, froxels, media);
    return float4(scene.rgb * volume.a + volume.rgb, scene.a);
}

[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target { return composeFog(input, false, false); }
[shader("fragment")]
float4 fragmentMediaMain(FullscreenVertexOutput input) : SV_Target { return composeFog(input, false, true); }

[shader("fragment")]
float4 fragmentFroxelMain(FullscreenVertexOutput input) : SV_Target { return composeFog(input, true, false); }
[shader("fragment")]
float4 fragmentFroxelMediaMain(FullscreenVertexOutput input) : SV_Target { return composeFog(input, true, true); }

// Lights one froxel of this frame's volume (FogFroxels.slang) and blends it with the previous frame's: the lighting
// alone, or the lighting and the local medium.
[shader("fragment")]
float4 froxelMain(FullscreenVertexOutput input) : SV_Target
{
    return injectFogFroxel(int2(input.position.xy), false).lighting;
}
[shader("fragment")]
FogFroxelTexels froxelMediaMain(FullscreenVertexOutput input) { return injectFogFroxel(int2(input.position.xy), true); }

// The DDGI probes' light at one cell of the half-resolution probe light volume the injection reads, and the haze's sky
// share there.
[shader("fragment")]
FogProbeLightTexels probeLightMain(FullscreenVertexOutput input) { return fogProbeLightAt(int2(input.position.xy)); }

// The haze's sky share averaged from the camera to each cell of the probe light volume, which the froxel march reads.
[shader("fragment")]
float4 hazeShareMain(FullscreenVertexOutput input) : SV_Target
{
    return averageFogHazeShare(int2(input.position.xy));
}

// Integrates this frame's froxel volume front to back into the scattering volume transparent surfaces read
// (FogScattering.slang): from the lighting alone, or with the local medium.
[shader("fragment")]
float4 scatteringMain(FullscreenVertexOutput input) : SV_Target
{
    return integrateFogScattering(int2(input.position.xy), false);
}
[shader("fragment")]
float4 scatteringMediaMain(FullscreenVertexOutput input) : SV_Target
{
    return integrateFogScattering(int2(input.position.xy), true);
}
