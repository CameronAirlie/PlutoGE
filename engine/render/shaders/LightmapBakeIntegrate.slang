// The GPU lightmap integrator (GpuLightmapBaker.h): one thread per texel, the CPU kernel's Integrator
// (scene/src/lightmap/LightmapBake.cpp) and light evaluation (scene/src/bake/BakeKernel.cpp) line for line, traced with
// hardware ray queries. The hashes and sample sequences are the CPU's, so the two agree within float rounding wherever
// they find the same hits. Shader-graph materials run their bytecode in the renderer's interpreter, with the material
// prologue and texture sampling of EvaluateMaterialShaderGraph (ShaderGraphCpu.cpp).
//
// Buffers are arrays of 16-byte elements in the C++ structs' layouts (GpuLightmapBaker.h), so no packing rules apply.

[[vk::binding(0, 0)]] StructuredBuffer<uint4> parameters : register(t0, space0);
[[vk::binding(1, 0)]] StructuredBuffer<uint4> texels : register(t1, space0);         // GpuBakeTexel: 3 each
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> results : register(u2, space0);     // GpuBakeTexelResult: 5 each
[[vk::binding(3, 0)]] StructuredBuffer<uint4> vertices : register(t3, space0);       // GpuBakeVertex: 2 each
[[vk::binding(4, 0)]] StructuredBuffer<uint4> materials : register(t4, space0);      // GpuBakeMaterial: 3 each
[[vk::binding(5, 0)]] RaytracingAccelerationStructure scene : register(t5, space0);
[[vk::binding(6, 0)]] StructuredBuffer<uint4> textures : register(t6, space0);       // GpuBakeTexture
[[vk::binding(7, 0)]] StructuredBuffer<uint> pixels : register(t7, space0);
[[vk::binding(8, 0)]] StructuredBuffer<float4> graphUv2 : register(t8, space0);      // xy per graph triangle corner
[[vk::binding(9, 0)]] StructuredBuffer<uint4> lights : register(t9, space0);         // GpuBakeLight: 5 each
[[vk::binding(10, 0)]] StructuredBuffer<float4> sky : register(t10, space0);
[[vk::binding(11, 0)]] StructuredBuffer<float4> skyDirections : register(t11, space0);
[[vk::binding(12, 0)]] StructuredBuffer<uint4> graphMaterials : register(t12, space0); // GpuBakeGraphMaterial: 11 each

// The graph interpreter, with this shader's texture hook.
float4 shaderGraphTexture(int slot, float2 uv);
#include "ShaderGraphEvaluation.slang"
[[vk::binding(13, 0)]] StructuredBuffer<ShaderGraphData> graphPrograms : register(t13, space0);

static const float kPi = 3.14159265358979;
static const float kMinRayHitDistance = 0.0000001;
static const float kFarDistance = 1.0e30;
static const uint kMaskAll = 0xFFu;
static const uint kMaskCastsShadow = 0x2u; // only shadow-casting buckets carry it
static const uint kNoTexture = 0xFFFFFFFFu;
static const uint kMaterialGraph = 1u;
static const uint kMaterialUnlit = 2u;
static const uint kLightDirectional = 0u;
static const uint kLightSpot = 2u;

// parameters[0]: first texel of the dispatch, texel count, light count, shadow mask light (~0: none)
// parameters[1]: indirect samples, sky directions, bounces, direct shadow samples
// parameters[2]: bounce strength (float bits), keep direction, sky resolution, bilinear sky
// parameters[3]: each bucket's first triangle
// parameters[4]: this pass's sky directions (first, count) and indirect samples (first, count)
// parameters[5].x: pass flags (kPassFirst: direct light and the mask, and the sums start at 0; kPassLast: the sums
// become the results)
uint firstTexel() { return parameters[0].x; }
uint texelCount() { return parameters[0].y; }
uint lightCount() { return parameters[0].z; }
uint shadowMaskLight() { return parameters[0].w; }
uint indirectSamples() { return parameters[1].x; }
uint skyDirectionCount() { return parameters[1].y; }
int bounces() { return int(parameters[1].z); }
int directShadowSamples() { return int(parameters[1].w); }
float bounceStrength() { return asfloat(parameters[2].x); }
bool keepDirection() { return parameters[2].y != 0u; }
uint bucketFirstTriangle(uint bucket) { return parameters[3][bucket]; }
uint passSkyFirst() { return parameters[4].x; }
uint passSkyCount() { return parameters[4].y; }
uint passSampleFirst() { return parameters[4].z; }
uint passSampleCount() { return parameters[4].w; }
static const uint kPassFirst = 1u;
static const uint kPassLast = 2u;
bool isFirstPass() { return (parameters[5].x & kPassFirst) != 0u; }
bool isLastPass() { return (parameters[5].x & kPassLast) != 0u; }

// ---- Sequences (LightmapBake.cpp) ----

uint hashValue(uint value)
{
    value ^= value >> 16; value *= 0x7feb352du;
    value ^= value >> 15; value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}
float radicalInverse(uint bits) { return float(reversebits(bits)) * 2.3283064365386963e-10; }
float unitValue(uint value) { return float(hashValue(value) >> 8) / float(1u << 24); }
float luminance(float3 value) { return dot(value, float3(0.2126, 0.7152, 0.0722)); }
float sampleMeanVariance(float sum, float squares, uint count)
{
    if (count < 2u)
        return 0.0;
    const float n = float(count), mean = sum / n;
    return max(squares / n - mean * mean, 0.0) / (n - 1.0);
}

void buildTangentBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
    const float3 referenceAxis = abs(normal.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    tangent = normalize(cross(referenceAxis, normal));
    bitangent = normalize(cross(normal, tangent));
}

float3 cosineDirection(float3 normal, float u, float v)
{
    float3 tangent, bitangent;
    buildTangentBasis(normal, tangent, bitangent);
    const float radius = sqrt(u);
    const float angle = 2.0 * kPi * v;
    return normalize(tangent * (radius * cos(angle)) + bitangent * (radius * sin(angle)) + normal * sqrt(max(0.0, 1.0 - u)));
}

// ---- Triangles ----

struct Triangle
{
    float3 positions[3];
    float3 normals[3];
    float2 uvs[3];
    uint material;
    uint graph;
};

float3 decodeNormal(float2 encoded)
{
    float3 normal = float3(encoded, 1.0 - abs(encoded.x) - abs(encoded.y));
    if (normal.z < 0.0)
        normal.xy = (1.0 - abs(normal.yx)) * float2(normal.x >= 0.0 ? 1.0 : -1.0, normal.y >= 0.0 ? 1.0 : -1.0);
    return normalize(normal);
}

Triangle loadTriangle(uint index)
{
    Triangle triangle;
    uint words[3];
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint4 first = vertices[(index * 3u + corner) * 2u];
        const uint4 second = vertices[(index * 3u + corner) * 2u + 1u];
        triangle.positions[corner] = asfloat(first.xyz);
        triangle.uvs[corner] = float2(asfloat(first.w), asfloat(second.x));
        triangle.normals[corner] = decodeNormal(asfloat(second.yz));
        words[corner] = second.w;
    }
    triangle.material = words[0];
    triangle.graph = words[1];
    return triangle;
}

float3 triangleNormal(Triangle triangle)
{
    const float3 normal = cross(triangle.positions[1] - triangle.positions[0], triangle.positions[2] - triangle.positions[0]);
    const float lengthSq = dot(normal, normal);
    return lengthSq <= 1e-10 ? float3(0.0, 1.0, 0.0) : normalize(normal);
}

float3 normalizeOr(float3 value, float3 fallback)
{
    const float lengthSq = dot(value, value);
    return (isinf(lengthSq) || isnan(lengthSq) || lengthSq <= 1e-10) ? fallback : value / sqrt(lengthSq);
}

float rayEpsilon(Triangle triangle)
{
    const float averageEdge = (length(triangle.positions[1] - triangle.positions[0]) + length(triangle.positions[2] - triangle.positions[1]) +
                               length(triangle.positions[0] - triangle.positions[2])) / 3.0;
    float largest = 1.0;
    for (uint corner = 0; corner < 3; ++corner)
    {
        const float3 magnitude = abs(triangle.positions[corner]);
        largest = max(largest, max(magnitude.x, max(magnitude.y, magnitude.z)));
    }
    return max(max(averageEdge * 1e-4, largest * 1.1920928955078125e-7 * 8.0), kMinRayHitDistance);
}

// The shading normal of a triangle without a graph (ResolveInterpolatedNormal).
float3 interpolatedNormal(Triangle triangle, float3 barycentric)
{
    const float3 geometric = triangleNormal(triangle);
    const float3 interpolated = triangle.normals[0] * barycentric.x + triangle.normals[1] * barycentric.y + triangle.normals[2] * barycentric.z;
    const float lengthSq = dot(interpolated, interpolated);
    if (lengthSq <= 1e-10)
        return geometric;
    float3 shading = interpolated / sqrt(lengthSq);
    if (dot(shading, geometric) < 0.0)
        shading = -shading;
    return shading;
}

// ---- Materials (BakeKernel.cpp SampleCpuTexture / SampleCpuTextureAlpha) ----

float4 readPixel(uint4 texture, int x, int y)
{
    const uint packed = pixels[texture.x + uint(x) + uint(y) * texture.y];
    return float4(float(packed & 0xFFu), float((packed >> 8) & 0xFFu), float((packed >> 16) & 0xFFu), float(packed >> 24)) / 255.0;
}

float4 sampleTexture(uint textureIndex, float2 uv)
{
    const uint4 texture = textures[textureIndex];
    const int width = int(texture.y), height = int(texture.z);
    uv = frac(uv);
    const float texelX = uv.x * float(width - 1);
    const float texelY = uv.y * float(height - 1);
    const int x0 = clamp(int(floor(texelX)), 0, width - 1);
    const int y0 = clamp(int(floor(texelY)), 0, height - 1);
    const int x1 = min(x0 + 1, width - 1);
    const int y1 = min(y0 + 1, height - 1);
    const float fx = texelX - float(x0);
    const float fy = texelY - float(y0);
    return lerp(lerp(readPixel(texture, x0, y0), readPixel(texture, x1, y0), fx),
                lerp(readPixel(texture, x0, y1), readPixel(texture, x1, y1), fx), fy);
}

float2 interpolatedUv(Triangle triangle, float3 barycentric)
{
    return triangle.uvs[0] * barycentric.x + triangle.uvs[1] * barycentric.y + triangle.uvs[2] * barycentric.z;
}

// ---- Shader graphs (ShaderGraphCpu.cpp EvaluateMaterialShaderGraph) ----

static uint gGraphMaterial = 0u; // the graph material shaderGraphTexture reads

float4 graphTexel(uint4 texture, int x, int y, uint mode, bool linearize)
{
    const int width = int(texture.y), height = int(texture.z);
    const int column = mode >= 2u ? clamp(x, 0, width - 1) : (x % width + width) % width;
    const int row = mode >= 2u ? clamp(y, 0, height - 1) : (y % height + height) % height;
    float4 color = readPixel(texture, column, row);
    if (linearize)
        for (int channel = 0; channel < 3; ++channel)
            color[channel] = color[channel] <= 0.04045 ? color[channel] / 12.92 : pow((color[channel] + 0.055) / 1.055, 2.4);
    return color;
}

float4 sampleGraphTexture(uint index, uint mode, bool linearize, float2 uv)
{
    const uint4 texture = textures[index];
    const float2 p = (mode >= 2u ? clamp(uv, float2(0.0, 0.0), float2(1.0, 1.0)) : frac(uv)) * float2(float(texture.y), float(texture.z)) - 0.5;
    const float2 f = frac(p);
    const int x = int(floor(p.x)), y = int(floor(p.y));
    if ((mode & 1u) != 0u)
        return graphTexel(texture, int(floor(p.x + 0.5)), int(floor(p.y + 0.5)), mode, linearize);
    return lerp(lerp(graphTexel(texture, x, y, mode, linearize), graphTexel(texture, x + 1, y, mode, linearize), f.x),
                lerp(graphTexel(texture, x, y + 1, mode, linearize), graphTexel(texture, x + 1, y + 1, mode, linearize), f.x), f.y);
}

// Sampler slots as the CPU's: 0-3 the material's maps, 4-7 graph textures, 10 emission. Missing maps read white
// (normal maps flat).
float4 shaderGraphTexture(int slot, float2 uv)
{
    const uint base = gGraphMaterial * 11u;
    uint index = kNoTexture, mode = 0u;
    if (slot >= 0 && slot < 4)
        index = graphMaterials[base + 3u][slot];
    else if (slot >= 4 && slot < 8)
    {
        index = graphMaterials[base + 4u][slot - 4];
        mode = graphMaterials[base + 6u][slot - 4];
    }
    else if (slot == 10)
        index = graphMaterials[base + 5u].x;
    if (index == kNoTexture)
        return slot == 1 ? float4(0.5, 0.5, 1.0, 1.0) : float4(1.0);
    const bool linearize = slot == 0 || (slot == 10 && graphMaterials[base + 7u].y == 0u);
    return sampleGraphTexture(index, mode, linearize, uv);
}

float2 shaderGraphScreenUV(float3 worldPosition) { return float2(0.0, 0.0); } // bakes have no screen

struct GraphSurface
{
    float4 color;
    float3 normal;
    float3 emission;
};

// A graph material at a hit (SampleBakeGraph): the material prologue, then the program.
GraphSurface evaluateGraph(Triangle triangle, float3 barycentric, uint graph)
{
    gGraphMaterial = graph;
    const uint base = graph * 11u;
    const float3 worldPosition = triangle.positions[0] * barycentric.x + triangle.positions[1] * barycentric.y +
                                 triangle.positions[2] * barycentric.z;
    const float2 uv = triangle.uvs[0] * barycentric.x + triangle.uvs[1] * barycentric.y + triangle.uvs[2] * barycentric.z;
    float2 uv2 = float2(0.0, 0.0);
    if (triangle.graph != 0xFFFFFFFFu)
        uv2 = graphUv2[triangle.graph].xy * barycentric.x + graphUv2[triangle.graph + 1u].xy * barycentric.y +
              graphUv2[triangle.graph + 2u].xy * barycentric.z;
    const float3 worldNormal = normalizeOr(triangle.normals[0] * barycentric.x + triangle.normals[1] * barycentric.y +
                                           triangle.normals[2] * barycentric.z, float3(0.0, 0.0, 1.0));
    GraphSurface surface;
    surface.color = asfloat(graphMaterials[base]);
    surface.emission = asfloat(graphMaterials[base + 1u].xyz);
    const float time = asfloat(graphMaterials[base + 1u].w);
    const float4 metallicRoughness = asfloat(graphMaterials[base + 2u]);
    float metallic = metallicRoughness.x, roughness = metallicRoughness.y;
    surface.normal = worldNormal;
    const float4 albedoSample = shaderGraphTexture(0, uv);
    surface.color *= albedoSample;
    const uint4 emissionInfo = graphMaterials[base + 7u];
    float3 emissionSample = emissionInfo.z != 0u ? shaderGraphTexture(10, emissionInfo.x == 1u ? uv2 : uv).rgb : albedoSample.rgb;
    if (emissionInfo.z != 0u && emissionInfo.y != 0u)
    {
        float3 mapped = float3(0.0);
        for (uint channel = 0; channel < 3; ++channel)
        {
            const float4 weights = asfloat(graphMaterials[base + 8u + channel]);
            mapped += emissionSample[channel] * weights.rgb * weights.w;
        }
        emissionSample = mapped;
    }
    surface.emission *= emissionSample;
    if (graphMaterials[base + 3u].z != kNoTexture)
        metallic *= shaderGraphTexture(2, uv)[int(metallicRoughness.z)];
    if (graphMaterials[base + 3u].w != kNoTexture)
        roughness *= shaderGraphTexture(3, uv)[int(metallicRoughness.w)];
    evaluateShaderGraph(graphPrograms[graph], worldPosition, worldNormal, worldNormal, time, uv, surface.color, surface.normal,
                        metallic, roughness, surface.emission);
    return surface;
}

// The alpha masked triangles are tested against (SampleTriangleAlpha): graph alpha, or base alpha times the texture's.
bool passesAlphaTest(uint triangleIndex, float2 hitBarycentrics)
{
    const Triangle triangle = loadTriangle(triangleIndex);
    const float3 barycentric = float3(1.0 - hitBarycentrics.x - hitBarycentrics.y, hitBarycentrics.x, hitBarycentrics.y);
    const uint4 base = materials[triangle.material * 3u];
    const uint4 emission = materials[triangle.material * 3u + 1u];
    const uint4 info = materials[triangle.material * 3u + 2u];
    float alpha;
    if ((info.y & kMaterialGraph) != 0u)
        alpha = evaluateGraph(triangle, barycentric, info.z).color.a;
    else
    {
        alpha = asfloat(base.w);
        if (info.x != kNoTexture)
            alpha *= sampleTexture(info.x, interpolatedUv(triangle, barycentric)).a;
    }
    return alpha >= asfloat(emission.w);
}

struct Surface
{
    float3 albedo;
    float3 emission;
    float3 shadingNormal; // ResolveInterpolatedNormal
    bool unlit;
};

// What a hit reflects and emits (LightmapBake.cpp SampleSurface), and its shading normal.
Surface sampleSurface(Triangle triangle, float3 barycentric)
{
    const uint4 base = materials[triangle.material * 3u];
    const uint4 emission = materials[triangle.material * 3u + 1u];
    const uint4 info = materials[triangle.material * 3u + 2u];
    Surface surface;
    surface.unlit = false;
    if ((info.y & kMaterialGraph) != 0u)
    {
        const GraphSurface graph = evaluateGraph(triangle, barycentric, info.z);
        surface.albedo = graph.color.rgb;
        surface.emission = asfloat(emission.xyz) * surface.albedo;
        if ((info.y & kMaterialUnlit) != 0u)
        {
            surface.unlit = true;
            surface.emission = graph.color.rgb;
        }
        surface.emission += graph.emission;
        surface.shadingNormal = normalizeOr(graph.normal, triangleNormal(triangle));
        return surface;
    }
    surface.albedo = asfloat(base.xyz);
    if (info.x != kNoTexture)
        surface.albedo *= sampleTexture(info.x, interpolatedUv(triangle, barycentric)).rgb;
    surface.emission = asfloat(emission.xyz) * surface.albedo;
    surface.shadingNormal = interpolatedNormal(triangle, barycentric);
    return surface;
}

// ---- Tracing ----

uint hitTriangle(uint bucket, uint primitive) { return bucketFirstTriangle(bucket) + primitive; }

struct Hit
{
    bool found;
    uint triangle;
    float3 barycentric;
    float distance;
};

// The closest accepted hit within maxDistance (TraceScene): masked triangles alpha tested, every triangle seen.
Hit traceClosestWithin(float3 origin, float3 direction, float maxDistance)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = kMinRayHitDistance;
    ray.TMax = min(maxDistance, kFarDistance);
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, kMaskAll, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            passesAlphaTest(hitTriangle(query.CandidateInstanceID(), query.CandidatePrimitiveIndex()), query.CandidateTriangleBarycentrics()))
            query.CommitNonOpaqueTriangleHit();
    }
    Hit hit;
    hit.found = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    hit.triangle = 0u;
    hit.barycentric = float3(0.0);
    hit.distance = maxDistance;
    if (hit.found)
    {
        hit.triangle = hitTriangle(query.CommittedInstanceID(), query.CommittedPrimitiveIndex());
        const float2 uv = query.CommittedTriangleBarycentrics();
        hit.barycentric = float3(1.0 - uv.x - uv.y, uv.x, uv.y);
        hit.distance = query.CommittedRayT();
    }
    return hit;
}

Hit traceClosest(float3 origin, float3 direction) { return traceClosestWithin(origin, direction, kFarDistance); }

// Whether an accepted hit lies within maxDistance (TraceOcclusion). Shadow rays skip triangles that cast no shadow.
bool traceOcclusion(float3 origin, float3 direction, float maxDistance, bool shadowRay)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = kMinRayHitDistance;
    ray.TMax = min(maxDistance, kFarDistance);
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, shadowRay ? kMaskCastsShadow : kMaskAll, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            passesAlphaTest(hitTriangle(query.CandidateInstanceID(), query.CandidatePrimitiveIndex()), query.CandidateTriangleBarycentrics()))
            query.CommitNonOpaqueTriangleHit();
    }
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// ---- Sky (BakeEnvironment::Radiance's face layout) ----

float3 skyTexel(uint resolution, uint face, int x, int y)
{
    return sky[(face * resolution + uint(y)) * resolution + uint(x)].rgb;
}

float3 skyRadiance(float3 d)
{
    const uint resolution = parameters[2].z;
    if (resolution == 0u)
        return float3(0.0);
    const float3 a = abs(d);
    uint face;
    float2 uv;
    if (a.x >= a.y && a.x >= a.z) { face = d.x >= 0.0 ? 0u : 1u; uv = float2(d.x >= 0.0 ? -d.z : d.z, -d.y) / a.x; }
    else if (a.y >= a.z) { face = d.y >= 0.0 ? 2u : 3u; uv = float2(d.x, d.y >= 0.0 ? d.z : -d.z) / a.y; }
    else { face = d.z >= 0.0 ? 4u : 5u; uv = float2(d.z >= 0.0 ? d.x : -d.x, -d.y) / a.z; }
    const int last = int(resolution) - 1;
    if (parameters[2].w == 0u)
    {
        const int2 xy = clamp(int2((uv * 0.5 + 0.5) * float(resolution)), int2(0, 0), int2(last, last));
        return skyTexel(resolution, face, xy.x, xy.y);
    }
    const float2 texel = clamp((uv * 0.5 + 0.5) * float(resolution) - 0.5, float2(0.0, 0.0), float2(float(last), float(last)));
    const int2 low = int2(floor(texel));
    const int2 high = min(low + 1, int2(last, last));
    const float2 f = texel - float2(low);
    return lerp(lerp(skyTexel(resolution, face, low.x, low.y), skyTexel(resolution, face, high.x, low.y), f.x),
                lerp(skyTexel(resolution, face, low.x, high.y), skyTexel(resolution, face, high.x, high.y), f.x), f.y);
}

// ---- Lights (BakeKernel.cpp) ----

struct Light
{
    float3 position;
    float range;
    float3 color;
    float intensity;
    float3 direction;
    float softness;
    float2 spotCosines;
    uint type;
    bool castsShadows;
    bool baked;
};

Light loadLight(uint index)
{
    Light light;
    const uint4 a = lights[index * 5u], b = lights[index * 5u + 1u], c = lights[index * 5u + 2u], d = lights[index * 5u + 3u];
    const uint4 info = lights[index * 5u + 4u];
    light.position = asfloat(a.xyz);
    light.range = asfloat(a.w);
    light.color = asfloat(b.xyz);
    light.intensity = asfloat(b.w);
    light.direction = asfloat(c.xyz);
    light.softness = asfloat(c.w);
    light.spotCosines = asfloat(d.xy);
    light.type = info.x;
    light.castsShadows = info.y != 0u;
    light.baked = info.z != 0u;
    return light;
}

struct LightPath
{
    float3 direction;
    float maxDistance;
    float attenuation;
};

float localLightAttenuation(float distance, float range)
{
    if (!(range > 0.0) || distance >= range)
        return 0.0;
    const float t = clamp((distance / range - 0.9) * 10.0, 0.0, 1.0);
    return (1.0 - t * t * (3.0 - 2.0 * t)) / max(distance * distance, 0.0001);
}

LightPath resolveLightPath(Light light, float3 position, float epsilon)
{
    LightPath path;
    path.direction = float3(0.0, 1.0, 0.0);
    path.maxDistance = kFarDistance;
    path.attenuation = 1.0;
    if (light.type == kLightDirectional)
    {
        path.direction = -light.direction;
        return path;
    }
    const float3 toLight = light.position - position;
    const float lightDistance = length(toLight);
    if (lightDistance <= 1e-4 || light.range <= 1e-4 || lightDistance >= light.range)
    {
        path.attenuation = 0.0;
        return path;
    }
    path.direction = toLight / lightDistance;
    path.maxDistance = max(lightDistance - epsilon, epsilon);
    path.attenuation = localLightAttenuation(lightDistance, light.range);
    if (light.type == kLightSpot)
    {
        const float coneFactor = dot(-path.direction, light.direction);
        path.attenuation *= smoothstep(light.spotCosines.x, max(light.spotCosines.y, light.spotCosines.x + 0.000001), coneFactor);
    }
    return path;
}

float traceLightVisibility(Light light, float3 rayOrigin, LightPath path, int shadowSamples, bool forceOcclusion)
{
    const bool honourShadowOptOut = !forceOcclusion || light.type != kLightDirectional;
    if (!light.castsShadows && !forceOcclusion)
        return 1.0;
    const int rayCount = light.type == kLightDirectional && light.softness > 0.001 ? clamp(shadowSamples, 1, 256) : 1;
    if (rayCount == 1)
        return traceOcclusion(rayOrigin, path.direction, path.maxDistance, honourShadowOptOut) ? 0.0 : 1.0;
    float3 tangent, bitangent;
    buildTangentBasis(path.direction, tangent, bitangent);
    const float angularRadius = min(0.0015 * light.softness, 0.012);
    int visible = 0;
    for (int index = 0; index < rayCount; ++index)
    {
        const float unitRadius = sqrt((float(index) + 0.5) / float(rayCount));
        const float angle = float(index) * 2.39996322973;
        const float3 direction = normalize(path.direction + (tangent * cos(angle) + bitangent * sin(angle)) * (angularRadius * unitRadius));
        if (!traceOcclusion(rayOrigin, direction, path.maxDistance, honourShadowOptOut))
            ++visible;
    }
    return float(visible) / float(rayCount);
}

// A lightmap texel's view of a light, over its footprint (BakeKernel.cpp TraceBakeTexelLightVisibility): shadow rays
// from points on a disc of the texel's area, so a shadow edge through it gives the share it covers. Points the centre
// cannot reach along the surface are skipped.
float traceTexelLightVisibility(Light light, float3 position, float3 geometricNormal, float epsilon, float footprint,
                                int shadowSamples, bool forceOcclusion)
{
    const float3 centre = position + geometricNormal * epsilon;
    if (!(footprint > 0.0))
        return traceLightVisibility(light, centre, resolveLightPath(light, position, epsilon), shadowSamples, forceOcclusion);
    const bool honourShadowOptOut = !forceOcclusion || light.type != kLightDirectional;
    if (!light.castsShadows && !forceOcclusion)
        return 1.0;
    const int rayCount = clamp(shadowSamples, 1, 256);
    const bool soft = light.type == kLightDirectional && light.softness > 0.001;
    const float angularRadius = min(0.0015 * light.softness, 0.012);
    const float discRadius = footprint * 0.5641896;
    float3 surfaceTangent, surfaceBitangent;
    buildTangentBasis(geometricNormal, surfaceTangent, surfaceBitangent);
    int reached = 0, visible = 0;
    for (int index = 0; index < rayCount; ++index)
    {
        const float pointIndex = float(rayCount - 1 - index);
        const float pointRadius = discRadius * sqrt((pointIndex + 0.5) / float(rayCount));
        const float pointAngle = pointIndex * 2.39996322973;
        const float3 offset = (surfaceTangent * cos(pointAngle) + surfaceBitangent * sin(pointAngle)) * pointRadius;
        if (pointRadius > 1.0e-6 && traceOcclusion(centre, offset / pointRadius, pointRadius, false))
            continue;
        ++reached;
        const LightPath path = resolveLightPath(light, position + offset, epsilon);
        float3 direction = path.direction;
        if (soft)
        {
            float3 tangent, bitangent;
            buildTangentBasis(path.direction, tangent, bitangent);
            const float unitRadius = sqrt((float(index) + 0.5) / float(rayCount));
            const float angle = float(index) * 2.39996322973;
            direction = normalize(path.direction + (tangent * cos(angle) + bitangent * sin(angle)) * (angularRadius * unitRadius));
        }
        if (!traceOcclusion(centre + offset, direction, path.maxDistance, honourShadowOptOut))
            ++visible;
    }
    if (reached == 0)
        return traceLightVisibility(light, centre, resolveLightPath(light, position, epsilon), shadowSamples, forceOcclusion);
    return float(visible) / float(reached);
}

struct LightSample
{
    float3 irradiance;
    float visibility;
};

LightSample evaluateLight(Light light, float3 position, float3 shadingNormal, float3 geometricNormal, float epsilon,
                          int shadowSamples, bool forceOcclusion)
{
    LightSample sample;
    sample.irradiance = float3(0.0);
    sample.visibility = 0.0;
    const LightPath path = resolveLightPath(light, position, epsilon);
    const float ndotl = max(dot(shadingNormal, path.direction), 0.0);
    if (ndotl <= 0.0 || path.attenuation <= 0.0)
        return sample;
    sample.visibility = traceLightVisibility(light, position + geometricNormal * epsilon, path, shadowSamples, forceOcclusion);
    sample.irradiance = light.color * (light.intensity * path.attenuation * ndotl);
    return sample;
}

float3 staticLightIrradiance(float3 position, float3 shadingNormal, float3 geometricNormal, float epsilon)
{
    float3 irradiance = float3(0.0);
    for (uint index = 0; index < lightCount(); ++index)
    {
        const LightSample sample = evaluateLight(loadLight(index), position, shadingNormal, geometricNormal, epsilon, 1, true);
        irradiance += sample.irradiance * sample.visibility;
    }
    return irradiance;
}

// ---- Integration (LightmapBake.cpp Integrator) ----

float3 tracePath(float3 origin, float3 direction, uint seed)
{
    float3 radiance = float3(0.0), throughput = float3(1.0);
    const float strength = bounceStrength();
    for (int depth = 0;; ++depth)
    {
        const Hit hit = traceClosest(origin, direction);
        if (!hit.found)
        {
            radiance += throughput * skyRadiance(direction);
            break;
        }
        if (depth >= bounces())
            break;
        const Triangle triangle = loadTriangle(hit.triangle);
        const float3 geometric = triangleNormal(triangle);
        // The far side of a closed surface is inside geometry: no light comes from there.
        if (dot(geometric, direction) > 0.0)
            break;
        const float3 position = triangle.positions[0] * hit.barycentric.x + triangle.positions[1] * hit.barycentric.y +
                                triangle.positions[2] * hit.barycentric.z;
        const Surface surface = sampleSurface(triangle, hit.barycentric);
        float3 shading = surface.shadingNormal;
        if (dot(shading, geometric) < 0.0)
            shading = geometric;
        const float epsilon = rayEpsilon(triangle);
        float3 outgoing = surface.emission;
        if (!surface.unlit)
            outgoing += surface.albedo * staticLightIrradiance(position, shading, geometric, epsilon) / kPi;
        radiance += throughput * strength * outgoing;
        if (surface.unlit || depth + 1 >= bounces())
            break;
        throughput *= surface.albedo * strength;
        if (max(throughput.r, max(throughput.g, throughput.b)) < 0.001)
            break;
        origin = position + geometric * epsilon;
        const uint next = seed * 2654435761u + uint(depth) * 40503u;
        direction = cosineDirection(shading, unitValue(next), unitValue(next ^ 0x9e3779b9u));
    }
    return radiance;
}

// A point turned about `axis` (normalized) by `angle`: glm::rotate's matrix, applied.
float3 rotateAbout(float3 value, float3 axis, float angle)
{
    const float c = cos(angle), s = sin(angle);
    return value * c + cross(axis, value) * s + axis * (dot(axis, value) * (1.0 - c));
}

[numthreads(64, 1, 1)]
void integrateMain(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= texelCount())
        return;
    const uint slot = firstTexel() + thread.x;
    // Read as integers: the seed lane holds an index whose bits are a denormal float.
    const uint4 positionEpsilon = texels[slot * 3u];
    const uint4 normalSeed = texels[slot * 3u + 1u];
    const float3 position = asfloat(positionEpsilon.xyz);
    const float epsilon = asfloat(positionEpsilon.w);
    const float3 normal = asfloat(normalSeed.xyz);
    const uint texelIndex = normalSeed.w;
    const float3 geometricNormal = asfloat(texels[slot * 3u + 2u].xyz);
    const float footprint = asfloat(texels[slot * 3u + 2u].w);
    const float3 origin = position + geometricNormal * epsilon;

    // A texel's work is split into passes, each a share of its sky directions and gather samples, so that one
    // dispatch never runs longer than a share of a texel (a host keeping its frame rate). Between passes the texel's
    // result record holds running sums:
    //   [0] direct radiance, mask (final from the first pass)   [1] direct direction, indirect luminance squares
    //   [2] indirect radiance sum, sky share squares             [3] indirect direction sum, sky share sum
    //   [4] sky direction sum, visible count
    // Every sample's sequence depends only on its index, so the passes add up to the single loop of the CPU.
    const uint base = slot * 5u;
    float4 sums1 = float4(0.0), sums2 = float4(0.0), sums3 = float4(0.0), sums4 = float4(0.0);
    if (isFirstPass())
    {
        float3 directRadiance = float3(0.0), directDirection = float3(0.0);
        float shadowMask = 1.0;
        const uint maskLight = shadowMaskLight();
        for (uint index = 0; index < lightCount(); ++index)
        {
            const Light light = loadLight(index);
            if (light.baked)
            {
                // evaluateLight, with shadow rays over the texel's footprint (anti-aliased edges).
                const LightPath path = resolveLightPath(light, position, epsilon);
                const float ndotl = max(dot(normal, path.direction), 0.0);
                if (ndotl > 0.0 && path.attenuation > 0.0)
                {
                    const float visibility = traceTexelLightVisibility(light, position, geometricNormal, epsilon, footprint,
                                                                       directShadowSamples(), false);
                    const float3 radiance = light.color * (light.intensity * path.attenuation * ndotl) * visibility / kPi;
                    directRadiance += radiance;
                    if (keepDirection())
                        directDirection += luminance(radiance) * path.direction;
                }
            }
            if (index == maskLight)
                shadowMask = traceTexelLightVisibility(light, position, geometricNormal, epsilon, footprint, directShadowSamples(), false);
        }
        results[base] = float4(directRadiance, shadowMask);
        sums1.xyz = directDirection;
    }
    else
    {
        sums1 = results[base + 1u];
        sums2 = results[base + 2u];
        sums3 = results[base + 3u];
        sums4 = results[base + 4u];
    }

    // Sky visibility (IntegrateSkyVisibility): the direction set turned per texel.
    const uint directionCount = skyDirectionCount();
    if (passSkyCount() > 0u)
    {
        const uint seed = hashValue(texelIndex * 7919u + 17u);
        const float3 axis = normalize(float3(unitValue(seed), unitValue(seed ^ 0x51ed27u), unitValue(seed ^ 0x2c1b3cu)) - 0.5 + 1.0e-4);
        const float angle = 6.2831853 * unitValue(seed ^ 0x9e37u);
        const uint end = passSkyFirst() + passSkyCount();
        for (uint index = passSkyFirst(); index < end; ++index)
        {
            const float3 direction = rotateAbout(skyDirections[index].xyz, axis, angle);
            if (dot(direction, geometricNormal) <= 0.0)
                continue;
            if (!traceOcclusion(origin, direction, kFarDistance, false))
            {
                sums4 += float4(direction, 1.0);
                const float share = 1.0 + 2.0 * dot(direction, normal);
                sums3.w += share;
                sums2.w += share * share;
            }
        }
    }

    const uint samples = indirectSamples();
    if (passSampleCount() > 0u)
    {
        const uint seed = hashValue(texelIndex * 9781u + 1u);
        const float rotateU = unitValue(seed), rotateV = unitValue(seed ^ 0x68bc21ebu);
        const uint end = passSampleFirst() + passSampleCount();
        for (uint sample = passSampleFirst(); sample < end; ++sample)
        {
            float u = (float(sample) + 0.5) / float(samples) + rotateU;
            u -= floor(u);
            float v = radicalInverse(sample) + rotateV;
            v -= floor(v);
            const float3 direction = cosineDirection(normal, u, v);
            // A direction under the triangle's plane would start inside the surface.
            if (dot(direction, geometricNormal) <= 0.0)
                continue;
            const float3 radiance = tracePath(origin, direction, seed + sample * 7919u);
            const float value = luminance(radiance);
            sums2.xyz += radiance;
            if (keepDirection())
                sums3.xyz += value * direction;
            sums1.w += value * value;
        }
    }

    if (!isLastPass())
    {
        results[base + 1u] = sums1;
        results[base + 2u] = sums2;
        results[base + 3u] = sums3;
        results[base + 4u] = sums4;
        return;
    }
    float4 skyVisibility = float4(0.0, 0.0, 0.0, 1.0);
    float skyVariance = 0.0;
    if (directionCount > 0u)
    {
        skyVariance = sampleMeanVariance(sums3.w, sums2.w, directionCount);
        skyVisibility = float4(sums4.xyz * (2.0 / float(directionCount)), sums4.w / float(directionCount));
    }
    float3 indirectRadiance = float3(0.0), indirectDirection = float3(0.0);
    float indirectVariance = 0.0;
    if (samples > 0u)
    {
        indirectRadiance = sums2.xyz / float(samples);
        indirectDirection = sums3.xyz / float(samples);
        indirectVariance = sampleMeanVariance(luminance(sums2.xyz), sums1.w, samples);
    }
    results[base + 1u] = float4(sums1.xyz, indirectVariance);
    results[base + 2u] = float4(indirectRadiance, skyVariance);
    results[base + 3u] = float4(indirectDirection, 0.0);
    results[base + 4u] = skyVisibility;
}

// ---- Probe volumes (scene/src/SceneBaker.cpp BakeProbe, line for line) ----
//
// Parameters as the texels' where they mean the same; besides: [1].y the quadrature's direction count, [1].w the sun's
// shadow samples, [2].y live sky, [4].xy the pass's directions, [5].y clearance, [5].z the reach of placement and
// distance rays, [5].w how many directions carry environment radiance. `texels` holds a float4 per probe (where it
// starts); `skyDirections` (direction, environment) pairs, the 64 placement directions first; `results` a
// GpuProbeResult (74 float4) per probe.

static const uint kProbeRecord = 74u;
static const uint kPlacementDirections = 64u;
static const uint kProbeSh = 1u;          // 7 float4: 9 RGB coefficients, then the sun's visibility
static const uint kProbeSky = 8u;         // between passes: visible direction sum, visible count
static const uint kProbeIrradiance = 9u;  // between passes: weighted irradiance sum, weight sum
static const uint kProbeDistances = 10u;  // 16 float4
static const uint kProbeNormals = 26u;    // 48 float4

float probeClearance() { return asfloat(parameters[5].y); }
float probeMaxRay() { return asfloat(parameters[5].z); }
uint probeEnvironmentCount() { return parameters[5].w; }
bool probeLiveSky() { return parameters[2].y != 0u; }

uint countBackFaces(float3 position)
{
    uint backFaces = 0u;
    for (uint index = 0u; index < kPlacementDirections; ++index)
    {
        const float3 direction = skyDirections[index * 2u].xyz;
        const Hit hit = traceClosestWithin(position, direction, probeMaxRay());
        if (hit.found && dot(triangleNormal(loadTriangle(hit.triangle)), direction) > 0.0)
            ++backFaces;
    }
    return backFaces;
}

void shBasis(float3 d, out float basis[9])
{
    basis[0] = 0.282095;
    basis[1] = 0.488603 * d.y;
    basis[2] = 0.488603 * d.z;
    basis[3] = 0.488603 * d.x;
    basis[4] = 1.092548 * d.x * d.y;
    basis[5] = 1.092548 * d.y * d.z;
    basis[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    basis[7] = 1.092548 * d.x * d.z;
    basis[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}

float shBand(int coefficient) { return coefficient == 0 ? 3.14159265 : coefficient < 4 ? 2.0943951 : 0.78539816; }

[numthreads(64, 1, 1)]
void probeMain(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= texelCount())
        return;
    const uint slot = firstTexel() + thread.x;
    const uint base = slot * kProbeRecord;
    const float clearance = probeClearance();
    const float maxRay = probeMaxRay();
    float3 position;
    float sh[28];
    float4 sky = float4(0.0), irradiance = float4(0.0);
    if (isFirstPass())
    {
        position = asfloat(texels[slot].xyz);
        // Relocate near surfaces, then reject probes predominantly seeing back faces (inside closed solids).
        uint backFaces = 0u;
        float closest = clearance;
        float3 escape = float3(0.0);
        for (uint index = 0u; index < kPlacementDirections; ++index)
        {
            const float3 direction = skyDirections[index * 2u].xyz;
            const Hit hit = traceClosestWithin(position, direction, maxRay);
            if (!hit.found)
                continue;
            const float3 n = triangleNormal(loadTriangle(hit.triangle));
            if (dot(n, direction) > 0.0)
                ++backFaces;
            else if (hit.distance < closest)
            {
                closest = hit.distance;
                escape = n * (clearance - closest);
            }
        }
        // The clearance must fit the free space: moving away from one wall must not push a probe through the other.
        const float escapeLength = length(escape);
        if (escapeLength > 0.000001)
        {
            const Hit opposite = traceClosestWithin(position, escape / escapeLength, escapeLength + clearance);
            if (opposite.found)
                escape *= min(1.0, opposite.distance * 0.45 / escapeLength);
        }
        position += escape;
        bool valid = backFaces <= 16u;
        if (length(escape) > 0.0)
            valid = countBackFaces(position) <= 16u;
        results[base] = float4(position, valid ? 1.0 : 0.0);
        if (!valid)
            return;
        // The octahedral distance map, sampled apart from the lighting quadrature.
        for (int v = 0; v < 8; ++v)
            for (int u = 0; u < 8; ++u)
            {
                const float2 oct = float2((float(u) + 0.5) / 4.0 - 1.0, (float(v) + 0.5) / 4.0 - 1.0);
                float3 d = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
                if (d.z < 0.0)
                {
                    d.x = (1.0 - abs(oct.y)) * (oct.x >= 0.0 ? 1.0 : -1.0);
                    d.y = (1.0 - abs(oct.x)) * (oct.y >= 0.0 ? 1.0 : -1.0);
                }
                d = normalize(d);
                const Hit hit = traceClosestWithin(position, d, maxRay);
                const uint texel = uint(u + v * 8);
                results[base + kProbeDistances + texel / 4u][texel % 4u] = hit.found ? hit.distance : maxRay;
                const float3 normal = hit.found ? triangleNormal(loadTriangle(hit.triangle)) : float3(0.0);
                for (uint axis = 0u; axis < 3u; ++axis)
                {
                    const uint lane = texel * 3u + axis;
                    results[base + kProbeNormals + lane / 4u][lane % 4u] = normal[axis];
                }
            }
        for (uint index = 0u; index < 28u; ++index)
            sh[index] = 0.0;
    }
    else
    {
        const float4 start = results[base];
        if (start.w == 0.0)
            return;
        position = start.xyz;
        for (uint index = 0u; index < 7u; ++index)
        {
            const float4 value = results[base + kProbeSh + index];
            sh[index * 4u] = value.x;
            sh[index * 4u + 1u] = value.y;
            sh[index * 4u + 2u] = value.z;
            sh[index * 4u + 3u] = value.w;
        }
        sky = results[base + kProbeSky];
        irradiance = results[base + kProbeIrradiance];
    }

    // The pass's share of the quadrature.
    const uint directionCount = skyDirectionCount();
    const float strength = bounceStrength();
    const bool liveSky = probeLiveSky();
    const uint end = passSkyFirst() + passSkyCount();
    for (uint index = passSkyFirst(); index < end; ++index)
    {
        const float3 direction = skyDirections[(kPlacementDirections + index) * 2u].xyz;
        const float3 environmentRadiance = index < probeEnvironmentCount()
            ? skyDirections[(kPlacementDirections + index) * 2u + 1u].xyz : float3(0.0);
        const Hit hit = traceClosest(position, direction);
        if (!hit.found)
            sky += float4(direction, 1.0);
        float3 radiance;
        if (!hit.found)
        {
            irradiance.w += 1.0;
            if (liveSky)
                continue;
            radiance = environmentRadiance * 3.14159265;
            irradiance.xyz += environmentRadiance * 3.14159265 * strength;
        }
        else
        {
            const Triangle triangle = loadTriangle(hit.triangle);
            const float3 hitPosition = triangle.positions[0] * hit.barycentric.x + triangle.positions[1] * hit.barycentric.y +
                                       triangle.positions[2] * hit.barycentric.z;
            const float3 geometric = triangleNormal(triangle);
            const float3 shading = interpolatedNormal(triangle, hit.barycentric);
            const float weight = max(dot(shading, -direction), 0.0);
            if (weight <= 0.0)
                continue;
            const Surface surface = sampleSurface(triangle, hit.barycentric);
            // Unlit graphs' colour is their radiance; others reflect the static lights and emit.
            radiance = surface.emission * 3.14159265;
            if (!surface.unlit)
                radiance += staticLightIrradiance(hitPosition, shading, geometric, rayEpsilon(triangle)) * surface.albedo;
            irradiance.xyz += radiance * (weight * strength);
            irradiance.w += weight;
        }
        float basis[9];
        shBasis(direction, basis);
        for (int c = 0; c < 9; ++c)
        {
            const float3 term = radiance * (basis[c] * strength * 4.0 / float(directionCount) * shBand(c));
            sh[c * 3] += term.x;
            sh[c * 3 + 1] += term.y;
            sh[c * 3 + 2] += term.z;
        }
    }

    if (isLastPass())
    {
        // How much of the Mixed sun static geometry lets through: soft, like the lightmap's shadow mask.
        sh[27] = 1.0;
        const uint sunLight = shadowMaskLight();
        if (sunLight < lightCount())
        {
            const Light sun = loadLight(sunLight);
            sh[27] = traceLightVisibility(sun, position, resolveLightPath(sun, position, clearance), directShadowSamples(), false);
        }
        // Baked lights have no realtime light: dynamic objects take their direct light from the probes, each light's
        // irradiance from one direction.
        for (uint index = 0u; index < lightCount(); ++index)
        {
            const Light light = loadLight(index);
            if (!light.baked)
                continue;
            const LightPath path = resolveLightPath(light, position, clearance);
            if (path.attenuation <= 0.0)
                continue;
            const float visibility = traceLightVisibility(light, position, path, 4, true);
            const float3 lightIrradiance = light.color * (light.intensity * path.attenuation * visibility);
            if (all(lightIrradiance == float3(0.0)))
                continue;
            float basis[9];
            shBasis(path.direction, basis);
            for (int c = 0; c < 9; ++c)
            {
                const float3 term = lightIrradiance * (basis[c] * shBand(c));
                sh[c * 3] += term.x;
                sh[c * 3 + 1] += term.y;
                sh[c * 3 + 2] += term.z;
            }
        }
        sky = directionCount > 0u ? float4(sky.xyz * (2.0 / float(directionCount)), sky.w / float(directionCount))
                                  : float4(0.0, 0.0, 0.0, 1.0);
        irradiance = irradiance.w > 0.0 ? float4(irradiance.xyz / irradiance.w, 0.0) : float4(0.0);
    }
    for (uint index = 0u; index < 7u; ++index)
        results[base + kProbeSh + index] = float4(sh[index * 4u], sh[index * 4u + 1u], sh[index * 4u + 2u], sh[index * 4u + 3u]);
    results[base + kProbeSky] = sky;
    results[base + kProbeIrradiance] = irradiance;
}
