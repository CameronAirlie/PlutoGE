#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/FogMediaConfig.h"
#include "PlutoGE/render/FogVolume.h"

#include <glm/glm.hpp>

#include <array>
#include <span>

namespace PlutoGE::render
{
    // One fog volume as FogMedia.slang reads it (FogMediaVolume).
    struct alignas(16) FogMediaVolumeParameters
    {
        // Rows of the world-to-unit-volume transform.
        std::array<glm::vec4, 3> worldToVolume{};
        // x shape (0 box, 1 ellipsoid), y blend (0 add, 1 multiply), z edge fade, w density or multiplier.
        glm::vec4 shape{0.0f};
        // rgb albedo, w anisotropy.
        glm::vec4 albedoAnisotropy{0.0f};
        // rgb emission per metre, w height falloff per metre.
        glm::vec4 emissionFalloff{0.0f};
        // x noise strength, y noise frequency per metre, z the volume's world height, w unused.
        glm::vec4 noise{0.0f};
    };
    static_assert(sizeof(FogMediaVolumeParameters) == 112);

    // The fog pass's view of local fog media at PLUTO_FOG_MEDIA_SLOT (FogMedia.slang FogMediaParameters): the fog
    // volumes this view draws and how much each local light glows in the fog.
    struct alignas(16) FogMediaParameters
    {
        // x volume count, y local light contribution, z local light count, w 1 when there is anything local to draw.
        glm::vec4 header{0.0f};
        // x the froxel medium's history weight this frame (0 without usable history); y, z the nearest and farthest
        // distance from the camera any volume or glowing light reaches (the march skips the medium outside them);
        // w reserved.
        glm::vec4 froxels{0.0f};
        // Volumetric scattering of local light id i in [i / 4][i % 4] (the frame's packed light order).
        std::array<glm::vec4, PLUTO_FOG_LIGHT_SCATTERING_ROWS> lightScattering{};
        std::array<FogMediaVolumeParameters, PLUTO_FOG_MAX_VOLUMES> volumes{};

        [[nodiscard]] bool Active() const noexcept { return header.w > 0.5f; }
        [[nodiscard]] std::uint32_t VolumeCount() const noexcept { return static_cast<std::uint32_t>(header.x); }
        [[nodiscard]] std::uint32_t LightCount() const noexcept { return static_cast<std::uint32_t>(header.z); }
    };

    // Packs the view's fog media seen from `camera`. `volumes` are those SelectFogVolumes chose (at most
    // PLUTO_FOG_MAX_VOLUMES are kept); local lights glow when `localLightContribution` and their own volumetric
    // scattering are above 0.
    [[nodiscard]] FogMediaParameters PackFogMedia(std::span<const FogVolume> volumes, const BasicLighting &lighting,
                                                  float localLightContribution, const glm::vec3 &camera);
}
