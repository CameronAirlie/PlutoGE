#include "FogMedia.h"

#include "../lighting/LocalLightPacking.h"

#include <algorithm>
#include <limits>

namespace PlutoGE::render
{
    FogMediaParameters PackFogMedia(std::span<const FogVolume> volumes, const BasicLighting &lighting,
                                    float localLightContribution, const glm::vec3 &camera)
    {
        FogMediaParameters parameters;
        // The span of ray distances the media reach: a sphere around each volume and each glowing light's range.
        float nearest = std::numeric_limits<float>::max(), farthest = 0.0f;
        const auto reach = [&](const glm::vec3 &centre, float radius)
        {
            const float distance = glm::length(centre - camera);
            nearest = std::min(nearest, std::max(distance - radius, 0.0f));
            farthest = std::max(farthest, distance + radius);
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
        ForEachPackedLocalLight(lighting, [&](const BasicPointLight &light, std::uint32_t id, PackedLocalLightType, std::size_t)
        {
            if (id >= PLUTO_FOG_LIGHT_SCATTERING_ROWS * 4) return;
            const float scattering = contribution > 0.0f ? std::max(light.volumetricScattering, 0.0f) : 0.0f;
            parameters.lightScattering[id / 4][id % 4] = scattering;
            if (scattering > 0.0f && light.intensity > 0.0f && light.range > 0.0f)
            {
                glowingLight = true;
                reach(light.position, light.range);
            }
            lights = id + 1;
        });

        const bool active = count > 0 || glowingLight;
        parameters.header = {static_cast<float>(count), contribution, static_cast<float>(lights), active ? 1.0f : 0.0f};
        parameters.froxels = {0.0f, active ? nearest : 0.0f, active ? farthest : 0.0f, 0.0f};
        return parameters;
    }
}
