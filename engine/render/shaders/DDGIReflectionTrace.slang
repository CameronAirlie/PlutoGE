// DDGI's reflection trace (DdgiVolume::Apply with DdgiSettings::reflectionTrace): one ray per glossy pixel, marched
// through the voxel scene along the pixel's reflection and shaded from the surface cache where it holds the surface hit.
//
// Reflection occlusion (DDGIReflection.slang) replaces the sky a glossy surface cannot see with the probes' radiance
// atlas: a 23-degree lobe at probe spacing, so a floor reflects a blur of the room. The trace finds what the reflection
// actually meets, at voxel detail along the ray and card detail where the cache answers, and DDGIApply.slang uses it
// in place of the probes for pixels up to the trace's roughness. SSR still wins wherever it finds its hit on screen:
// it falls back to the environment reflection this replaces.
//
// One thread per half-resolution texel, which traces for the top-left pixel of its 2x2 block. Output (rgba16f):
//   rgb  radiance of the surface the reflection meets (not premultiplied)
//   a    how much of the reflection the scene blocks (0 sees past everything), or -1 where the pixel was not traced
//        (sky, too rough, outside the voxel scene)
//
// A hit's radiance is the voxel scene's along the ray, plus the light the hit reflects from the probes (as DDGI's
// voxel rays with Multiple Bounces). Where the surface cache holds the hit's surface it takes the cache's lit radiance
// instead (direct light and emission per card texel), plus the same probe light: the cache's own bounce is off.
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"

// Binding 0 is the volume's parameters (DDGICommon.slang).
[[vk::binding(1, 0)]] cbuffer ScreenParameters : register(b1, space0) { PostProcessParameterBlock pass; };
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> traceOutput : register(u2, space0);
[[vk::binding(3, 0)]] Sampler2D probeStateTexture : register(t3, space0);
[[vk::binding(14, 0)]] Sampler2D irradianceAtlas : register(t14, space0);
[[vk::binding(15, 0)]] Sampler2D distanceAtlas : register(t15, space0);
[[vk::binding(16, 0)]] StructuredBuffer<uint> ddgiOcclusion : register(t16, space0);
[[vk::binding(17, 0)]] Sampler2D depthTexture : register(t17, space0);
[[vk::binding(18, 0)]] Sampler2D normalTexture : register(t18, space0);
[[vk::binding(19, 0)]] Sampler2D materialTexture : register(t19, space0);

#define PLUTO_DDGI_SAMPLING
// Hits lie on ray-source geometry, which ordinary probes always cover: the fallback lattice is not for them.
#define PLUTO_DDGI_HIT_LOOKUPS
#include "DDGICommon.slang"
#include "VCTVoxelOpacity.slang"
// The voxel scene (bindings 4 and 8-13).
#include "VoxelSceneSampling.slang"
// The hit surfaces' records (bindings 5-7) and the probe light they reflect.
#include "DDGIVoxelHits.slang"
// The surface cache lookup (bindings 56-61).
#include "SurfaceCacheSampling.slang"
#include "ReflectionLobes.slang"

#define PLUTO_DDGI_REFLECTION_TRACE_GROUP 8

// Diameter per unit distance of the cone a reflection of `roughness` stands for: GGX's lobe narrows with the square of
// roughness. Never narrower than a few percent, so mirror rays still widen into coarser voxels far away.
float reflectionConeSpread(float roughness)
{
    const float alpha = roughness * roughness;
    return clamp(2.0 * tan(min(alpha, 1.2)), 0.03, 1.5);
}

// Marches the voxel scene from `origin` along `direction`. Returns the blocked share in a and the premultiplied radiance
// gathered in rgb; `hitDistance` is where transmission crosses one half (-1 when it never does), `hitVoxel` the voxel
// size there.
float4 marchReflection(float3 origin, float3 direction, float spread, out float hitDistance, out float hitVoxel)
{
    hitDistance = -1.0;
    float covered, voxelSize;
    const float4 start = sampleScene(origin, direction, 0.0, covered, voxelSize);
    hitVoxel = voxelSize;
    if (covered <= 0.0)
        return float4(0.0, 0.0, 0.0, -1.0);
    float distance = voxelSize, previousDistance = 0.0;
    float transmission = 1.0;
    float3 radiance = 0.0;
    for (uint step = 0; step < 64 && transmission > 0.02 && distance < voxelTrace.y; ++step)
    {
        const float diameter = max(voxelSize, distance * spread);
        float sampleCovered, sampleVoxel;
        float4 sample = sampleScene(origin + direction * distance, direction, diameter, sampleCovered, sampleVoxel);
        if (sampleCovered <= 0.0)
            break;
        // As DDGIVoxelTrace.slang: a wall thinner than a voxel reads half opaque between two samples; while the
        // footprint is a single voxel its opacity counts in full.
        const float narrow = saturate(2.0 - diameter / sampleVoxel);
        const float solidOpacity = lerp(sample.a, sample.a >= 0.5 ? 1.0 : sample.a, narrow);
        sample.rgb *= sample.a > 0.0001 ? solidOpacity / sample.a : 1.0;
        radiance += transmission * sample.rgb;
        const float next = transmission * (1.0 - saturate(solidOpacity));
        if (hitDistance < 0.0 && next < 0.5)
        {
            hitDistance = lerp(previousDistance, distance, saturate((transmission - 0.5) / max(transmission - next, 0.0001)));
            hitVoxel = sampleVoxel;
        }
        transmission = next;
        voxelSize = sampleVoxel;
        previousDistance = distance;
        distance += max(sampleVoxel, diameter * 0.5);
    }
    return float4(radiance, 1.0 - transmission);
}

[shader("compute")]
[numthreads(PLUTO_DDGI_REFLECTION_TRACE_GROUP, PLUTO_DDGI_REFLECTION_TRACE_GROUP, 1)]
void traceMain(uint3 id : SV_DispatchThreadID)
{
    const int2 fullResolution = int2(round(1.0 / pass.inverseResolution));
    const int2 traceSize = (fullResolution + 1) / 2;
    if (any(int2(id.xy) >= traceSize))
        return;
    const int2 texel = int2(id.xy);
    const int2 pixel = min(texel * 2, fullResolution - 1);
    const float depth = depthTexture.Load(int3(pixel, 0)).r;
    const float maximumRoughness = ddgiSky.z;
    if (depth <= 0.000001 || maximumRoughness <= 0.0)
    {
        traceOutput[texel] = float4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    const float4 encodedNormal = normalTexture.Load(int3(pixel, 0));
    const float4 material = saturate(materialTexture.Load(int3(pixel, 0)));
    const float roughness = reflectionTraceRoughness(material, encodedNormal.a);
    if (roughness > maximumRoughness)
    {
        traceOutput[texel] = float4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    const float3 normal = decodeNormal(encodedNormal.xyz);
    const float2 uv = (float2(pixel) + 0.5) * pass.inverseResolution;
    const float3 position = reconstructWorldPosition(uv, depth, pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
    const float3 viewDirection = normalize(pass.cameraPosition.xyz - position);
    const float3 direction = reflect(-viewDirection, normal);
    // Leave the receiver's own voxels: a voxel and a half along the normal clears the layer it lies in.
    float covered, voxelSize;
    const float4 local = sampleScene(position, direction, 0.0, covered, voxelSize);
    if (covered <= 0.0)
    {
        traceOutput[texel] = float4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    const float3 origin = position + normal * (1.5 * voxelSize);
    float hitDistance, hitVoxel;
    const float4 marched = marchReflection(origin, direction, reflectionConeSpread(roughness), hitDistance, hitVoxel);
    if (marched.a < 0.0)
    {
        traceOutput[texel] = float4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    const float blocked = saturate(marched.a);
    float3 radiance = marched.rgb;
    if (hitDistance >= 0.0)
    {
        const float3 hitPoint = origin + direction * hitDistance;
        const float3 probeLight = reflectedProbeLight(hitPoint, direction, hitVoxel);
        // The voxel field holds direct light (and one bounce without Multiple Bounces); the probes add the rest, as
        // they do for DDGI's own voxel rays.
        radiance += blocked * ddgiState.w * probeLight;
        if (surfaceCacheAvailable())
        {
            float3 reflectance, surfaceNormal;
            bool foliage;
            if (!voxelSurface(hitPoint + direction * (hitVoxel * 0.5), reflectance, surfaceNormal, foliage))
                surfaceNormal = -direction;
            if (dot(surfaceNormal, direction) > 0.0)
                surfaceNormal = -surfaceNormal;
            float coverage;
            const float3 cached = surfaceCacheRadiance(hitPoint, surfaceNormal, hitVoxel * 1.5, false, coverage);
            radiance = lerp(radiance, blocked * (cached + probeLight), coverage);
        }
    }
    radiance /= max(blocked, 0.001);
    traceOutput[texel] = all(isfinite(radiance)) ? float4(max(radiance, 0.0), blocked) : float4(0.0, 0.0, 0.0, -1.0);
}
