// Realtime reflection captures (RealtimeReflectionCaptures.h): the GPU side of a capture's update.
//
//   copyFaceMain    one rendered cube face into the capture's face strip (resolution x 6 * resolution), rows flipped
//                   to the bottom-row-first order baked captures use (EditorSceneRenderService::CaptureIbl).
//   prefilterMain   one roughness level of the reflection atlas from the face strip, exactly as the CPU builds baked
//                   captures' atlases (IblPrefilter.h BuildIblPrefilterAtlas): level 0 is the faces, level l (size
//                   resolution / 2^l, at x = 2 * resolution - 2 * size) a 128-sample GGX convolution of roughness
//                   l / maxLevel. BasicLit.slang sampleIblRoughnessLevel reads it.
#include "EnvironmentSampling.slang"

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0)
{
    // x resolution, y face (copy) or level (prefilter), z max level, w samples
    uint4 capture;
};
[[vk::binding(1, 0)]] Sampler2D sourceTexture : register(t1, space0);
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> targetImage : register(u2, space0);

static const float Pi = 3.14159265359;

[shader("compute")]
[numthreads(8, 8, 1)]
void copyFaceMain(uint3 id : SV_DispatchThreadID)
{
    const uint resolution = capture.x;
    if (id.x >= resolution || id.y >= resolution)
        return;
    const float3 color = max(sourceTexture.Load(int3(id.x, resolution - 1u - id.y, 0)).rgb, 0.0);
    // Non-finite colour would spread through every level of the convolution.
    targetImage[uint2(id.x, capture.y * resolution + id.y)] = float4(all(isfinite(color)) ? color : float3(0.0), 1.0);
}

float3 loadFace(int face, int size, int x, int y)
{
    return sourceTexture.Load(int3(clamp(x, 0, size - 1), face * size + clamp(y, 0, size - 1), 0)).rgb;
}

// The face strip bilinearly sampled along `direction`, clamped within the face (IblPrefilter.h SampleIblFaces).
float3 sampleFaces(float3 direction)
{
    const int size = int(capture.x);
    int face;
    float2 uv;
    environmentCubeCoordinate(direction, face, uv);
    const float2 texel = uv * float(size) - 0.5;
    const int2 base = int2(floor(texel));
    const float2 blend = texel - float2(base);
    return lerp(lerp(loadFace(face, size, base.x, base.y), loadFace(face, size, base.x + 1, base.y), blend.x),
                lerp(loadFace(face, size, base.x, base.y + 1), loadFace(face, size, base.x + 1, base.y + 1), blend.x),
                blend.y);
}

float radicalInverse(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void prefilterMain(uint3 id : SV_DispatchThreadID)
{
    const uint resolution = capture.x, level = capture.y, maxLevel = max(capture.z, 1u), samples = max(capture.w, 1u);
    const uint size = max(resolution >> level, 1u);
    if (id.x >= size || id.y >= size * 6u)
        return;
    const uint face = id.y / size, y = id.y % size;
    const float2 uv = (float2(id.x, y) + 0.5) / float(size);
    const float3 n = normalize(environmentCubeDirection(int(face), uv));
    float3 color;
    if (level == 0u)
        color = sampleFaces(n);
    else
    {
        const float roughness = float(level) / float(maxLevel);
        const float alpha = roughness * roughness;
        const float3 up = abs(n.z) < 0.999 ? float3(0, 0, 1) : float3(1, 0, 0);
        const float3 tangent = normalize(cross(up, n));
        const float3 bitangent = cross(n, tangent);
        color = 0.0;
        float weight = 0.0;
        for (uint i = 0u; i < samples; ++i)
        {
            const float xi = radicalInverse(i);
            const float phi = 2.0 * Pi * float(i) / float(samples);
            const float cosine = sqrt((1.0 - xi) / (1.0 + (alpha * alpha - 1.0) * xi));
            const float sine = sqrt(max(0.0, 1.0 - cosine * cosine));
            const float3 h = tangent * (cos(phi) * sine) + bitangent * (sin(phi) * sine) + n * cosine;
            const float3 l = 2.0 * dot(n, h) * h - n;
            const float ndotl = dot(n, l);
            if (ndotl > 0.0)
            {
                color += sampleFaces(l) * ndotl;
                weight += ndotl;
            }
        }
        color /= max(weight, 0.00001);
    }
    targetImage[uint2(2u * resolution - 2u * size + id.x, face * size + y)] = float4(color, 1.0);
}
