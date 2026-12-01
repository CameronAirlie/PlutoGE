#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <vector>

namespace PlutoGE::render
{
    struct BasicPostProcessEffect;

    // The scene's global height fog (docs/FOG.md): an exponential medium over the whole world, plus the distant horizon
    // haze. Authored on a HeightFogComponent, or on the legacy Volumetric Fog post-process effect; both pack it with
    // PackHeightFogEffect, so the renderer sees one representation whichever authored it. Local fog volumes
    // (FogVolume.h) add to this medium or carve it away.
    struct HeightFogSettings
    {
        // Medium. Density is extinction per metre at and below baseHeight (world Y); it divides by e every
        // 1 / heightFalloff metres above it. Max Opacity scales how much the fog hides the scene (1 is physical).
        float density = 0.035f;
        float heightFalloff = 0.12f;
        float baseHeight = 0.0f;
        float maxOpacity = 1.0f;

        // Lighting. Color tints the fog's scattered light and the haze; Scattering is the fog's albedo; the
        // contributions scale the sky light, the sun and local lights the medium scatters. Fog volumes take the same
        // contributions, so a volume and the height fog around it are lit alike.
        glm::vec3 color{1.0f};
        float scattering = 0.65f;
        float anisotropy = 0.2f;
        float ambientContribution = 1.0f;
        float directionalContribution = 6.0f;
        float localLightContribution = 1.0f;

        // Distant aerial haze, independent of density.
        float horizonHaze = 1.0f;
        float hazeWidth = 4.0f;     // degrees above the horizon
        float hazeDistance = 2000.0f; // metres over which it builds up

        // Mean-preserving density variation.
        float noiseStrength = 0.5f;
        float noiseScale = 40.0f;    // feature size in metres
        glm::vec2 noiseWind{1.5f, 0.5f}; // metres per second along X and Z

        // Quality. Within Volumetric Distance of the camera the fog takes shadows, noise and shadowed light glow (its
        // froxel volume); beyond it the height fog, fog volumes and light glow continue analytically.
        float volumetricDistance = 80.0f;
        int stepCount = 16;
        int shadowStepStride = 2;
        bool halfResolution = true;

        static constexpr int kMinStepCount = 16, kMaxStepCount = 64;
        static constexpr int kMinShadowStepStride = 1, kMaxShadowStepStride = 4;
        static constexpr float kMinVolumetricDistance = 1.0f, kMaxVolumetricDistance = 5000.0f;

        // Every field clamped to the range the renderer supports; non-finite values take their defaults.
        [[nodiscard]] HeightFogSettings Sanitized() const;
        // A medium that draws nothing of its own (no density, no haze) with default lighting and quality: the fog
        // pass that renders fog volumes in a scene without height fog.
        [[nodiscard]] static HeightFogSettings MediaOnly();
        bool operator==(const HeightFogSettings &) const = default;
    };

    // The renderer's VolumetricFog packet for `settings` (sanitized first). Lane layout in VolumetricFog.slang; the
    // renderer fills lanes 4.x, 4.w, 5 and 7 per frame, and lane 6 carries the noise wind until it does.
    [[nodiscard]] BasicPostProcessEffect PackHeightFogEffect(const HeightFogSettings &settings);

    // One fog medium per view. `effects` holds the scene's packets followed by the camera's. Keeps the first
    // VolumetricFog packet, so the scene's wins (a HeightFogComponent overrides camera fog), and removes the rest. When
    // none remains and `fogMedia` (the view has fog volumes to draw), appends a HeightFogSettings::MediaOnly packet so
    // the fog pass runs for them.
    void ResolveFogEffects(std::vector<BasicPostProcessEffect> &effects, bool fogMedia);
}
