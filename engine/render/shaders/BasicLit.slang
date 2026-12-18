float4 shaderGraphTexture(int slot, float2 uv);
#ifdef PLUTO_SHADER_GRAPH_GENERATED
// Runtime specialisation (ShaderGraphVariantCache) supplies one graph's
// straight-line code with the same API as the interpreter.
#include "ShaderGraphGenerated.slang"
#else
#include "ShaderGraphEvaluation.slang"
#endif
#include "FoliageWind.slang"
#include "FoliageCrown.slang"
#include "ShaderCodeSize.slang"
#include "SurfaceFeatures.slang"
#include "VirtualShadowCommon.slang"
[[vk::binding(1, 0)]]
cbuffer VirtualShadowData : register(b1, space0) { VirtualShadowParameters vsm; };
[[vk::binding(11, 1)]] Sampler2D virtualShadowAtlas : register(t11, space1);
[[vk::binding(12, 1)]] Sampler2D virtualShadowTable : register(t12, space1);
#include "VirtualShadowSampling.slang"
#include "VirtualShadowTent.slang"

[[vk::binding(13, 1)]] Sampler2D pointShadowAtlas : register(t13, space1);

// Every capture's GGX roughness atlas, one per layer, in its layer's top-left corner (BasicRenderer copies them in).
[[vk::binding(27, 0)]] Sampler2DArray iblAtlases : register(t27, space0);
// The physical sky's lighting atlas, which also holds the cloud shadow map (SkyEnvironmentConfig.h).
[[vk::binding(2, 0)]] Sampler2D skyQuadratureTexture : register(t2, space0);
#define PLUTO_CLOUD_SHADOW_ATLAS skyQuadratureTexture
#define PLUTO_SKY_LIGHTING_ATLAS skyQuadratureTexture

#include "SceneLightingParameters.slang"
#include "LocalLightRecords.slang"
#include "../include/PlutoGE/render/LocalShadowConfig.h"
#include "LightClusters.slang"
#include "SurfaceSunOcclusion.slang"
#include "LightProfileSampling.slang"

// Photometric profiles of the frame's local lights (LightProfileSampling.slang, render/src/lighting/LightProfileAtlas.h).
[[vk::binding(PLUTO_LIGHT_PROFILE_BINDING, 0)]] Sampler2D lightProfileAtlas;
// The share of local light `light`'s intensity it sends along `fromLight` (unit, from the light): 1 without a profile.
float localLightProfile(uint light, float3 fromLight)
{
    return sampleLightProfile(lightProfileAtlas, localLightRecords[light].profileAxis, localLightRecords[light].profileRight.xyz, fromLight);
}

#include "../include/PlutoGE/render/LightCookieConfig.h"
// Spot light cookies (docs/LIGHT_COOKIES.md, render/src/lighting/LightCookieAtlas.h): square layers stacked vertically.
[[vk::binding(PLUTO_LIGHT_COOKIE_BINDING, 0)]] Sampler2D lightCookieAtlas;
// The colour spot light `light`'s cookie gives the direction `fromLight` (unit, from the light): its texture projected
// over the outer cone as a projector shows it: u along the light's right axis (shape.yzw), v down the image, which is
// forward x right (looking along the light, image up is right x forward). 1 without a cookie.
float3 localLightCookie(uint light, float3 fromLight)
{
    const float layer = localLightRecords[light].extra.z - 1.0;
    if (layer < 0.0) return 1.0;
    const float3 forward = localLightRecords[light].directionSpot.xyz;
    const float3 right = localLightRecords[light].shape.yzw;
    const float3 down = cross(forward, right);
    const float along = dot(fromLight, forward);
    if (along <= 0.0) return 0.0;
    const float outerCos = clamp(localLightRecords[light].settings.z, 0.01, 0.9999);
    const float tanOuter = sqrt(1.0 - outerCos * outerCos) / outerCos;
    float2 uv = float2(dot(fromLight, right), dot(fromLight, down)) / (along * tanOuter) * 0.5 + 0.5;
    // Clamped half a texel inside the layer, so filtering never reads the next one.
    const float inset = 0.5 / float(PLUTO_LIGHT_COOKIE_SIZE);
    uv = clamp(uv, inset, 1.0 - inset);
    return lightCookieAtlas.SampleLevel(float2(uv.x, (layer + uv.y) / float(PLUTO_LIGHT_COOKIE_CAPACITY)), 0.0).rgb;
}

#ifndef PLUTO_GLASS
#include "../include/PlutoGE/render/DecalBufferConfig.h"
// The decal buffer (DecalBufferConfig.h): the view's decals, drawn before surfaces shade.
[[vk::binding(PLUTO_DECAL_BUFFER_ALBEDO_BINDING, 0)]] Sampler2D decalBufferAlbedo;
[[vk::binding(PLUTO_DECAL_BUFFER_NORMAL_BINDING, 0)]] Sampler2D decalBufferNormal;
[[vk::binding(PLUTO_DECAL_BUFFER_SURFACE_BINDING, 0)]] Sampler2D decalBufferSurface;
// Blends the decals at this pixel into the surface's material: each target holds the decals' premultiplied values and
// their coverage.
void applyDecalBuffer(float2 pixel, inout float3 albedo, inout float3 normal, inout float roughness, inout float metallic)
{
    uint width, height;
    decalBufferAlbedo.GetDimensions(width, height);
    const float2 uv = pixel / float2(width, height);
    const float4 decalAlbedo = decalBufferAlbedo.SampleLevel(uv, 0.0);
    albedo = albedo * (1.0 - decalAlbedo.a) + decalAlbedo.rgb;
    const float4 decalNormal = decalBufferNormal.SampleLevel(uv, 0.0);
    if (decalNormal.a > 0.001)
    {
        const float3 average = decalNormal.rgb / decalNormal.a * 2.0 - 1.0;
        const float3 blended = lerp(normal, average, decalNormal.a);
        normal = dot(blended, blended) > 1e-8 ? normalize(blended) : normal;
    }
    const float4 decalSurface = decalBufferSurface.SampleLevel(uv, 0.0);
    roughness = roughness * (1.0 - decalSurface.a) + decalSurface.r;
    metallic = metallic * (1.0 - decalSurface.a) + decalSurface.g;
}
#endif

#ifndef PLUTO_GLASS
// The light visibility mask (LightVisibilityCommon.slang): contact shadows and traced world occlusion for up to
// PLUTO_LIGHT_VISIBILITY_SLOTS lights, packed, and the device depth they were traced for.
[[vk::binding(7, 0)]] Sampler2D lightVisibilityMask : register(t7, space0);
// The directional shadow at each pixel's coverage depth (DirectionalShadowMask.slang), which prepassed shading
// pipelines read instead of filtering (kSurfaceShadowMask; BasicRenderer DirectionalShadowMaskSlot).
[[vk::binding(5, 0)]] Sampler2D directionalShadowMask : register(t5, space0);
#endif

// The light visibility mask's id for the directional light (local lights use their index).
static const uint LightVisibilityDirectional = PLUTO_LIGHT_VISIBILITY_DIRECTIONAL;

// The level held in light visibility mask slot `slot` plus one for this fragment, else 1 (no slot, draws absent from
// the coverage depth, transparent surfaces, no mask).
float lightVisibilitySlot(float4 fragmentPosition, bool transparentPass, uint slot)
{
#ifdef PLUTO_GLASS
    return 1.0;
#else
    if (transparentPass || lightVisibilityParameters.x < 0.5 || slot == 0u) return 1.0;
    const float4 mask = lightVisibilityMask.Load(int3(int2(fragmentPosition.xy), 0));
    if (abs(mask.a - fragmentPosition.z) > 0.0001 * fragmentPosition.z + 1.e-7) return 1.0;
    // Slot s is level (s % 4) of channel s / 4: an exact integer of PLUTO_LIGHT_VISIBILITY_BITS-bit fields.
    const uint index = slot - 1u;
    const uint channel = index / uint(PLUTO_LIGHT_VISIBILITY_SLOTS_PER_CHANNEL);
    const uint packed = uint(channel == 0u ? mask.r : channel == 1u ? mask.g : mask.b);
    const uint shift = (index % uint(PLUTO_LIGHT_VISIBILITY_SLOTS_PER_CHANNEL)) * uint(PLUTO_LIGHT_VISIBILITY_BITS);
    return float((packed >> shift) & uint(PLUTO_LIGHT_VISIBILITY_LEVELS)) / float(PLUTO_LIGHT_VISIBILITY_LEVELS);
#endif
}

// How much of light `lightId` reaches this fragment past contact occluders and, for traced lights, the world: its mask
// slot where the mask was traced for this surface, else 1. Local lights carry their slot in their record instead
// (localLightVisibility); the id table holds the directional light's.
float lightVisibility(float4 fragmentPosition, bool transparentPass, uint lightId)
{
    if (lightId >= uint(PLUTO_LIGHT_VISIBILITY_IDS)) return 1.0;
    return lightVisibilitySlot(fragmentPosition, transparentPass, lightVisibilitySlots[lightId / 4u][lightId % 4u]);
}

float localLightVisibility(float4 fragmentPosition, bool transparentPass, uint light)
{
    return lightVisibilitySlot(fragmentPosition, transparentPass, uint(localLightRecords[light].extra.x + 0.5));
}

struct VertexInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float4 tangent : TANGENT;
    float4 previousPosition : TEXCOORD1;
    float2 uv2 : TEXCOORD2;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float3 worldNormal : NORMAL;
    float2 uv : TEXCOORD0;
    float3 worldPosition : TEXCOORD1;
    float4 worldTangent : TEXCOORD2;
    float4 currentClip : TEXCOORD3;
    float4 previousClip : TEXCOORD4;
    float objectDebug : TEXCOORD5;
    float outlineWidth : TEXCOORD6;
    float2 uv2 : TEXCOORD7;
    nointerpolation float2 probeDebug : TEXCOORD8;
#ifdef PLUTO_BINDLESS_MATERIAL
    nointerpolation uint materialIndex : TEXCOORD9;
#endif
    // LOD crossfade (instanceLodFade): 0 drawn whole, f > 0 the finer side, -f the coarser side of a switch.
    nointerpolation float lodFade : TEXCOORD10;
    // The lightmap atlas coordinate, z 1 when the draw is lightmapped (LightmapSampling.slang lightmapCoordinate).
    float3 lightmapUv : TEXCOORD12;
    // The distant shadow layers at the vertex (SurfaceSunOcclusion.slang distantSunLayers; zeros: clear).
    float4 distantSunLayers : TEXCOORD13;
#ifdef PLUTO_DETAIL_GRASS
    // Detail grass (BasicLitGrass.slang): rgb multiplies the albedo, a the material occlusion.
    float4 grassTint : TEXCOORD11;
#endif
};

// Motion vectors (UV units) are stored in half precision (BasicRenderer::MotionVectorFormat): clamp so a vertex near
// the camera plane cannot overflow to infinity. 32 screens of motion is already "no history".
float2 clampMotion(float2 motion)
{
    return clamp(motion, -32.0, 32.0);
}

float4 clipMotion(float4 currentClip, float4 previousClip)
{
    return float4(clampMotion((currentClip.xy / max(abs(currentClip.w), 0.00001) -
                               previousClip.xy / max(abs(previousClip.w), 0.00001)) * 0.5), 0.0, 1.0);
}

struct FragmentOutput
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
    float4 material : SV_Target2;
    float4 motion : SV_Target3;
    float4 albedo : SV_Target4;
    float4 indirect : SV_Target5;
    float4 environmentSpecular : SV_Target6;
    float4 debug : SV_Target7;
};


#include "AmbientProbeSampling.slang"
#include "LightmapSampling.slang"
#include "BakedEnvironment.slang"

float3 sampleIblRoughnessLevel(int index, int face, float2 faceUV, float level)
{
    const float resolution = iblSettings[index].y;
    const float size = max(1.0, resolution / exp2(level));
    const float2 texel = float2(2.0 * resolution - 2.0 * size, face * size) +
                         clamp(faceUV * size, 0.5, size - 0.5);
    // The capture's 2R x 6R atlas starts at its layer's corner; the layer is 2S x 6S (iblParameters.y = S).
    const float slot = max(iblParameters.y, resolution);
    const float2 uv = texel / float2(2.0 * slot, 6.0 * slot);
    return iblAtlases.SampleLevel(float3(uv, float(index)), 0).rgb;
}

#include "EnvironmentBRDF.slang"
#include "ReflectionLobes.slang"
#include "EnvironmentSampling.slang"

float3 iblRadiance(int index, float3 position, float3 direction, float roughness)
{
    if (!iblInfiniteProjection(index))
    {
        const float3 lo = iblOriginIntensity[index].xyz;
        const float3 hi = lo + iblSizeBlend[index].xyz;
        // Box projection retains nearby walls in the reflected direction as the receiver moves.
        const float3 safeDirection = float3(direction.x >= 0 ? 1 : -1, direction.y >= 0 ? 1 : -1,
                                           direction.z >= 0 ? 1 : -1) * max(abs(direction), 0.000001);
        const float3 intersections = max((lo - position) / safeDirection, (hi - position) / safeDirection);
        direction = position + direction * min(intersections.x, min(intersections.y, intersections.z)) - (lo + hi) * 0.5;
    }
    float2 faceUV;
    int face;
    environmentCubeCoordinate(direction, face, faceUV);
    const float lod = saturate(roughness) * iblSettings[index].z;
    const float3 radiance = lerp(sampleIblRoughnessLevel(index, face, faceUV, floor(lod)),
                                 sampleIblRoughnessLevel(index, face, faceUV, ceil(lod)), frac(lod));
    return max(radiance, 0.0) * iblOriginIntensity[index].w;
}

float3 blendIblReflection(float3 fallback, float3 position, float3 direction, float roughness)
{
    // Captures arrive most specific first; each claims only the coverage left.
    float3 radiance = float3(0);
    CaptureBlend blend = captureBlend(position);
    int i;
    float weight;
    while (blend.next(i, weight))
        radiance += iblRadiance(i, position, direction, roughness) * weight;
    const float weightSum = blend.sum;
    return lerp(fallback, radiance / max(weightSum, 0.0001), saturate(weightSum));
}

// How much of blendIblReflection's result comes from captures rather than its fallback (the sky).
float iblReflectionCoverage(float3 position)
{
    CaptureBlend blend = captureBlend(position);
    int i;
    float weight;
    while (blend.next(i, weight)) {}
    return saturate(blend.sum);
}

[[vk::binding(0, 2)]]
cbuffer ObjectParameters : register(b0, space2)
{
    column_major float4x4 model;
    column_major float4x4 previousModel;
    float4 objectDebugParameters;
    float4 objectLightmapScaleOffset; // BasicDraw::lightmap; zero scale when not lightmapped
};

struct InstanceObjectParameters
{
    column_major float4x4 model;
    column_major float4x4 previousModel;
    float4 debugParameters;
    float4 lightmapScaleOffset;
};

// Streamed objects and transient instance chunks: up to 64 per block, selected by the instance index.
[[vk::binding(0, 3)]]
cbuffer InstancedObjectParameters : register(b0, space3)
{
    InstanceObjectParameters instances[64];
};

// Instanced draws whose instances live in persistent storage (InstanceStorage.h): their matrices come from records,
// optionally through per-instance LOD bins, and their shared constants from this block.
struct InstanceRecord
{
    column_major float4x4 model;
    column_major float4x4 previousModel;
};
[[vk::binding(3, 3)]]
cbuffer InstanceStorageParameters : register(b3, space3)
{
    uint4 instanceRange;            // x first record or bin entry, y 1 for storage, z 1 through bins, w impostor frames per side
    float4 instanceDebugParameters; // normalized LOD, outline width, probe debug; impostors: bounds centre and radius
};
[[vk::binding(1, 3)]] StructuredBuffer<InstanceRecord> instanceRecords : register(t1, space3);
// Per-instance LOD bins: record indices grouped by LOD (InstanceStorage::StageBins). A struct element gives the
// OpenGL block its own name: GL links storage blocks by name, and a plain uint buffer would collide with the
// fragment stage's light cluster masks.
struct InstanceIndex
{
    uint record;
};
[[vk::binding(2, 3)]] StructuredBuffer<InstanceIndex> instanceIndices : register(t2, space3);

// The first record or bin entry of the draw: instanceRange.z is 0 for records from x, 1 for bins from entry x, 2 for
// the GPU-written bin whose offset is header entry x (InstanceCulling.slang, where draws have no first instance).
uint instanceFirstEntry()
{
    return instanceRange.z == 2 ? instanceIndices[instanceRange.x].record : instanceRange.x;
}

InstanceObjectParameters instanceObject(uint instanceId)
{
    if (instanceRange.y == 0)
        return instances[instanceId];
    const uint first = instanceFirstEntry();
    // Bin entries (CPU and GPU written) carry a dither code above the record index (instanceLodFade).
    const uint index = instanceRange.z != 0 ? instanceIndices[first + instanceId].record & 0x00ffffffu : first + instanceId;
    const InstanceRecord record = instanceRecords[index];
    InstanceObjectParameters result;
    result.model = record.model;
    result.previousModel = record.previousModel;
    result.debugParameters = instanceDebugParameters;
    // Storage-instanced draws (foliage, scattered models) are never lightmapped.
    result.lightmapScaleOffset = float4(0.0, 0.0, 0.0, 0.0);
    return result;
}

// Interleaved gradient noise with a golden-ratio step per frame.
float interleavedGradientNoise(float2 pixel, float frame)
{
    const float noise = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    return frac(noise + frame * 0.61803398875);
}

// An instance's LOD crossfade, from its bin entry (BasicInstanceLodChain::SelectBlend, or InstanceCulling.slang): instances near a LOD or
// impostor switch draw on both sides with complementary dithers. Positive f keeps the finer side where the dither
// noise is at least f; negative keeps the coarser side where it is below -f.
float instanceLodFade(uint instanceId)
{
    if (instanceRange.y == 0 || instanceRange.z == 0)
        return 0.0;
    const uint code = instanceIndices[instanceFirstEntry() + instanceId].record >> 24;
    const float fade = float(code & 0x7fu) / 127.0;
    return (code & 0x80u) != 0u ? -fade : fade;
}
// Whether a crossfading fragment belongs to the other side of its switch. Interleaved gradient noise in screen space;
// under a temporal resolve (temporalClipOffset.z) it varies per frame, so the dither averages into a blend.
bool lodDitherDiscards(float lodFade, float2 pixel)
{
    if (lodFade == 0.0)
        return false;
    const float noise = interleavedGradientNoise(floor(pixel), temporalClipOffset.z > 0.5 ? temporalClipOffset.w : 0.0);
    return lodFade > 0.0 ? noise < lodFade : noise >= -lodFade;
}

// MaterialParameters::hasNormalTexture: how the normal texture holds the normal (NormalTextureEncoding + 1).
static const uint MaterialNormalNone = 0;
static const uint MaterialNormalRgb = 1;
// Block-compressed (BC5) normals keep X and Y; Z is rebuilt.
static const uint MaterialNormalXy = 2;

#ifdef PLUTO_BINDLESS_MATERIAL
#include "BindlessMaterials.slang"
// Draws carrying wind never take the bindless path (GpuDrivenOpaque::Eligible).
FoliageWindParameters materialFoliageWind()
{
    FoliageWindParameters none;
    none.field = float4(0.0);
    none.timing = float4(0.0);
    none.response = float4(0.0);
    none.shape = float4(0.0);
    return none;
}
#else
[[vk::binding(0, 1)]]
cbuffer MaterialParameters : register(b0, space1)
{
    float4 baseColor;
    float2 uvScale;
    float metallic;
    float roughness;
    float3 emission;
    float alphaCutoff;
    uint alphaMode;
    uint hasNormalTexture;
    uint hasMetallicTexture;
    uint hasRoughnessTexture;
    uint metallicChannel;
    uint roughnessChannel;
    uint flipNormalY;
    uint materialTwoSided;
    float4 subsurfaceColorStrength;
    float4 subsurfaceRadiusPadding;
    float4 glassParameters; // surface type, transmission, IOR, thickness
    float4 attenuationColorDistance;
    float4 glassViewport; // inverse dimensions, Vulkan Y orientation
    float4 glassFog[4];
    ShaderGraphData shaderGraph;
    float4 shaderGraphFrame;
    uint4 emissionParameters; // map present, UV set, RGB channel masks
    float4 emissionChannels[3];
    uint4 surfaceTextureParameters; // BasicSurfaceParameters.h: x presence bits, y channels
    float4 occlusionParameters;     // x strength, y diffuse transmission's albedo tint
    float4 clearCoatParameters;     // x factor, y roughness
    float4 sheenParameters;         // rgb colour, a roughness
    float4 diffuseTransmissionParameters; // rgb colour, a factor (occlusionParameters.y: albedo tint)
    float4 foliageCrownParameters;  // crown centre in the mesh's space, strength (FoliageCrown.slang); -strength on cards
    float4 foliageCrownShape;       // x the crown's vertical scale (FoliageCrown.slang foliageCrownOffset)
    FoliageWindParameters foliageWind; // FoliageWind.slang; zero unless the draw sways
};
FoliageWindParameters materialFoliageWind()
{
    return foliageWind;
}

[[vk::binding(18, 1)]] Sampler2D emissionTexture : register(t18, space1);
// Optional surface textures (BasicSurfaceTexture), from set 1 binding 26 (BasicRenderer::SurfaceTextureBinding).
[[vk::binding(26, 1)]] Sampler2D occlusionTexture : register(t26, space1);
[[vk::binding(27, 1)]] Sampler2D clearCoatTexture : register(t27, space1);
[[vk::binding(28, 1)]] Sampler2D clearCoatRoughnessTexture : register(t28, space1);
[[vk::binding(29, 1)]] Sampler2D sheenColorTexture : register(t29, space1);
[[vk::binding(30, 1)]] Sampler2D sheenRoughnessTexture : register(t30, space1);
[[vk::binding(31, 1)]] Sampler2D diffuseTransmissionTexture : register(t31, space1);

[[vk::binding(1, 1)]]
Sampler2D baseColorTexture : register(t1, space1);
[[vk::binding(2, 1)]]
Sampler2D normalTexture : register(t2, space1);
[[vk::binding(3, 1)]]
Sampler2D metallicTexture : register(t3, space1);
[[vk::binding(4, 1)]]
Sampler2D roughnessTexture : register(t4, space1);
#endif

// Optional surface textures, indexed as BasicSurfaceTexture (BasicRenderer.h).
static const uint SurfaceTextureOcclusion = 0;
static const uint SurfaceTextureClearCoat = 1;
static const uint SurfaceTextureClearCoatRoughness = 2;
static const uint SurfaceTextureSheenColor = 3;
static const uint SurfaceTextureSheenRoughness = 4;
static const uint SurfaceTextureDiffuseTransmission = 5;
bool surfaceTexturePresent(uint texture) { return (surfaceTextureParameters.x & (1u << texture)) != 0u; }
uint surfaceTextureChannel(uint texture) { return (surfaceTextureParameters.y >> (2u * texture)) & 3u; }
// The light channels the draw receives (BasicSurfaceParameters textures.z); 0, as bindless materials hold, is channel 1.
uint surfaceLightChannels() { return surfaceTextureParameters.z == 0u ? 1u : surfaceTextureParameters.z; }
#include "AmbientOcclusion.slang"
#include "DiffuseResponse.slang"
[[vk::binding(5, 1)]]
Sampler2D directionalShadowTexture : register(t5, space1);
[[vk::binding(6, 1)]]
Sampler2D directionalShadowTexture1 : register(t6, space1);
[[vk::binding(7, 1)]]
Sampler2D directionalShadowTexture2 : register(t7, space1);
[[vk::binding(8, 1)]]
Sampler2D directionalShadowTexture3 : register(t8, space1);

#ifdef PLUTO_TERRAIN_LAYERS
#include "TerrainLayers.slang"
#endif

[[vk::binding(14,1)]] Sampler2D graphExtra0 : register(t14,space1);
[[vk::binding(15,1)]] Sampler2D graphExtra1 : register(t15,space1);
[[vk::binding(16,1)]] Sampler2D graphExtra2 : register(t16,space1);
[[vk::binding(17,1)]] Sampler2D graphExtra3 : register(t17,space1);
#ifdef PLUTO_GLASS
[[vk::binding(9, 1)]]
Sampler2D glassSceneColor : register(t9, space1);
[[vk::binding(10, 1)]]
Sampler2D glassSceneDepth : register(t10, space1);
// Immutable opaque HDR image: refraction snapshots can contain earlier panes.
[[vk::binding(19, 1)]] Sampler2D glassReflectionScene : register(t19, space1);
// The transparency pass's parameters, the same for every pane (BasicRenderer TransparencyPassParameters).
[[vk::binding(3, 0)]] cbuffer TransparencyPassParameters : register(b3, space0)
{
    column_major float4x4 glassInverseViewProjection;
    float4 glassReflectionTrace; // intensity, distance, hit thickness, start bias
    float4 glassReflectionOptions; // steps, refinements, edge fade, zero-to-one depth
    float4 fogScatteringLanes; // the fog scattering volume's grid and range (FogScattering.slang); range 0 without one
};
// The fog's integrated scattering volume (FogScattering.slang, BasicRenderer::FogScatteringSlot). OpenGL allows 32
// samplers per stage and this module had used them all; it frees diffuse transmission's (see shadeSurface).
[[vk::binding(43, 0)]] Sampler2D fogScatteringVolume : register(t43, space0);
#include "FogScattering.slang"
// The DDGI volume's light for transparent surfaces (kTranslucencyGlobalIllumination).
#include "DDGIForward.slang"

#endif
// The tangent-space normal in a material normal texel ([-1, 1], not normalised).
float3 decodeMaterialNormal(float4 texel)
{
    if (hasNormalTexture == MaterialNormalXy)
    {
        const float2 xy = texel.xy * 2.0 - 1.0;
        return float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
    }
    return texel.xyz * 2.0 - 1.0;
}
// The texel re-expressed with Z in blue, so shader graphs read every encoding as RGB normals.
float4 encodeMaterialNormalTexel(float4 texel)
{
    return hasNormalTexture == MaterialNormalXy ? float4(decodeMaterialNormal(texel) * 0.5 + 0.5, texel.w) : texel;
}
float2 shaderGraphScreenUV(float3 worldPosition) {
    float4 clip=mul(viewProjection,float4(worldPosition,1));
    float2 uv=(clip.xy/max(abs(clip.w),.000001)+temporalClipOffset.xy)*.5+.5;
    if(glassViewport.z>.5)uv.y=1.0-uv.y;return uv;
}
float4 shaderGraphTexture(int slot, float2 uv)
{
#ifdef PLUTO_GLASS
    if(slot==8)return glassSceneColor.SampleLevel(uv,0.0);
    if(slot==9)return float4(glassSceneDepth.SampleLevel(uv,0.0).r);
#endif
    if(slot==4)return graphExtra0.SampleLevel(uv,0.0);
    if(slot==5)return graphExtra1.SampleLevel(uv,0.0);
    if(slot==6)return graphExtra2.SampleLevel(uv,0.0);
    if(slot==7)return graphExtra3.SampleLevel(uv,0.0);
    if(slot==0) return baseColorTexture.SampleLevel(uv, 0.0);
    if(slot==1) return encodeMaterialNormalTexel(normalTexture.SampleLevel(uv, 0.0));
    if(slot==2) return metallicTexture.SampleLevel(uv, 0.0);
    return roughnessTexture.SampleLevel(uv, 0.0);
}

#ifdef PLUTO_GLASS
// Reject opaque foreground samples with the same reversed-Z depth convention
// as the depth attachment. Every frosted-glass tap also receives this test.
float3 sampleGlassBackground(float2 uv, float2 originalUv, float surfaceDepth)
{
    const float2 margin = glassViewport.xy * 0.5;
    const float2 edge = min(uv, 1.0 - uv);
    const float fade = saturate(min(edge.x, edge.y) * 40.0);
    uv = clamp(lerp(originalUv, uv, fade), margin, 1.0 - margin);
    if (glassSceneDepth.SampleLevel(uv, 0.0).r > surfaceDepth + 0.00001)
        uv = originalUv;
    return glassSceneColor.SampleLevel(uv, 0.0).rgb;
}


// Glass supplies its own receiver position/normal; the opaque SSR G-buffer
// deliberately excludes panes. Trace only the immutable opaque colour/depth.
bool projectGlassReflection(float3 world, out float2 uv, out float depth)
{
    float4 clip = mul(viewProjection, float4(world, 1.0));
    uv = 0.0; depth = 0.0;
    if (clip.w <= 0.000001) return false;
    uv = (clip.xy / clip.w + temporalClipOffset.xy) * 0.5 + 0.5;
    if (glassViewport.z > 0.5) uv.y = 1.0 - uv.y;
    depth = clip.z / clip.w;
    if (glassReflectionOptions.w < 0.5) depth = depth * 0.5 + 0.5;
    return all(uv > glassViewport.xy * 0.5) && all(uv < 1.0 - glassViewport.xy * 0.5)
        && depth > 0.0 && depth <= 1.0;
}
float4 traceGlassReflection(float3 world, float3 normal, float3 viewDirection, float roughness)
{
    if (glassReflectionTrace.x <= 0.0 || roughness >= 1.0) return float4(0.0);
    const float start = max(glassReflectionTrace.w, 0.001);
    const float distance = max(glassReflectionTrace.y, start);
    const float3 origin = world + normal * start;
    const float3 tangent = normalize(cross(abs(normal.z) < 0.999 ? float3(0,0,1) : float3(1,0,0), normal));
    const float3 bitangent = cross(normal, tangent);
    const int samples = roughness > 0.15 ? 4 : 1;
    float3 sum = 0.0; float confidence = 0.0;
    for (int sample = 0; sample < samples; ++sample)
    {
        const float phi = float(sample) * 2.39996323;
        const float radius = samples == 1 ? 0.0 : roughness * roughness * sqrt((float(sample) + 0.5) / samples);
        const float3 halfVector = normalize(normal + radius * (cos(phi) * tangent + sin(phi) * bitangent));
        const float3 ray = reflect(-viewDirection, halfVector);
        if (dot(normal, ray) <= 0.0) continue;
        float previousTravel = 0.0;
        for (int step = 0; step < clamp(int(glassReflectionOptions.x), 8, 128); ++step)
        {
            const float fraction = (float(step) + 1.0) / clamp(glassReflectionOptions.x, 8.0, 128.0);
            const float travel = start + distance * fraction * fraction;
            float2 uv; float rayDepth;
            if (!projectGlassReflection(origin + ray * travel, uv, rayDepth)) break;
            float sceneDepth = glassSceneDepth.SampleLevel(uv, 0.0).r;
            if (sceneDepth > 0.000001 && sceneDepth >= rayDepth)
            {
                float low = previousTravel, high = travel;
                for (int refinement = 0; refinement < clamp(int(glassReflectionOptions.y), 0, 8); ++refinement)
                {
                    const float middle = (low + high) * 0.5;
                    float2 middleUv; float middleDepth;
                    if (!projectGlassReflection(origin + ray * middle, middleUv, middleDepth)) break;
                    const float middleScene = glassSceneDepth.SampleLevel(middleUv, 0.0).r;
                    if (middleScene > 0.000001 && middleScene >= middleDepth)
                    { high = middle; uv = middleUv; sceneDepth = middleScene; }
                    else low = middle;
                }
                float2 ndc = uv * 2.0 - 1.0;
                if (glassViewport.z > 0.5) ndc.y = -ndc.y;
                const float z = glassReflectionOptions.w > 0.5 ? sceneDepth : sceneDepth * 2.0 - 1.0;
                const float4 hit = mul(glassInverseViewProjection, float4(ndc, z, 1.0));
                if (abs(hit.w) > 0.000001 &&
                    length(hit.xyz / hit.w - (origin + ray * high)) <= max(glassReflectionTrace.z, 0.001))
                {
                    const float2 edge = min(uv, 1.0 - uv);
                    const float fade = saturate(min(edge.x, edge.y) / max(glassReflectionOptions.z, 0.000001));
                    sum += glassReflectionScene.SampleLevel(uv, 0.0).rgb * fade;
                    confidence += fade;
                }
                break;
            }
            previousTravel = travel;
        }
    }
    return float4(sum / max(confidence, 0.000001), confidence / float(samples));
}

#endif

static const float PI = 3.14159265359;

#define PLUTO_SKY_QUADRATURE_TEXTURE 1
#include "PhysicalSkyEnvironment.slang"
#include "FogEnvironment.slang"
#include "FogIntegration.slang"

float sampleConventionalShadowCascade(int cascade, float2 uv)
{
    if (cascade == 0) return directionalShadowTexture.Sample(uv).r;
    if (cascade == 1) return directionalShadowTexture1.Sample(uv).r;
    if (cascade == 2) return directionalShadowTexture2.Sample(uv).r;
    return directionalShadowTexture3.Sample(uv).r;
}

float compareShadowCascade(int cascade, float2 uv, float receiverDepth)
{
    if (!all(uv >= 0.0) || !all(uv < 1.0)) return 1.0;
    return receiverDepth <= sampleConventionalShadowCascade(cascade, uv) ? 1.0 : 0.0;
}

float4 gatherConventionalShadowCascade(int cascade, float2 uv)
{
    if (cascade == 0) return directionalShadowTexture.GatherRed(uv);
    if (cascade == 1) return directionalShadowTexture1.GatherRed(uv);
    if (cascade == 2) return directionalShadowTexture2.GatherRed(uv);
    return directionalShadowTexture3.GatherRed(uv);
}

// Contact hardening's tent half-width on a cascade (ShadowPenumbra.slang): blockers from a 3x3 grid of 2x2 gathers
// four texels apart, which spans the widest tent. Texels off the map are not searched.
float cascadePenumbraSupport(int cascade, float2 position, float2 shadowUv, float2 texelSize, float receiverDepth,
                             float2 receiverPlaneGradient, float minimumSupport)
{
    ShadowBlockers blockers = shadowBlockersNone();
    const float2 centre = floor(position);
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const float2 baseTexel = centre + float2(x, y) * 4.0;
            if (any(baseTexel < 0.0) || any((baseTexel + 1.5) * texelSize >= 1.0))
                continue;
            const float4 stored = gatherConventionalShadowCascade(cascade, (baseTexel + 1.0) * texelSize);
            // Gather order: (0,1), (1,1), (1,0), (0,0).
            const float4 tx = baseTexel.x + float4(0.5, 1.5, 1.5, 0.5);
            const float4 ty = baseTexel.y + float4(1.5, 1.5, 0.5, 0.5);
            const float4 receiver = receiverDepth + receiverPlaneGradient.x * (tx * texelSize.x - shadowUv.x)
                                                  + receiverPlaneGradient.y * (ty * texelSize.y - shadowUv.y);
            addShadowBlockers(blockers, stored, receiver, float4(1.0));
        }
    // Map depth is scaled by shadowDepthScale; the cascade's depth range is its world length along the light.
    const float depthToWorld = shadowCascadeMetrics[cascade].y / max(shadowDepthScale, 0.000001);
    return penumbraSupport(penumbraHalfWidth(blockers, receiverDepth, depthToWorld, shadowPenumbra.x),
                           shadowCascadeMetrics[cascade].x, minimumSupport, PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT);
}

// Bilinear visibility of one gathered 2x2 texel block at `uv`.
float compareGatheredShadowTexels(float4 depths, float2 baseTexel, float2 fraction, float2 texelSize,
                                  float2 uv, float receiverDepth, float2 receiverPlaneGradient)
{
    float visibility = 0.0;
    [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            // Gather order: (0,1), (1,1), (1,0), (0,0).
            const int component = y == 0 ? 3 - x : x;
            const float2 sampleUv = (baseTexel + float2(x, y) + 0.5) * texelSize;
            const float2 weight = lerp(1.0 - fraction, fraction, float2(x, y));
            const float depth = receiverDepth + dot(receiverPlaneGradient, sampleUv - uv);
            visibility += weight.x * weight.y * (depth <= depths[component] ? 1.0 : 0.0);
        }
    return visibility;
}

// Interpolate visibility, never depth. Sampling texel centres works with the
// existing point sampler on both backends, without a comparison-sampler ABI.
float compareShadowCascadeBilinear(int cascade, float2 uv, float receiverDepth,
                                  float2 receiverPlaneGradient)
{
    const float2 texelSize = shadowInverseResolutions[cascade].xy;
    const float2 texelPosition = uv / texelSize - 0.5;
    const float2 baseTexel = floor(texelPosition);
    const float2 fraction = frac(texelPosition);
    // Gather only fully resident footprints: the scalar path explicitly treats
    // out-of-map taps as lit, independently of sampler address modes. Snap to
    // the footprint centre to avoid gather selection at texel boundaries.
    if (pointParameters.w != 3.0 && all(baseTexel >= 0.0) &&
        all((baseTexel + 1.5) * texelSize < 1.0))
        return compareGatheredShadowTexels(gatherConventionalShadowCascade(cascade, (baseTexel + 1.0) * texelSize),
                                           baseTexel, fraction, texelSize, uv, receiverDepth, receiverPlaneGradient);
    float visibility = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
        {
            const float2 sampleUv = (baseTexel + float2(x, y) + 0.5) * texelSize;
            const float2 weight = lerp(1.0 - fraction, fraction, float2(x, y));
            visibility += weight.x * weight.y * compareShadowCascade(
                cascade, sampleUv,
                receiverDepth + dot(receiverPlaneGradient, sampleUv - uv));
        }
    return visibility;
}

float2 computeReceiverPlaneDepthGradient(float3 shadowDx, float3 shadowDy)
{
    // shadowCoord.xy is NDC here; the factor of two converts the solved
    // gradient to the [0, 1] texture coordinates used by the PCF offsets.
    // Condition each equation before testing degeneracy. An absolute
    // determinant cutoff drops slope correction as clipmap spans or screen
    // resolution grow, creating level-dependent self-shadow stripes.
    shadowDx /= max(max(abs(shadowDx.x), abs(shadowDx.y)), 1.e-20);
    shadowDy /= max(max(abs(shadowDy.x), abs(shadowDy.y)), 1.e-20);
    const float determinant = shadowDx.x * shadowDy.y - shadowDx.y * shadowDy.x;
    if (abs(determinant) < 0.000001)
        return float2(0.0);
    return 2.0 * float2(
        shadowDy.y * shadowDx.z - shadowDx.y * shadowDy.z,
        shadowDx.x * shadowDy.z - shadowDy.x * shadowDx.z) / determinant;
}

uint pointShadowFace(float3 ray)
{
    float3 axis = abs(ray);
    return axis.x >= axis.y && axis.x >= axis.z ? (ray.x >= 0 ? 0 : 1) :
        (axis.y >= axis.z ? (ray.y >= 0 ? 2 : 3) : (ray.z >= 0 ? 4 : 5));
}
float3 pointShadowRay(uint face, float2 uv)
{
    if (pointParameters.y > 0.5) uv.y = 1.0 - uv.y;
    float2 p = uv * 2.0 - 1.0;
    if (face == 0) return float3(1, -p.y, -p.x);
    if (face == 1) return float3(-1, -p.y, p.x);
    if (face == 2) return float3(p.x, 1, p.y);
    if (face == 3) return float3(p.x, -1, -p.y);
    if (face == 4) return float3(p.x, -p.y, 1);
    return float3(-p.x, -p.y, -1);
}
float2 pointShadowUv(uint face, float3 ray)
{
    float2 p;
    if (face == 0) p = float2(-ray.z, -ray.y) / ray.x;
    else if (face == 1) p = float2(ray.z, -ray.y) / -ray.x;
    else if (face == 2) p = float2(ray.x, ray.z) / ray.y;
    else if (face == 3) p = float2(ray.x, -ray.z) / -ray.y;
    else if (face == 4) p = float2(ray.x, -ray.y) / ray.z;
    else p = float2(-ray.x, -ray.y) / -ray.z;
    float2 uv = p * 0.5 + 0.5;
    if (pointParameters.y > 0.5) uv.y = 1.0 - uv.y;
    return uv;
}
// Receiver-plane depth at one point-shadow texel centre: intersect the texel's
// ray with the receiver plane and project it. Comparing against the plane at
// the actual sampled texel, not the fragment's depth, remains valid across
// perspective cube faces and avoids slope-dependent self-shadowing on side
// faces. Returns false where the plane is edge-on or behind the light (lit).
// The projected depth a shadow face (a perspective from PLUTO_LOCAL_SHADOW_NEAR to `range`, zero-to-one clip depth)
// stores for a point `distance` along its axis.
float localShadowDepth(float distance, float range)
{
    const float nearPlane = PLUTO_LOCAL_SHADOW_NEAR;
    return range / (range - nearPlane) * (1.0 - nearPlane / max(distance, nearPlane));
}
// A local shadow atlas tile (LocalShadowConfig.h): xy its first texel, z a face's size in texels.
float3 localShadowTile(uint code)
{
    const float cell = pointParameters.z * 0.5;
    const uint index = code & (PLUTO_LOCAL_SHADOW_FULL_TILE - 1u);
    return float3(float2(index % PLUTO_LOCAL_SHADOW_GRID_X, index / PLUTO_LOCAL_SHADOW_GRID_X) * cell,
                  code >= PLUTO_LOCAL_SHADOW_FULL_TILE ? 2.0 * cell : cell);
}
float2 localShadowAtlasSize() { return float2(PLUTO_LOCAL_SHADOW_GRID_X, PLUTO_LOCAL_SHADOW_GRID_Y) * pointParameters.z * 0.5; }
// The atlas texel `texel` (fractional, within face `face`'s square) of `tile`, as a texture coordinate.
float2 localShadowAtlasUv(float3 tile, uint face, float2 texel)
{
    return (tile.xy + float2(face * tile.z, 0.0) + texel) / localShadowAtlasSize();
}

bool pointShadowPlaneDepth(float range, uint face, float2 uv, float3 lightPosition, float3 receiverNormal,
                           float planeDistance, float2 depthTransform, out float depth)
{
    depth = 0.0;
    const float3 ray = pointShadowRay(face, uv);
    const float denominator = dot(receiverNormal, ray);
    if (abs(denominator) < 1.e-6 || planeDistance / denominator <= 0) return false;
    // The ray's component along the face axis is 1, so the plane point lies this far along it.
    depth = localShadowDepth(planeDistance / denominator, range) * depthTransform.x + depthTransform.y;
    return true;
}

// One tap of the general filter. Texels past the face edge re-project onto
// the cube face that owns their ray.
float pointShadowReprojectedTap(float3 tile, float range, uint face, float2 texel, float resolution, float3 lightPosition,
                                float3 receiverNormal, float planeDistance, float2 depthTransform)
{
    const float3 tapRay = pointShadowRay(face, texel / resolution);
    const uint tapFace = pointShadowFace(tapRay);
    float2 tapUv = pointShadowUv(tapFace, tapRay);
    tapUv = (clamp(floor(tapUv * resolution), 0.0, resolution - 1.0) + 0.5) / resolution;
    float planeDepth;
    if (!pointShadowPlaneDepth(range, tapFace, tapUv, lightPosition, receiverNormal, planeDistance, depthTransform, planeDepth))
        return 1.0;
    const float depth = pointShadowAtlas.SampleLevel(localShadowAtlasUv(tile, tapFace, tapUv * resolution), 0).r;
    // Only floating-point/raster precision bias remains necessary.
    return planeDepth - 0.000001 <= depth ? 1.0 : 0.0;
}

float evaluatePointShadow(uint code, float4 lightPositionRange, float3 world, float3 receiverNormal, float2 depthTransform)
{
    const float3 lightPosition = lightPositionRange.xyz;
    const float range = lightPositionRange.w;
    float3 ray = world - lightPosition;
    if (dot(ray, ray) < 1.e-12) return 1.0;
    const uint face = pointShadowFace(ray);
    const float3 tile = localShadowTile(code);
    const float resolution = tile.z;
    const float2 center = floor(pointShadowUv(face, ray) * resolution) + 0.5;
    const float planeDistance = dot(receiverNormal, ray);
    // Within one face, the cube projection is a perspective projection from
    // the light, which maps the receiver plane to a plane: its depth is affine
    // in the face's texel coordinates, as is the texel ray. When the whole
    // 3x3 footprint lies inside the face, solve both exactly at the centre
    // texel and one neighbour per axis and evaluate each tap with a
    // multiply-add. The nine atlas reads are then independent and branch-free.
    float depth0, depthX, depthY;
    if (all(center > 1.0) && all(center < resolution - 1.0) &&
        pointShadowPlaneDepth(range, face, center / resolution, lightPosition, receiverNormal, planeDistance, depthTransform, depth0) &&
        pointShadowPlaneDepth(range, face, (center + float2(1.0, 0.0)) / resolution, lightPosition, receiverNormal, planeDistance, depthTransform, depthX) &&
        pointShadowPlaneDepth(range, face, (center + float2(0.0, 1.0)) / resolution, lightPosition, receiverNormal, planeDistance, depthTransform, depthY))
    {
        const float3 centerRay = pointShadowRay(face, center / resolution);
        const float3 denominators = float3(dot(receiverNormal, centerRay),
            dot(receiverNormal, pointShadowRay(face, (center + float2(1.0, 0.0)) / resolution) - centerRay),
            dot(receiverNormal, pointShadowRay(face, (center + float2(0.0, 1.0)) / resolution) - centerRay));
        const float2 depthGradient = float2(depthX - depth0, depthY - depth0);
        float visibility = 0;
        [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                const float depth = pointShadowAtlas.SampleLevel(localShadowAtlasUv(tile, face, center + float2(x, y)), 0).r;
                // The plane can still turn edge-on between the solved texels.
                const float denominator = denominators.x + x * denominators.y + y * denominators.z;
                const bool facing = abs(denominator) >= 1.e-6 && planeDistance / denominator > 0;
                visibility += !facing || depth0 + dot(depthGradient, float2(x, y)) - 0.000001 <= depth ? 1.0 / 9.0 : 0.0;
            }
        return visibility;
    }
    float visibility = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            visibility += pointShadowReprojectedTap(tile, range, face, center + float2(x, y), resolution, lightPosition,
                                                    receiverNormal, planeDistance, depthTransform) / 9.0;
    return visibility;
}

// A spot light's shadow face in the local shadow atlas (spots without a virtual shadow map): a perspective over the outer
// cone from the light along its axis, with the basis BasicRenderer builds (forward, and up the world's y unless the
// spot points nearly along it). 3 x 3 comparisons, the receiver pushed off its surface by about a texel.
float evaluateSpotAtlasShadow(uint light, float3 world, float3 normal, float3 toLight)
{
    const float3 position = localLightRecords[light].positionRange.xyz;
    const float range = localLightRecords[light].positionRange.w;
    const float3 forward = localLightRecords[light].directionSpot.xyz;
    const float3 worldUp = abs(forward.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 side = normalize(cross(forward, worldUp));
    const float3 up = cross(side, forward);
    const float outerCos = clamp(localLightRecords[light].settings.z, 0.01, 0.9999);
    const float tanHalf = sqrt(1.0 - outerCos * outerCos) / outerCos;
    const float3 tile = localShadowTile(uint(localLightRecords[light].settings.x));
    if (dot(normal, toLight) < 0.0) normal = -normal;
    const float along = dot(world - position, forward);
    if (along <= PLUTO_LOCAL_SHADOW_NEAR) return 1.0;
    // A texel spans this much world at the receiver; offset along the normal by that, more at grazing angles.
    const float texelWorld = 2.0 * along * tanHalf / tile.z;
    const float slope = 1.0 - saturate(dot(normal, toLight));
    const float3 receiver = world + normal * texelWorld * (1.0 + 2.0 * slope);
    const float3 offset = receiver - position;
    const float distance = max(dot(offset, forward), PLUTO_LOCAL_SHADOW_NEAR);
    float2 uv = float2(dot(offset, side), dot(offset, up)) / (distance * tanHalf) * 0.5 + 0.5;
    if (pointParameters.y > 0.5) uv.y = 1.0 - uv.y;
    if (any(uv <= 0.0) || any(uv >= 1.0)) return 1.0;
    const float depth = localShadowDepth(distance, range) - 0.00001;
    const float2 center = floor(uv * tile.z) + 0.5;
    float visibility = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const float2 texel = clamp(center + float2(x, y), 0.5, tile.z - 0.5);
            visibility += depth <= pointShadowAtlas.SampleLevel(localShadowAtlasUv(tile, 0, texel), 0).r ? 1.0 / 9.0 : 0.0;
        }
    return visibility;
}

float evaluateSpotVirtualShadow(uint level, float3 world, float3 normal, float3 lightDirection,
                               float3 worldDx, float3 worldDy)
{
    // Bias in world space before projection; perspective depth is nonlinear.
    if (dot(normal, lightDirection) < 0) normal = -normal;
    float4 clip = mul(vsm.matrices[level], float4(world, 1));
    float3 receiver = world + normal * max(0.00001, clip.w * 0.0001);
    float3 coordinate = virtualCoordinate(vsm, level, receiver);
    if (clip.w <= 0 || any(coordinate.xy <= 0) || any(coordinate.xy >= 1) || coordinate.z < 0 || coordinate.z > 1) return 1;
    // A planar receiver has linear projected depth, including perspective
    // spot projections. Apply the quotient rule before solving its UV slope.
    float4 receiverClip = mul(vsm.matrices[level], float4(receiver, 1));
    float4 clipDx = mul(vsm.matrices[level], float4(worldDx, 0));
    float4 clipDy = mul(vsm.matrices[level], float4(worldDy, 0));
    float3 ndc = receiverClip.xyz / receiverClip.w;
    float2 gradient = computeReceiverPlaneDepthGradient(
        (clipDx.xyz - ndc * clipDx.w) / receiverClip.w,
        (clipDy.xyz - ndc * clipDy.w) / receiverClip.w);
    float visibility;
    for (uint attempt = 0; attempt < 2; ++attempt)
    {
        uint sampleLevel = level + attempt * PLUTO_VSM_SPOT_COUNT;
        float support = 1.0 + clamp(vsm.settings.x, 0.0, 4.0) *
            float(virtualResolution(vsm, sampleLevel)) / virtualResolution(vsm, level);
        if (filterVirtualShadow(vsm, virtualShadowAtlas, virtualShadowTable, sampleLevel,
                                coordinate, gradient, 0.000001, support, visibility)) return visibility;
    }
    return 1.0;
}
// Contact-hardening directional shadows (ShadowPenumbra.slang): the light has a size and the pipeline keeps the search.
bool contactHardeningActive()
{
    return kSurfaceContactHardening && shadowPenumbra.x > 0.0;
}

float evaluateVirtualShadowLevels(float3 world, float3 normal, float3 worldDx, float3 worldDy,
                                  float slope, int firstLevel, int endLevel,
                                  out float rawVisibility, out float normalizedLevel)
{
    rawVisibility = 1.0; normalizedLevel = 0.0;
    // Contact hardening (ShadowPenumbra.slang). A penumbra reaches as far outside the shadow as the light's projected
    // size, so blockers are searched for receiverFilter.y levels coarser than the first resident one (texels twice
    // as wide each, so the widest tent covers four times the area; marking requests those levels and reserves the
    // tent around receivers, receiverFilter.x). The blockers give the penumbra's world half-width, and the finest
    // level from the first resident one whose tent holds it filters; wider penumbrae clamp to the search level.
    const bool hardening = contactHardeningActive();
    float penumbraWorld = -1.0;
    int residentLevel = -1;
    for (int level = firstLevel; level < endLevel; ++level)
    {
        const bool searching = hardening && penumbraWorld < 0.0;
        // Softness is defined at the requested resolution. A coarse fallback
        // must not multiply the world-space penumbra by its larger texel size.
        const float softSupport = 1.0 + clamp(vsm.settings.x, 0.0, 4.0) *
            min(1.0, vsm.metrics[firstLevel].x / vsm.metrics[level].x);
        const float searchSupport = searching ? max(softSupport, PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT)
            : hardening ? penumbraSupport(penumbraWorld, vsm.metrics[level].x, softSupport, PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT)
            : softSupport;
        float3 receiver = world + normal * vsm.metrics[level].x * lerp(0.08, 0.60, slope);
        float3 coordinate = virtualCoordinate(vsm, level, receiver);
        // Hoisted: each call re-derives the level's grid, and the loop body is inlined at every call site.
        const float resolution = float(virtualResolution(vsm, level));
        float2 position = coordinate.xy * resolution - 0.5;
        int2 first = int2(floor(position - searchSupport)) + 1;
        int2 last = int2(ceil(position + searchSupport)) - 1;
        if (any(first < 0) || any(float2(last) >= resolution) || coordinate.z < 0 || coordinate.z > 1) continue;
        int2 lowPage = first / PLUTO_VSM_PAGE_SIZE, highPage = last / PLUTO_VSM_PAGE_SIZE;
        // Decode each resident page once into an integer virtual-to-atlas
        // offset. The tent spans at most two pages per axis (support <= 5).
        // Every access below uses a constant index once the corner loops unroll, so the offsets stay in registers;
        // a dynamically indexed array lives in scratch memory, which every shadowed fragment would write and read.
        int2 atlasOffsets[4];
        bool complete = true;
        [ForceUnroll] for (int corner = 0; corner < 4; ++corner)
        {
            // Most filter footprints stay in one physical page. Reuse the
            // mapping along axes that do not cross a page boundary.
            if ((corner & 1) != 0 && lowPage.x == highPage.x)
            {
                atlasOffsets[corner] = atlasOffsets[corner - 1];
                continue;
            }
            if ((corner & 2) != 0 && lowPage.y == highPage.y)
            {
                atlasOffsets[corner] = atlasOffsets[corner - 2];
                continue;
            }
            int2 page = int2((corner & 1) != 0 ? highPage.x : lowPage.x, (corner & 2) != 0 ? highPage.y : lowPage.y);
            float2 at = (float2(page + int2(0, level * PLUTO_VSM_GRID)) + 0.5) /
                        float2(PLUTO_VSM_GRID, PLUTO_VSM_GRID * PLUTO_VSM_LEVELS);
            const uint mapping = uint(virtualShadowTable.SampleLevel(at, 0).r);
            complete = complete && mapping != 0;
            // Missing mappings are never sampled; avoid unsigned underflow
            // while preparing their unused offsets.
            const uint slot = max(mapping, 1u) - 1;
            atlasOffsets[corner] = (int2(slot % vsm.pool.y,
                slot / vsm.pool.y) - page) * PLUTO_VSM_PAGE_SIZE;
        }
        // Try a resident coarser clipmap when the requested filter footprint
        // is unavailable. The VSM path never samples conventional cascades.
        if (!complete) continue;
        if (searching && residentLevel < 0)
        {
            residentLevel = level;
            const int searchLevel = min(level + int(vsm.receiverFilter.y), endLevel - 1);
            if (searchLevel > level)
            {
                level = searchLevel - 1;
                continue;
            }
        }
        float3 dx = mul(vsm.matrices[level], float4(worldDx, 0)).xyz;
        float3 dy = mul(vsm.matrices[level], float4(worldDy, 0)).xyz;
        float2 gradient = computeReceiverPlaneDepthGradient(dx, dy);
        float depth = coordinate.z - max(0.0000005, vsm.metrics[level].x * lerp(0.25, 1.0, slope) / vsm.metrics[level].y);
        float visibility = 0, weightSum = 0;
        const int2 nearestTexel = int2(floor(position + 0.5));
        // A resident contiguous footprint needs one raw gather per 2x2 block.
        // Page crossings and diagnostic reference mode retain scalar addressing.
        const int pageBoundaryX = (lowPage.x + 1) * PLUTO_VSM_PAGE_SIZE;
        const int pageBoundaryY = (lowPage.y + 1) * PLUTO_VSM_PAGE_SIZE;
        float support = searchSupport;
        if (searching)
        {
            // Every fourth texel pair per axis of the search footprint, page by page (as the tent below). Reference
            // mode searches the same way, so it checks the tent alone.
            ShadowBlockers blockers = shadowBlockersNone();
            // A rolled loop: the search runs once per receiver, so one copy of it is enough. Selecting the page offset
            // keeps the offsets in registers, as constant indices do.
            [loop] for (int corner = 0; corner < 4; ++corner)
            {
                const bool right = (corner & 1) != 0, top = (corner & 2) != 0;
                if ((right && lowPage.x == highPage.x) || (top && lowPage.y == highPage.y)) continue;
                const int2 cornerFirst = int2(right ? pageBoundaryX : first.x, top ? pageBoundaryY : first.y);
                const int2 cornerLast = int2(right || lowPage.x == highPage.x ? last.x : pageBoundaryX - 1,
                                             top || lowPage.y == highPage.y ? last.y : pageBoundaryY - 1);
                const int2 offset = top ? (right ? atlasOffsets[3] : atlasOffsets[2]) : (right ? atlasOffsets[1] : atlasOffsets[0]);
                searchResidentVirtualBlockers(virtualShadowAtlas, vsm.pool.z, resolution,
                    offset, cornerFirst, cornerLast, coordinate.xy, gradient, depth, 4, blockers);
            }
            penumbraWorld = penumbraHalfWidth(blockers, depth, vsm.metrics[level].y, shadowPenumbra.x);
            int penumbraLevel = level;
            for (int finer = level - 1; finer >= residentLevel; --finer)
                if (penumbraTexels(penumbraWorld, vsm.metrics[finer].x) <= PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT)
                    penumbraLevel = finer;
            // Filter on the finer level; one that is not resident falls back towards this one.
            if (penumbraLevel < level)
            {
                level = penumbraLevel - 1;
                continue;
            }
            support = penumbraSupport(penumbraWorld, vsm.metrics[level].x, softSupport, PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT);
            first = int2(floor(position - support)) + 1;
            last = int2(ceil(position + support)) - 1;
        }
        normalizedLevel = float(level) / virtualRootLevel(vsm);
        if (pointParameters.w != 3.0)
        {
            // The footprint is the union of up to four single-page rectangles
            // (one unless it crosses a page edge). Gather each with its page's
            // offset; weights and comparisons match the per-texel loop below.
            // One path for every pixel keeps waves free of page-edge divergence.
            [ForceUnroll] for (int corner = 0; corner < 4; ++corner)
            {
                const bool right = (corner & 1) != 0, top = (corner & 2) != 0;
                if ((right && lowPage.x == highPage.x) || (top && lowPage.y == highPage.y)) continue;
                // Pages come from the search footprint; the tent's own may be narrower and leave a page empty.
                const int2 cornerFirst = int2(right ? max(first.x, pageBoundaryX) : first.x,
                                              top ? max(first.y, pageBoundaryY) : first.y);
                const int2 cornerLast = int2(right || lowPage.x == highPage.x ? last.x : min(last.x, pageBoundaryX - 1),
                                             top || lowPage.y == highPage.y ? last.y : min(last.y, pageBoundaryY - 1));
                accumulateResidentVirtualTent(virtualShadowAtlas, vsm.pool.z, resolution,
                    atlasOffsets[corner], cornerFirst, cornerLast, position, coordinate.xy, gradient, depth,
                    support, nearestTexel, visibility, weightSum, rawVisibility);
            }
            return visibility / max(weightSum, 0.000001);
        }
        // Reference mode visits every tent texel with a scalar read. At most four page-table fetches
        // resolve the entire footprint; depth is sampled at texel centres.
        for (int y = first.y; y <= last.y; ++y)
        {
            const bool upper = y >= pageBoundaryY;
            const int2 leftOffset = upper ? atlasOffsets[2] : atlasOffsets[0];
            const int2 rightOffset = upper ? atlasOffsets[3] : atlasOffsets[1];
            const float tentY = max(support - abs(float(y) - position.y), 0.0);
            for (int x = first.x; x <= last.x; ++x)
            {
                const int2 texel = int2(x, y);
                const int2 offset = x >= pageBoundaryX ? rightOffset : leftOffset;
                // Integer addressing preserves the original texel centres,
                // including filters crossing unrelated physical atlas pages.
                float2 atlas = (float2(texel + offset) + 0.5) / vsm.pool.z;
                float2 tapUv = (float2(texel) + 0.5) / resolution;
                float comparison = depth + dot(gradient, tapUv - coordinate.xy) <= virtualShadowAtlas.SampleLevel(atlas, 0).r ? 1.0 : 0.0;
                float weight = max(support - abs(float(x) - position.x), 0.0) * tentY;
                visibility += comparison * weight; weightSum += weight;
                if (all(texel == nearestTexel)) rawVisibility = comparison;
            }
        }
        normalizedLevel = float(level) / virtualRootLevel(vsm);
        return visibility / max(weightSum, 0.000001);
    }
    return -1.0;
}


float evaluateVirtualShadow(float3 world, float3 normal, float3 worldDx, float3 worldDy,
                            float slope, float2 pixel, out float rawVisibility, out float normalizedLevel)
{
    rawVisibility = 1.0; normalizedLevel = 0.0;
    const float footprint = virtualReceiverFootprint(vsm, world);
    const int firstLevel = selectVirtualLevel(vsm, world, footprint);
    if (firstLevel < 0) return -1.0;
    // Residency fallback already returns a coherent coarse footprint. Blend
    // only the requested level with its immediate neighbour, never with an
    // arbitrarily distant fallback or missing (unshadowed) page.
    const float blend = virtualLevelBlend(vsm, firstLevel, world, footprint);
    // Under temporal accumulation, pick one level per pixel with a per-frame
    // dither instead; the resolve reproduces the blend with one evaluation.
    // Both choices share one call site so a wave never runs the filter twice.
    const bool dithered = temporalClipOffset.z > 0.5;
    const int ditheredLevel = dithered && blend > interleavedGradientNoise(pixel, temporalClipOffset.w)
        ? firstLevel + 1 : firstLevel;
    const int rootEnd = int(virtualRootLevel(vsm)) + 1;
    // At most two filter evaluations: the chosen level, then either the requested level (a dithered neighbour that
    // was not resident falls back to it, as the blend does) or the blend's next level. They share one call site in a
    // real loop: the filter is this shader's largest function and every call site is a whole inlined copy of it.
    // (ShaderCodeSize.slang: the directional shadow mask unrolls it, which is faster there.)
    float visibility = -1.0;
    int fromLevel = ditheredLevel, endLevel = rootEnd;
    PLUTO_LARGE_LOOP for (int pass = 0; pass < 2; ++pass)
    {
        float passRaw, passLevel;
        const float passVisibility = evaluateVirtualShadowLevels(world, normal, worldDx, worldDy,
            slope, fromLevel, endLevel, passRaw, passLevel);
        const bool fallback = ditheredLevel != firstLevel;
        if (pass == 0 || fallback)
        {
            visibility = passVisibility;
            rawVisibility = passRaw;
            normalizedLevel = passLevel;
        }
        if (pass == 1)
        {
            if (!fallback && passVisibility >= 0.0)
            {
                rawVisibility = lerp(rawVisibility, passRaw, blend);
                normalizedLevel = lerp(normalizedLevel, passLevel, blend);
                visibility = lerp(visibility, passVisibility, blend);
            }
            break;
        }
        if (fallback)
        {
            if (normalizedLevel == float(ditheredLevel) / virtualRootLevel(vsm)) break;
            fromLevel = firstLevel;
            continue;
        }
        if (dithered || visibility < 0.0 || blend <= 0.0 ||
            normalizedLevel != float(firstLevel) / virtualRootLevel(vsm)) break;
        fromLevel = firstLevel + 1;
        endLevel = firstLevel + 2;
    }
    return visibility;
}

// Bilinear taps per axis that can carry tent weight: a tent of half-width
// `support` covers at most ceil(2 * support) texels, paired into one tap each.
int shadowTentTapCount(float support)
{
    return (int(ceil(2.0 * support)) + 1) / 2;
}

// Taps per axis of the unrolled resident filter: softness up to 2 (the
// default is 1.5). A fixed count measured faster than specialising per count.
static const int ResidentShadowTentTaps = 3;

// The separable tent of evaluateShadowCascade over a footprint whose every
// bilinear tap is resident in `shadowMap`. The fixed tap count unrolls the
// loop, so each tap is one independent gather without per-tap cascade or
// edge branches. Taps past the tent add zero weight.
float filterResidentShadowTent(Sampler2D shadowMap, float2 firstTexel, float2 position, float support,
                               float2 texelSize, float2 shadowUv, float receiverDepth, float2 receiverPlaneGradient)
{
    float visibility = 0.0;
    float totalWeight = 0.0;
    [unroll] for (int y = 0; y < ResidentShadowTentTaps; ++y)
    {
        const float row = firstTexel.y + float(y * 2);
        const float2 wy = max(support - abs(float2(row, row + 1.0) - position.y), 0.0);
        const float weightY = wy.x + wy.y;
        [unroll] for (int x = 0; x < ResidentShadowTentTaps; ++x)
        {
            const float column = firstTexel.x + float(x * 2);
            const float2 wx = max(support - abs(float2(column, column + 1.0) - position.x), 0.0);
            const float weightX = wx.x + wx.y;
            const float2 offset = float2(weightX > 0.0 ? wx.y / weightX : 0.0, weightY > 0.0 ? wy.y / weightY : 0.0);
            const float2 sampleUv = (float2(column, row) + offset + 0.5) * texelSize;
            const float2 texelPosition = sampleUv / texelSize - 0.5;
            const float2 baseTexel = floor(texelPosition);
            const float weight = weightX * weightY;
            visibility += weight * compareGatheredShadowTexels(shadowMap.GatherRed((baseTexel + 1.0) * texelSize),
                baseTexel, frac(texelPosition), texelSize, sampleUv,
                receiverDepth + dot(receiverPlaneGradient, sampleUv - shadowUv), receiverPlaneGradient);
            totalWeight += weight;
        }
    }
    return visibility / max(totalWeight, 0.000001);
}

float filterResidentShadowCascade(int cascade, float2 firstTexel, float2 position, float support,
                                  float2 texelSize, float2 shadowUv, float receiverDepth, float2 receiverPlaneGradient)
{
    if (cascade == 0)
        return filterResidentShadowTent(directionalShadowTexture, firstTexel, position, support,
                                        texelSize, shadowUv, receiverDepth, receiverPlaneGradient);
    if (cascade == 1)
        return filterResidentShadowTent(directionalShadowTexture1, firstTexel, position, support,
                                        texelSize, shadowUv, receiverDepth, receiverPlaneGradient);
    if (cascade == 2)
        return filterResidentShadowTent(directionalShadowTexture2, firstTexel, position, support,
                                        texelSize, shadowUv, receiverDepth, receiverPlaneGradient);
    return filterResidentShadowTent(directionalShadowTexture3, firstTexel, position, support,
                                    texelSize, shadowUv, receiverDepth, receiverPlaneGradient);
}

float evaluateShadowCascade(int cascade, float3 worldPosition, float3 worldDx, float3 worldDy, float depthBias)
{
    const float4 lightClip = mul(shadowMatrices[cascade], float4(worldPosition, 1.0));
    const float3 shadowCoord = lightClip.xyz / lightClip.w;
    const float4 lightClipDx = mul(shadowMatrices[cascade], float4(worldDx, 0.0));
    const float4 lightClipDy = mul(shadowMatrices[cascade], float4(worldDy, 0.0));
    // Transform the unconditional world-space derivatives with this
    // cascade's matrix. Taking ddx/ddy after dynamic cascade selection makes
    // neighboring lanes at a split subtract coordinates from two unrelated
    // projections, producing a one-pixel shadow seam.
    const float3 shadowDx = (lightClip.xyz + lightClipDx.xyz) /
                            (lightClip.w + lightClipDx.w) - shadowCoord;
    const float3 shadowDy = (lightClip.xyz + lightClipDy.xyz) /
                            (lightClip.w + lightClipDy.w) - shadowCoord;
    float2 shadowUv = shadowCoord.xy * 0.5 + 0.5;
    if (shadowFlipY != 0)
        shadowUv.y = 1.0 - shadowUv.y;
    if (!all(shadowUv >= 0.0) || !all(shadowUv <= 1.0) || shadowCoord.z < 0.0 || shadowCoord.z > 1.0)
        return 1.0;
    const float2 texelSize = shadowInverseResolutions[cascade].xy;
    // Softness controls shadow-map filtering. Screen-space blur settings must
    // not spread a sparse PCF grid apart and introduce plateaus in coverage.
    const float softSupport = clamp(shadowCascadeParameters.z, 0.0, 4.0) + 1.0;
    const float2 position = shadowUv / texelSize - 0.5;
    const float receiverDepth = shadowCoord.z * shadowDepthScale + shadowDepthBias - depthBias;
    float2 receiverPlaneGradient = computeReceiverPlaneDepthGradient(shadowDx, shadowDy) * shadowDepthScale;
    if (shadowFlipY != 0)
        receiverPlaneGradient.y = -receiverPlaneGradient.y;
    const float support = contactHardeningActive()
        ? cascadePenumbraSupport(cascade, position, shadowUv, texelSize, receiverDepth, receiverPlaneGradient, softSupport)
        : softSupport;
    const float2 firstTexel = floor(position - support) + 1.0;
    // Away from the map edges every tap gathers from one map. Hard shadows
    // (one tap) and wider tents keep the general loop. Keep one texel of
    // margin so rounding in a tap's texel address cannot reach the edge.
    const int taps = shadowTentTapCount(support);
    if (taps > 1 && taps <= ResidentShadowTentTaps && pointParameters.w != 3.0 && all(firstTexel >= 1.0) &&
        all((firstTexel + 2.0 * ResidentShadowTentTaps + 1.5) * texelSize < 1.0))
        return filterResidentShadowCascade(cascade, firstTexel, position, support, texelSize, shadowUv,
                                           receiverDepth, receiverPlaneGradient);
    float visibility = 0.0;
    float totalWeight = 0.0;
    // Integrate a separable tent over consecutive texels. Pair adjacent weights
    // into a bilinear comparison, retaining every texel in the footprint.
    // Default softness needs at most 3x3 bilinear taps (36 depth reads).
    for (int y = 0; y < 5; ++y)
    {
        const float row = firstTexel.y + float(y * 2);
        const float2 wy = max(support - abs(float2(row, row + 1.0) - position.y), 0.0);
        const float weightY = wy.x + wy.y;
        if (weightY <= 0.0) break;
        for (int x = 0; x < 5; ++x)
        {
            const float column = firstTexel.x + float(x * 2);
            const float2 wx = max(support - abs(float2(column, column + 1.0) - position.x), 0.0);
            const float weightX = wx.x + wx.y;
            if (weightX <= 0.0) break;
            const float2 sampleUv = (float2(column + wx.y / weightX, row + wy.y / weightY) + 0.5) * texelSize;
            const float weight = weightX * weightY;
            visibility += weight * compareShadowCascadeBilinear(
                cascade, sampleUv, receiverDepth + dot(receiverPlaneGradient, sampleUv - shadowUv),
                receiverPlaneGradient);
            totalWeight += weight;
        }
    }
    return visibility / max(totalWeight, 0.000001);
}

float evaluateShadowCascadeTap(int cascade, float3 worldPosition, float depthBias, bool fadeFogCoverage = false)
{
    const float4 lightClip = mul(shadowMatrices[cascade], float4(worldPosition, 1.0));
    const float3 shadowCoord = lightClip.xyz / lightClip.w;
    float2 shadowUv = shadowCoord.xy * 0.5 + 0.5;
    if (shadowFlipY != 0)
        shadowUv.y = 1.0 - shadowUv.y;
    if (!all(shadowUv >= 0.0) || !all(shadowUv <= 1.0) || shadowCoord.z < 0.0 || shadowCoord.z > 1.0)
        return 1.0;
    const float visibility = compareShadowCascade(cascade, shadowUv,
                                shadowCoord.z * shadowDepthScale + shadowDepthBias - depthBias);
    const float edge = min(min(min(shadowUv.x, 1.0 - shadowUv.x),
                              min(shadowUv.y, 1.0 - shadowUv.y)),
                              min(shadowCoord.z, 1.0 - shadowCoord.z));
    return fadeFogCoverage ? lerp(1.0, visibility, smoothstep(0.0, 0.05, edge)) : visibility;
}

#include "SurfaceBrdf.slang"
#include "SurfaceWetness.slang"
#include "SurfaceLayers.slang"
#include "LtcAreaLights.slang"

#ifdef PLUTO_GLASS
// Fog volumes and local light glow between the camera and the pane (FogMedia.slang): the frame's local lights under
// this shader's names, the media block at the glass pipeline's slot. Within the fog's scattering volume glass reads
// them from it; beyond it, or over the whole camera-to-pane ray without one, it takes them analytically, as particles
// do (unshadowed, without noise): the shader is compiled into many glass pipelines, so it keeps the per-point
// evaluation, and its shadow lookups, out.
#define FOG_MEDIA_LIGHT_POSITION_RANGE pointPositionRange
#define FOG_MEDIA_LIGHT_COLOR_INTENSITY pointColorIntensity
#define FOG_MEDIA_LIGHT_SETTINGS pointSettings
#define FOG_MEDIA_LIGHT_DIRECTION_SPOT pointDirectionSpot
#define PLUTO_FOG_MEDIA_BINDING PLUTO_FOG_MEDIA_GLASS_SLOT
#include "FogMedia.slang"

// The height fog along the ray from the camera to a pane: its medium and lighting from the frame's fog (glassFog, lanes
// as VolumetricFog.slang's).
struct GlassFogRay
{
    float3 direction;
    float distance;
    float3 sunDirection;
    FogMedium medium;
    FogLighting lighting;
    float3 albedo;
    float anisotropy;
};

GlassFogRay glassFogRay(float3 worldPosition)
{
    GlassFogRay ray;
    const float3 offset = worldPosition - cameraPositionAmbient.xyz;
    ray.distance = length(offset);
    ray.direction = offset / max(ray.distance, 0.0001);
    ray.sunDirection = normalize(-directionalDirectionIntensity.xyz);
    ray.anisotropy = clamp(glassFog[2].x, -0.85, 0.85);
    const float g = ray.anisotropy;
    const float cosine = dot(ray.direction, ray.sunDirection);
    const float phase = (1.0 - g * g) / (4.0 * PI * pow(max(1.0 + g * g - 2.0 * g * cosine, 0.0001), 1.5));
    ray.albedo = max(glassFog[0].rgb, 0.0) * max(glassFog[1].w, 0.0);
    ray.medium = makeFogMedium(max(glassFog[0].w, 0.0), glassFog[1].x, glassFog[1].y);
    ray.lighting.ambientAlbedo = ray.albedo * max(glassFog[2].y, 0.0);
    ray.lighting.environment = fogEnvironmentLighting(cameraPositionAmbient.w);
    ray.lighting.sunRadiance = ray.albedo * max(glassFog[2].z, 0.0) * max(directionalColor.rgb, 0.0) *
        max(directionalDirectionIntensity.w, 0.0) * phase;
    return ray;
}

// The fog composed along the ray so far: the light scattered toward the camera, the transmittance, and the
// opacity-weighted scattering distance that places the fog within the horizon haze.
struct GlassFogAccumulator
{
    float3 radiance;
    float transmittance;
    float scatterDistance;
    float scatterWeight;
};

GlassFogAccumulator makeGlassFogAccumulator()
{
    GlassFogAccumulator fog;
    fog.radiance = 0.0;
    fog.transmittance = 1.0;
    fog.scatterDistance = 0.0;
    fog.scatterWeight = 0.0;
    return fog;
}

// Adds the height fog from `start` to the pane analytically, with optical depth `depth`, lit at its scattering
// midpoint and unshadowed (the march's tail beyond its detail).
void addGlassFogTail(GlassFogRay ray, float start, float depth, inout GlassFogAccumulator fog)
{
    const float tailTransmittance = exp(-depth);
    if (tailTransmittance < 1.0)
    {
        const float tailHeight = cameraPositionAmbient.y + ray.direction.y * start;
        const float tailMidpoint = heightFogScatteringMidpoint(ray.medium.density, ray.medium.falloff,
            ray.medium.heightOffset, tailHeight, ray.direction.y, depth, max(ray.distance - start, 0.0));
        const float weight = fog.transmittance * (1.0 - tailTransmittance);
        fog.radiance += weight * fogPointRadiance(ray.lighting, ray.medium, cloudOcclusion,
            cameraPositionAmbient.xyz + ray.direction * (start + tailMidpoint), ray.sunDirection, 1.0);
        fog.scatterDistance += weight * (start + tailMidpoint);
        fog.scatterWeight += weight;
    }
    fog.transmittance *= tailTransmittance;
}

// Fog volumes and light glow (FogMedia.slang) from `start` to the pane, analytically: unshadowed and without noise.
void addGlassFogMedia(GlassFogRay ray, float start, inout GlassFogAccumulator fog)
{
    const float3 origin = cameraPositionAmbient.xyz;
    const FogIncident incident = fogIncident(ray.lighting.environment, ray.medium, cloudOcclusion,
                                             origin + ray.direction * (0.5 * (start + ray.distance)), ray.sunDirection,
                                             1.0);
    FogMediaIncident mediaIncident;
    mediaIncident.ambient = max(glassFog[2].y, 0.0) * incident.sky;
    mediaIncident.sun = max(glassFog[2].z, 0.0) * max(directionalColor.rgb, 0.0) *
                        max(directionalDirectionIntensity.w, 0.0) * incident.sun;
    mediaIncident.sunDirection = ray.sunDirection;
    const float4 volumes = fogSegmentVolumes(origin, ray.direction, start, ray.distance, mediaIncident, true);
    fog.radiance += fog.transmittance * (volumes.rgb + fogSegmentLightGlow(origin, ray.direction, start, ray.distance,
                                                                           ray.medium, ray.albedo, ray.anisotropy));
    fog.transmittance *= volumes.a;
}

// Max Opacity and the horizon haze over the composed fog, as VolumetricFog.slang applies them.
float4 finishGlassFog(GlassFogRay ray, GlassFogAccumulator accumulated)
{
    const float opacityScale = saturate(glassFog[2].w);
    float4 fog = float4(accumulated.radiance * opacityScale, 1.0 - opacityScale * (1.0 - accumulated.transmittance));
    if (glassFog[3].y > 0.0)
    {
        const float3 hazeLighting = horizonHazeLighting(ray.direction, cameraPositionAmbient.w,
            directionalColor.rgb * max(directionalDirectionIntensity.w, 0.0),
            hazeCloudLighting(cloudOcclusion, cameraPositionAmbient.xyz, ray.medium.heightOffset));
        fog = composeHorizonHaze(fog, accumulated.scatterWeight > 0.0
                                          ? accumulated.scatterDistance / accumulated.scatterWeight : 0.0,
                                 cameraPositionAmbient.y, ray.medium.heightOffset, ray.direction.y, ray.distance,
                                 false, glassFog[3], hazeLighting, glassFog[0].rgb);
    }
    return fog;
}

// The fog's scattering volume (FogScattering.slang) up to the pane, or its range, then what lies beyond it: the
// height fog's tail and the fog media past the volume, as the froxel march composes them. The volume already holds the
// media within its range, with the clearing of Multiply volumes. `uv`: the pixel's texture coordinate in the view.
float4 readGlassFog(GlassFogRay ray, float2 uv)
{
    const FogScatteringSample near = sampleFogScattering(fogScatteringVolume, fogScatteringLayout(fogScatteringLanes),
                                                         uv, ray.distance);
    GlassFogAccumulator fog = makeGlassFogAccumulator();
    fog.radiance = near.radiance;
    fog.transmittance = exp(-near.opticalDepth);
    // The volume keeps no scattering distance. Its light lies within its span, which the distant haze hardly
    // resolves, so place it at the span's middle.
    fog.scatterWeight = 1.0 - fog.transmittance;
    fog.scatterDistance = fog.scatterWeight * 0.5 * near.distance;
    if (ray.distance - near.distance > 0.001)
    {
        float tailDepth = heightFogOpticalDepth(ray.medium.density, ray.medium.falloff, ray.medium.heightOffset,
            cameraPositionAmbient.y + ray.direction.y * near.distance, ray.direction.y, ray.distance - near.distance);
        if (fogMediaBeyond(near.distance))
        {
            tailDepth = max(tailDepth - fogSegmentClearing(cameraPositionAmbient.xyz, ray.direction, near.distance,
                                                           ray.distance, ray.medium), 0.0);
            addGlassFogMedia(ray, near.distance, fog);
        }
        addGlassFogTail(ray, near.distance, tailDepth, fog);
    }
    return finishGlassFog(ray, fog);
}

// Without a scattering volume (froxels off, or a second fog or camera in the frame): march the height fog per pixel,
// shadowing each step, then add the analytic tail and the fog media over the whole ray.
float4 marchGlassFog(GlassFogRay ray)
{
    const bool media = fogMediaActive();
    const int steps = clamp((int)glassFog[3].x, 1, 64);
    float detailDistance = max(glassFog[1].z, 0.001);
    if (shadowsEnabled != 0 && shadowCascadeParameters.w <= 0.5)
    {
        const int count = clamp((int)shadowCascadeParameters.x, 1, 4);
        const float viewScale = max(-mul((float3x3)view, ray.direction).z, 0.0001);
        detailDistance = min(detailDistance, max(shadowCascadeSplits[count - 1], 0.001) / viewScale);
    }
    const float marchDistance = min(ray.distance, detailDistance);
    const float stepLength = marchDistance / steps;
    const FogMedium medium = ray.medium;
    // Multiply volumes clear their share of the height fog along the ray, spread evenly over it.
    float heightFogScale = 1.0;
    if (media)
    {
        const float total = heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset,
                                                  cameraPositionAmbient.y, ray.direction.y, ray.distance);
        if (total > 1e-6)
            heightFogScale = saturate(1.0 - fogSegmentClearing(cameraPositionAmbient.xyz, ray.direction, 0.0,
                                                               ray.distance, medium) / total);
    }
    GlassFogAccumulator fog = makeGlassFogAccumulator();
    for (int i = 0; i < steps; ++i)
    {
        const float sampleDistance = (i + 0.5) * stepLength;
        const float3 position = cameraPositionAmbient.xyz + ray.direction * sampleDistance;
        const float opticalDepth = heightFogScale * heightFogOpticalDepth(medium.density, medium.falloff,
            medium.heightOffset, cameraPositionAmbient.y + ray.direction.y * (i * stepLength), ray.direction.y,
            stepLength);
        float visibility = 1.0;
        if (shadowsEnabled != 0 && any(ray.lighting.sunRadiance > 0.0))
        {
            if (shadowCascadeParameters.w > 0.5)
                visibility = virtualShadowFogVisibility(vsm, virtualShadowAtlas, virtualShadowTable, position);
            else
            {
                const float depth = -mul(view, float4(position, 1)).z;
                const int count = clamp((int)shadowCascadeParameters.x, 1, 4);
                int cascade = 0;
                while (cascade + 1 < count && depth > shadowCascadeSplits[cascade]) ++cascade;
                visibility = depth >= shadowCascadeSplits[count - 1]
                    ? 1.0 : evaluateShadowCascadeTap(cascade, position, 0.0015, true);
                visibility = lerp(1.0, visibility, fogShadowWeight(depth, max(shadowCascadeSplits[count - 1], 0.001)));
            }
        }
        visibility = lerp(1.0, visibility, fogShadowWeight(sampleDistance, detailDistance));
        const float segment = exp(-opticalDepth);
        const float weight = fog.transmittance * (1.0 - segment);
        fog.radiance += weight * fogPointRadiance(ray.lighting, medium, cloudOcclusion, position, ray.sunDirection,
                                                  visibility);
        fog.scatterDistance += weight * sampleDistance;
        fog.scatterWeight += weight;
        fog.transmittance *= segment;
    }
    addGlassFogTail(ray, marchDistance,
                    heightFogScale * heightFogOpticalDepth(medium.density, medium.falloff, medium.heightOffset,
                        cameraPositionAmbient.y + ray.direction.y * marchDistance, ray.direction.y,
                        max(ray.distance - marchDistance, 0.0)),
                    fog);
    // Fog volumes and light glow over the whole ray, composited over the height fog as particles composite them.
    if (media)
    {
        GlassFogAccumulator volumes = makeGlassFogAccumulator();
        addGlassFogMedia(ray, 0.0, volumes);
        fog.radiance += volumes.radiance;
        fog.transmittance *= volumes.transmittance;
    }
    return finishGlassFog(ray, fog);
}

// The fog between the camera and a transparent surface: rgb the light it adds, alpha the share of the surface it lets
// through. Only camera-to-pane fog: the scene snapshot already holds the background's, so transmission must keep its
// in-scattering. `uv`: the pixel's texture coordinate in the view, where the scattering volume is read.
float4 glassAtmosphere(float3 worldPosition, float2 uv)
{
    if (glassFog[0].w <= 0.0 && glassFog[3].y <= 0.0 && !fogMediaActive()) return float4(0, 0, 0, 1);
    const GlassFogRay ray = glassFogRay(worldPosition);
    return fogScatteringPresent(fogScatteringLanes) ? readGlassFog(ray, uv) : marchGlassFog(ray);
}
#endif

// Cofactor normal transform keeps shell thickness in world units under nonuniform scale.
float3 outlineOffset(float4x4 transform, float3 normal, float width)
{
    if (width <= 0.0) return float3(0.0);
    float3 c0 = transform[0].xyz;
    float3 c1 = transform[1].xyz;
    float3 c2 = transform[2].xyz;
    float3x3 cofactors = float3x3(cross(c1, c2), cross(c2, c0), cross(c0, c1));
    float3 n = mul(cofactors, normal) * (dot(c0, cross(c1, c2)) < 0.0 ? -1.0 : 1.0);
    return n * (width / max(length(n), 0.000001));
}

float4 graphWorldPosition(float4x4 transform, float3 position, float3 normal, float2 uv, float time, float width)
{
    float4 world = mul(transform,float4(position,1.0));
    float3 worldNormal = outlineOffset(transform,normal,1.0);
#ifndef PLUTO_STANDARD_MATERIAL
    world.xyz += shaderGraphVertexOffset(shaderGraph,world.xyz,worldNormal,
        normalize(cameraPositionAmbient.xyz-world.xyz),time,uv*uvScale,
        baseColor,metallic,roughness,emission);
#endif
    world.xyz += worldNormal*width;
    return world;
}

// The vertex transform every lit entry point shares; they differ only in where object parameters come from.
[ForceInline]
VertexOutput transformSurfaceVertex(VertexInput input, float4x4 objectModel, float4x4 objectPreviousModel,
                                    float4 debugParameters, float4 lightmapScaleOffset)
{
    VertexOutput output;
    const FoliageWindParameters wind = materialFoliageWind();
    const bool swaying = foliageWindActive(wind);
    FoliageWindVertex windVertex = (FoliageWindVertex)0;
    float3 windOffset = float3(0.0, 0.0, 0.0);
    if (swaying)
    {
        windVertex = foliageWindVertex(wind, objectModel, input.position);
        windOffset = foliageWindOffsetAt(wind, windVertex, wind.timing.x);
    }
    float4 worldPosition = graphWorldPosition(objectModel,input.position,input.normal,input.uv,shaderGraphFrame.x,debugParameters.y);
    worldPosition.xyz += windOffset;
    float3 localTangent = input.tangent.xyz;
    if (dot(localTangent, localTangent) < 0.000001)
    {
        const float3 tangentAxis = abs(input.normal.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        localTangent = normalize(cross(tangentAxis, input.normal));
    }
    output.position = mul(viewProjection, worldPosition);
    output.position.xy += temporalClipOffset.xy * output.position.w;
    output.currentClip = mul(motionViewProjection, worldPosition);
    const float3 previousPosition = input.previousPosition.w > 0.5 ? input.previousPosition.xyz : input.position;
    float4 previousWorld = graphWorldPosition(objectPreviousModel,previousPosition,input.normal,input.uv,shaderGraphFrame.y,debugParameters.y);
    // Wind at the previous frame's time, so motion vectors carry the sway and temporal filters do not smear it, where it
    // moves the vertex a visible fraction of a pixel (foliageWindPreviousOffset). An instance that did not move shares
    // this frame's per-vertex setup.
    if (swaying)
    {
        const bool unmoved = all(objectPreviousModel[0] == objectModel[0]) && all(objectPreviousModel[1] == objectModel[1]) &&
                             all(objectPreviousModel[2] == objectModel[2]) && all(objectPreviousModel[3] == objectModel[3]) &&
                             all(previousPosition == input.position);
        const FoliageWindVertex previousVertex = unmoved ? windVertex
                                                         : foliageWindVertex(wind, objectPreviousModel, previousPosition);
        previousWorld.xyz += unmoved ? foliageWindPreviousOffset(wind, previousVertex, windOffset, output.position.w)
                                     : foliageWindOffsetAt(wind, previousVertex, wind.timing.y);
    }
    output.previousClip = mul(previousViewProjection, previousWorld);
    output.objectDebug = debugParameters.x;
    output.probeDebug = debugParameters.zw;
    output.outlineWidth = debugParameters.y;
    output.worldNormal = normalize(mul((float3x3)objectModel, input.normal));
    // Crown normals (FoliageCrown.slang). Bindless draws load their material per fragment only; GpuDrivenOpaque::Eligible
    // keeps two-sided crown draws off that path.
#ifndef PLUTO_BINDLESS_MATERIAL
    if (foliageCrownParameters.w > 0.0 && materialTwoSided != 0)
    {
        const float3 crown = mul((float3x3)objectModel,
                                 foliageCrownOffset(input.position - foliageCrownParameters.xyz, float3(0.0, 1.0, 0.0),
                                                    foliageCrownShape.x));
        if (dot(crown, crown) > 1e-12)
            output.worldNormal = foliageCrownNormal(output.worldNormal, normalize(crown), foliageCrownParameters.w);
    }
#endif
    output.uv = input.uv;
    output.uv2 = input.uv2;
    output.lightmapUv = lightmapCoordinate(input.uv2, lightmapScaleOffset);
    output.worldPosition = worldPosition.xyz;
    output.distantSunLayers = distantSunLayers(worldPosition.xyz, output.worldNormal);
    output.worldTangent = float4(normalize(mul((float3x3)objectModel, localTangent)), input.tangent.w == 0.0 ? 1.0 : input.tangent.w);
    output.lodFade = 0.0;
#ifdef PLUTO_DETAIL_GRASS
    output.grassTint = float4(1.0, 1.0, 1.0, 1.0);
#endif
    return output;
}

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    return transformSurfaceVertex(input, model, previousModel, objectDebugParameters, objectLightmapScaleOffset);
}

[shader("vertex")]
// RHI instanced draws always use firstInstance = 0. The raw Vulkan/OpenGL
// index avoids requiring SPIR-V's BaseInstance capability on affected drivers.
VertexOutput instancedVertexMain(VertexInput input, uint instanceId : SV_VulkanInstanceID)
{
    const InstanceObjectParameters instance = instanceObject(instanceId);
    VertexOutput output = transformSurfaceVertex(input, instance.model, instance.previousModel, instance.debugParameters,
                                                 instance.lightmapScaleOffset);
    output.lodFade = instanceLodFade(instanceId);
    return output;
}

#ifdef PLUTO_BINDLESS_MATERIAL
// Multi-draw commands select their instance record with firstInstance, which the Vulkan instance index includes.
[shader("vertex")]
VertexOutput bindlessVertexMain(VertexInput input, uint instanceId : SV_VulkanInstanceID)
{
    const BindlessInstance instance = bindlessInstances[instanceId];
    VertexOutput output = transformSurfaceVertex(input, instance.model, instance.previousModel, instance.debugParameters,
                                                 instance.lightmapScaleOffset);
    output.materialIndex = instance.material.x;
    return output;
}

[shader("vertex")]
VertexOutput bindlessColorVertexMain(VertexInput input, uint instanceId : SV_VulkanInstanceID)
{
    VertexOutput output = bindlessVertexMain(input, instanceId);
    output.previousClip = 0;
    output.currentClip = 0;
    return output;
}
#endif

// Evaluate derivatives while all fragment/helper lanes are active. Implicit
// texture LOD inside the branched material helpers can reveal primitive edges
// on affected drivers; explicit gradients also keep alpha coverage consistent.
struct SurfaceDerivatives
{
    float2 uvDx, uvDy, uv2Dx, uv2Dy;
    float3 worldDx, worldDy;
    // The interpolated normal's, for geometric specular antialiasing (SurfaceBrdf.slang).
    float3 normalDx, normalDy;
};
[ForceInline]
SurfaceDerivatives surfaceDerivatives(VertexOutput input)
{
#ifdef PLUTO_BINDLESS_MATERIAL
    // Every fragment entry evaluates derivatives first, so the material is in place before anything reads it.
    loadBindlessMaterial(input.materialIndex);
#endif
    SurfaceDerivatives result;
    result.uvDx = ddx(input.uv) * uvScale;
    result.uvDy = ddy(input.uv) * uvScale;
    result.uv2Dx = ddx(input.uv2) * uvScale;
    result.uv2Dy = ddy(input.uv2) * uvScale;
    result.worldDx = ddx(input.worldPosition);
    result.worldDy = ddy(input.worldPosition);
    result.normalDx = ddx(input.worldNormal);
    result.normalDy = ddy(input.worldNormal);
    // After the derivatives, so a crossfade's discarded neighbours still supply them.
    if (lodDitherDiscards(input.lodFade, input.position.xy))
        discard;
    return result;
}

// How much alpha-tested (Mask) coverage sharpens per mip level of the base colour texture (maskedCoverageAlpha).
static const float MaskedCoverageMipScale = 0.25;

// The alpha a Mask material tests against its cutoff (SurfaceCoverage.slang). Mipmaps average a leaf card's alpha
// with the gaps around it, so at a distance thin leaves, needles and grass fall below the cutoff and vanish: a far
// tree mesh thins to its bare branches while its impostor, baked from the full-size texture, stays solid. Raising
// the alpha with the mip level being sampled keeps about the coverage of the full-size texture at every distance,
// in the colour, depth and shadow passes alike. Textures without mips, or seen at full size, are unchanged.
float maskedCoverageAlpha(float alpha, SurfaceDerivatives derivatives)
{
#ifdef PLUTO_BINDLESS_MATERIAL
    const float2 size = baseColorTexture.Size();
#else
    uint width, height;
    baseColorTexture.GetDimensions(width, height);
    const float2 size = float2(width, height);
#endif
    const float2 dx = derivatives.uvDx * size, dy = derivatives.uvDy * size;
    const float level = max(0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1.0e-8)), 0.0);
    return alpha * (1.0 + level * MaskedCoverageMipScale);
}

// The directional light's shadow at a receiver, through virtual shadow maps or cascades as the frame selects:
// shadeSurface's own filter, and DirectionalShadowMask.slang's once per pixel. `shadowNormal` is the receiver plane's
// normal on the shaded side, `worldDx` and `worldDy` its world position's screen derivatives (the filter's receiver
// plane), `pixel` the fragment position (dithering).
struct DirectionalShadowSample
{
    float visibility; // 1 is lit
    float raw;        // the nearest unfiltered tap (geometry diagnostics)
    float level;      // the normalized cascade or clipmap level (geometry diagnostics)
};
// How far a thin surface's far-side shadow lookup moves towards the light to leave its own shadow map entry; bent leaves
// and shadow map texels both grow the distance it must clear with the distance to the camera.
float foliageShadowOffset(float3 worldPosition)
{
    return 0.04 + 0.004 * length(cameraPositionAmbient.xyz - worldPosition);
}

// The shadow terminator. A smooth-shaded mesh is lit by its interpolated normals but casts its flat triangles. Near the
// terminator, a triangle whose plane already turns from the sun while its normals still face it lies behind its
// neighbours' silhouette: a lookup from its plane finds them, and the terminator steps along the polygons (sharply up
// close, where virtual shadow texels are finer than the triangles and the texel-scaled bias no longer hides it).
// Subsurface wrap lighting, which reaches past the terminator onto exactly those triangles, makes it plain on skin.
//
// The lookup moves along the smooth normal onto the surface the normals describe, as "Hacking the Shadow Terminator"
// (Hanika, Ray Tracing Gems) does from the triangle's vertices: the polygon is inscribed in that surface, so from there
// the body's own triangles no longer shadow it, and the shadow follows the interpolated normals. Without the vertices,
// the lift comes from the local radius of curvature R = 1 / |dN/dP| (the screen derivatives of the normal). A triangle
// spanning angle phi = s / R (s its size) must rise about phi^2 R = s^2 / R to clear its neighbours' silhouette. The
// normals within it deviate from its plane by up to phi / 2 (theta), which gives 4 theta^2 R towards its edges; at its
// centre theta is zero, though that is where it lies deepest, so a typical character triangle's size
// (ShadowTerminatorTriangleSize) sets a floor of s^2 / R, which vanishes on flat surfaces. Past the smooth terminator,
// wrapped light still reaches as far as `wrapReach` in N.L (x): the body's own silhouette rises above the surface there
// by R (1 / cos - 1), about x^2 R / 2.
//
// The lift is zero away from the terminator and on surfaces curved more gently than ShadowTerminatorMaxRadius
// (terrain, walls: their triangles' steps fall within distant shadow texels, and a lifted pixel leaves the shadow mask
// to filter in the surface shader, which across open ground at a low sun would undo the mask's saving). It is capped,
// so real occluders only lose a few millimetres of contact. `smoothNormal` is the vertex normal and `plane` the
// triangle's, both on the shaded side.
static const float ShadowTerminatorFacetScale = 4.0;
static const float ShadowTerminatorTriangleSize = 0.015;
static const float ShadowTerminatorMaxRadius = 1.0;
static const float ShadowTerminatorMaxLift = 0.03;
float shadowTerminatorLift(float3 smoothNormal, float3 plane, float3 lightDirection, float wrapReach,
                           SurfaceDerivatives derivatives)
{
    const float ndotl = dot(smoothNormal, lightDirection);
    const float facing = dot(smoothNormal, plane);
    // Well lit (no triangle there turns from the sun), unlit, or normals unrelated to the plane (authored ones).
    if (ndotl >= 0.5 || ndotl <= -wrapReach || facing < 0.5) return 0.0;
    const float curvature = sqrt(max(
        dot(derivatives.normalDx, derivatives.normalDx) / max(dot(derivatives.worldDx, derivatives.worldDx), 1.e-12),
        dot(derivatives.normalDy, derivatives.normalDy) / max(dot(derivatives.worldDy, derivatives.worldDy), 1.e-12)));
    const float deviation = 2.0 * (1.0 - facing); // theta^2
    const float past = max(-ndotl, 0.0);
    if (curvature * ShadowTerminatorMaxRadius < 1.0) return 0.0;
    const float radius = 1.0 / curvature;
    const float lift = max(ShadowTerminatorFacetScale * deviation * radius,
                           ShadowTerminatorTriangleSize * ShadowTerminatorTriangleSize * curvature) +
                       0.5 * past * past * radius;
    // Fades in over the band the triangles can turn from the sun in, so lit surfaces keep the mask.
    const float lifted = min(lift, ShadowTerminatorMaxLift) * saturate((0.5 - ndotl) / 0.2);
    return lifted > 1.e-4 ? lifted : 0.0;
}

DirectionalShadowSample evaluateDirectionalShadow(float3 worldPosition, float3 shadowNormal, float3 worldDx,
                                                  float3 worldDy, float2 pixel, float3 lightDirection)
{
    DirectionalShadowSample result;
    result.visibility = 1.0;
    result.raw = 1.0;
    result.level = 0.0;
    const float shadowNdotl = saturate(dot(shadowNormal, lightDirection));
    const float slope = 1.0 - shadowNdotl;
    if (kSurfaceVirtualShadows && shadowCascadeParameters.w > 0.5)
    {
        float virtualRaw, virtualLevel;
        const float visibility = evaluateVirtualShadow(worldPosition, shadowNormal,
            worldDx, worldDy, slope, pixel, virtualRaw, virtualLevel);
        // Try resident coarser VSM levels inside evaluateVirtualShadow.
        // Unmapped/deferred pages are lit until resident, never backed by CSM.
        result.visibility = visibility >= 0.0 ? visibility : 1.0;
        result.raw = virtualRaw;
        result.level = virtualLevel;
    }
    else if (kSurfaceCascadedShadows)
    {
        const float receiverDistance = -(mul(view, float4(worldPosition, 1.0))).z;
        const int cascadeCount = clamp((int)shadowCascadeParameters.x, 1, 4);
        int cascade = cascadeCount - 1;
        for (int index = 0; index < cascadeCount; ++index)
        {
            if (receiverDistance <= shadowCascadeSplits[index])
            {
                cascade = index;
                break;
            }
        }
        const float cascadeWorldTexel = max(shadowCascadeMetrics[cascade].x, 0.00001);
        const float cascadeDepthRange = max(shadowCascadeMetrics[cascade].y, 0.0001);
        const float normalBias = cascadeWorldTexel * lerp(0.08, 0.60, slope);
        // A large caster range can make the world-space-derived bias approach
        // zero in the near cascade. Retain a texel-scaled floor to prevent
        // every receiver from self-shadowing while preserving cascade scale.
        const float worldDepthBias =
            cascadeWorldTexel * lerp(0.25, 1.00, slope) / cascadeDepthRange;
        // Only the tightly fitted first cascade needs a normalized-depth
        // floor. Applying it to lower-resolution, wide-coverage cascades
        // turns the same texel fraction into a large world-space offset and
        // causes distant shadows to detach or disappear.
        const float depthBias = cascade == 0
            ? max(worldDepthBias,
                  shadowInverseResolutions[0].x * lerp(0.5, 2.0, slope))
            : worldDepthBias;
        const float3 receiverPosition = worldPosition + shadowNormal * normalBias;
        result.visibility = evaluateShadowCascade(
            cascade, receiverPosition, worldDx, worldDy, depthBias);
        result.raw = evaluateShadowCascadeTap(cascade, receiverPosition, depthBias);
        result.level = cascadeCount > 1 ? (float)cascade / (float)(cascadeCount - 1) : 0.0;
        if (cascade + 1 < cascadeCount && shadowCascadeParameters.y > 0.0)
        {
            const float blend = saturate((receiverDistance -
                                          (shadowCascadeSplits[cascade] - shadowCascadeParameters.y)) /
                                         shadowCascadeParameters.y);
            if (blend > 0.0)
            {
                const float nextWorldTexel = max(shadowCascadeMetrics[cascade + 1].x, 0.00001);
                const float nextDepthRange = max(shadowCascadeMetrics[cascade + 1].y, 0.0001);
                const float nextNormalBias = nextWorldTexel * lerp(0.08, 0.60, slope);
                const float nextWorldDepthBias =
                    nextWorldTexel * lerp(0.25, 1.00, slope) / nextDepthRange;
                // A blended next cascade is necessarily cascade 1 or later,
                // so it must retain the world-scaled bias without the near
                // cascade's normalized-depth floor.
                const float nextDepthBias = nextWorldDepthBias;
                const float3 nextReceiverPosition = worldPosition + shadowNormal * nextNormalBias;
                result.visibility = lerp(result.visibility,
                                        evaluateShadowCascade(cascade + 1, nextReceiverPosition,
                                                              worldDx, worldDy, nextDepthBias), blend);
                result.raw = lerp(result.raw,
                                  evaluateShadowCascadeTap(cascade + 1, nextReceiverPosition, nextDepthBias), blend);
                result.level = lerp(result.level,
                                    (float)(cascade + 1) / (float)(cascadeCount - 1), blend);
            }
        }
    }
    return result;
}

// The receiver of local lights: everything the point, spot and rectangle loop reads of a shaded surface. The geometry
// pass fills it from the fragment; the deferred surface lighting pass (DeferredSurfaceLighting.slang) from the G-buffer
// and depth.
struct LocalLightReceiver
{
    float3 position;             // world position
    float3 normal;               // shading normal
    float3 planeNormal;          // receiver plane (shadow lookups' bias): normalised cross of the screen derivatives
    float3 worldDx, worldDy;     // world-position steps to the next pixel
    float4 screenPosition;       // SV_Position (the light visibility mask)
    float occlusion;             // material occlusion (micro-shadowing)
    float3 diffuseTransmittance; // light leaving the far side (zero for ordinary surfaces)
    uint lightChannels;          // light channels the surface receives (BasicDraw::lightChannels; record extra.y)
};

// Adds every local light reaching `receiver` to `lighting` (and its specular share to `specularLighting`). Inlined so
// a constant `customLighting` (false in standard materials) removes graph lighting and the graph textures it samples:
// OpenGL counts every referenced sampler against its limit.
[ForceInline]
void accumulateLocalLights(LocalLightReceiver receiver, BrdfSurface brdf, SurfaceLayers layers, bool transparentPass,
                           bool customLighting, inout ShaderGraphState graphState, inout float3 lighting,
                           inout float3 specularLighting)
{
    const bool transmits = any(receiver.diffuseTransmittance > 0.0);
    LocalLightIterator localLightIterator = localLights(receiver.position);
    uint light;
    while (kSurfaceLocalLights && (transparentPass || pointParameters.w != 6.0) && localLightIterator.next(light))
    {
        const float3 offset = localLightRecords[light].positionRange.xyz - receiver.position;
        const float distance = length(offset);
        const float range = localLightRecords[light].positionRange.w;
        if (range <= 0.0 || distance >= range) continue;
        if ((uint(localLightRecords[light].extra.y) & receiver.lightChannels) == 0u) continue;
        if (localLightType(light) == LocalLightRect)
        {
            // A one-sided rectangle facing pointDirectionSpot.xyz (LtcAreaLights.slang). Its intensity is along the
            // normal, so its radiance is intensity over area; corners are relative to the surface.
            const float3 forward = localLightRecords[light].directionSpot.xyz;
            const float3 rightHalf = localLightRecords[light].shape.yzw;
            const float3 upHalf = normalize(cross(rightHalf, forward)) * localLightRecords[light].shape.x;
            const float3 corners[4] = {offset - rightHalf - upHalf, offset + rightHalf - upHalf,
                                       offset + rightHalf + upHalf, offset - rightHalf + upHalf};
            float3 diffuseRect, specularRect;
            ltcRectLight(brdf, layers, corners, diffuseRect, specularRect);
            const float area = max(4.0 * length(rightHalf) * localLightRecords[light].shape.x, 1e-6);
            const float window = 1.0 - smoothstep(range * 0.9, range, distance);
            const float3 toCentre = offset / max(distance, 0.0001);
            const float rectVisibility = microShadowing(receiver.occlusion, dot(receiver.normal, toCentre)) *
                                         localLightVisibility(receiver.screenPosition, transparentPass, light);
            const float3 intensity = localLightRecords[light].colorIntensity.rgb * localLightRecords[light].colorIntensity.w;
            const float3 rectRadiance = intensity / area * window * rectVisibility;
            if (customLighting)
                // Graph lighting takes one direction: the rectangle as a cosine emitter at its centre.
                lighting += evaluateShaderGraphLighting(shaderGraph, graphState, toCentre, intensity,
                    window * saturate(dot(-toCentre, forward)) / max(distance * distance, 0.0001), rectVisibility);
            else lighting += (diffuseRect + specularRect) * rectRadiance;
            specularLighting += specularRect * rectRadiance;
            // Through a thin surface: a cosine emitter at its centre, unshadowed as rectangles are.
            if (transmits)
                lighting += receiver.diffuseTransmittance / PI * saturate(-dot(receiver.normal, toCentre)) * intensity * window *
                                 saturate(dot(-toCentre, forward)) / max(distance * distance, 0.0001);
            continue;
        }
        // Source shape (SceneLightingParameters.slang): sphere radius, tube axis times length.
        const float tubeLength = length(localLightRecords[light].shape.yzw);
        float3 l;
        const BrdfLight shape = brdfAreaLight(brdf, offset, localLightRecords[light].shape.x,
            tubeLength > 0.0 ? localLightRecords[light].shape.yzw / tubeLength : float3(0.0), tubeLength, l);
        const float nl = saturate(dot(receiver.normal, l));
        float3 diffusePoint, specularPoint;
        brdfEvaluate(brdf, shape, nl, diffusePoint, specularPoint);
        layersEvaluate(brdf, layers, shape, nl, diffusePoint, specularPoint);
        float visibility = 1.0;
        // Through a thin surface: its near side faces away from the light, so the lookup moves to the side the light
        // reaches, past the surface's own entry in the shadow map. Either nl or this is zero, so one lookup serves both.
        const float farNdotL = transmits ? saturate(-dot(receiver.normal, l)) : 0.0;
        const float3 shadowPosition = farNdotL > 0.0 ? receiver.position + l * foliageShadowOffset(receiver.position) : receiver.position;
        const float3 shadowReceiver = farNdotL > 0.0 && dot(receiver.planeNormal, l) < 0.0 ? -receiver.planeNormal : receiver.planeNormal;
        // Standard lighting scales by nl, so surfaces facing away from the
        // light need no shadow lookup. Custom graph lighting receives visibility.
        if (localLightType(light) == LocalLightPoint && localLightRecords[light].settings.x >= 0.0 &&
            (customLighting || nl > 0.0 || farNdotL > 0.0))
            visibility = evaluatePointShadow(uint(localLightRecords[light].settings.x), localLightRecords[light].positionRange,
                                             shadowPosition, shadowReceiver, localLightRecords[light].settings.yz);
        float attenuation = (1.0 - smoothstep(range * 0.9, range, distance)) / max(distance * distance, 0.0001);
        // Its photometric profile towards the receiver, from the emitter's centre (points and spots; rectangles have none).
        attenuation *= localLightProfile(light, -offset / max(distance, 0.0001));
        float3 lightColor = localLightRecords[light].colorIntensity.rgb * localLightRecords[light].colorIntensity.w;
        if (localLightType(light) == LocalLightSpot)
        {
            lightColor *= localLightCookie(light, -l);
            attenuation *= smoothstep(localLightRecords[light].settings.z, max(localLightRecords[light].settings.w, localLightRecords[light].settings.z + 0.000001), dot(-l, localLightRecords[light].directionSpot.xyz));
            if (attenuation > 0 && localLightRecords[light].settings.y >= 0)
                visibility = evaluateSpotVirtualShadow(uint(localLightRecords[light].settings.y), shadowPosition,
                    shadowReceiver, l, receiver.worldDx, receiver.worldDy);
            else if (attenuation > 0 && localLightRecords[light].settings.x >= 0)
                visibility = evaluateSpotAtlasShadow(light, shadowPosition, shadowReceiver, l);
        }
        if (farNdotL > 0.0)
            lighting += receiver.diffuseTransmittance / PI * farNdotL * lightColor * attenuation * visibility;
        visibility *= microShadowing(receiver.occlusion, nl) *
                      localLightVisibility(receiver.screenPosition, transparentPass, light);
        const float3 pointRadiance = lightColor * attenuation * visibility;
        if(customLighting)
            lighting += evaluateShaderGraphLighting(shaderGraph,graphState,l,
                lightColor,attenuation,visibility);
        else lighting += (diffusePoint + specularPoint) * pointRadiance;
        specularLighting += specularPoint * pointRadiance;
    }
}

FragmentOutput shadeSurface(VertexOutput input, bool transparentPass, SurfaceDerivatives derivatives)
{
    const float4 sampledBaseColor = baseColorTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy);
    float4 sampledColor = sampledBaseColor * baseColor;
#ifdef PLUTO_DETAIL_GRASS
    sampledColor.rgb *= input.grassTint.rgb;
#endif

    // Coverage must remain intact for these controlled cost comparisons.
    const bool skipDetailTextures = !transparentPass && pointParameters.w == 5.0 && shaderGraph.header.x == 0;
    // kTranslucencyRefraction is false only in pipelines whose draw is not glass (TranslucencyFeatures.slang).
    const bool glass = transparentPass && kTranslucencyRefraction && glassParameters.x > 0.5;
    // A two-sided surface (leaves) seen from behind shades its far side, whose normal is the near side's reversed.
    // Facing comes from the interpolated geometric normal rather than SV_IsFrontFace, which mirrored instances in a
    // batch drawn without culling invert. Without this, a leaf's underside kept the upper side's normal, facing away
    // from the viewer: its specular reached the grazing Fresnel limit and mirrored the sky in grey.
    const float3 toCamera = cameraPositionAmbient.xyz - input.worldPosition;
    // Leaves with crown normals (FoliageCrown.slang) keep their crown's side instead: turning the far side of a crown,
    // seen through its gaps, toward the viewer would bring back the view dependence the crown removes.
    // Glass (PLUTO_GLASS) never shades leaves, so it compiles crown normals out.
#ifdef PLUTO_GLASS
    const bool crownLeaves = false;
#else
    const bool crownLeaves = materialTwoSided != 0 && foliageCrownParameters.w > 0.0;
#endif
    const bool shadedBackFace = materialTwoSided != 0 && !crownLeaves && dot(input.worldNormal, toCamera) < 0.0;
    // The receiver orientation (shadow bias, probe hemispheres) follows the side being shaded.
    const float3 geometricNormal = shadedBackFace ? -input.worldNormal : input.worldNormal;
    float3 normal = normalize(input.worldNormal);
    if (hasNormalTexture != 0 && !skipDetailTextures)
    {
        const float4 normalTexel = normalTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy);
        float3 tangentNormal = decodeMaterialNormal(normalTexel);
        if (flipNormalY != 0)
            tangentNormal.y = -tangentNormal.y;
        const float3 tangent = normalize(input.worldTangent.xyz);
        const float3 bitangent = normalize(cross(normal, tangent)) * input.worldTangent.w;
        // Impostor cards with crown normals: uv2 is the card position and the atlas alpha its depth (ImpostorLayout.h).
        // The crown's upright axis in the card's frame is the world's up there (a tree stands upright).
#ifndef PLUTO_GLASS
        if (foliageCrownParameters.w < 0.0)
            tangentNormal = impostorCrownNormal(tangentNormal, input.uv2, normalTexel.w * 2.0 - 1.0, -foliageCrownParameters.w,
                                                float3(tangent.y, bitangent.y, normal.y), foliageCrownShape.x);
#endif
        normal = normalize(tangent * tangentNormal.x + bitangent * tangentNormal.y + normal * tangentNormal.z);
    }
    if (shadedBackFace)
        normal = -normal;
    else if (crownLeaves)
        normal = foliageCrownVisibleNormal(normal, normalize(toCamera));
    else if ((transparentPass || alphaMode == 2) && dot(normal, toCamera) < 0.0)
        normal = -normal;
    float sampledMetallic = 1.0;
    if (hasMetallicTexture != 0 && !skipDetailTextures)
        sampledMetallic = metallicTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy)[metallicChannel];
    float sampledRoughness = 1.0;
    if (hasRoughnessTexture != 0 && !skipDetailTextures)
        sampledRoughness = roughnessTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy)[roughnessChannel];
    float materialMetallic = glass ? 0.0 : saturate(metallic * sampledMetallic);
    float materialRoughness = clamp(roughness * sampledRoughness, 0.04, 1.0);
    // Material ambient occlusion (AmbientOcclusion.slang): ambient light, reflections and, as micro-shadowing,
    // direct light. Glass transmits rather than occludes.
    float materialOcclusion = 1.0;
    if (!glass && surfaceTexturePresent(SurfaceTextureOcclusion) && !skipDetailTextures)
        materialOcclusion = lerp(1.0, occlusionTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy)
            [surfaceTextureChannel(SurfaceTextureOcclusion)], saturate(occlusionParameters.x));
#ifdef PLUTO_DETAIL_GRASS
    materialOcclusion *= input.grassTint.a;
#endif
    // Large-scale occlusion: the share of the sky a point sees (cave depth, wide crevices). Unlike material occlusion it
    // darkens ambient light and reflections only, never micro-shadows direct light: a light inside the hollow lights it.
    float skyOcclusion = 1.0;
    // Clear coat and sheen layers (SurfaceLayers.slang), each map scaling its factor. Glass has neither.
    float layerClearCoat = glass || !kSurfaceLayers ? 0.0 : clearCoatParameters.x;
    float layerClearCoatRoughness = clearCoatParameters.y;
    float3 layerSheenColor = glass || !kSurfaceLayers ? float3(0.0) : sheenParameters.rgb;
    float layerSheenRoughness = sheenParameters.a;
    // Anisotropy (SurfaceBrdf.slang brdfSetAnisotropy) in tangent space: the direction (the UV tangent turned by the
    // material's rotation) times the strength, clearCoatParameters.zw.
    float2 layerAnisotropy = glass || !kSurfaceLayers || clearCoatParameters.z <= 0.0 ? float2(0.0)
        : clearCoatParameters.z * float2(cos(clearCoatParameters.w), sin(clearCoatParameters.w));
    if (!skipDetailTextures)
    {
        const float2 layerUv = input.uv * uvScale;
        if (layerClearCoat > 0.0 && surfaceTexturePresent(SurfaceTextureClearCoat))
            layerClearCoat *= clearCoatTexture.SampleGrad(layerUv, derivatives.uvDx, derivatives.uvDy)
                [surfaceTextureChannel(SurfaceTextureClearCoat)];
        if (layerClearCoat > 0.0 && surfaceTexturePresent(SurfaceTextureClearCoatRoughness))
            layerClearCoatRoughness *= clearCoatRoughnessTexture.SampleGrad(layerUv, derivatives.uvDx, derivatives.uvDy)
                [surfaceTextureChannel(SurfaceTextureClearCoatRoughness)];
        if (any(layerSheenColor > 0.0) && surfaceTexturePresent(SurfaceTextureSheenColor))
            layerSheenColor *= sheenColorTexture.SampleGrad(layerUv, derivatives.uvDx, derivatives.uvDy).rgb;
        if (any(layerSheenColor > 0.0) && surfaceTexturePresent(SurfaceTextureSheenRoughness))
            layerSheenRoughness *= sheenRoughnessTexture.SampleGrad(layerUv, derivatives.uvDx, derivatives.uvDy)
                [surfaceTextureChannel(SurfaceTextureSheenRoughness)];
    }
#ifdef PLUTO_TERRAIN_LAYERS
    // The layers replace the material maps; the material colour still tints the result. Beyond the detail distance
    // the material's own albedo (the terrain's macro colour, sampled above) stands in for them.
    const float terrainDetail = terrainDetailAmount(distance(cameraPositionAmbient.xyz, input.worldPosition));
    // Past the detail distance the layers' mean roughness stands in for their maps, as the macro albedo does for
    // their colours (the material's own roughness is not the ground's: distant ground would turn glossy).
    if (terrainDetail < 1.0)
        materialRoughness = terrainDistantRoughness(input.uv);
    if (terrainDetail > 0.0)
    {
        const TerrainSurface terrain = sampleTerrainLayers(input.uv, input.uv2, input.worldPosition, derivatives.worldDx, derivatives.worldDy,
                                                           normalize(input.worldNormal), input.worldTangent);
        sampledColor = float4(lerp(sampledBaseColor.rgb, terrain.albedo, terrainDetail) * baseColor.rgb, 1.0);
        normal = normalize(lerp(normal, terrain.normal, terrainDetail));
        materialMetallic = lerp(materialMetallic, terrain.metallic, terrainDetail);
        materialRoughness = lerp(materialRoughness, terrain.roughness, terrainDetail);
        // Vertex layers carry occlusion (crevices, cave depth): how much sky a point sees, so it darkens ambient light
        // only. A torch inside a cave lights its walls in full.
        skyOcclusion = terrain.occlusion;
    }
    // Past its grass's draw distance the ground takes the grass's colour (TerrainLayers.slang).
    applyTerrainGroundCover(input.uv, input.worldPosition, derivatives.worldDx, derivatives.worldDy, normalize(input.worldNormal),
                            normalize(cameraPositionAmbient.xyz - input.worldPosition),
                            distance(cameraPositionAmbient.xyz, input.worldPosition), sampledColor.rgb, materialRoughness,
                            materialOcclusion);
#endif
    // Material emission illuminates the albedo texture. An explicit graph
    // emission output can replace this textured input independently.
    float3 emissionSample = emissionParameters.x != 0
        ? emissionTexture.SampleGrad((emissionParameters.y == 1 ? input.uv2 : input.uv) * uvScale,
            emissionParameters.y == 1 ? derivatives.uv2Dx : derivatives.uvDx,
            emissionParameters.y == 1 ? derivatives.uv2Dy : derivatives.uvDy).rgb
        : sampledBaseColor.rgb;
    if (emissionParameters.x != 0 && emissionParameters.z != 0)
        emissionSample = emissionSample.r * emissionChannels[0].rgb * emissionChannels[0].a
                       + emissionSample.g * emissionChannels[1].rgb * emissionChannels[1].a
                       + emissionSample.b * emissionChannels[2].rgb * emissionChannels[2].a;
    float3 surfaceEmission = emission * emissionSample;
    // The graph state keeps the pre-graph material inputs and the surface
    // registers, so per-light graph evaluation neither repeats the surface
    // instructions nor sees already tinted values a second time.
    ShaderGraphState graphState;
#ifdef PLUTO_STANDARD_MATERIAL
    // The renderer selects this variant only for materials without a graph.
    // customLighting is constant, so the interpreter and its register array
    // are eliminated from this shader.
    const bool customLighting = false;
#else
    const bool customLighting=shaderGraph.outputs1.w!=0 && !glass;
    evaluateShaderGraph(shaderGraph, input.worldPosition, normalize(input.worldNormal),
                        normalize(cameraPositionAmbient.xyz-input.worldPosition), shaderGraphFrame.x,
                        input.uv*uvScale, sampledColor, normal, materialMetallic, materialRoughness, surfaceEmission,
                        graphState);
    // The graph's optional layer outputs replace the material's values (ShaderGraphProgramData::outputs2).
    if (shaderGraph.outputs2.x != 0 && !glass)
        materialOcclusion = saturate(graphState.layerOutputs.x);
    if (kSurfaceLayers && !glass)
    {
        if (shaderGraph.outputs2.y != 0)
            layerClearCoat = saturate(graphState.layerOutputs.y);
        if (shaderGraph.outputs2.z != 0)
            layerClearCoatRoughness = saturate(graphState.layerOutputs.z);
        if (shaderGraph.outputs2.w != 0)
            layerAnisotropy = graphState.anisotropyOutput;
    }
#endif
#ifndef PLUTO_GLASS
    // Decals painted onto opaque surfaces before they shade (frame flag geometryParameters.z); a draw opts out with
    // surfaceTextureParameters.w bit 0 (BasicDraw::receivesDecals).
    if (!transparentPass && geometryParameters.z > 0.5 && (surfaceTextureParameters.w & 1u) == 0u)
        applyDecalBuffer(input.position.xy, sampledColor.rgb, normal, materialRoughness, materialMetallic);
#endif
    // Rain soaks opaque lit surfaces (WeatherComponent); a uniform branch, free when dry.
    if (!transparentPass && shaderGraph.header.y == 0 && surfaceWeather.x > 0.0)
        applySurfaceWetness(surfaceWeather.x, geometricNormal, sampledColor.rgb, materialRoughness, materialMetallic);
    // Rough enough that the geometric normal's variation over the pixel stays inside the specular lobe.
    materialRoughness = clamp(surfaceAntialiasedRoughness(derivatives.normalDx, derivatives.normalDy,
                                                          materialRoughness), 0.04, 1.0);
#include "SurfaceCoverage.slang"
    // Unlit graphs output colour + emission only (see the end of this function). The flag is graph data, not a
    // compile-time constant, so return before lighting, probes and the transparent fog march instead of computing
    // and discarding them; the branch is uniform per draw.
    if (shaderGraph.header.y != 0)
    {
        FragmentOutput output = (FragmentOutput)0;
        output.color = float4(sampledColor.rgb + surfaceEmission, sampledColor.a);
        output.normal = float4(normal * 0.5 + 0.5, 1.0);
        output.material = float4(materialMetallic, materialRoughness, length(surfaceEmission), 1.0);
        output.motion = clipMotion(input.currentClip, input.previousClip);
        output.albedo = float4(sampledColor.rgb, 1.0);
        output.debug = float4(saturate(input.objectDebug), 0.0, 1.0, 1.0);
        return output;
    }
    if (!transparentPass && (pointParameters.w == 4.0 || pointParameters.w == 10.0))
    {
        // Retain material evaluation, alpha coverage, MRT bandwidth and motion;
        // omit all lighting. This is not a pure vertex/raster timing.
        FragmentOutput output = (FragmentOutput)0;
        output.color = float4(sampledColor.rgb + surfaceEmission, sampledColor.a);
        output.normal = float4(normal * 0.5 + 0.5, 1);
        output.material = float4(materialMetallic, materialRoughness, length(surfaceEmission), 1.0);
        output.motion = clipMotion(input.currentClip, input.previousClip);
        output.albedo = float4(sampledColor.rgb, 1.0);
        output.debug = float4(saturate(input.objectDebug), 0, 1, 1);
        return output;
    }
    // Thin translucency (KHR_materials_diffuse_transmission, docs/FOLIAGE_TRANSMISSION.md): this share of the diffuse
    // light leaves the far side instead of the near side, so reflection loses what transmission gains.
    float3 diffuseTransmittance = 0.0;
#ifndef PLUTO_GLASS
    // The glass module shades transparent passes only, which never take this branch. Compiling it out there keeps
    // that module within OpenGL's 32 samplers per stage (its fog scattering volume takes the texture unit).
    if (diffuseTransmissionParameters.a > 0.0 && !transparentPass && !customLighting)
    {
        float transmissionFactor = diffuseTransmissionParameters.a;
        if (surfaceTexturePresent(SurfaceTextureDiffuseTransmission) && !skipDetailTextures)
            transmissionFactor *= diffuseTransmissionTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy)
                [surfaceTextureChannel(SurfaceTextureDiffuseTransmission)];
        diffuseTransmittance = transmissionFactor * (1.0 - materialMetallic) * diffuseTransmissionParameters.rgb *
                               lerp(float3(1.0), foliageAlbedoTint(sampledColor.rgb), occlusionParameters.y);
        sampledColor.rgb *= 1.0 - transmissionFactor;
    }
#endif
    const bool transmits = any(diffuseTransmittance > 0.0);
    const float3 lightDirection = normalize(-directionalDirectionIntensity.xyz);
    // Baked lighting (LightmapSampling.slang): a Baked directional light reaches surfaces only through lightmaps and
    // ambient volumes, and a lightmapped surface takes its ambient light (and the sun's static shadows) from its texels.
    const float sunIntensity = directionalLightBaked() ? 0.0 : directionalDirectionIntensity.w;
    const LightmapSample lightmap = sampleLightmap(input.lightmapUv, normal);
    // What relights the captures a pipeline defers (kSurfaceDeferredCaptures), for the material target: deferred
    // surfaces relight from their lightmap's sky-visibility texel (lightmapEnvironment below), never from a grid sample.
    const float deferredCaptureRelight = kSurfaceDeferredCaptures
        ? encodeCaptureRelight(lightmap.present && lightmap.hasSkyVisibility, bakedLuminance(lightmap.radiance),
                               lightmapLayers.w, interleavedGradientNoise(floor(input.position.xy),
                                   temporalClipOffset.z > 0.5 ? temporalClipOffset.w : 0.0))
        : 0.0;
    const float3 viewDirection = normalize(cameraPositionAmbient.xyz - input.worldPosition);
    const float ndotl = saturate(dot(normal, lightDirection));
    const float dielectricF0 = pow((glassParameters.z - 1.0) / (glassParameters.z + 1.0), 2.0);
    const float3 f0 = glass ? float3(dielectricF0) : lerp(float3(0.04), sampledColor.rgb, materialMetallic);
    BrdfSurface brdf = brdfSurface(normal, viewDirection, sampledColor.rgb, materialMetallic, materialRoughness,
                                   f0, glass ? glassParameters.z : 0.0);
    if (kSurfaceLayers && any(layerAnisotropy != 0.0))
    {
        // The UV tangent frame, as normal mapping builds it.
        const float3 anisotropyTangent = normalize(input.worldTangent.xyz);
        const float3 anisotropyBitangent = normalize(cross(normalize(input.worldNormal), anisotropyTangent)) * input.worldTangent.w;
        brdfSetAnisotropy(brdf, anisotropyTangent * layerAnisotropy.x + anisotropyBitangent * layerAnisotropy.y,
                          min(length(layerAnisotropy), 1.0));
    }
    const float ndotv = brdf.ndotv;
    const SurfaceLayers layers = surfaceLayers(brdf, layerClearCoat, layerClearCoatRoughness, layerSheenColor,
                                               layerSheenRoughness);
    float3 directDiffuse, specular;
    brdfEvaluate(brdf, brdfPointLight(lightDirection), ndotl, directDiffuse, specular);
    layersEvaluate(brdf, layers, brdfPointLight(lightDirection), ndotl, directDiffuse, specular);
    const float3 direct = (directDiffuse + specular) * directionalColor.rgb * sunIntensity;
    float3 pointLighting = 0.0;
    float3 pointSpecularLighting = 0.0;
    // Evaluate geometry derivatives before divergent per-light/face selection.
    float3 pointWorldDx = derivatives.worldDx, pointWorldDy = derivatives.worldDy;
    float3 pointReceiverNormal = cross(pointWorldDx, pointWorldDy);
    float pointNormalLength = dot(pointReceiverNormal, pointReceiverNormal);
    pointReceiverNormal = pointNormalLength > 1.e-12 ? pointReceiverNormal * rsqrt(pointNormalLength) : normalize(input.worldNormal);
    LocalLightReceiver localReceiver;
    localReceiver.position = input.worldPosition;
    localReceiver.normal = normal;
    localReceiver.planeNormal = pointReceiverNormal;
    localReceiver.worldDx = pointWorldDx;
    localReceiver.worldDy = pointWorldDy;
    localReceiver.screenPosition = input.position;
    localReceiver.occlusion = materialOcclusion;
    localReceiver.diffuseTransmittance = diffuseTransmittance;
    localReceiver.lightChannels = surfaceLightChannels();
    // A pipeline whose local lights the deferred pass adds (kSurfaceDeferredLocalLights) leaves them out here.
    if (!kSurfaceDeferredLocalLights || transparentPass)
        accumulateLocalLights(localReceiver, brdf, layers, transparentPass, customLighting, graphState, pointLighting,
                              pointSpecularLighting);
    const float subsurfaceStrength = saturate(subsurfaceColorStrength.w) * (1.0 - materialMetallic);
    const float subsurfaceRadius = max(subsurfaceRadiusPadding.x, 0.001);
    const float wrappedNdotL = saturate((dot(normal, lightDirection) + subsurfaceRadius * 0.25) /
                                        (1.0 + subsurfaceRadius * 0.25));
    const float backScatter = pow(saturate(dot(viewDirection, -lightDirection)),
                                  lerp(8.0, 1.5, saturate(subsurfaceRadius * 0.1)));
    const float3 subsurfaceLighting = sampledColor.rgb * max(subsurfaceColorStrength.rgb, 0.0) *
                                      (wrappedNdotL * 0.65 + backScatter * 0.35) *
                                      directionalColor.rgb * sunIntensity * subsurfaceStrength;
    const float3 unshadowedDirectionalLighting = direct * (1.0 - subsurfaceStrength) + subsurfaceLighting;
    // Sun through a thin surface. Its near side faces away from the sun, so the camera-facing shadow (the mask, or the
    // filter below) would find the surface's own entry in the map: the lookup moves to the side the sun reaches, where
    // other leaves and branches still shade it. Either ndotl or this is zero, so one lookup serves both.
    const float farSunNdotL = transmits && sunIntensity > 0.0 ? saturate(-dot(normal, lightDirection)) : 0.0;
    const float3 transmittedSun = diffuseTransmittance / PI * farSunNdotL * directionalColor.rgb * sunIntensity;
    const bool needsDirectionalShadow = customLighting || geometryParameters.x > 0.5 || farSunNdotL > 0.0 ||
                                        any(unshadowedDirectionalLighting != float3(0.0));
    float shadowVisibility = 1.0;
    float rawShadowVisibility = 1.0;
    float normalizedCascade = 0.0;
    const float terminatorLift = farSunNdotL > 0.0 ? 0.0 : shadowTerminatorLift(normalize(geometricNormal),
        dot(pointReceiverNormal, toCamera) < 0.0 ? -pointReceiverNormal : pointReceiverNormal, lightDirection,
        subsurfaceStrength > 0.0 ? subsurfaceRadius * 0.25 : 0.0, derivatives);
    // pointParameters.w records the explicit geometry diagnostic mode.
    // Mode 2 bypasses directional receiver sampling without changing page generation.
    if (shadowsEnabled != 0 && pointParameters.w != 2.0 && needsDirectionalShadow)
    {
#ifndef PLUTO_GLASS
        // The mask's receiver has no smooth normal to lift along: terminator pixels filter here instead, unless the
        // mask is exact for this surface (kSurfaceShadowMaskOnly: under shadowmask a static receiver is not in the
        // realtime maps, so it cannot shadow itself at a terminator). Then the filter below compiles out.
        if (kSurfaceShadowMask && (kSurfaceShadowMaskOnly || (farSunNdotL <= 0.0 && terminatorLift <= 0.0)))
        {
            // A prepassed pipeline reads the shadow DirectionalShadowMask.slang filtered at this pixel's coverage
            // depth, which is this fragment's: the shaded pass tests depth for equality.
            shadowVisibility = directionalShadowMask.Load(int3(int2(input.position.xy), 0)).r;
            rawShadowVisibility = shadowVisibility;
        }
        else
#endif
        {
            // Shadow bias must follow the actual receiver plane. A normal-map
            // perturbation is a lighting detail and can point the bias back into
            // the geometry, which becomes visible as acne in wider cascades.
            // Derivatives come from before any per-pixel cascade-dependent work, so
            // they remain continuous when a 2x2 fragment quad straddles a split.
            // The plane faces the side in view, as the mask pass orients it from depth: authored normals (vertical
            // ones on grass, outward ones on leaf cards) need not say which side of a facet that is.
            float3 shadowNormal = pointReceiverNormal;
            if (dot(shadowNormal, farSunNdotL > 0.0 ? lightDirection : toCamera) < 0.0)
                shadowNormal = -shadowNormal;
            const float3 shadowPosition = farSunNdotL > 0.0
                ? input.worldPosition + lightDirection * foliageShadowOffset(input.worldPosition)
                : input.worldPosition + normalize(geometricNormal) * terminatorLift;
            const DirectionalShadowSample directional = evaluateDirectionalShadow(shadowPosition, shadowNormal,
                pointWorldDx, pointWorldDy, input.position.xy, lightDirection);
            shadowVisibility = directional.visibility;
            rawShadowVisibility = directional.raw;
            normalizedCascade = directional.level;
        }
    }
    // A lightmapped surface's static occluders are also in its baked shadow mask, which stays sharp beyond the realtime
    // shadow distance and when realtime shadows are off. Dynamic casters only exist in the realtime shadow.
    // Under shadowmask the realtime shadow holds moving casters only (Shadowmask.h), so surfaces without lightmaps take
    // static occluders' shadow from the ambient volumes' baked sun visibility.
    if (lightmap.present)
        shadowVisibility = min(shadowVisibility, lightmap.shadowMask);
    else if (kSurfaceDiffuseVolumes && bakedShadowmask() && needsDirectionalShadow)
        shadowVisibility = min(shadowVisibility, probeSunVisibility(input.worldPosition,
            dot(pointReceiverNormal, toCamera) < 0.0 ? -pointReceiverNormal : pointReceiverNormal));
    // Contact shadows (the light visibility mask) and micro-shadowing concern the near side, and do not apply to light
    // from the far side.
    const float farSunVisibility = shadowVisibility;
    if (shadowsEnabled != 0 && needsDirectionalShadow)
        shadowVisibility *= lightVisibility(input.position, transparentPass, LightVisibilityDirectional);
    shadowVisibility *= microShadowing(materialOcclusion, dot(normal, lightDirection));
    // Clouds shade the directional light in moving patches (the cloud shadow map) and, as coverage grows, replace
    // the clear sky with their base: a full deck leaves only soft overcast light. rawShadowVisibility stays the
    // geometry diagnostic.
    const CloudLighting cloudLighting = evaluateCloudLighting(cloudOcclusion, input.worldPosition, lightDirection);
    shadowVisibility *= cloudLighting.sun;
    // Past the shadow maps, terrain and woods shade the sun, and a wood's canopy the sky (SurfaceSunOcclusion.slang).
    const DistantSunOcclusion distantOcclusion = evaluateDistantSunOcclusion(input.distantSunLayers, input.worldPosition,
                                                                             length(toCamera), lightDirection);
    shadowVisibility *= distantOcclusion.sun;
    skyOcclusion *= distantOcclusion.sky;
    // Environment lighting layers, most specific first: reflection captures,
    // then the baked diffuse grid, then the physical sky, then flat ambient.
    // A layer below full capture coverage is only evaluated where it shows.
    const float3 ambientFresnel = f0 + (max(float3(1.0 - materialRoughness), f0) - f0) * pow(1.0 - ndotv, 5.0);
    const float layerBaseScale = layersEnvironmentBaseScale(layers);
    const float3 coatResponse = coatEnvironmentResponse(layers, ndotv);
    // Multiplies cosine-weighted mean radiance (irradiance / pi), the convention of every environment layer below:
    // albedo / pi times irradiance is albedo times mean radiance (DiffuseResponse.slang).
    const float3 diffuseResponse = sampledColor.rgb * (1.0 - ambientFresnel) * (1.0 - materialMetallic) * layerBaseScale +
                                   sheenEnvironmentResponse(layers, ndotv);
    // Captures arrive most specific first (priority, then smallest volume); each claims only the coverage the earlier
    // ones left (CaptureBlend). The weights are not kept: each loop below visits the captures again, which costs a few
    // uniform reads per capture where an array of up to PLUTO_MAX_IBL_CAPTURES weights would cost registers. Only the
    // captures containing the point are visited: their mask is found once, here.
    const bool capturesShade = kSurfaceReflectionCaptures && (transparentPass || pointParameters.w != 11.0);
    const uint captureMask = capturesShade ? iblCaptureMask(input.worldPosition) : 0u;
    float captureWeightSum = 0;
    // The share whose diffuse light captures supply: reflections-only captures (realtime ones) leave the layers below
    // in charge of it, so those are still evaluated under them.
    float diffuseCaptureWeightSum = 0.0;
    if (capturesShade)
    {
        CaptureBlend blend = captureBlend(input.worldPosition, captureMask);
        int capture;
        float weight;
        while (blend.next(capture, weight))
            if (!iblSpecularOnly(capture)) diffuseCaptureWeightSum += weight;
        captureWeightSum = blend.sum;
    }
    const float captureCoverage = saturate(captureWeightSum);
    const float diffuseCaptureCoverage = saturate(diffuseCaptureWeightSum);
    // A pipeline whose captures the deferred pass adds (kSurfaceDeferredCaptures) keeps only their coverage: the sky
    // reflection is scaled by what they leave, and DeferredSurfaceLighting.slang adds their share from the G-buffer.
    const bool capturesDeferred = kSurfaceDeferredCaptures && !transparentPass;
    // Use the actual receiver plane for hemisphere rejection and ray offsets;
    // normal maps affect SH evaluation, not which side of a wall a probe is on.
    float3 ambientReceiverNormal=pointReceiverNormal;
    if (dot(ambientReceiverNormal,geometricNormal)<0) ambientReceiverNormal=-ambientReceiverNormal;
    if ((transparentPass || alphaMode==2) && dot(ambientReceiverNormal,normal)<0) ambientReceiverNormal=-ambientReceiverNormal;
    // Inside a baked volume the grid supplies all diffuse environment light,
    // including under captures. Opaque surfaces can defer it to the
    // screen-space resolve (DiffuseProbeResolve.slang), which adds
    // irradiance * diffuse response where normal.a marks a pending pixel (SurfaceNormalMarks.slang).
    // The resolve then also applies the grid's reflection terms (BakedEnvironment.slang);
    // here they apply only where ambientGrid.coverage > 0.
    const int gridVolume = kSurfaceDiffuseVolumes && (transparentPass || pointParameters.w != 12.0)
        ? selectDiffuseVolume(input.worldPosition) : -1;
    const bool gridCovered = gridVolume >= 0;
    // Lightmapped surfaces take diffuse light from their texels, so only the grid's reflection terms (sky occlusion,
    // capture relighting) remain for them. A lightmap with a sky visibility layer holds those too: the surface's own
    // texels stand in for the grid, everywhere, and the probes are not touched.
    const bool lightmapEnvironment = lightmap.present && lightmap.hasSkyVisibility;
    // probeAtlasParameters.w: 1 when the resolve adds the grid's irradiance, 2 when it applies its reflection terms too.
    // Other lightmapped surfaces defer those terms when the resolve applies them, else the grid is sampled here. A
    // forward grid sample is the most expensive path in this shader, so it must not run on every lightmapped pixel.
    const bool gridDeferred = gridCovered && !lightmapEnvironment && !transparentPass && probeAtlasParameters.w > 0.5 &&
                              (!lightmap.present || probeAtlasParameters.w > 1.5);
    const bool gridIrradianceDeferred = gridDeferred && !lightmap.present;
    const int gridMark = !gridDeferred ? SurfaceProbeNone
                       : gridIrradianceDeferred ? SurfaceProbeIrradiance : SurfaceProbeReflections;
    DiffuseGridSample ambientGrid = emptyDiffuseGridSample();
    if (lightmapEnvironment)
    {
        // Same conventions as a grid sample: mean radiance (the capture relighting reference) and L1 sky visibility.
        ambientGrid.irradiance = lightmap.radiance;
        ambientGrid.skyVisibility = lightmap.skyVisibility;
        ambientGrid.coverage = 1;
    }
    // The grid on the near side and, for a thin surface transmitting ambient light (below), on its far side, through
    // one call site in a real loop: each sampleDiffuseGrid call is a whole inlined copy of the probe sampler.
    const bool nearGrid = !lightmapEnvironment && gridCovered && !gridDeferred;
    bool farGrid = false;
#ifndef PLUTO_GLASS
    farGrid = transmits && !kSurfaceDeferredCaptures && diffuseCaptureCoverage < 1.0 && gridCovered && !gridIrradianceDeferred;
#endif
    float3 farGridIrradiance = 0.0;
    PLUTO_LARGE_LOOP for (int side = nearGrid ? 0 : 1; side < (farGrid ? 2 : 1); ++side)
    {
        const float facing = side == 0 ? 1.0 : -1.0;
        const DiffuseGridSample gridSample = sampleDiffuseGrid(input.worldPosition, normal * facing, ambientReceiverNormal * facing);
        if (side == 0) ambientGrid = gridSample;
        else farGridIrradiance = gridSample.irradiance;
    }
    const float3 gridDiffuse = ambientGrid.irradiance * diffuseResponse;
    const float3 lightmapDiffuse = lightmap.radiance * diffuseResponse;
    // Crown leaves (meshes and cards) reflect about their leaves' facets, not the crown (foliageCrownSpecularNormal).
    float3 specularNormal = brdfAnisotropicNormal(brdf);
#ifndef PLUTO_GLASS
    if (materialTwoSided != 0 && foliageCrownParameters.w != 0.0)
        specularNormal = foliageCrownSpecularNormal(normal, viewDirection, abs(foliageCrownParameters.w));
#endif
    // Leaning toward the viewer only raises the facing, so this is ndotv wherever the normals agree.
    const float specularNdotv = max(dot(specularNormal, viewDirection), ndotv);
    const float3 reflectionDirection = reflect(-viewDirection, specularNormal);
    float3 ambient = 0.0;
    float3 environmentSpecular = 0.0;
    // The share of environmentSpecular that reflects the sky rather than captures.
    float skySpecularShare = 0.0;
    if (diffuseCaptureCoverage < 1.0)
    {
        const bool skyLighting = physicalSkySettings.x > 0.5 && (transparentPass || pointParameters.w != 7.0);
        const float3 overcastIrradiance = cloudOvercastRadiance(cloudLighting.overcast, normal) * diffuseResponse;
        if (lightmap.present)
            ambient = lightmapDiffuse;
        else if (gridCovered)
            ambient = gridDiffuse;
        else if (skyLighting)
            ambient = cloudySky(samplePhysicalSkyIrradiance(normal) * diffuseResponse * physicalSkySettings.z,
                                overcastIrradiance, cloudLighting);
        else
            // Flat ambient radiance: the base's albedo without Fresnel (as before layers), under and with the layers.
            ambient = cloudySky((sampledColor.rgb * (1.0 - materialMetallic) * layerBaseScale +
                                 sheenEnvironmentResponse(layers, ndotv)) * cameraPositionAmbient.w,
                                overcastIrradiance, cloudLighting);
        // The terrain around the surface hides part of that sky and reflects light in its place (SurfaceSunOcclusion.slang
        // applyTerrainSkyOcclusion). Lightmaps and ambient volumes already hold their surroundings.
        if (!lightmap.present && !gridCovered)
            ambient = applyTerrainSkyOcclusion(ambient, distantOcclusion.terrainSky, sampledColor.rgb);
        if (skyLighting)
        {
            // Inside a volume, each lobe reflects only the sky its probes see.
            const float skyVisibility = bakedSkyReflectionVisibility(ambientGrid, reflectionDirection, specularNormal,
                                                                     materialRoughness);
            environmentSpecular = cloudySky(samplePhysicalSkySpecular(reflectionDirection, materialRoughness) *
                                                physicalSkySettings.z, cloudLighting.overcast, cloudLighting) *
                                  iblSpecularResponse(f0, materialRoughness, specularNdotv) * layerBaseScale * skyVisibility;
            if (layers.clearCoatActive)
                environmentSpecular += cloudySky(samplePhysicalSkySpecular(reflectionDirection, layers.clearCoatRoughness) *
                                                     physicalSkySettings.z, cloudLighting.overcast, cloudLighting) *
                                       coatResponse *
                                       bakedSkyReflectionVisibility(ambientGrid, reflectionDirection, normal, layers.clearCoatRoughness);
            skySpecularShare = (1.0 - captureCoverage) * skyVisibility;
        }
    }
    if (capturesDeferred)
    {
        // Deferred surfaces are lightmapped (render/src/DeferredSurfaceLighting.h DeferredCaptureEligible): under
        // captures their diffuse light is still their texels', so only the sky reflection gives way to the captures'
        // share, which the pass adds.
        ambient = lerp(ambient, lightmapDiffuse, captureCoverage);
        environmentSpecular *= 1.0 - captureCoverage;
    }
    else if (captureWeightSum > 0)
    {
        float3 capturedAmbient = float3(0);
        float3 capturedSpecular = float3(0);
        CaptureBlend blend = captureBlend(input.worldPosition, captureMask);
        int i;
        float captureWeight;
        while (blend.next(i, captureWeight))
        {
            // A reflections-only capture leaves diffuse light as the layers above gave it.
            const float3 diffuse = iblSpecularOnly(i) ? ambient : lightmap.present ? lightmapDiffuse
                : gridCovered ? gridDiffuse : iblDiffuse(i, normal) * diffuseResponse;
            float3 specular = iblRadiance(i, input.worldPosition, reflectionDirection, materialRoughness) *
                              iblSpecularResponse(f0, materialRoughness, specularNdotv) * layerBaseScale;
            if (layers.clearCoatActive)
                specular += iblRadiance(i, input.worldPosition, reflectionDirection, layers.clearCoatRoughness) *
                            coatResponse;
            if (ambientGrid.coverage > 0)
                specular *= iblRelightFactor(i, normal, ambientGrid.irradiance);
            capturedAmbient += diffuse * captureWeight;
            capturedSpecular += specular * captureWeight;
        }
        ambient = lerp(ambient, capturedAmbient / max(captureWeightSum, 0.0001), captureCoverage);
        environmentSpecular = lerp(environmentSpecular, capturedSpecular / max(captureWeightSum, 0.0001), captureCoverage);
    }
#ifndef PLUTO_GLASS
    // Ambient light reaching the far side of a thin surface, from the same environment layers as the near side's. A
    // deferred grid and DDGI replace this with their own (DiffuseProbeResolve.slang, DDGIApply.slang). Surfaces that
    // defer captures never transmit (render/src/DeferredSurfaceLighting.h DeferredCaptureEligible), so their
    // pipelines compile this out.
    if (transmits && !kSurfaceDeferredCaptures)
    {
        const float3 farNormal = -normal;
        const float3 farResponse = diffuseTransmittance;
        const float3 farOvercast = cloudOvercastRadiance(cloudLighting.overcast, farNormal) * farResponse;
        float3 farAmbient = 0.0;
        if (diffuseCaptureCoverage < 1.0)
        {
            if (gridCovered)
                farAmbient = gridIrradianceDeferred ? float3(0.0) : farGridIrradiance * farResponse; // sampled with the near side
            else if (physicalSkySettings.x > 0.5 && (transparentPass || pointParameters.w != 7.0))
                farAmbient = cloudySky(samplePhysicalSkyIrradiance(farNormal) * farResponse * physicalSkySettings.z,
                                       farOvercast, cloudLighting);
            else
                farAmbient = cloudySky(diffuseTransmittance * cameraPositionAmbient.w, farOvercast, cloudLighting);
        }
        if (captureWeightSum > 0)
        {
            float3 capturedFar = float3(0);
            CaptureBlend blend = captureBlend(input.worldPosition, captureMask);
            int i;
            float captureWeight;
            while (blend.next(i, captureWeight))
                capturedFar += (iblSpecularOnly(i) ? farAmbient
                                : gridCovered ? float3(0.0) : iblDiffuse(i, farNormal) * farResponse) * captureWeight;
            farAmbient = lerp(farAmbient, capturedFar / max(captureWeightSum, 0.0001), captureCoverage);
        }
        ambient += farAmbient;
    }
#endif
#ifdef PLUTO_GLASS
    // The DDGI volume's diffuse light replaces the ambient above where it covers the surface, and its sky visibility
    // occludes the sky reflection, as DDGIApply.slang does for opaque surfaces (DDGIForward.slang). Glass reads the same
    // lookup below for its own diffuse and reflection terms. Unlit and custom-lit surfaces keep theirs.
    DdgiSample ddgiProbes = ddgiZeroSample();
    float ddgiCoverage = 0.0;
    if (kTranslucencyGlobalIllumination && transparentPass && !customLighting)
    {
        ddgiProbes = ddgiForwardSample(input.worldPosition, normal, viewDirection, reflectionDirection,
                                       materialRoughness, ddgiCoverage);
        ambient = lerp(ambient, ddgiProbes.irradiance * diffuseResponse, ddgiCoverage);
        if (!glass)
            environmentSpecular = ddgiForwardOcclude(float4(environmentSpecular, skySpecularShare), ddgiProbes,
                                                     ddgiCoverage, iblSpecularResponse(f0, materialRoughness,
                                                                                       specularNdotv) * layerBaseScale);
    }
#endif
    const float ambientOcclusion = materialOcclusion * skyOcclusion;
    ambient *= multiBounceOcclusion(ambientOcclusion, sampledColor.rgb);
    environmentSpecular *= specularOcclusion(ambientOcclusion, specularNdotv, materialRoughness);
    ambient += environmentSpecular;
    float3 directionalLighting=unshadowedDirectionalLighting * shadowVisibility;
    directionalLighting += transmittedSun * farSunVisibility * cloudLighting.sun * distantOcclusion.sun;
    if(customLighting)
    {
        directionalLighting=float3(0.0);
        if(sunIntensity>0.0)
            directionalLighting=evaluateShaderGraphLighting(shaderGraph,graphState,lightDirection,
                directionalColor.rgb*sunIntensity,1.0,shadowVisibility);
    }
    FragmentOutput output = (FragmentOutput)0;
    output.color = float4(ambient + pointLighting + directionalLighting + surfaceEmission,
                          sampledColor.a);
#ifdef PLUTO_GLASS
    // Glass and other transparent surfaces share one glassAtmosphere call below: Slang inlines every call site, and the
    // fog is a third of this module. Transparent surfaces keep their colour and alpha; glass replaces both.
    float3 surface = output.color.rgb;
    float3 transmitted = 0.0;
    float3 fogWeight = 1.0;
    float alpha = output.color.a;
    if (glass)
    {
        const float transmission = saturate(glassParameters.y);
        const float thickness = max(glassParameters.w, 0.0);
        const float3 refracted = refract(-viewDirection, normal, 1.0 / glassParameters.z);
        const float pathLength = thickness / max(abs(dot(refracted, normal)), 0.1);
        // Parallel-sided slab: project the lateral ray displacement. Thickness
        // and camera distance set distortion, avoiding arbitrary UV offsets.
        const float3 displacement = refracted * pathLength + viewDirection *
                                    (thickness / max(ndotv, 0.1));
        float4 refractedClip = mul(viewProjection, float4(input.worldPosition + displacement, 1.0));
        refractedClip.xy += temporalClipOffset.xy * refractedClip.w;
        float2 refractedUv = refractedClip.xy / max(refractedClip.w, 0.0001) * 0.5 + 0.5;
        if (glassViewport.z > 0.5) refractedUv.y = 1.0 - refractedUv.y;
        const float2 sceneUv = input.position.xy * glassViewport.xy;
        if (refractedClip.w <= 0.0) refractedUv = sceneUv;
        refractedUv = lerp(sceneUv, refractedUv, transmission);
        const float blurRadius = materialRoughness * materialRoughness * 12.0;
        float3 background = sampleGlassBackground(refractedUv, sceneUv, input.position.z) * 4.0;
        const float2 offsets[8] = {float2(1,0),float2(-1,0),float2(0,1),float2(0,-1),
                                   float2(.707,.707),float2(-.707,.707),float2(.707,-.707),float2(-.707,-.707)};
        for (int tap = 0; tap < 8; ++tap)
            background += sampleGlassBackground(refractedUv + offsets[tap] * glassViewport.xy * blurRadius,
                                                sceneUv, input.position.z);
        background /= 12.0;
        const float3 absorption = exp(log(clamp(attenuationColorDistance.rgb, 0.0001, 1.0)) *
                                       pathLength / max(attenuationColorDistance.w, 0.0001));
        const float3 viewFresnel = float3(dielectricFresnel(ndotv, glassParameters.z));
        const float3 fallbackEnvironment = cloudySky(physicalSkySettings.x > 0.5
            ? samplePhysicalSkySpecular(reflectionDirection, materialRoughness) * physicalSkySettings.z
            : float3(cameraPositionAmbient.w), cloudLighting.overcast, cloudLighting);
        float3 environment = blendIblReflection(fallbackEnvironment, input.worldPosition, reflectionDirection, materialRoughness);
        // The sky share (what captures leave to the fallback) reflects only the sky the DDGI probes see: indoors, glass
        // otherwise mirrors open sky wherever SSR misses and turns white. Fresnel is applied below, so the response is 1.
        environment = ddgiForwardOcclude(float4(environment, 1.0 - iblReflectionCoverage(input.worldPosition)),
                                         ddgiProbes, ddgiCoverage, float3(1.0));
        const float4 screenReflection = traceGlassReflection(input.worldPosition, normal, viewDirection, materialRoughness);
        // Replace the covered environment contribution; Fresnel is applied once
        // below. Misses and screen edges retain the sky/probe fallback.
        environment = lerp(environment, screenReflection.rgb,
            saturate(screenReflection.a * glassReflectionTrace.x * (1.0 - materialRoughness)));
        // Diffuse ambient: the flat ambient radiance, or the DDGI probes' light where they cover the surface.
        const float3 glassAmbient = lerp(float3(cameraPositionAmbient.w), ddgiProbes.irradiance, ddgiCoverage);
        const float3 surfaceDiffuse = sampledColor.rgb * (glassAmbient +
            directionalColor.rgb * sunIntensity * ndotl * shadowVisibility / PI);
        const float3 directSpecular = specular * directionalColor.rgb * sunIntensity *
                                      shadowVisibility;
        const float3 transmissionWeight = (1.0 - viewFresnel) * transmission * absorption * saturate(sampledColor.rgb);
        surface = (1.0 - viewFresnel) * (1.0 - transmission) * surfaceDiffuse +
                  viewFresnel * environment + directSpecular + surfaceEmission + pointSpecularLighting +
                  (pointLighting - pointSpecularLighting) * (1.0 - transmission);
        transmitted = transmissionWeight * background;
        fogWeight = 1.0 - transmissionWeight;
        alpha = saturate(sampledColor.a);
    }
    if (glass || transparentPass)
    {
        const float4 fog = glassAtmosphere(input.worldPosition, input.position.xy * glassViewport.xy);
        output.color = float4(transmitted + fog.a * surface + fogWeight * fog.rgb, alpha);
    }
#endif
    if (shaderGraph.header.y != 0) output.color = float4(sampledColor.rgb + surfaceEmission, sampledColor.a);
    // Diffuse AO must not alter the replaceable specular fallback used by SSR.
    // Specular visibility requires its own directional occlusion model: DDGI's
    // reflection occlusion (DDGIReflection.slang) scales the sky share in alpha,
    // which already excludes what a baked volume occluded (BakedEnvironment.slang).
    output.environmentSpecular = shaderGraph.header.y != 0 || glass ? float4(0) : float4(environmentSpecular, skySpecularShare);
    // Alpha 1 marks a surface lit by diffuse ambient light, which DDGI and SSGI may replace (unlit and glass are 0).
    // Above one half, it is also how much screen-space AO applies (SSAOUpsample.slang): overlapping leaves are not the
    // closed creases AO darkens, and light reaches them through each other.
    output.indirect = shaderGraph.header.y != 0 || glass ? float4(0)
        : float4(max(ambient - environmentSpecular, 0.0),
                 lightmap.present ? BakedIndirectAlpha : transmits ? FoliageIndirectAlpha : 1.0);
    // Alpha marks what the probe resolve and the deferred local lights add (encodeSurfaceNormalMarks); unlit graphs
    // never receive the grid.
    // Captures are marked only where they cover the pixel, so the deferred pass leaves the rest at once.
    const bool capturesMarked = capturesDeferred && captureCoverage > 0.0;
    output.normal = float4(normal * 0.5 + 0.5,
        encodeSurfaceNormalMarks(shaderGraph.header.y == 0 && !glass ? gridMark : SurfaceProbeNone,
                                 kSurfaceDeferredLocalLights && !transparentPass, capturesMarked));
    // Alpha is the material occlusion that passes rebuilding ambient light apply (DiffuseResponse.slang). z is the
    // clear coat the passes replacing the environment reflection trace (ReflectionLobes.slang encodeClearCoatLayer), or
    // on pixels marked as deferring captures what relights them (BakedEnvironment.slang encodeCaptureRelight).
    // (Emission's strength, once shown here by the material debug view, kept a float3 live to the end: the lightmapped
    // variant rose from 123 to 150 VGPRs on GCN, one wave instead of two.)
    output.material = float4(materialMetallic, materialRoughness,
        kSurfaceDeferredCaptures && capturesMarked ? deferredCaptureRelight
                                                   : encodeClearCoatLayer(layers.clearCoat, layers.clearCoatRoughness),
        materialOcclusion);
    const float2 currentNdc = input.currentClip.xy / max(abs(input.currentClip.w), 0.00001);
    const float2 previousNdc = input.previousClip.xy / max(abs(input.previousClip.w), 0.00001);
    // Signed current-minus-previous displacement in normalized Y-up units.
    // Temporal upscaler adapters convert direction and texture orientation.
    // Keeping the buffer unbiased preserves sub-pixel precision around zero.
    output.motion = float4(clampMotion((currentNdc - previousNdc) * 0.5), 0.0, 1.0);
    // Alpha carries the far side's response for the passes rebuilding ambient light (DiffuseResponse.slang).
    output.albedo = float4(sampledColor.rgb, encodeFoliageTransmittance(diffuseTransmittance, sampledColor.rgb));
    output.debug = float4(saturate(input.objectDebug), normalizedCascade,
                          rawShadowVisibility, shadowVisibility);
    if (geometryParameters.y > 0.5)
        output.albedo = float4(lightmapDebugColor(geometryParameters.y, input.lightmapUv, lightmap, saturate(ndotv)), output.albedo.a);
    return output;
}

// Shared by every opaque fragment entry point. Entry points call this helper
// rather than each other: Slang cannot link an entry point that calls another.
FragmentOutput shadeFragment(VertexOutput input, bool frontFacing, SurfaceDerivatives derivatives)
{
    if (input.probeDebug.x > 0.5) {
        const float3 n = normalize(input.worldNormal);
        const int index = int(input.probeDebug.y);
        float3 color = float3(1,0.025,0.025);
        // Modes and indices: render/AmbientProbeDebug.h.
        if (input.probeDebug.x < 1.5 && probeOrigin.w > 0.5)
            color = gridProbeDebugIrradiance(index, n, input.worldPosition);
        else if (input.probeDebug.x > 3.5 && adaptiveProbePresent())
            color = adaptiveProbeDebugIrradiance(uint(index), n, input.worldPosition);
        else if (input.probeDebug.x > 1.5 && input.probeDebug.x < 2.5 && index < iblCaptureCount() && iblSettings[index].x > 0.5) {
            const float3 centre = iblOriginIntensity[index].xyz+iblSizeBlend[index].xyz*0.5;
            color = iblRadiance(index,centre,reflect(-normalize(cameraPositionAmbient.xyz-input.worldPosition),n),roughness);
        }
        FragmentOutput output = (FragmentOutput)0;
        output.color = float4(color,1);
        output.normal = float4(n*0.5+0.5,1);
        output.material = float4(0,1,0,1);
        output.motion = clipMotion(input.currentClip, input.previousClip);
        output.albedo = float4(0,0,0,1);
        output.debug = float4(0,0,1,1);
        return output;
    }
    // The shared opaque pipeline has culling disabled. Preserve the culling
    // used by the transparent pipeline when rendering its solid coverage.
    if (alphaMode == 2 && materialTwoSided == 0 && !frontFacing) discard;
    if (input.outlineWidth > 0.0)
    {
        FragmentOutput output = (FragmentOutput)0;
        output.color = float4(baseColor.rgb, 1.0);
        output.normal = float4(normalize(input.worldNormal) * 0.5 + 0.5, 1.0);
        output.material = float4(0.0, 1.0, length(baseColor.rgb), 1.0);
        output.motion = clipMotion(input.currentClip, input.previousClip);
        output.albedo = float4(0.0, 0.0, 0.0, 1.0);
        output.debug = float4(0.0, 0.0, 1.0, 1.0);
        return output;
    }
    if (pointParameters.w == 10.0 && alphaMode == 0 && shaderGraph.header.x == 0)
    {
        FragmentOutput output = (FragmentOutput)0;
        output.color = float4(0.5, 0.5, 0.5, 1);
        output.normal = float4(normalize(input.worldNormal) * 0.5 + 0.5, 1);
        output.material = float4(0, 1, 0, 1);
        output.motion = clipMotion(input.currentClip, input.previousClip);
        output.albedo = float4(0.5, 0.5, 0.5, 1);
        output.debug = float4(saturate(input.objectDebug), 0, 1, 1);
        return output;
    }
    return shadeSurface(input, false, derivatives);
}

[shader("fragment")]
FragmentOutput fragmentMain(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    return shadeFragment(input, frontFacing, surfaceDerivatives(input));
}

[shader("fragment")]
float4 transparentMain(VertexOutput input) : SV_Target0
{
    const float4 color = shadeSurface(input, true, surfaceDerivatives(input)).color;
    // RHI blending uses ONE / ONE_MINUS_SRC_ALPHA (premultiplied coverage).
    return float4(color.rgb * saturate(color.a), saturate(color.a));
}

// Compact outputs share the production material evaluation.
[shader("fragment")]
float4 colorMain(VertexOutput input, bool frontFacing : SV_IsFrontFace) : SV_Target0
{
    return shadeFragment(input, frontFacing, surfaceDerivatives(input)).color;
}
struct ColorMotionOutput
{
    float4 color : SV_Target0;
    float2 motion : SV_Target1;
};
[shader("fragment")]
ColorMotionOutput colorMotionMain(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    FragmentOutput surface = shadeFragment(input, frontFacing, surfaceDerivatives(input));
    ColorMotionOutput result;
    result.color = surface.color;
    result.motion = surface.motion.xy;
    return result;
}
[shader("fragment")]
void coverageMain(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    const SurfaceDerivatives derivatives = surfaceDerivatives(input);
    // Opaque coverage is the rasterized footprint: no material input, graph or
    // lighting can discard it. Vertex graphs are already applied by the vertex stage.
    if (alphaMode == 0) return;
    // Graph alpha can depend on any material input, so keep its exact evaluation.
#ifndef PLUTO_STANDARD_MATERIAL
    if (shaderGraph.header.x != 0)
    {
        shadeFragment(input, frontFacing, derivatives);
        return;
    }
#endif
    if (alphaMode == 2 && materialTwoSided == 0 && !frontFacing) discard;
    const float alpha = baseColorTexture.SampleGrad(input.uv * uvScale, derivatives.uvDx, derivatives.uvDy).a * baseColor.a;
    float4 sampledColor = float4(0, 0, 0, alpha);
    const bool transparentPass = false;
#include "SurfaceCoverage.slang"
}

[shader("vertex")]
VertexOutput colorVertexMain(VertexInput input)
{
    VertexOutput result = vertexMain(input);
    result.previousClip = 0;
    result.currentClip = 0;
    return result;
}
[shader("vertex")]
VertexOutput colorInstancedVertexMain(VertexInput input, uint instanceId : SV_VulkanInstanceID)
{
    VertexOutput result = instancedVertexMain(input, instanceId);
    result.previousClip = 0;
    result.currentClip = 0;
    return result;
}

// AO-only receivers do not need the albedo export. Reuse its attachment slot
// instead of forcing an additional MRT across every opaque fragment.
struct IndirectSurfaceOutput
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
    float4 material : SV_Target2;
    float2 motion : SV_Target3;
    float4 indirect : SV_Target4;
};
[shader("fragment")]
IndirectSurfaceOutput indirectMain(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    const FragmentOutput surface = shadeFragment(input, frontFacing, surfaceDerivatives(input));
    IndirectSurfaceOutput result;
    result.color = surface.color; result.normal = surface.normal;
    result.material = surface.material; result.motion = surface.motion.xy;
    result.indirect = surface.indirect;
    return result;
}
