// Standard materials for GPU-driven draws (BasicLitBindless.slang). A draw's instance record names a material
// record, whose texture indices select entries of the device's bindless table. The values BasicLit reads from
// MaterialParameters become per-invocation statics that loadBindlessMaterial fills; graph and glass inputs keep
// neutral values, since only opaque standard materials draw this way. Layouts match GpuSceneTables.h.
// Requires ShaderGraphCommon.slang (ShaderGraphData).

// Every member is 16 bytes, so storage and uniform layouts agree.
struct BindlessMaterial
{
    float4 baseColor;
    float4 uvScaleMetallicRoughness;
    float4 emissionAlphaCutoff;
    uint4 flags;       // alpha mode, texture/normal flags (BindlessMaterialFlag*), metallic channel, roughness channel
    float4 subsurfaceColorStrength;
    float4 subsurfaceRadiusPadding;
    float4 glassParameters;
    float4 attenuationColorDistance;
    uint4 emissionParameters;
    float4 emissionChannels[3];
    uint4 textures;    // base colour, normal, metallic, roughness
    uint4 extraTextures[2]; // emission, then each BasicSurfaceTexture in order
    uint4 surfaceTextureParameters;
    float4 occlusionParameters;
    float4 clearCoatParameters;
    float4 sheenParameters;
    float4 diffuseTransmissionParameters;
    float4 foliageCrownParameters;
    float4 foliageCrownShape;
};

struct BindlessInstance
{
    column_major float4x4 model;
    column_major float4x4 previousModel;
    float4 debugParameters;
    uint4 material;
    float4 lightmapScaleOffset; // BasicDraw::lightmap
};

static const uint BindlessMaterialHasNormal = 1;
static const uint BindlessMaterialHasMetallic = 2;
static const uint BindlessMaterialHasRoughness = 4;
static const uint BindlessMaterialFlipNormalY = 8;
static const uint BindlessMaterialTwoSided = 16;
static const uint BindlessMaterialNormalXy = 32;

[[vk::binding(0, 4)]] Sampler2D bindlessTextures[] : register(t0, space4);
[[vk::binding(1, 2)]] StructuredBuffer<BindlessInstance> bindlessInstances : register(t1, space2);
[[vk::binding(2, 2)]] StructuredBuffer<BindlessMaterial> bindlessMaterials : register(t2, space2);

// Stands in for a material Sampler2D. The index varies within a multi-draw, so it is non-uniform.
struct BindlessTexture
{
    uint index;
    float4 SampleGrad(float2 uv, float2 dx, float2 dy)
    {
        return bindlessTextures[NonUniformResourceIndex(index)].SampleGrad(uv, dx, dy);
    }
    float4 SampleLevel(float2 uv, float level)
    {
        return bindlessTextures[NonUniformResourceIndex(index)].SampleLevel(uv, level);
    }
    float2 Size()
    {
        uint width, height;
        bindlessTextures[NonUniformResourceIndex(index)].GetDimensions(width, height);
        return float2(width, height);
    }
};

static float4 baseColor;
static float2 uvScale;
static float metallic;
static float roughness;
static float3 emission;
static float alphaCutoff;
static uint alphaMode;
static uint hasNormalTexture;
static uint hasMetallicTexture;
static uint hasRoughnessTexture;
static uint metallicChannel;
static uint roughnessChannel;
static uint flipNormalY;
static uint materialTwoSided;
static float4 subsurfaceColorStrength;
static float4 subsurfaceRadiusPadding;
static float4 glassParameters;
static float4 attenuationColorDistance;
static float4 glassViewport;
static float4 glassFog[4];
static ShaderGraphData shaderGraph;
static float4 shaderGraphFrame;
static uint4 emissionParameters;
static float4 emissionChannels[3];
static uint4 surfaceTextureParameters;
static float4 occlusionParameters;
static float4 clearCoatParameters;
static float4 sheenParameters;
static float4 diffuseTransmissionParameters;
static float4 foliageCrownParameters;
static float4 foliageCrownShape;
static BindlessTexture baseColorTexture, normalTexture, metallicTexture, roughnessTexture, emissionTexture;
static BindlessTexture occlusionTexture, clearCoatTexture, clearCoatRoughnessTexture, sheenColorTexture, sheenRoughnessTexture, diffuseTransmissionTexture;

void loadBindlessMaterial(uint index)
{
    const BindlessMaterial material = bindlessMaterials[NonUniformResourceIndex(index)];
    baseColor = material.baseColor;
    uvScale = material.uvScaleMetallicRoughness.xy;
    metallic = material.uvScaleMetallicRoughness.z;
    roughness = material.uvScaleMetallicRoughness.w;
    emission = material.emissionAlphaCutoff.xyz;
    alphaCutoff = material.emissionAlphaCutoff.w;
    alphaMode = material.flags.x;
    hasNormalTexture = (material.flags.y & BindlessMaterialHasNormal) == 0 ? MaterialNormalNone
        : (material.flags.y & BindlessMaterialNormalXy) != 0 ? MaterialNormalXy : MaterialNormalRgb;
    hasMetallicTexture = (material.flags.y & BindlessMaterialHasMetallic) != 0 ? 1u : 0u;
    hasRoughnessTexture = (material.flags.y & BindlessMaterialHasRoughness) != 0 ? 1u : 0u;
    flipNormalY = (material.flags.y & BindlessMaterialFlipNormalY) != 0 ? 1u : 0u;
    materialTwoSided = (material.flags.y & BindlessMaterialTwoSided) != 0 ? 1u : 0u;
    metallicChannel = material.flags.z;
    roughnessChannel = material.flags.w;
    subsurfaceColorStrength = material.subsurfaceColorStrength;
    subsurfaceRadiusPadding = material.subsurfaceRadiusPadding;
    glassParameters = material.glassParameters;
    attenuationColorDistance = material.attenuationColorDistance;
    glassViewport = float4(0.0);
    for (int index = 0; index < 4; ++index)
        glassFog[index] = float4(0.0);
    // Standard shading reads only the graph header (no graph); the rest is never evaluated.
    shaderGraph.header = int4(0);
    shaderGraph.outputs0 = int4(0);
    shaderGraph.outputs1 = int4(0);
    shaderGraphFrame = float4(0.0);
    emissionParameters = material.emissionParameters;
    emissionChannels = material.emissionChannels;
    baseColorTexture.index = material.textures.x;
    normalTexture.index = material.textures.y;
    metallicTexture.index = material.textures.z;
    roughnessTexture.index = material.textures.w;
    emissionTexture.index = material.extraTextures[0].x;
    surfaceTextureParameters = material.surfaceTextureParameters;
    occlusionParameters = material.occlusionParameters;
    clearCoatParameters = material.clearCoatParameters;
    sheenParameters = material.sheenParameters;
    diffuseTransmissionParameters = material.diffuseTransmissionParameters;
    foliageCrownParameters = material.foliageCrownParameters;
    foliageCrownShape = material.foliageCrownShape;
    occlusionTexture.index = material.extraTextures[0].y;
    clearCoatTexture.index = material.extraTextures[0].z;
    clearCoatRoughnessTexture.index = material.extraTextures[0].w;
    sheenColorTexture.index = material.extraTextures[1].x;
    sheenRoughnessTexture.index = material.extraTextures[1].y;
    diffuseTransmissionTexture.index = material.extraTextures[1].z;
}
