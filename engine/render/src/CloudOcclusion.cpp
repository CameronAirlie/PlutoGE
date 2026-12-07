#include "PlutoGE/render/CloudOcclusion.h"

#include "CloudNoiseVolume.h"
#include "PlutoGE/render/BasicRenderer.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <tuple>

namespace PlutoGE::render
{
    namespace
    {
        constexpr int kDensitySamples = 16384;
        constexpr float kInverseFourPi = 0.0795774715f;
        // Mean of VolumetricCloud.slang's ambient height gradient over the lower half of a deck.
        constexpr float kBaseAmbientHeight = 0.66f;

        float Saturate(float value) { return std::clamp(value, 0.0f, 1.0f); }
        float SmoothStep(float edge0, float edge1, float x)
        {
            const float t = Saturate((x - edge0) / (edge1 - edge0));
            return t * t * (3.0f - 2.0f * t);
        }
        float Lerp(float a, float b, float t) { return a + (b - a) * t; }

        // Mirrors cloudDensityLocal in VolumetricCloudDensity.slang away from the volume's sides, before the Density
        // scale, at q = world position times the base scale (wind shear aside) and height in the volume.
        float NoiseDensity(const glm::vec3 &q, float height, const CloudDensityShape &shape)
        {
            if (height <= 0.0f)
                return 0.0f;
            float coverage = std::pow(Saturate(shape.coverage), 1.4f);
            float type = shape.controls.cloudHeight;
            if (shape.controls.weatherVariation > 0.0f)
            {
                const glm::vec3 weather =
                    CloudNoiseVolume::SampleShape(glm::vec3(q.x, 0.0f, q.z) * (1.0f / 32.0f) + glm::vec3(0.0f, 0.37f, 0.0f));
                coverage = Saturate(coverage + (weather.z - 0.5f) * 4.0f * coverage * (1.0f - coverage) *
                                                   shape.controls.weatherVariation);
                type = Saturate(type + (weather.z + weather.x - 1.0f) * shape.controls.weatherVariation);
            }
            coverage = std::max(coverage, 0.001f);
            // cloudHeightProfile.
            const float top = Lerp(0.3f, 1.0f, type);
            const float relative = height / top;
            const float profile = SmoothStep(0.0f, 0.05f, height) * (1.0f - SmoothStep(Lerp(0.25f, 0.45f, type), 1.0f, relative));
            if (profile <= 0.0f)
                return 0.0f;
            const glm::vec3 noise = CloudNoiseVolume::SampleShape(q * 0.25f);
            const float base = Lerp(noise.x, 1.0f, SmoothStep(0.75f, 1.0f, coverage) * 0.6f);
            float density = Saturate((base * profile - (1.0f - coverage)) / coverage);
            if (density <= 0.0f)
                return 0.0f;
            if (shape.erosion > 0.001f)
            {
                const glm::vec3 distortion = glm::vec3(noise.z - 0.5f, noise.y - 0.5f, 0.5f - noise.z) * 0.3f;
                const float detail = CloudNoiseVolume::SampleShape(q * (shape.detailScaleRatio * 0.125f) + distortion).y;
                const float erosion = Lerp(detail, 1.0f - detail, Saturate(relative * 3.0f)) * shape.erosion;
                density = Saturate((density - erosion) / std::max(1.0f - erosion, 0.001f));
            }
            return density * Lerp(0.6f, 1.0f, Saturate(relative * 3.0f));
        }

        float ComputeMeanDensity(const CloudDensityShape &shape)
        {
            // An R3 low-discrepancy sequence over one weather tile (32 base features across, the volume one feature
            // deep) converges far faster than random sampling for this smooth integrand.
            constexpr double g = 1.2207440846057596;
            const glm::dvec3 step{1.0 / g, 1.0 / (g * g), 1.0 / (g * g * g)};
            double sum = 0.0;
            glm::dvec3 u{0.5};
            for (int sample = 0; sample < kDensitySamples; ++sample)
            {
                u = glm::fract(u + step);
                const float height = static_cast<float>(u.y);
                sum += NoiseDensity(glm::vec3(float(u.x * 32.0), height, float(u.z * 32.0)), height, shape);
            }
            return static_cast<float>(sum / kDensitySamples);
        }

        // World-space vertical extent of the volume's unit box.
        float VolumeHeight(const glm::mat4 &worldToLocal)
        {
            const glm::mat4 localToWorld = glm::inverse(worldToLocal);
            return std::abs(localToWorld[0].y) + std::abs(localToWorld[1].y) + std::abs(localToWorld[2].y);
        }

        // cloudOcclusionChord in CloudOcclusion.slang.
        float Chord(const glm::mat4 &worldToLocal, const glm::vec3 &position, const glm::vec3 &direction)
        {
            const glm::vec3 origin = glm::vec3(worldToLocal * glm::vec4(position, 1.0f));
            const glm::vec3 local = glm::vec3(worldToLocal * glm::vec4(direction, 0.0f));
            float nearDistance = 0.0f, farDistance = 1e30f;
            for (int axis = 0; axis < 3; ++axis)
            {
                if (local[axis] == 0.0f)
                {
                    if (std::abs(origin[axis]) > 0.5f) return 0.0f;
                    continue;
                }
                const float a = (-0.5f - origin[axis]) / local[axis];
                const float b = (0.5f - origin[axis]) / local[axis];
                nearDistance = std::max(nearDistance, std::min(a, b));
                farDistance = std::min(farDistance, std::max(a, b));
            }
            return std::max(farDistance - nearDistance, 0.0f);
        }

    }

    std::uint32_t PackCloudShapeControls(const CloudShapeControls &controls)
    {
        const auto byte = [](float value)
        { return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
        return (byte(controls.cloudHeight) << 16u) | (byte(controls.weatherVariation) << 24u);
    }

    CloudShapeControls UnpackCloudShapeControls(std::uint32_t quality)
    {
        return {static_cast<float>((quality >> 16u) & 255u) / 255.0f, static_cast<float>(quality >> 24u) / 255.0f};
    }

    float EstimateMeanCloudDensity(const CloudDensityShape &shape)
    {
        CloudDensityShape key = shape;
        key.coverage = std::clamp(shape.coverage, 0.001f, 1.0f);
        key.erosion = std::max(shape.erosion, 0.0f);
        key.detailScaleRatio = std::max(shape.detailScaleRatio, 0.0f);
        // Authored values change rarely; quantize so slider drags reuse entries.
        const auto quantized = std::make_tuple(std::lround(key.coverage * 1000.0f), std::lround(key.erosion * 1000.0f),
                                               std::lround(key.detailScaleRatio * 100.0f),
                                               std::lround(key.controls.cloudHeight * 255.0f),
                                               std::lround(key.controls.weatherVariation * 255.0f));
        static std::mutex mutex;
        static std::map<decltype(quantized), float> cache;
        {
            const std::lock_guard lock(mutex);
            if (const auto found = cache.find(quantized); found != cache.end())
                return found->second;
        }
        const float mean = ComputeMeanDensity(key);
        const std::lock_guard lock(mutex);
        return cache.emplace(quantized, mean).first->second;
    }

    CloudLighting EvaluateCloudLighting(const CloudOcclusionParameters &clouds, const glm::vec3 &position,
                                        const glm::vec3 &sunDirection)
    {
        constexpr float diffusivity = 1.66f;
        float sunDepth = 0.0f, skyDepth = 0.0f, overcastWeight = 0.0f;
        glm::vec3 overcast{0.0f};
        for (std::size_t index = 0; index < clouds.volumes.size(); ++index)
        {
            const float extinction = clouds.volumes[index].w;
            if (extinction <= 0.0f) continue;
            sunDepth += extinction * Chord(clouds.volumeWorldToLocal[index], position, sunDirection);
            const float zenithDepth = diffusivity * extinction *
                                      Chord(clouds.volumeWorldToLocal[index], position, glm::vec3(0.0f, 1.0f, 0.0f));
            skyDepth += zenithDepth;
            const float blocked = 1.0f - std::exp(-zenithDepth);
            overcast += glm::vec3(clouds.volumes[index]) * blocked;
            overcastWeight += blocked;
        }
        CloudLighting result;
        result.sun = std::exp(-sunDepth);
        result.sky = std::exp(-skyDepth);
        result.overcast = overcastWeight > 0.0f ? overcast / overcastWeight : glm::vec3(0.0f);
        return result;
    }

    void StoreCameraCloudLighting(CloudOcclusionParameters &clouds, const glm::vec3 &cameraPosition,
                                  const glm::vec3 &sunDirection)
    {
        // cloudLightingActive: volumes pack from index zero, so an empty first slot means clear light.
        CloudLighting lighting;
        if (clouds.volumes[0].w > 0.0f)
        {
            const float length = glm::length(sunDirection);
            lighting = EvaluateCloudLighting(clouds, cameraPosition,
                                             length > 1.0e-6f ? sunDirection / length : glm::vec3(0.0f, 1.0f, 0.0f));
        }
        clouds.cameraLighting = {lighting.sun, lighting.sky, 0.0f, 0.0f};
        clouds.cameraOvercast = glm::vec4(lighting.overcast, 0.0f);
    }

    CloudOcclusionParameters BuildCloudOcclusion(std::span<const BasicPostProcessEffect> effects)
    {
        CloudOcclusionParameters result;
        std::size_t count = 0;
        for (auto effect = effects.rbegin(); effect != effects.rend() && count < result.volumes.size(); ++effect)
        {
            if (effect->type != BasicPostProcessEffectType::VolumetricCloud)
                continue;
            // Lanes follow BuildSceneAtmosphere's cloud packet.
            const auto &lanes = effect->parameters;
            const float coverage = lanes[0].w, density = lanes[1].w, extinction = lanes[2].w;
            const float baseScale = lanes[4].w, detailScale = lanes[5].x, erosion = lanes[5].y;
            if (coverage <= 0.0f || density <= 0.0f || extinction <= 0.0f || baseScale <= 0.0f)
                continue;
            const float meanExtinction =
                EstimateMeanCloudDensity({.coverage = coverage, .erosion = erosion, .detailScaleRatio = detailScale / baseScale,
                                          .controls = UnpackCloudShapeControls(effect->quality)}) *
                density * extinction;
            if (meanExtinction <= 0.0f)
                continue;

            // Cloud-base radiance follows the cloud pass's lighting: its
            // ambient fill (dimmed toward the base, VolumetricCloud.slang
            // ambientHeight) plus sunlight that reaches mid-cloud through the
            // pass's multiple-scattering octaves, scattered isotropically
            // because multiple scattering diffuses it.
            const glm::vec3 lightDirection = glm::dot(glm::vec3(lanes[2]), glm::vec3(lanes[2])) > 0.000001f
                                                 ? glm::normalize(glm::vec3(lanes[2])) : glm::vec3(0.0f, 1.0f, 0.0f);
            // RGB ambient in lanes 4.z, 5.z and 6.w, already faded through twilight.
            const glm::vec3 ambientFill =
                kBaseAmbientHeight * glm::max(glm::vec3(lanes[4].z, lanes[5].z, lanes[6].w), glm::vec3(0.0f));
            const float sunDepth = meanExtinction * 0.5f * VolumeHeight(effect->worldToLocal) /
                                   std::max(lightDirection.y, 0.1f);
            float octaves = 0.0f, attenuation = 1.0f, contribution = 1.0f;
            for (int octave = 0; octave < 3; ++octave, attenuation *= 0.25f, contribution *= 0.5f)
                octaves += contribution * std::exp(-sunDepth * attenuation);
            const glm::vec3 sunlight = glm::max(glm::vec3(lanes[3]), glm::vec3(0.0f)) * std::max(lanes[3].w, 0.0f) *
                                       kInverseFourPi * octaves;
            const glm::vec3 baseRadiance = glm::max(glm::vec3(lanes[0]), glm::vec3(0.0f)) *
                                           std::max(lanes[4].x, 0.0f) * (ambientFill + sunlight);

            result.volumeWorldToLocal[count] = effect->worldToLocal;
            result.volumes[count] = glm::vec4(baseRadiance, meanExtinction);
            ++count;
        }
        return result;
    }
}
