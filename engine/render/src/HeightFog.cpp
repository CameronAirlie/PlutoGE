#include "PlutoGE/render/HeightFog.h"

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace PlutoGE::render
{
    namespace
    {
        float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }
        float Clamp(float value, float fallback, float low, float high) { return std::clamp(Finite(value, fallback), low, high); }
    }

    HeightFogSettings HeightFogSettings::Sanitized() const
    {
        const HeightFogSettings defaults;
        HeightFogSettings result = *this;
        result.density = std::max(Finite(density, defaults.density), 0.0f);
        result.heightFalloff = std::max(Finite(heightFalloff, defaults.heightFalloff), 0.0f);
        result.baseHeight = Finite(baseHeight, defaults.baseHeight);
        result.maxOpacity = Clamp(maxOpacity, defaults.maxOpacity, 0.0f, 1.0f);
        for (int channel = 0; channel < 3; ++channel)
            result.color[channel] = Clamp(color[channel], 1.0f, 0.0f, 1.0f);
        result.scattering = Clamp(scattering, defaults.scattering, 0.0f, 2.0f);
        result.anisotropy = Clamp(anisotropy, defaults.anisotropy, -0.85f, 0.85f);
        result.ambientContribution = Clamp(ambientContribution, defaults.ambientContribution, 0.0f, 4.0f);
        result.directionalContribution = Clamp(directionalContribution, defaults.directionalContribution, 0.0f, 32.0f);
        result.localLightContribution = Clamp(localLightContribution, defaults.localLightContribution, 0.0f, 32.0f);
        result.skyOcclusion = Clamp(skyOcclusion, defaults.skyOcclusion, 0.0f, 1.0f);
        result.shadowSkyOcclusion = Clamp(shadowSkyOcclusion, defaults.shadowSkyOcclusion, 0.0f, 1.0f);
        result.horizonHaze = Clamp(horizonHaze, defaults.horizonHaze, 0.0f, 4.0f);
        result.hazeHeight = Clamp(hazeHeight, defaults.hazeHeight, kMinHazeHeight, kMaxHazeHeight);
        result.hazeDistance = Clamp(hazeDistance, defaults.hazeDistance, kMinHazeDistance, kMaxHazeDistance);
        result.noiseStrength = Clamp(noiseStrength, defaults.noiseStrength, 0.0f, 1.0f);
        result.noiseScale = Clamp(noiseScale, defaults.noiseScale, 1.0f, 10000.0f);
        result.noiseWind = {Clamp(noiseWind.x, defaults.noiseWind.x, -100.0f, 100.0f),
                            Clamp(noiseWind.y, defaults.noiseWind.y, -100.0f, 100.0f)};
        // The legacy effect accepted distances below 1 m; keep accepting them rather than moving its froxels.
        result.volumetricDistance = Clamp(volumetricDistance, defaults.volumetricDistance, 0.1f, kMaxVolumetricDistance);
        result.stepCount = std::clamp(stepCount, kMinStepCount, kMaxStepCount);
        result.shadowStepStride = std::clamp(shadowStepStride, kMinShadowStepStride, kMaxShadowStepStride);
        result.forestHaze = forestHaze.Sanitized();
        return result;
    }

    ForestHazeSettings ForestHazeSettings::Sanitized() const noexcept
    {
        const ForestHazeSettings defaults;
        ForestHazeSettings result;
        result.strength = Clamp(strength, defaults.strength, 0.0f, MaxStrength);
        result.fade = Clamp(fade, defaults.fade, MinFade, MaxFade);
        return result;
    }

    HeightFogSettings HeightFogSettings::MediaOnly()
    {
        HeightFogSettings settings;
        settings.density = 0.0f;
        settings.horizonHaze = 0.0f;
        settings.noiseStrength = 0.0f;
        return settings;
    }

    float HazeExtinction(const HeightFogSettings &settings) noexcept
    {
        return settings.horizonHaze > 0.0f ? 3.0f * settings.horizonHaze / std::max(settings.hazeDistance, 1.0f) : 0.0f;
    }

    LegacyHaze ConvertLegacyHaze(float widthDegrees, float onsetDistance) noexcept
    {
        // The old band (as the old Sanitized clamped it): optical depth 8 s exp(-sin^2(e) / (2 sin^2(w))) in the sky and
        // 8 s smoothstep(0, D, d) toward the horizon. The layer seen from its base: 3 s d / D' toward the horizon, and
        // 3 s H / (D' sin(e)) in the sky. Both reach 4 s at d = D / 2, and in the sky at sin(e) = sqrt(2 ln 2) sin(w).
        const float width = std::clamp(Finite(widthDegrees, 4.0f), 0.1f, 45.0f);
        const float distance = std::clamp(Finite(onsetDistance, 2000.0f), 1.0f, 1000000.0f);
        constexpr float kHalfStrengthElevation = 1.17741002f; // sqrt(2 ln 2)
        LegacyHaze result;
        result.distance = std::clamp(0.375f * distance, HeightFogSettings::kMinHazeDistance,
                                     HeightFogSettings::kMaxHazeDistance);
        result.height = std::clamp(0.5f * kHalfStrengthElevation * distance * std::sin(glm::radians(width)),
                                   HeightFogSettings::kMinHazeHeight, HeightFogSettings::kMaxHazeHeight);
        return result;
    }

    BasicPostProcessEffect PackHeightFogEffect(const HeightFogSettings &authored)
    {
        const auto settings = authored.Sanitized();
        BasicPostProcessEffect result{BasicPostProcessEffectType::VolumetricFog};
        result.quality = static_cast<std::uint32_t>(settings.stepCount);
        result.volumetricResolutionDivisor = settings.halfResolution ? 2u : 1u;
        result.parameters[0] = {settings.color, settings.density};
        result.parameters[1] = {settings.heightFalloff, settings.baseHeight, settings.volumetricDistance, settings.scattering};
        result.parameters[2] = {settings.anisotropy, settings.ambientContribution, settings.directionalContribution,
                                settings.maxOpacity};
        result.parameters[3] = {static_cast<float>(settings.shadowStepStride), settings.horizonHaze, settings.hazeHeight,
                                settings.hazeDistance};
        // Lane 4.x and lane 5 are written per frame by the renderer.
        result.parameters[4] = {0.0f, settings.noiseStrength, 1.0f / settings.noiseScale, 0.0f};
        // Lane 6 until the renderer replaces it with the froxel grid: the noise wind (x, z) and the local light
        // contribution (y), which the renderer moves into the fog media block (FogMedia.slang).
        result.parameters[6] = {settings.noiseWind.x, settings.localLightContribution, settings.noiseWind.y, 0.0f};
        // Lane 7.xy until the renderer replaces lane 7: the sky occlusion settings, for the fog's DDGI block.
        result.parameters[7] = {settings.skyOcclusion, settings.shadowSkyOcclusion, 0.0f, 0.0f};
        return result;
    }

    HeightFogSettings LegacyHeightFog(std::span<const PostProcessParameter> parameters)
    {
        HeightFogSettings settings;
        settings.localLightContribution = 0.0f;
        // The effect's haze was always the old band, its defaults included.
        float hazeWidth = 4.0f, hazeOnset = 2000.0f;
        const auto number = [](const std::string &text, float fallback)
        {
            try { return std::stof(text); }
            catch (const std::exception &) { return fallback; }
        };
        for (const auto &parameter : parameters)
        {
            const auto &name = parameter.name;
            const auto &value = parameter.value;
            if (name == "Density") settings.density = number(value, settings.density);
            else if (name == "Height Falloff") settings.heightFalloff = number(value, settings.heightFalloff);
            else if (name == "Height Offset") settings.baseHeight = number(value, settings.baseHeight);
            else if (name == "Shadow Detail Distance" || name == "Max Distance")
                settings.volumetricDistance = number(value, settings.volumetricDistance);
            else if (name == "Max Opacity") settings.maxOpacity = number(value, settings.maxOpacity);
            else if (name == "Color R") settings.color.r = number(value, settings.color.r);
            else if (name == "Color G") settings.color.g = number(value, settings.color.g);
            else if (name == "Color B") settings.color.b = number(value, settings.color.b);
            else if (name == "Scattering") settings.scattering = number(value, settings.scattering);
            else if (name == "Anisotropy") settings.anisotropy = number(value, settings.anisotropy);
            else if (name == "Ambient Contribution") settings.ambientContribution = number(value, settings.ambientContribution);
            else if (name == "Directional Contribution")
                settings.directionalContribution = number(value, settings.directionalContribution);
            else if (name == "Horizon Haze") settings.horizonHaze = number(value, settings.horizonHaze);
            else if (name == "Haze Width") hazeWidth = number(value, hazeWidth);
            else if (name == "Haze Distance") hazeOnset = number(value, hazeOnset);
            else if (name == "Noise Strength") settings.noiseStrength = number(value, settings.noiseStrength);
            else if (name == "Noise Scale") settings.noiseScale = number(value, settings.noiseScale);
            else if (name == "Noise Wind X") settings.noiseWind.x = number(value, settings.noiseWind.x);
            else if (name == "Noise Wind Z") settings.noiseWind.y = number(value, settings.noiseWind.y);
            else if (name == "Step Count")
                settings.stepCount = static_cast<int>(number(value, static_cast<float>(settings.stepCount)));
            else if (name == "Shadow Step Stride")
                settings.shadowStepStride = static_cast<int>(number(value, static_cast<float>(settings.shadowStepStride)));
            else if (name == "Half Resolution") settings.halfResolution = value == "true" || value == "1";
        }
        const auto haze = ConvertLegacyHaze(hazeWidth, hazeOnset);
        settings.hazeHeight = haze.height;
        settings.hazeDistance = haze.distance;
        return settings.Sanitized();
    }

    void ResolveFogEffects(std::vector<BasicPostProcessEffect> &effects, bool fogMedia)
    {
        const auto isFog = [](const BasicPostProcessEffect &effect)
        { return effect.type == BasicPostProcessEffectType::VolumetricFog; };
        // The scene's packets come first, so the first fog packet is the scene's when it has one.
        std::vector<BasicPostProcessEffect> resolved;
        resolved.reserve(effects.size() + 1);
        bool haveFog = false;
        for (auto &effect : effects)
        {
            if (isFog(effect))
            {
                if (haveFog)
                    continue;
                haveFog = true;
            }
            resolved.push_back(std::move(effect));
        }
        if (!haveFog && fogMedia)
            resolved.push_back(PackHeightFogEffect(HeightFogSettings::MediaOnly()));
        effects = std::move(resolved);
    }
}
