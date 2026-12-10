// The specular lobes a G-buffer pixel reflects its environment with, for the passes that replace that reflection after
// the geometry pass: SSR (SSR.slang, SSRStochastic.slang), DDGI's reflection occlusion (DDGIApply.slang) and ray-traced
// reflections (RayTracedReflections.slang). docs/REFLECTIONS.md describes the model.
//
// The geometry pass reflects the environment twice for a clear-coated surface (BasicLit.slang, SurfaceLayers.slang):
// the base lobe at the base roughness, attenuated by the light the coat reflects, and the coat's own lobe at its
// roughness with F0 0.04. Car paint pairs a rough metallic base with a mirror-like coat, so tracing the base's
// roughness alone blurred exactly the reflection that should be sharp. The material target's z carries the coat
// (encodeClearCoatLayer), except on pixels marked as deferring reflection captures, where it holds their relighting
// (BakedEnvironment.slang encodeCaptureRelight); those read as uncoated (reflectionLayerCode).
//
// Replacement passes trace one lobe, the sharpest (reflectionTraceRoughness), and replace the share of the
// environment reflection that lobe stands for (ReflectionLobes::traced): the whole coat, and the base as far as its
// roughness is close to the traced one (a rough base under a smooth coat keeps its environment light, which is
// already as blurry as it should be). Requires EnvironmentBRDF.slang.
#ifndef PLUTO_REFLECTION_LOBES
#define PLUTO_REFLECTION_LOBES

#include "EnvironmentBRDF.slang"
#include "SurfaceNormalMarks.slang"

// The coat's F0 (IOR 1.5), as SurfaceLayers.slang.
static const float ReflectionCoatF0 = 0.04;
// The perceptual roughness both lobes are clamped to, as SurfaceLayers.slang and SSR.
static const float ReflectionMinimumRoughness = 0.04;
// A base lobe this much rougher than the traced lobe keeps its environment light; closer, it is replaced in
// proportion.
static const float ReflectionLobeSimilarityRange = 0.2;

// 8 bits: high nibble the coat factor in fifteenths (0: no coat), low nibble the coat's square-root roughness in
// fifteenths, so smooth coats keep their precision (steps of 0.004 near 0, 0.13 near 1).
float encodeClearCoatLayer(float clearCoat, float clearCoatRoughness)
{
    const float factor = round(saturate(clearCoat) * 15.0);
    if (factor <= 0.0)
        return 0.0;
    const float roughness = round(sqrt(saturate(clearCoatRoughness)) * 15.0);
    return (factor * 16.0 + roughness) / 255.0;
}

struct ClearCoatLayer
{
    float factor;    // 0 without a coat
    float roughness; // perceptual
};

ClearCoatLayer decodeClearCoatLayer(float code)
{
    const uint bits = uint(round(saturate(code) * 255.0));
    ClearCoatLayer layer;
    layer.factor = float(bits >> 4) / 15.0;
    const float root = float(bits & 15u) / 15.0;
    layer.roughness = root * root;
    return layer;
}

struct ReflectionLobes
{
    // The base lobe: its perceptual roughness and the split-sum response its environment reflection was weighted by,
    // including the share the coat reflects away.
    float baseRoughness;
    float3 baseResponse;
    // The coat (zero response without one).
    float coatRoughness;
    float3 coatResponse;
    // The lobe a single trace follows, and the response of the share of the environment reflection it replaces.
    float traceRoughness;
    float3 traced;
    // Both lobes' responses: what the environment reflection the geometry pass wrote was weighted by.
    float3 total;
};

// The lobes of a surface with base F0 `f0` and perceptual `roughness`, coated as `layerCode` (encodeClearCoatLayer;
// 0 uncoated), seen at `ndotv`.
ReflectionLobes reflectionLobes(float3 f0, float roughness, float layerCode, float ndotv)
{
    const ClearCoatLayer coat = decodeClearCoatLayer(layerCode);
    ReflectionLobes lobes;
    lobes.baseRoughness = clamp(roughness, ReflectionMinimumRoughness, 1.0);
    lobes.coatRoughness = clamp(coat.roughness, ReflectionMinimumRoughness, 1.0);
    const float viewCoatFresnel = coat.factor * (ReflectionCoatF0 + (1.0 - ReflectionCoatF0) * pow(1.0 - saturate(ndotv), 5.0));
    lobes.baseResponse = iblSpecularResponse(f0, lobes.baseRoughness, ndotv) * (1.0 - viewCoatFresnel);
    lobes.coatResponse = coat.factor > 0.0
        ? coat.factor * iblSpecularResponse(float3(ReflectionCoatF0), lobes.coatRoughness, ndotv) : float3(0.0);
    lobes.traceRoughness = coat.factor > 0.0 ? min(lobes.baseRoughness, lobes.coatRoughness) : lobes.baseRoughness;
    const float similarity = saturate(1.0 - (lobes.baseRoughness - lobes.traceRoughness) / ReflectionLobeSimilarityRange);
    lobes.traced = lobes.coatResponse + lobes.baseResponse * similarity;
    lobes.total = lobes.coatResponse + lobes.baseResponse;
    return lobes;
}

// The F0 a single trace weights its rays by: the coat's where the coat is the traced lobe.
float3 reflectionTraceF0(ReflectionLobes lobes, float3 f0)
{
    return any(lobes.coatResponse > 0.0) && lobes.coatRoughness <= lobes.baseRoughness ? float3(ReflectionCoatF0) : f0;
}

// The share of the environment reflection `environment` (as the geometry pass wrote it, weighted by `lobes.total`)
// the traced lobe stands for.
float3 reflectionTracedEnvironment(ReflectionLobes lobes, float3 environment)
{
    return environment * lobes.traced / max(lobes.total, float3(0.000001));
}

// The clear-coat layer code of a G-buffer pixel: its material texel's z, unless its normal alpha marks it as deferring
// reflection captures, whose relighting z holds instead (SurfaceNormalMarks.slang); those pixels read as uncoated.
float reflectionLayerCode(float4 material, float normalAlpha)
{
    return surfaceDefersCaptures(normalAlpha) ? 0.0 : material.z;
}

// The roughness reflection passes trace for a material texel (metallic, roughness, z, occlusion) and its normal alpha.
float reflectionTraceRoughness(float4 material, float normalAlpha)
{
    const ClearCoatLayer coat = decodeClearCoatLayer(reflectionLayerCode(material, normalAlpha));
    const float roughness = clamp(material.y, ReflectionMinimumRoughness, 1.0);
    return coat.factor > 0.0 ? min(roughness, clamp(coat.roughness, ReflectionMinimumRoughness, 1.0)) : roughness;
}

#endif
