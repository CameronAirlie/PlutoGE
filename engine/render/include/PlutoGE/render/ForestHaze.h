#pragma once

namespace PlutoGE::render
{
    // Haze under forest canopies (docs/FOG.md, Forest haze): extra fog in the air beneath the canopy layer the distant
    // shadows already build from foliage (SunOcclusion.h CanopySunOcclusion). Its extinction is a share of the leaves'
    // own, so denser woods hold thicker haze, and it thins out over `fade` metres below the canopy's top. Authored on
    // the Height Fog (HeightFogSettings::forestHaze); the fog pass draws it within the fog's Volumetric Distance with the
    // fog's lighting, shadows and history (FogMedia.h ApplyForestHaze).
    struct ForestHazeSettings
    {
        // Share of the canopy's extinction per metre the haze adds below it: 0 off. A closed canopy of 20 m trees has
        // an extinction of about 0.15 per metre, so 0.1 hides 95% of what lies 200 m into it.
        float strength = 0.0f;
        // Metres below the canopy's top over which the haze thins to nothing.
        float fade = 8.0f;

        static constexpr float MaxStrength = 1.0f;
        static constexpr float MinFade = 0.5f, MaxFade = 100.0f;

        [[nodiscard]] bool Active() const noexcept { return strength > 0.0f; }
        // Clamped to the ranges above; non-finite values take their defaults.
        [[nodiscard]] ForestHazeSettings Sanitized() const noexcept;
        bool operator==(const ForestHazeSettings &) const = default;
    };
}
