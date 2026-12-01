#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    // A local fog volume (docs/FOG.md): a box or ellipsoid of participating medium that adds to the scene's fog or
    // scales it. Authored on a FogVolumeComponent; the renderer evaluates volumes within the height fog's Volumetric
    // Distance in the fog's froxel volume (FogMedia.slang), lit like the height fog.
    enum class FogVolumeShape : std::uint8_t
    {
        Box,
        Ellipsoid,
    };

    enum class FogVolumeBlend : std::uint8_t
    {
        // Adds medium: density, colour, glow.
        Add,
        // Multiplies the density of all fog inside it, height fog and other volumes alike: 0 clears it (a torch's
        // clearing in the murk, a dry interior), above 1 thickens it.
        Multiply,
    };

    struct FogVolumeSettings
    {
        FogVolumeShape shape = FogVolumeShape::Box;
        FogVolumeBlend blend = FogVolumeBlend::Add;
        // Add: extinction per metre at the volume's core. Multiply: the factor on fog density at the core.
        float density = 0.1f;
        // Add: the medium's albedo (scattered light colour) and forward scattering.
        glm::vec3 albedo{1.0f};
        float anisotropy = 0.2f;
        // Add: light the medium gives off by itself per metre, in linear colour times intensity (swamp glow).
        glm::vec3 emission{0.0f};
        // Share of the volume's half extent over which it fades in from its surface, 0 (hard edge) to 1 (soft all
        // the way to the centre).
        float edgeFade = 0.25f;
        // Add: density divides by e every 1 / falloff metres above the volume's bottom; 0 is even.
        float heightFalloff = 0.0f;
        // Add: mean-preserving patchiness of the density, and the size of the patches in metres.
        float noiseStrength = 0.0f;
        float noiseScale = 10.0f;

        static constexpr float kMaxDensity = 10.0f, kMaxMultiplier = 8.0f;
        [[nodiscard]] FogVolumeSettings Sanitized() const;
        bool operator==(const FogVolumeSettings &) const = default;
    };

    // A volume placed in the world: its settings and the transform from world space to the unit volume (a cube of
    // side 1, or the sphere of diameter 1, centred on the origin).
    struct FogVolume
    {
        FogVolumeSettings settings;
        glm::mat4 worldToVolume{1.0f};

        // The volume whose unit shape `volumeToWorld` places (the entity's transform times the volume's size).
        [[nodiscard]] static FogVolume Placed(const FogVolumeSettings &settings, const glm::mat4 &volumeToWorld);
        // World centre and radius of a sphere enclosing the volume.
        [[nodiscard]] glm::vec3 Centre() const;
        [[nodiscard]] float BoundingRadius() const;
        // World-space length of the volume along its own up axis (heightFalloff is measured in it).
        [[nodiscard]] float Height() const;
        // Whether the volume draws anything: an Add volume with medium or glow, or a Multiply volume that changes
        // the fog.
        [[nodiscard]] bool Visible() const;
    };

    // How far from the camera fog volumes draw at all: within the height fog's Volumetric Distance through the froxels,
    // beyond it analytically along each ray.
    inline constexpr float FogVolumeDrawDistance = 5000.0f;

    // The volume's shape weight at a world position: 1 at the core, fading to 0 at its surface over the edge fade
    // (FogMedia.slang fogVolumeShapeWeight). Height falloff and noise are not included.
    [[nodiscard]] float FogVolumeShapeWeight(const FogVolume &volume, const glm::vec3 &world);

    // The volumes a view draws: visible ones whose bounds reach within `range` of the camera and intersect the view
    // frustum (`viewProjection`, any depth convention), nearest first, at most `maxVolumes`.
    [[nodiscard]] std::vector<FogVolume> SelectFogVolumes(std::span<const FogVolume> volumes, const glm::vec3 &camera,
                                                          const glm::mat4 &viewProjection, float range,
                                                          std::size_t maxVolumes);
}
