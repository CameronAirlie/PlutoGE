#include "PlutoGE/scene/components/HeightFogComponent.h"

#include "FogPropertyText.h"
#include "PlutoGE/scene/Entity.h"

#include <optional>

namespace PlutoGE::scene
{
    std::vector<Property> HeightFogComponent::Serialize() const
    {
        using namespace fog_text;
        const auto &s = m_settings;
        return {
            {"Density", PropertyType::Float, Text(s.density)},
            {"Height Falloff", PropertyType::Float, Text(s.heightFalloff)},
            {"Max Opacity", PropertyType::Float, Text(s.maxOpacity)},
            {"Color", PropertyType::Color, ColorText(s.color)},
            {"Scattering", PropertyType::Float, Text(s.scattering)},
            {"Anisotropy", PropertyType::Float, Text(s.anisotropy)},
            {"Ambient Contribution", PropertyType::Float, Text(s.ambientContribution)},
            {"Directional Contribution", PropertyType::Float, Text(s.directionalContribution)},
            {"Local Light Contribution", PropertyType::Float, Text(s.localLightContribution)},
            {"Sky Occlusion", PropertyType::Float, Text(s.skyOcclusion)},
            {"Shadow Sky Occlusion", PropertyType::Float, Text(s.shadowSkyOcclusion)},
            {"Horizon Haze", PropertyType::Float, Text(s.horizonHaze)},
            {"Haze Height", PropertyType::Float, Text(s.hazeHeight)},
            {"Haze Distance", PropertyType::Float, Text(s.hazeDistance)},
            {"Noise Strength", PropertyType::Float, Text(s.noiseStrength)},
            {"Noise Scale", PropertyType::Float, Text(s.noiseScale)},
            {"Noise Wind", PropertyType::Vec2, Text(s.noiseWind)},
            {"Forest Haze", PropertyType::Float, Text(s.forestHaze.strength)},
            {"Forest Haze Fade", PropertyType::Float, Text(s.forestHaze.fade)},
            {"Volumetric Distance", PropertyType::Float, Text(s.volumetricDistance)},
            {"Step Count", PropertyType::Int, std::to_string(s.stepCount)},
            {"Shadow Step Stride", PropertyType::Int, std::to_string(s.shadowStepStride)},
            {"Half Resolution", PropertyType::Bool, s.halfResolution ? "true" : "false"},
        };
    }

    void HeightFogComponent::Deserialize(const std::vector<Property> &properties)
    {
        using namespace fog_text;
        auto s = m_settings;
        // Scenes saved before the haze was a layer give its old band's Haze Width, and its Haze Distance as the band's
        // onset; they convert together (HeightFog.h ConvertLegacyHaze).
        std::optional<float> legacyHazeWidth;
        bool hazeHeight = false;
        for (const auto &property : properties)
        {
            const auto &name = property.name;
            const auto &value = property.value;
            if (name == "Density") s.density = Float(value, s.density);
            else if (name == "Height Falloff") s.heightFalloff = Float(value, s.heightFalloff);
            else if (name == "Max Opacity") s.maxOpacity = Float(value, s.maxOpacity);
            else if (name == "Color") s.color = Vector<3>(value, s.color);
            else if (name == "Scattering") s.scattering = Float(value, s.scattering);
            else if (name == "Anisotropy") s.anisotropy = Float(value, s.anisotropy);
            else if (name == "Ambient Contribution") s.ambientContribution = Float(value, s.ambientContribution);
            else if (name == "Directional Contribution") s.directionalContribution = Float(value, s.directionalContribution);
            else if (name == "Local Light Contribution") s.localLightContribution = Float(value, s.localLightContribution);
            else if (name == "Sky Occlusion") s.skyOcclusion = Float(value, s.skyOcclusion);
            else if (name == "Shadow Sky Occlusion") s.shadowSkyOcclusion = Float(value, s.shadowSkyOcclusion);
            else if (name == "Horizon Haze") s.horizonHaze = Float(value, s.horizonHaze);
            else if (name == "Haze Height")
            {
                s.hazeHeight = Float(value, s.hazeHeight);
                hazeHeight = true;
            }
            else if (name == "Haze Width") legacyHazeWidth = Float(value, 4.0f);
            else if (name == "Haze Distance") s.hazeDistance = Float(value, s.hazeDistance);
            else if (name == "Noise Strength") s.noiseStrength = Float(value, s.noiseStrength);
            else if (name == "Noise Scale") s.noiseScale = Float(value, s.noiseScale);
            else if (name == "Noise Wind") s.noiseWind = Vector<2>(value, s.noiseWind);
            else if (name == "Forest Haze") s.forestHaze.strength = Float(value, s.forestHaze.strength);
            else if (name == "Forest Haze Fade") s.forestHaze.fade = Float(value, s.forestHaze.fade);
            else if (name == "Volumetric Distance") s.volumetricDistance = Float(value, s.volumetricDistance);
            else if (name == "Step Count") s.stepCount = Int(value, s.stepCount);
            else if (name == "Shadow Step Stride") s.shadowStepStride = Int(value, s.shadowStepStride);
            else if (name == "Half Resolution") s.halfResolution = Bool(value);
        }
        if (legacyHazeWidth && !hazeHeight)
        {
            const auto haze = render::ConvertLegacyHaze(*legacyHazeWidth, s.hazeDistance);
            s.hazeHeight = haze.height;
            s.hazeDistance = haze.distance;
        }
        SetAuthoredSettings(s);
    }

    void HeightFogComponent::SetAuthoredSettings(const render::HeightFogSettings &settings)
    {
        m_settings = settings.Sanitized();
        m_settings.baseHeight = 0.0f;
        if (m_settings.volumetricDistance < render::HeightFogSettings::kMinVolumetricDistance)
            m_settings.volumetricDistance = render::HeightFogSettings::kMinVolumetricDistance;
    }

    render::HeightFogSettings HeightFogComponent::GetSettings() const
    {
        auto settings = m_settings;
        if (const auto *owner = GetOwner())
            settings.baseHeight = owner->GetWorldPosition().y;
        return settings;
    }
}
