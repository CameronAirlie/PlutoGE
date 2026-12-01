#include "PlutoGE/render/FogVolume.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace PlutoGE::render
{
    namespace
    {
        float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

        glm::vec3 FiniteColour(const glm::vec3 &value, const glm::vec3 &fallback, float high)
        {
            glm::vec3 result;
            for (int channel = 0; channel < 3; ++channel)
                result[channel] = std::clamp(Finite(value[channel], fallback[channel]), 0.0f, high);
            return result;
        }

        bool FiniteMatrix(const glm::mat4 &matrix)
        {
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 4; ++row)
                    if (!std::isfinite(matrix[column][row])) return false;
            return true;
        }

        glm::mat4 VolumeToWorld(const FogVolume &volume) { return glm::inverse(volume.worldToVolume); }
    }

    FogVolumeSettings FogVolumeSettings::Sanitized() const
    {
        const FogVolumeSettings defaults;
        FogVolumeSettings result = *this;
        if (shape != FogVolumeShape::Box && shape != FogVolumeShape::Ellipsoid) result.shape = defaults.shape;
        if (blend != FogVolumeBlend::Add && blend != FogVolumeBlend::Multiply) result.blend = defaults.blend;
        result.density = std::clamp(Finite(density, defaults.density), 0.0f,
                                    result.blend == FogVolumeBlend::Multiply ? kMaxMultiplier : kMaxDensity);
        result.albedo = FiniteColour(albedo, defaults.albedo, 1.0f);
        result.anisotropy = std::clamp(Finite(anisotropy, defaults.anisotropy), -0.85f, 0.85f);
        result.emission = FiniteColour(emission, defaults.emission, 1000.0f);
        result.edgeFade = std::clamp(Finite(edgeFade, defaults.edgeFade), 0.0f, 1.0f);
        result.heightFalloff = std::clamp(Finite(heightFalloff, defaults.heightFalloff), 0.0f, 10.0f);
        result.noiseStrength = std::clamp(Finite(noiseStrength, defaults.noiseStrength), 0.0f, 1.0f);
        result.noiseScale = std::clamp(Finite(noiseScale, defaults.noiseScale), 0.1f, 10000.0f);
        return result;
    }

    FogVolume FogVolume::Placed(const FogVolumeSettings &settings, const glm::mat4 &volumeToWorld)
    {
        FogVolume volume;
        volume.settings = settings.Sanitized();
        // A degenerate placement (zero scale) draws nothing: an empty volume far from any point.
        const float determinant = glm::determinant(glm::mat3(volumeToWorld));
        volume.worldToVolume = std::abs(determinant) > 1e-12f && FiniteMatrix(volumeToWorld)
                                   ? glm::inverse(volumeToWorld)
                                   : glm::mat4(0.0f);
        return volume;
    }

    glm::vec3 FogVolume::Centre() const
    {
        if (worldToVolume == glm::mat4(0.0f)) return glm::vec3(0.0f);
        return glm::vec3(VolumeToWorld(*this)[3]);
    }

    float FogVolume::BoundingRadius() const
    {
        if (worldToVolume == glm::mat4(0.0f)) return 0.0f;
        // Half the sum of the axes' lengths encloses the box's corners (and so the ellipsoid).
        const glm::mat4 toWorld = VolumeToWorld(*this);
        const glm::vec3 half = 0.5f * glm::vec3(glm::length(glm::vec3(toWorld[0])), glm::length(glm::vec3(toWorld[1])),
                                                glm::length(glm::vec3(toWorld[2])));
        return glm::length(half);
    }

    float FogVolume::Height() const
    {
        if (worldToVolume == glm::mat4(0.0f)) return 0.0f;
        return glm::length(glm::vec3(VolumeToWorld(*this)[1]));
    }

    bool FogVolume::Visible() const
    {
        if (worldToVolume == glm::mat4(0.0f)) return false;
        if (settings.blend == FogVolumeBlend::Multiply) return settings.density != 1.0f;
        return settings.density > 0.0f || glm::any(glm::greaterThan(settings.emission, glm::vec3(0.0f)));
    }

    float FogVolumeShapeWeight(const FogVolume &volume, const glm::vec3 &world)
    {
        const glm::vec3 local = glm::vec3(volume.worldToVolume * glm::vec4(world, 1.0f));
        // Distance inside the surface, as a share of the half extent: 1 at the centre, 0 on the surface.
        const glm::vec3 a = glm::abs(local) * 2.0f;
        const float inside = volume.settings.shape == FogVolumeShape::Ellipsoid
                                 ? 1.0f - glm::length(a)
                                 : 1.0f - std::max({a.x, a.y, a.z});
        if (inside <= 0.0f) return 0.0f;
        const float fade = volume.settings.edgeFade;
        return fade > 0.0f ? std::clamp(inside / fade, 0.0f, 1.0f) : 1.0f;
    }

    std::vector<FogVolume> SelectFogVolumes(std::span<const FogVolume> volumes, const glm::vec3 &camera,
                                            const glm::mat4 &viewProjection, float range, std::size_t maxVolumes)
    {
        // The side planes of the frustum (Gribb-Hartmann), which do not depend on the depth convention.
        const glm::mat4 m = glm::transpose(viewProjection);
        const std::array<glm::vec4, 4> planes{m[3] + m[0], m[3] - m[0], m[3] + m[1], m[3] - m[1]};
        struct Candidate
        {
            const FogVolume *volume;
            float distance;
        };
        std::vector<Candidate> candidates;
        for (const auto &volume : volumes)
        {
            if (!volume.Visible()) continue;
            const glm::vec3 centre = volume.Centre();
            const float radius = volume.BoundingRadius();
            const float distance = std::max(glm::length(centre - camera) - radius, 0.0f);
            if (distance > range) continue;
            bool outside = false;
            for (const auto &plane : planes)
            {
                const float length = glm::length(glm::vec3(plane));
                if (length > 0.0f && (glm::dot(glm::vec3(plane), centre) + plane.w) / length < -radius)
                {
                    outside = true;
                    break;
                }
            }
            if (!outside) candidates.push_back({&volume, distance});
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate &a, const Candidate &b) { return a.distance < b.distance; });
        std::vector<FogVolume> selected;
        for (std::size_t index = 0; index < candidates.size() && index < maxVolumes; ++index)
            selected.push_back(*candidates[index].volume);
        return selected;
    }
}
