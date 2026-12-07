#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/FogMediaConfig.h"
#include "PlutoGE/render/FogVolume.h"
#include "PlutoGE/render/ForestHaze.h"
#include "PlutoGE/render/SunOcclusion.h"

#include <glm/glm.hpp>

#include <array>
#include <span>
#include <vector>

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

    // The view's local fog media as FogMedia.slang reads them (FogMediaParameters): the fog volumes it draws, how much
    // each local light glows in the fog, and which media moved since the previous frame. The fog pass binds it at
    // PLUTO_FOG_MEDIA_SLOT, glass at PLUTO_FOG_MEDIA_GLASS_SLOT and particles at PLUTO_FOG_MEDIA_SLOT.
    struct alignas(16) FogMediaParameters
    {
        // x volume count, y local light contribution, z local light count, w 1 when there is anything local to draw.
        glm::vec4 header{0.0f};
        // x the froxel medium's history weight this frame (0 without usable history); y, z the nearest and farthest
        // distance from the camera any volume or glowing light reaches within the volumetric distance (the march skips
        // the medium outside them; y > z when none does); w the count of moved media in `motion`.
        glm::vec4 froxels{0.0f};
        // x the farthest distance from the camera any volume or glowing light reaches (rays whose march ends beyond it
        // skip the analytic tail); yzw reserved.
        glm::vec4 reach{0.0f};
        // Forest haze (ApplyForestHaze): the canopy layer's grid (xy world XZ origin, z extent, 0 without haze), and
        // x the haze's share of the canopy's extinction, y the metres below the canopy's top over which it thins, z its reach
        // (the volumetric distance), over whose last 30% it thins out.
        glm::vec4 canopyGrid{0.0f};
        glm::vec4 forestHaze{0.0f};
        // Volumetric scattering of local light id i in [i / 4][i % 4] (the frame's packed light order).
        std::array<glm::vec4, PLUTO_FOG_LIGHT_SCATTERING_ROWS> lightScattering{};
        std::array<FogMediaVolumeParameters, PLUTO_FOG_MAX_VOLUMES> volumes{};
        // Bounding spheres (xyz centre, w radius) of media that moved since the previous frame.
        std::array<glm::vec4, PLUTO_FOG_MAX_MOTION> motion{};

        [[nodiscard]] bool Active() const noexcept { return header.w > 0.5f; }
        [[nodiscard]] std::uint32_t VolumeCount() const noexcept { return static_cast<std::uint32_t>(header.x); }
        [[nodiscard]] std::uint32_t LightCount() const noexcept { return static_cast<std::uint32_t>(header.z); }
    };

    // Packs the view's fog media seen from `camera`. `volumes` are those SelectFogVolumes chose (at most
    // PLUTO_FOG_MAX_VOLUMES are kept); local lights glow when `localLightContribution` and their own volumetric
    // scattering are above 0. `volumetricDistance` bounds the span the froxels carry (froxels.yz); the analytic tail
    // carries media beyond it.
    [[nodiscard]] FogMediaParameters PackFogMedia(std::span<const FogVolume> volumes, const BasicLighting &lighting,
                                                  float localLightContribution, const glm::vec3 &camera,
                                                  float volumetricDistance);

    // What one volume or glowing light looks like to the fog, to tell whether it changed between frames: its bounding
    // sphere and everything about it the fog draws.
    struct FogMediaFootprint
    {
        glm::vec4 bounds{0.0f}; // xyz centre, w radius
        std::array<glm::vec4, 6> signature{};
        bool operator==(const FogMediaFootprint &) const = default;
    };

    // The footprints of the volumes and glowing lights a FogMediaParameters packed.
    [[nodiscard]] std::vector<FogMediaFootprint> FogMediaFootprints(std::span<const FogVolume> volumes,
                                                                    const BasicLighting &lighting,
                                                                    float localLightContribution);

    // Media that changed between two frames: the bounds of every footprint without an identical one in the other
    // frame (moved, changed, appeared or went away). `overflow` when more than PLUTO_FOG_MAX_MOTION changed, in which
    // case the medium's whole history must go.
    struct FogMediaMotion
    {
        std::vector<glm::vec4> spheres;
        bool overflow = false;
    };
    [[nodiscard]] FogMediaMotion CompareFogMediaFootprints(std::span<const FogMediaFootprint> previous,
                                                           std::span<const FogMediaFootprint> current);
    // Writes `motion` into the block (froxels.w and motion).
    void ApplyFogMediaMotion(FogMediaParameters &parameters, const FogMediaMotion &motion);

    // Adds forest haze to the block when `haze` is on and the canopy layer (`canopy`, null without one) lies within
    // `volumetricDistance` of the camera: the haze is a local medium within the froxels' span, so it makes the block
    // active and widens that span to the camera's whole volumetric distance. Nothing beyond the distance draws it.
    void ApplyForestHaze(FogMediaParameters &parameters, const ForestHazeSettings &haze, const SunOcclusionGrid *canopy,
                         const glm::vec3 &camera, float volumetricDistance);
}
