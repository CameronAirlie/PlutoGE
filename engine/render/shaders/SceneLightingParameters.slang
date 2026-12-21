// Per-frame camera, lighting and ambient-probe parameters shared by the
// forward surface shader and screen-space passes that reuse its uniform
// buffer. The layout must match BasicRenderer's FrameParameters.

[[vk::binding(31, 0)]] Sampler2D diffuseProbeAtlas : register(t31, space0);

#include "../include/PlutoGE/render/AmbientProbeConfig.h"
#include "../include/PlutoGE/render/ReflectionCaptureConfig.h"
#include "../include/PlutoGE/render/PhysicalSkyLayout.h"
#include "../include/PlutoGE/render/LightVisibilityConfig.h"
#include "CloudOcclusion.slang"
struct AmbientProbeVolumeParameters
{
    float4 origin, size, resolutionBase;
    float4 worldToGridRows[3];
};

[[vk::binding(0, 0)]]
cbuffer CameraParameters : register(b0, space0)
{
    column_major float4x4 viewProjection;
    float4 cameraPositionAmbient;
    float4 directionalDirectionIntensity;
    float4 directionalColor;
    column_major float4x4 shadowMatrices[4];
    uint shadowsEnabled;
    uint shadowFlipY;
    float shadowDepthScale;
    float shadowDepthBias;
    float4 shadowInverseResolutions[4];
    float4 shadowCascadeSplits;
    float4 shadowCascadeMetrics[4];
    float4 shadowCascadeParameters;
    float4 shadowFilterParameters;
    float4 shadowFilterEdgeParameters;
    column_major float4x4 view;
    column_major float4x4 motionViewProjection;
    column_major float4x4 previousViewProjection;
    float4 physicalSkyParameters[PLUTO_SKY_LANE_COUNT];
    float4 physicalSkySettings;
    CloudOcclusionParameters cloudOcclusion;
    float4 temporalClipOffset; // clip jitter xy, temporal accumulation, dither frame
    float4 pointPositionRange[32];
    float4 pointColorIntensity[32];
    float4 pointSettings[32];
    // xyz: spot or rectangle direction; w: local light type (localLightType).
    float4 pointDirectionSpot[32];
    float4 pointParameters;
    // Reflection captures (BakedEnvironment.slang), most specific first; iblParameters.x of them are set.
    float4 iblOriginIntensity[PLUTO_MAX_IBL_CAPTURES];
    float4 iblSizeBlend[PLUTO_MAX_IBL_CAPTURES];
    float4 iblSettings[PLUTO_MAX_IBL_CAPTURES];
    float4 iblIrradiance[PLUTO_MAX_IBL_CAPTURES * 9];
    float4 probeOrigin, probeSize, probeResolution;
    float4 probeAtlasParameters;
    AmbientProbeVolumeParameters probeVolumes[PLUTO_AMBIENT_PROBE_VOLUMES];
    // The adaptive probe volume (AdaptiveProbeSampling.slang states the lanes); [1].w 0 without one. Next to the grids,
    // within the prefix fog declares (FogLightingParameters.slang).
    float4 adaptiveProbe[4];
    // x geometry diagnostics on; y lightmap debug view (1 Lightmap, 2 Lightmap Coverage); z decal buffer present
    // (DecalBufferConfig.h)
    float4 geometryParameters;
    // Clustered local lights (LightClusters.slang): the culling projection, and first-slice depth, slices per
    // log-depth unit, farthest light reach, enabled.
    column_major float4x4 lightClusterProjection;
    float4 lightClusterDepth;
    // Local light emitter shapes. Points and spots (SurfaceBrdf.slang brdfAreaLight): sphere radius, tube axis times
    // length. Rectangles (LtcAreaLights.slang): half-height, right axis times half-width.
    float4 pointShape[32];
    // The light visibility mask (BasicLit.slang lightVisibility): x 1 when it is present this frame.
    float4 lightVisibilityParameters;
    // Live sky irradiance for ambient volumes baked with a live sky (SkyIrradiance.h): cosine-convolved L2 SH of
    // mean radiance, in AmbientProbeSampling's coefficient order. [0].w is 1 when a physical sky supplied it.
    float4 skyIrradiance[9];
    // Weather on surfaces (SurfaceWetness.slang): x wetness 0..1; yzw reserved.
    float4 surfaceWeather;
    // The light visibility mask's slot for each light id ([id / 4][id % 4]): 0 for none, else the slot plus one
    // (LightVisibilityConfig.h; local lights by index, the directional light PLUTO_LIGHT_VISIBILITY_DIRECTIONAL).
    uint4 lightVisibilitySlots[PLUTO_LIGHT_VISIBILITY_ID_ROWS];
    // Lightmaps (LightmapSampling.slang): x lightmaps active, y the directional light's mode (0 Realtime, 1 Mixed,
    // 2 Baked), z 1 when the atlas' alpha is its static shadow mask, w 1 under shadowmask (static geometry's sun
    // shadow is baked: the realtime one holds moving casters only, see Shadowmask.h).
    float4 bakedLighting;
    // Lightmap layers (LightmapSampling.slang): x the atlas texture's stacked layer count, y the sky visibility layer
    // (-1 none), z its reflection occlusion strength, w the luminance deferred capture relighting is encoded against
    // (BakedEnvironment.slang encodeCaptureRelight).
    float4 lightmapLayers;
    // Distant shadows (SurfaceSunOcclusion.slang; render/src/DistantShadowLanes.h): the terrain and canopy layers' grid
    // origin x and z, extent (0: off) and fade start; x and y the fades' lengths, z impostor ground shading, w 1 when the
    // terrain layer shadows surfaces.
    float4 distantTerrainShadow;
    float4 distantCanopyShadow;
    float4 distantShadowParameters;
    // x how far the canopy dims sky light inside its trees' own shadow reach (0..1); yzw reserved.
    float4 distantCanopySky;
    // More lightmap layers (LightmapSampling.slang): x the directionality layer (render::LightmapEncoding::
    // Directionality; -1 none), y 1 to filter the atlas bicubically (scene::LightmapFilter), zw the atlas texture's width
    // and height in texels while y is 1.
    float4 lightmapLayersExtra;
    // Contact-hardening shadows (ShadowPenumbra.slang): x tan of the directional light's angular radius (0: the fixed
    // softness tent); yzw reserved for local lights' penumbrae.
    float4 shadowPenumbra;
    // Photometric light profiles (LightProfileSampling.slang) by local light id: xyz the luminaire's nadir (vertical
    // angle 0), w its atlas layer (-1 none); xyz the direction of horizontal angle 0, w reserved.
    float4 pointProfileAxis[32];
    float4 pointProfileRight[32];
    // Reflection captures: x how many (the capture arrays' entries in use), y the resolution of a slot of the capture
    // texture array (each capture's atlas sits in its slot's top-left corner); zw reserved.
    float4 iblParameters;
};

// Local light types, as BasicRenderer packs them into pointDirectionSpot.w: points, then spots, then rectangles.
#ifndef PLUTO_LOCAL_LIGHT_TYPES
#define PLUTO_LOCAL_LIGHT_TYPES
static const uint LocalLightPoint = 0;
static const uint LocalLightSpot = 1;
static const uint LocalLightRect = 2;
#endif
// The type of frame light `light` (the PLUTO_FRAME_LOCAL_LIGHTS subset; LocalLightRecords.slang has every light).
uint frameLocalLightType(uint light) { return uint(pointDirectionSpot[light].w + 0.5); }
