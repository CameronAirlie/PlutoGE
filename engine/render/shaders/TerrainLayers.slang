// Terrain material layers for the BasicLitTerrain variant (PLUTO_TERRAIN_LAYERS). C++ side:
// PlutoGE/render/TerrainLayers.h (data and array packing) and BasicTerrainLayers (bindings, parameters).
//
// Layer i's weight is channel i % 4 of weight map i / 4, over the terrain's 0..1 UVs. Each layer's maps sit in
// array layer i of two arrays, so a layer costs two texture fetches: albedo (sRGB colour, height in alpha) and
// normal (OpenGL tangent normal, roughness in alpha). Layer maps tile in world space (x and z), so a layer's tile
// size is in world units.
//
// Cost: beyond the detail distance the terrain shades from its macro albedo instead (terrainDetailAmount; like
// a "base map distance"), pixels inside one layer take a single-layer path; elsewhere every layer's weight is read but only the
// kTerrainShadedLayers strongest are shaded (blends of more than four layers at one point are imperceptible), and
// the albedo fetched for height blending is reused for colour. Layers with anti-tiling fetch each map twice.
//
// Two switches (terrainMapping) let other surfaces share the layers:
// - weights: the weight maps over the terrain's UVs, or vertex layers (terrain volume chunks; no terrain UVs, no macro
//   albedo): uv.x packs the triangle's three layers (a + 256 b + 65536 c), uv.y and uv2.x weigh a and b (c takes the
//   rest), and uv2.y is the vertex's occlusion (scene::volume::VertexLayerEncoding).
// - projection: top-down (x and z), or triplanar (each map projected along the three axes and blended by the
//   normal), for cave walls, overhangs and cliffs a top-down projection would smear.
//
// Ground cover (applyTerrainGroundCover): past a detail grass layer's draw distance the terrain takes the grass's
// average colour, roughness and root shade, so far ground keeps the colour the grass gave it near the camera.
//
// OpenGL flattening (NormalizeOpenGLShader.cmake): textures 20..23 -> units 3..6, parameters 25 -> block 4.
#include "DetailGrassCommon.slang"

static const uint kTerrainMaxLayers = 8;
static const uint kTerrainShadedLayers = 4;
// render::kMaxTerrainGroundCover covers of six vectors each (BasicTerrainLayers::groundCover documents the packing).
static const uint kTerrainMaxGroundCover = 4;
static const uint kTerrainGroundCoverVectors = 6;

[[vk::binding(20, 1)]] Sampler2D terrainWeights0 : register(t20, space1);
[[vk::binding(21, 1)]] Sampler2D terrainWeights1 : register(t21, space1);
[[vk::binding(22, 1)]] Sampler2DArray terrainAlbedo : register(t22, space1); // rgb colour, a height
[[vk::binding(23, 1)]] Sampler2DArray terrainNormal : register(t23, space1); // xyz normal, a roughness

[[vk::binding(25, 1)]]
cbuffer TerrainLayerParameters : register(b25, space1)
{
    float4 terrainTiling[kTerrainMaxLayers]; // x 1 / tile size, y normal strength, z roughness, w metallic
    float4 terrainTint[kTerrainMaxLayers];   // rgb tint, w anti-tiling (0 or 1)
    float4 terrainParameters;                // x layer count, y height blend, z detail distance (0 = everywhere), w fade
    float4 terrainMapping;                   // x weights (0 maps, 1 vertex layer), y projection (0 top-down, 1 triplanar),
                                             // z triplanar sharpness
    float4 terrainFarRoughness[kTerrainMaxLayers / 4]; // each layer's mean roughness, for past the detail distance
    float4 terrainCover;                     // x ground covers, y their distance scale (0: no grass in this view, so
                                             // cover at every distance), z the nearest distance any cover starts (m, unscaled)
    float4 terrainCoverData[kTerrainMaxGroundCover * kTerrainGroundCoverVectors];
};

struct TerrainSurface
{
    float3 albedo;
    float3 normal; // world space
    float roughness;
    float metallic;
    float occlusion; // sky visibility: darkens ambient light only, not direct light (vertex layers carry one; otherwise 1)
};

// Below this weight a layer is skipped: it cannot change an 8-bit result.
static const float kTerrainMinimumWeight = 1.0 / 255.0;

[ForceInline]
float terrainWeight(float4 weights0, float4 weights1, uint layer)
{
    const float4 weights = layer < 4 ? weights0 : weights1;
    const uint channel = layer & 3;
    return channel == 0 ? weights.x : channel == 1 ? weights.y : channel == 2 ? weights.z : weights.w;
}

// ---- anti-tiling ------------------------------------------------------------------------------------------------
// Stochastic tiling (after Quilez, "texture repetition", technique 3): a slowly varying noise over the layer's UVs
// picks between two offset copies of its maps, so repeats never line up into a visible grid. Offsets only (no
// rotation) keep tangent-space normals valid; every map of a layer uses the same variation.

struct TerrainTileVariation
{
    bool enabled;
    float2 offsetA, offsetB;
    float blend;
};

float terrainHash(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float terrainValueNoise(float2 p)
{
    const float2 cell = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(terrainHash(cell), terrainHash(cell + float2(1, 0)), f.x),
                lerp(terrainHash(cell + float2(0, 1)), terrainHash(cell + float2(1, 1)), f.x), f.y);
}

TerrainTileVariation terrainTileVariation(float2 uv, bool enabled)
{
    TerrainTileVariation variation;
    variation.enabled = enabled;
    variation.offsetA = variation.offsetB = 0.0;
    variation.blend = 0.0;
    if (enabled)
    {
        // Patches a few repeats across, each with its own offset; neighbours cross-fade.
        const float k = terrainValueNoise(uv * 0.25) * 8.0;
        const float index = floor(k);
        variation.offsetA = sin(float2(3.0, 7.0) * index);
        variation.offsetB = sin(float2(3.0, 7.0) * (index + 1.0));
        variation.blend = smoothstep(0.2, 0.8, k - index);
    }
    return variation;
}

float4 sampleTerrainArray(Sampler2DArray map, float2 uv, uint layer, float2 dx, float2 dy, TerrainTileVariation variation)
{
    if (!variation.enabled)
        return map.SampleGrad(float3(uv, float(layer)), dx, dy);
    const float4 a = map.SampleGrad(float3(uv + variation.offsetA, float(layer)), dx, dy);
    const float4 b = map.SampleGrad(float3(uv + variation.offsetB, float(layer)), dx, dy);
    return lerp(a, b, variation.blend);
}

// ---- one layer --------------------------------------------------------------------------------------------------
// A layer's maps at a point, projected top-down or triplanar. Normals come back in world space (unnormalised), so
// layers blend the same whatever their projection.

struct TerrainShadingFrame
{
    float3 position; // world
    float3 dx, dy;   // world-space derivatives of the position
    float3 normal;   // geometric, normalised
    float3 tangent, bitangent;
};

bool terrainVertexLayers() { return terrainMapping.x > 0.5; }
bool terrainTriplanar() { return terrainMapping.y > 0.5; }

// The three projections' weights: the normal's axes, sharpened so only steep transitions blend.
float3 terrainTriplanarWeights(float3 normal)
{
    const float3 weights = pow(abs(normal), max(terrainMapping.z, 1.0));
    return weights / max(weights.x + weights.y + weights.z, 1.0e-4);
}

float4 sampleTerrainPlane(Sampler2DArray map, uint layer, float2 position, float2 dx, float2 dy)
{
    const float scale = terrainTiling[layer].x;
    const float2 uv = position * scale;
    return sampleTerrainArray(map, uv, layer, dx * scale, dy * scale, terrainTileVariation(uv, terrainTint[layer].w > 0.5));
}

// rgb colour, a height.
float4 sampleTerrainLayerAlbedo(uint layer, TerrainShadingFrame frame)
{
    if (!terrainTriplanar())
        return sampleTerrainPlane(terrainAlbedo, layer, frame.position.xz, frame.dx.xz, frame.dy.xz);
    const float3 weights = terrainTriplanarWeights(frame.normal);
    float4 result = 0.0;
    if (weights.x > kTerrainMinimumWeight)
        result += sampleTerrainPlane(terrainAlbedo, layer, frame.position.zy, frame.dx.zy, frame.dy.zy) * weights.x;
    if (weights.y > kTerrainMinimumWeight)
        result += sampleTerrainPlane(terrainAlbedo, layer, frame.position.xz, frame.dx.xz, frame.dy.xz) * weights.y;
    if (weights.z > kTerrainMinimumWeight)
        result += sampleTerrainPlane(terrainAlbedo, layer, frame.position.xy, frame.dx.xy, frame.dy.xy) * weights.z;
    return result;
}

float3 terrainTangentNormal(float4 normalRoughness, uint layer)
{
    float3 tangentNormal = normalRoughness.xyz * 2.0 - 1.0;
    tangentNormal.xy *= terrainTiling[layer].y;
    return tangentNormal;
}

// xyz world normal (unnormalised), w roughness (before the layer's multiplier).
float4 sampleTerrainLayerNormal(uint layer, TerrainShadingFrame frame)
{
    if (!terrainTriplanar())
    {
        const float4 normalRoughness = sampleTerrainPlane(terrainNormal, layer, frame.position.xz, frame.dx.xz, frame.dy.xz);
        const float3 tangentNormal = terrainTangentNormal(normalRoughness, layer);
        return float4(frame.tangent * tangentNormal.x + frame.bitangent * tangentNormal.y +
                      frame.normal * max(tangentNormal.z, 0.001), normalRoughness.a);
    }
    // Whiteout blend (Golus, "Normal Mapping for a Triplanar Shader"): each projection's tangent normal is added to
    // the geometric normal swizzled into that projection's plane, then swizzled back.
    const float3 weights = terrainTriplanarWeights(frame.normal);
    const float3 n = frame.normal;
    float3 normal = 0.0;
    float roughness = 0.0;
    if (weights.x > kTerrainMinimumWeight)
    {
        const float4 sample = sampleTerrainPlane(terrainNormal, layer, frame.position.zy, frame.dx.zy, frame.dy.zy);
        const float3 t = terrainTangentNormal(sample, layer);
        normal += float3(abs(t.z) * n.x, t.y + n.y, t.x + n.z) * weights.x;
        roughness += sample.a * weights.x;
    }
    if (weights.y > kTerrainMinimumWeight)
    {
        const float4 sample = sampleTerrainPlane(terrainNormal, layer, frame.position.xz, frame.dx.xz, frame.dy.xz);
        const float3 t = terrainTangentNormal(sample, layer);
        normal += float3(t.x + n.x, abs(t.z) * n.y, t.y + n.z) * weights.y;
        roughness += sample.a * weights.y;
    }
    if (weights.z > kTerrainMinimumWeight)
    {
        const float4 sample = sampleTerrainPlane(terrainNormal, layer, frame.position.xy, frame.dx.xy, frame.dy.xy);
        const float3 t = terrainTangentNormal(sample, layer);
        normal += float3(t.x + n.x, t.y + n.y, abs(t.z) * n.z) * weights.z;
        roughness += sample.a * weights.z;
    }
    return float4(normal, roughness);
}

// ---- blending -------------------------------------------------------------------------------------------------

// How much of the layers shows at a distance from the camera: 1 within the detail distance, fading to 0 (the
// macro albedo alone) over the fade band beyond it. Surfaces with vertex layers have no macro albedo.
float terrainDetailAmount(float cameraDistance)
{
    const float limit = terrainParameters.z;
    return limit <= 0.0 || terrainVertexLayers() ? 1.0 : saturate((limit - cameraDistance) / max(terrainParameters.w, 0.001) + 1.0);
}

// The roughness past the detail distance, where the layers' maps are not read: each layer's mean roughness by its
// painted weight (two small fetches), so distant ground is as rough as the layers the macro albedo stands for.
float terrainDistantRoughness(float2 terrainUv)
{
    const float4 weights0 = terrainWeights0.SampleLevel(terrainUv, 0.0);
    const float4 weights1 = terrainWeights1.SampleLevel(terrainUv, 0.0);
    const uint count = min(uint(terrainParameters.x + 0.5), kTerrainMaxLayers);
    const float4 mask0 = float4(count > 0 ? 1.0 : 0.0, count > 1 ? 1.0 : 0.0, count > 2 ? 1.0 : 0.0, count > 3 ? 1.0 : 0.0);
    const float4 mask1 = float4(count > 4 ? 1.0 : 0.0, count > 5 ? 1.0 : 0.0, count > 6 ? 1.0 : 0.0, count > 7 ? 1.0 : 0.0);
    const float total = dot(weights0, mask0) + dot(weights1, mask1);
    // Unpainted texels show the first layer.
    if (total <= kTerrainMinimumWeight)
        return terrainFarRoughness[0].x;
    return (dot(weights0 * mask0, terrainFarRoughness[0]) + dot(weights1 * mask1, terrainFarRoughness[1])) / total;
}

TerrainSurface terrainLayerSurface(float3 albedo, float3 normal, float roughness, float metallic)
{
    TerrainSurface surface;
    surface.albedo = albedo;
    surface.normal = normalize(normal);
    surface.roughness = clamp(roughness, 0.04, 1.0);
    surface.metallic = saturate(metallic);
    surface.occlusion = 1.0;
    return surface;
}

// Vertex layers: up to three layers named by the triangle, weighed per vertex, so seams between layers blend.
TerrainSurface sampleVertexLayers(float2 terrainUv, float2 terrainUv2, TerrainShadingFrame frame, uint count)
{
    const uint packed = uint(max(terrainUv.x, 0.0) + 0.5);
    const uint last = max(count, 1u) - 1u;
    uint layers[3] = { min(packed & 255u, last), min((packed >> 8) & 255u, last), min((packed >> 16) & 255u, last) };
    float weights[3] = { saturate(terrainUv.y), saturate(terrainUv2.x), 0.0 };
    weights[2] = saturate(1.0 - weights[0] - weights[1]);
    // The same layer in two slots counts once.
    [unroll] for (uint slot = 1; slot < 3; ++slot)
        [unroll] for (uint earlier = 0; earlier < slot; ++earlier)
            if (layers[slot] == layers[earlier] && weights[slot] > 0.0)
            {
                weights[earlier] += weights[slot];
                weights[slot] = 0.0;
            }

    float3 albedo = 0.0;
    float3 normal = 0.0;
    float roughness = 0.0;
    float metallic = 0.0;
    float total = 0.0;
    [unroll] for (uint slot = 0; slot < 3; ++slot)
    {
        if (weights[slot] <= kTerrainMinimumWeight)
            continue;
        const uint layer = layers[slot];
        const float4 normalRoughness = sampleTerrainLayerNormal(layer, frame);
        albedo += sampleTerrainLayerAlbedo(layer, frame).rgb * terrainTint[layer].rgb * weights[slot];
        normal += normalRoughness.xyz * weights[slot];
        roughness += normalRoughness.a * terrainTiling[layer].z * weights[slot];
        metallic += terrainTiling[layer].w * weights[slot];
        total += weights[slot];
    }
    if (total <= 0.0)
    {
        const float4 normalRoughness = sampleTerrainLayerNormal(layers[0], frame);
        albedo = sampleTerrainLayerAlbedo(layers[0], frame).rgb * terrainTint[layers[0]].rgb;
        normal = normalRoughness.xyz;
        roughness = normalRoughness.a * terrainTiling[layers[0]].z;
        metallic = terrainTiling[layers[0]].w;
        total = 1.0;
    }
    TerrainSurface surface = terrainLayerSurface(albedo / total, normal, roughness / total, metallic / total);
    surface.occlusion = saturate(terrainUv2.y);
    return surface;
}

TerrainSurface sampleTerrainLayers(float2 terrainUv, float2 terrainUv2, float3 worldPosition, float3 worldDx, float3 worldDy,
                                   float3 geometricNormal, float4 worldTangent)
{
    const uint count = min(uint(terrainParameters.x + 0.5), kTerrainMaxLayers);
    const float heightBlend = terrainParameters.y;

    TerrainShadingFrame frame;
    frame.position = worldPosition;
    frame.dx = worldDx;
    frame.dy = worldDy;
    frame.normal = geometricNormal;
    // The same tangent frame as the standard material path (terrain tangents run along +X, like its UVs).
    frame.tangent = normalize(worldTangent.xyz);
    frame.bitangent = normalize(cross(geometricNormal, frame.tangent)) * worldTangent.w;

    if (terrainVertexLayers())
        return sampleVertexLayers(terrainUv, terrainUv2, frame, count);

    // Fast path: one layer. Most of a painted terrain lies inside one layer (open dust, rock faces), where no
    // blending is needed.
    uint only = kTerrainMaxLayers;
    float4 weights0 = 0.0, weights1 = 0.0;
    {
        // Weights change slowly across the terrain; the base level avoids blurring painted edges at a distance.
        weights0 = terrainWeights0.SampleLevel(terrainUv, 0.0);
        weights1 = terrainWeights1.SampleLevel(terrainUv, 0.0);
        [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
            if (layer < count && terrainWeight(weights0, weights1, layer) >= 1.0 - kTerrainMinimumWeight)
                only = layer;
    }
    if (only < kTerrainMaxLayers || count <= 1)
    {
        const uint layer = only < kTerrainMaxLayers ? only : 0;
        const float4 normalRoughness = sampleTerrainLayerNormal(layer, frame);
        return terrainLayerSurface(sampleTerrainLayerAlbedo(layer, frame).rgb * terrainTint[layer].rgb, normalRoughness.xyz,
                                   normalRoughness.a * terrainTiling[layer].z, terrainTiling[layer].w);
    }

    // Blend factors: the painted weights, or with height blending the layers whose height plus weight comes
    // within `heightBlend` of the highest (the higher surface shows through the transition).
    float blend[kTerrainMaxLayers];
    float4 albedoSample[kTerrainMaxLayers];
    uint sampledAlbedo = 0;
    float top = -1.0e9;
    [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
    {
        const float weight = layer < count ? terrainWeight(weights0, weights1, layer) : 0.0;
        blend[layer] = weight;
        albedoSample[layer] = 0.0;
        if (heightBlend > 0.0 && weight > kTerrainMinimumWeight)
        {
            albedoSample[layer] = sampleTerrainLayerAlbedo(layer, frame);
            sampledAlbedo |= 1u << layer;
            blend[layer] = weight + albedoSample[layer].a;
            top = max(top, blend[layer]);
        }
    }
    if (heightBlend > 0.0)
        [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
            blend[layer] = blend[layer] > kTerrainMinimumWeight ? max(blend[layer] - (top - heightBlend), 0.0) : 0.0;

    // Shade only the strongest layers (usually all of them: few points have more).
    uint shaded = 0;
    uint present = 0;
    [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
        if (blend[layer] > kTerrainMinimumWeight)
        {
            shaded |= 1u << layer;
            ++present;
        }
    if (present > kTerrainShadedLayers)
        shaded = 0;
    [unroll] for (uint pick = 0; present > kTerrainShadedLayers && pick < kTerrainShadedLayers; ++pick)
    {
        uint best = kTerrainMaxLayers;
        float bestBlend = kTerrainMinimumWeight;
        [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
            if ((shaded & (1u << layer)) == 0 && blend[layer] > bestBlend)
            {
                best = layer;
                bestBlend = blend[layer];
            }
        if (best < kTerrainMaxLayers)
            shaded |= 1u << best;
    }
    float total = 0.0;
    [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
        total += (shaded & (1u << layer)) != 0 ? blend[layer] : 0.0;
    // Unpainted texels show the first layer.
    if (shaded == 0)
    {
        shaded = 1;
        blend[0] = 1.0;
        total = 1.0;
    }

    float3 albedo = 0.0;
    float3 normal = 0.0;
    float roughness = 0.0;
    float metallic = 0.0;
    [unroll] for (uint layer = 0; layer < kTerrainMaxLayers; ++layer)
    {
        if ((shaded & (1u << layer)) == 0)
            continue;
        const float amount = blend[layer] / total;
        const float4 layerAlbedo = (sampledAlbedo & (1u << layer)) != 0 ? albedoSample[layer] : sampleTerrainLayerAlbedo(layer, frame);
        albedo += layerAlbedo.rgb * terrainTint[layer].rgb * amount;
        const float4 normalRoughness = sampleTerrainLayerNormal(layer, frame);
        normal += normalRoughness.xyz * amount;
        roughness += normalRoughness.a * terrainTiling[layer].z * amount;
        metallic += terrainTiling[layer].w * amount;
    }
    return terrainLayerSurface(albedo, normal, roughness, metallic);
}

// ---- ground cover -----------------------------------------------------------------------------------------------
// Each cover is one detail grass layer (render::TerrainGroundCover, DetailGrassGroundCover). Where the grass grows
// (its terrain layer's weight past the threshold, the slope, the height band and its bare patches, as
// DetailGrassGenerate.slang decides) the ground takes the blades' colour, as far as the blades would hide it seen from
// the camera's elevation over the ground, fading in as the grass fades out toward its draw distance. Patches use the
// grass's own noise, so dry and bare patches carry on past the grass; once a patch shrinks to a few pixels its mean
// takes over, which is cheaper and does not shimmer. Pixels nearer than every cover's fade skip it all.

// DetailGrassGenerate.slang valueNoise with the layer's seed.
float terrainCoverNoise(float2 position, uint seed)
{
    const int2 cell = int2(floor(position));
    float2 t = position - float2(cell);
    t = t * t * (3.0 - 2.0 * t);
    const float a = detailGrassUnit(detailGrassHash(cell.x, cell.y, seed, PLUTO_DETAIL_GRASS_SALT_PATCH));
    const float b = detailGrassUnit(detailGrassHash(cell.x + 1, cell.y, seed, PLUTO_DETAIL_GRASS_SALT_PATCH));
    const float c = detailGrassUnit(detailGrassHash(cell.x, cell.y + 1, seed, PLUTO_DETAIL_GRASS_SALT_PATCH));
    const float d = detailGrassUnit(detailGrassHash(cell.x + 1, cell.y + 1, seed, PLUTO_DETAIL_GRASS_SALT_PATCH));
    return lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);
}

// render::kTerrainGroundCoverMinSine.
static const float kTerrainGroundCoverMinSine = 0.02;

// `albedo` is the ground's final colour (layers or macro, times the material colour); `normal` the geometric normal.
void applyTerrainGroundCover(float2 terrainUv, float3 worldPosition, float3 worldDx, float3 worldDy, float3 normal,
                             float3 toCamera, float cameraDistance, inout float3 albedo, inout float roughness,
                             inout float occlusion)
{
    const uint count = min(uint(terrainCover.x + 0.5), kTerrainMaxGroundCover);
    const float scale = terrainCover.y;
    if (count == 0 || terrainVertexLayers() || (scale > 0.0 && cameraDistance < terrainCover.z * scale))
        return;
    const float4 weights0 = terrainWeights0.SampleLevel(terrainUv, 0.0);
    const float4 weights1 = terrainWeights1.SampleLevel(terrainUv, 0.0);
    // The blades hide the ground by their side area times the cotangent of the view's elevation, plus their top area.
    const float elevation = max(dot(normal, toCamera), kTerrainGroundCoverMinSine);
    const float cotangent = sqrt(saturate(1.0 - elevation * elevation)) / elevation;
    // The pixel's footprint on the ground, in metres.
    const float footprint = max(length(worldDx), length(worldDy));
    [loop]
    for (uint cover = 0; cover < count; ++cover)
    {
        const uint base = cover * kTerrainGroundCoverVectors;
        const float4 look = terrainCoverData[base];         // rgb colour, w dry share
        const float4 dryLook = terrainCoverData[base + 1];  // rgb dry colour, w roughness
        const float4 where = terrainCoverData[base + 2];    // x terrain layer + 1 (0 everywhere) | excluded layer bits << 4, y threshold, z cos max slope, w cos fade end
        const float4 band = terrainCoverData[base + 3];     // x min altitude, y max altitude, z altitude fade, w bare share
        const float4 extent = terrainCoverData[base + 4];   // x 1 / patch size, y side depth, z top depth, w draw distance (m)
        const float4 shade = terrainCoverData[base + 5];    // x root tint toward the ground, y mean occlusion, zw seed (16 bits each)

        // In as the grass shrinks away over the last fifth of its draw distance (DetailGrassGenerate.slang).
        const float drawDistance = extent.w * scale;
        const float fade = scale > 0.0
            ? saturate((cameraDistance - drawDistance * (1.0 - PLUTO_DETAIL_GRASS_DISTANCE_FADE)) /
                       max(PLUTO_DETAIL_GRASS_DISTANCE_FADE * drawDistance, 1.0e-3))
            : 1.0;
        float mask = fade;
        const uint code = uint(where.x + 0.5);
        if ((code & 15u) != 0u)
            mask *= saturate((terrainWeight(weights0, weights1, (code & 15u) - 1u) - where.y) / max(1.0 - where.y, 1.0e-4));
        // Layers it keeps off (streets, paving): their weight takes it away.
        const uint excluded = code >> 4u;
        if (excluded != 0u)
        {
            float away = 0.0;
            for (uint layer = 0; layer < 8u; ++layer)
                if ((excluded >> layer) & 1u)
                    away += terrainWeight(weights0, weights1, layer);
            mask *= saturate(1.0 - away);
        }
        mask *= saturate((normal.y - where.z) / max(where.w - where.z, 1.0e-4));
        const float altitudeFade = max(band.z, 1.0e-3);
        mask *= saturate((worldPosition.y - band.x) / altitudeFade + 1.0) * saturate((band.y - worldPosition.y) / altitudeFade + 1.0);
        if (mask <= 0.0)
            continue;

        // Patches a pixel spans a quarter of keep their shapes; by half a patch a pixel shows their mean.
        const float patchDetail = saturate(2.0 - 4.0 * footprint * extent.x);
        const uint seed = uint(shade.z + 0.5) | (uint(shade.w + 0.5) << 16u);
        const float2 patch = worldPosition.xz * extent.x;
        float bare = 1.0 - band.w;
        if (band.w > 0.0 && patchDetail > 0.0)
            bare = lerp(bare, smoothstep(band.w - 0.08, band.w + 0.08, terrainCoverNoise(patch + float2(53.7, 19.3), seed)), patchDetail);
        float dryness = look.w;
        if (look.w > 0.0 && look.w < 1.0 && patchDetail > 0.0)
        {
            const float noise = 0.65 * terrainCoverNoise(patch, seed) + 0.35 * terrainCoverNoise(patch * 2.3 + 17.1, seed);
            dryness = lerp(dryness, smoothstep(1.0 - look.w - 0.12, 1.0 - look.w + 0.12, noise), patchDetail);
        }

        const float share = mask * bare * (1.0 - exp(-(extent.y * cotangent + extent.z)));
        const float3 blades = lerp(look.rgb, dryLook.rgb, dryness);
        albedo = lerp(albedo, lerp(blades, albedo, shade.x), share);
        roughness = lerp(roughness, dryLook.w, share);
        occlusion *= lerp(1.0, shade.y, share);
    }
}
