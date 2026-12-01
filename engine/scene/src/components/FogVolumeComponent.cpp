#include "PlutoGE/scene/components/FogVolumeComponent.h"

#include "FogPropertyText.h"
#include "PlutoGE/scene/Entity.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>

namespace PlutoGE::scene
{
    std::vector<Property> FogVolumeComponent::Serialize() const
    {
        using namespace fog_text;
        const auto &s = m_settings;
        return {
            {"Shape", PropertyType::Enum, std::to_string(static_cast<int>(s.shape)), {"Box", "Ellipsoid"}},
            {"Blend", PropertyType::Enum, std::to_string(static_cast<int>(s.blend)), {"Add", "Multiply"}},
            {"Size", PropertyType::Vec3, Text(m_size)},
            {"Density", PropertyType::Float, Text(s.density)},
            {"Albedo", PropertyType::Color, ColorText(s.albedo)},
            {"Anisotropy", PropertyType::Float, Text(s.anisotropy)},
            {"Emission", PropertyType::Vec3, Text(s.emission)},
            {"Edge Fade", PropertyType::Float, Text(s.edgeFade)},
            {"Height Falloff", PropertyType::Float, Text(s.heightFalloff)},
            {"Noise Strength", PropertyType::Float, Text(s.noiseStrength)},
            {"Noise Scale", PropertyType::Float, Text(s.noiseScale)},
        };
    }

    void FogVolumeComponent::Deserialize(const std::vector<Property> &properties)
    {
        using namespace fog_text;
        auto s = m_settings;
        auto size = m_size;
        for (const auto &property : properties)
        {
            const auto &name = property.name;
            const auto &value = property.value;
            if (name == "Shape") s.shape = Int(value, 0) == 1 ? render::FogVolumeShape::Ellipsoid : render::FogVolumeShape::Box;
            else if (name == "Blend") s.blend = Int(value, 0) == 1 ? render::FogVolumeBlend::Multiply : render::FogVolumeBlend::Add;
            else if (name == "Size") size = Vector<3>(value, size);
            else if (name == "Density") s.density = Float(value, s.density);
            else if (name == "Albedo") s.albedo = Vector<3>(value, s.albedo);
            else if (name == "Anisotropy") s.anisotropy = Float(value, s.anisotropy);
            else if (name == "Emission") s.emission = Vector<3>(value, s.emission);
            else if (name == "Edge Fade") s.edgeFade = Float(value, s.edgeFade);
            else if (name == "Height Falloff") s.heightFalloff = Float(value, s.heightFalloff);
            else if (name == "Noise Strength") s.noiseStrength = Float(value, s.noiseStrength);
            else if (name == "Noise Scale") s.noiseScale = Float(value, s.noiseScale);
        }
        SetSettings(s);
        SetSize(size);
    }

    void FogVolumeComponent::SetSize(const glm::vec3 &size)
    {
        for (int axis = 0; axis < 3; ++axis)
            m_size[axis] = std::isfinite(size[axis]) ? std::clamp(size[axis], kMinSize, kMaxSize) : m_size[axis];
    }

    glm::mat4 FogVolumeComponent::GetVolumeTransform() const
    {
        const glm::mat4 world = GetOwner() ? GetOwner()->GetWorldTransform() : glm::mat4(1.0f);
        return world * glm::scale(glm::mat4(1.0f), m_size);
    }

    render::FogVolume FogVolumeComponent::GetVolume() const
    {
        return render::FogVolume::Placed(m_settings, GetVolumeTransform());
    }
}
