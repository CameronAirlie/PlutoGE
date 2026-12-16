#include "FogMedia.h"

#include "../lighting/LocalLightPacking.h"

#include <algorithm>
#include <limits>

namespace PlutoGE::render
{
    namespace
    {
        bool Glows(const BasicPointLight &light, float contribution)
        {
            return contribution > 0.0f && light.volumetricScattering > 0.0f && light.intensity > 0.0f && light.range > 0.0f;
        }
    }

    FogMediaParameters PackFogMedia(std::span<const FogVolume> volumes, const BasicLighting &lighting,
                                    float localLightContribution, const glm::vec3 &camera, float volumetricDistance)
    {
        FogMediaParameters parameters;
        // The span of ray distances the media reach within the volumetric distance: a sphere around each volume and
        // each glowing light's range.
        float nearest = std::numeric_limits<float>::max(), farthest = 0.0f, outermost = 0.0f;
        const auto reach = [&](const glm::vec3 &centre, float radius)
        {
            const float distance = glm::length(centre - camera);
            outermost = std::max(outermost, distance + radius);
            const float from = std::max(distance - radius, 0.0f);
            if (from > volumetricDistance) return;
            nearest = std::min(nearest, from);
            farthest = std::max(farthest, std::min(distance + radius, volumetricDistance));
        };

        const auto count = std::min<std::size_t>(volumes.size(), PLUTO_FOG_MAX_VOLUMES);
        for (std::size_t index = 0; index < count; ++index)
        {
            const auto &volume = volumes[index];
            const auto &settings = volume.settings;
            auto &packed = parameters.volumes[index];
            const glm::mat4 rows = glm::transpose(volume.worldToVolume);
            packed.worldToVolume = {rows[0], rows[1], rows[2]};
            packed.shape = {settings.shape == FogVolumeShape::Ellipsoid ? 1.0f : 0.0f,
                            settings.blend == FogVolumeBlend::Multiply ? 1.0f : 0.0f, settings.edgeFade, settings.density};
            packed.albedoAnisotropy = {settings.albedo, settings.anisotropy};
            packed.emissionFalloff = {settings.emission, settings.heightFalloff};
            packed.noise = {settings.noiseStrength, 1.0f / std::max(settings.noiseScale, 0.1f), volume.Height(), 0.0f};
            reach(volume.Centre(), volume.BoundingRadius());
        }

        std::uint32_t lights = 0;
        bool glowingLight = false;
        const float contribution = std::max(localLightContribution, 0.0f);
        // Fog reads the frame subset of the local lights (FogLightingParameters.slang), indexed by frame light.
        const auto frameLights = SelectFrameLocalLights(lighting);
        ForEachFrameLocalLight(lighting, frameLights, [&](const BasicPointLight &light, std::uint32_t id, std::uint32_t,
                                                          PackedLocalLightType, std::size_t)
        {
            if (id >= PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4) return;
            parameters.lightScattering[id / 4][id % 4] = contribution > 0.0f ? std::max(light.volumetricScattering, 0.0f) : 0.0f;
            if (Glows(light, contribution))
            {
                glowingLight = true;
                reach(light.position, light.range);
            }
            lights = id + 1;
        });

        const bool active = count > 0 || glowingLight;
        const bool near = active && nearest <= farthest;
        parameters.header = {static_cast<float>(count), contribution, static_cast<float>(lights), active ? 1.0f : 0.0f};
        parameters.froxels = {0.0f, near ? nearest : 1.0f, near ? farthest : 0.0f, 0.0f};
        parameters.reach = {active ? outermost : 0.0f, 0.0f, 0.0f, 0.0f};
        return parameters;
    }

    std::vector<FogMediaFootprint> FogMediaFootprints(std::span<const FogVolume> volumes, const BasicLighting &lighting,
                                                      float localLightContribution)
    {
        std::vector<FogMediaFootprint> footprints;
        for (std::size_t index = 0; index < volumes.size() && index < PLUTO_FOG_MAX_VOLUMES; ++index)
        {
            const auto &volume = volumes[index];
            const auto &s = volume.settings;
            const glm::mat4 rows = glm::transpose(volume.worldToVolume);
            footprints.push_back({glm::vec4(volume.Centre(), volume.BoundingRadius()),
                                  {rows[0], rows[1], rows[2],
                                   glm::vec4(s.density, s.edgeFade, s.heightFalloff,
                                             static_cast<float>(s.shape) * 2.0f + static_cast<float>(s.blend)),
                                   glm::vec4(s.albedo, s.anisotropy), glm::vec4(s.emission, s.noiseStrength)}});
        }
        const auto frameLights = SelectFrameLocalLights(lighting);
        ForEachFrameLocalLight(lighting, frameLights, [&](const BasicPointLight &light, std::uint32_t id, std::uint32_t,
                                                          PackedLocalLightType type, std::size_t index)
        {
            if (id >= PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4 || !Glows(light, localLightContribution)) return;
            glm::vec4 shape{0.0f};
            if (type == PackedLocalLightType::Spot)
            {
                const auto &spot = lighting.spotLights[index];
                const auto cone = spot.cone.Cosines();
                shape = {spot.direction * cone.x, cone.y};
            }
            else if (type == PackedLocalLightType::Rect)
                shape = {lighting.rectLights[index].direction, 2.0f};
            footprints.push_back({glm::vec4(light.position, light.range),
                                  {glm::vec4(light.position, light.range),
                                   glm::vec4(light.color * light.intensity, light.volumetricScattering), shape,
                                   glm::vec4(static_cast<float>(id), static_cast<float>(type), 0.0f, 0.0f),
                                   glm::vec4(0.0f), glm::vec4(0.0f)}});
        });
        return footprints;
    }

    FogMediaMotion CompareFogMediaFootprints(std::span<const FogMediaFootprint> previous,
                                             std::span<const FogMediaFootprint> current)
    {
        FogMediaMotion motion;
        const auto unmatched = [&](std::span<const FogMediaFootprint> from, std::span<const FogMediaFootprint> in)
        {
            for (const auto &footprint : from)
                if (std::find(in.begin(), in.end(), footprint) == in.end())
                {
                    if (motion.spheres.size() == PLUTO_FOG_MAX_MOTION)
                    {
                        motion.overflow = true;
                        return;
                    }
                    motion.spheres.push_back(footprint.bounds);
                }
        };
        unmatched(current, previous);
        if (!motion.overflow)
            unmatched(previous, current);
        if (motion.overflow)
            motion.spheres.clear();
        return motion;
    }

    void ApplyForestHaze(FogMediaParameters &parameters, const ForestHazeSettings &authored, const SunOcclusionGrid *canopy,
                         const glm::vec3 &camera, float volumetricDistance)
    {
        const auto haze = authored.Sanitized();
        if (!haze.Active() || !canopy || !canopy->Valid() || !(volumetricDistance > 0.0f))
            return;
        // How far the camera is from the canopy grid's square, across the ground.
        const glm::vec2 position(camera.x, camera.z);
        const glm::vec2 outside = glm::max(glm::max(canopy->origin - position, position - (canopy->origin + canopy->extent)), 0.0f);
        if (glm::length(outside) > volumetricDistance)
            return;
        parameters.header.w = 1.0f;
        // The haze reaches from the camera to the end of the froxels' span, whatever other media reach.
        parameters.froxels.y = 0.0f;
        parameters.froxels.z = std::max(parameters.froxels.z, volumetricDistance);
        parameters.canopyGrid = {canopy->origin.x, canopy->origin.y, canopy->extent, 0.0f};
        parameters.forestHaze = {haze.strength, haze.fade, volumetricDistance, 0.0f};
    }

    void ApplyFogMediaMotion(FogMediaParameters &parameters, const FogMediaMotion &motion)
    {
        const auto count = std::min<std::size_t>(motion.spheres.size(), PLUTO_FOG_MAX_MOTION);
        for (std::size_t index = 0; index < count; ++index)
            parameters.motion[index] = motion.spheres[index];
        parameters.froxels.w = static_cast<float>(count);
    }
}
