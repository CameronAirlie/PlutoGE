#pragma once

#include "PlutoGE/render/ForestHaze.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace PlutoGE::render
{
    struct BasicPostProcessEffect;
    struct PostProcessParameter;

    // The scene's global height fog (docs/FOG.md): an exponential medium over the whole world, plus the distant horizon
    // haze. Authored on a HeightFogComponent and packed for the renderer with PackHeightFogEffect. Local fog volumes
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

        // Sky occlusion (docs/FOG.md). Sky Occlusion: how far the DDGI probes' light replaces the open sky's where they
        // cover the fog. The probes hold the light arriving from every direction where they stand, the sky they see and
        // the light surfaces bounce, so at 1 fog under a roof or in a shadowed alley is as dark as the place it fills;
        // 0 lights all fog with the open sky. Shadow Sky Occlusion: where no probe covers the fog (no DDGI, or beyond
        // its reach), the share of the sky light taken away in the sun's shadow, an approximation that keeps shadowed
        // fog darker without probes. 0 is off.
        float skyOcclusion = 1.0f;
        float shadowSkyOcclusion = 0.0f;

        // Horizon haze: a layer of air over the whole world, independent of Density (FogIntegration.slang
        // hazeOpticalDepth). Horizon Haze scales it; at 1 it hides 95% of what lies hazeDistance away at and below the
        // base height, and it thins by e every hazeHeight metres above the base, so it lies over the lowlands and
        // clears toward the clouds.
        float horizonHaze = 1.0f;
        float hazeHeight = 600.0f;     // metres
        float hazeDistance = 20000.0f; // metres
        static constexpr float kMinHazeHeight = 1.0f, kMaxHazeHeight = 20000.0f;
        static constexpr float kMinHazeDistance = 1.0f, kMaxHazeDistance = 1000000.0f;

        // Mean-preserving density variation.
        float noiseStrength = 0.5f;
        float noiseScale = 40.0f;    // feature size in metres
        glm::vec2 noiseWind{1.5f, 0.5f}; // metres per second along X and Z

        // Haze under forest canopies, lit like this fog (ForestHaze.h). Off by default.
        ForestHazeSettings forestHaze;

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

    // The haze's extinction per metre at and below the base height (FogIntegration.slang hazeExtinction).
    [[nodiscard]] float HazeExtinction(const HeightFogSettings &settings) noexcept;

    // The haze used to be a band of angle: Haze Width degrees above the camera's horizon, built up over
    // Haze Distance metres (onset) to an optical depth of 8 x Horizon Haze. These are the height and distance of the
    // layer that looks like that band from the base height: half built at half the old distance, and at half strength
    // in the sky as high as the band was. Scenes, legacy camera fog and scripts that still give a Haze Width convert
    // with it.
    struct LegacyHaze
    {
        float height = 0.0f;
        float distance = 0.0f;
    };
    [[nodiscard]] LegacyHaze ConvertLegacyHaze(float widthDegrees, float onsetDistance) noexcept;

    // The renderer's VolumetricFog packet for `settings` (sanitized first). Lane layout in VolumetricFog.slang; the
    // renderer fills lanes 4.x, 4.w, 5 and 7 per frame, lane 6 carries the noise wind until it does, and lane 7.xy the
    // sky occlusion settings, which the renderer moves into the fog's DDGI block (FogProbeLighting.slang).
    [[nodiscard]] BasicPostProcessEffect PackHeightFogEffect(const HeightFogSettings &settings);

    // One fog medium per view: keeps the first VolumetricFog packet and removes the rest. When none remains and
    // `fogMedia` (the view has fog volumes to draw), appends a HeightFogSettings::MediaOnly packet so the fog pass runs
    // for them.
    void ResolveFogEffects(std::vector<BasicPostProcessEffect> &effects, bool fogMedia);

    // The post-process effect type that held height fog before it became a scene component. Presets and cameras saved
    // then still carry it; the engine no longer has the effect, but reads its settings (LegacyHeightFog) so such scenes
    // keep their fog until the editor moves it onto a Height Fog component.
    inline constexpr std::string_view LegacyHeightFogEffectType = "VolumetricFog";
    // The height fog a legacy "VolumetricFog" effect's parameters describe, as that effect read them: its Height Offset
    // is the base height, Shadow Detail Distance (or the older Max Distance) the volumetric distance, its haze the
    // band ConvertLegacyHaze converts, and it has no light glow (local light contribution 0).
    [[nodiscard]] HeightFogSettings LegacyHeightFog(std::span<const PostProcessParameter> parameters);
}
