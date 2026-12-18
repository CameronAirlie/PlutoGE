#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <sstream>

namespace PlutoGE::scene
{
    namespace
    {
        std::atomic<std::uint64_t> nextRevision{1};
    }

    void AdaptiveProbeVolumeComponent::SetSize(glm::vec3 size)
    {
        size = glm::max(size, glm::vec3(1.0f));
        if (size == m_size)
            return;
        m_size = size;
        m_revision = nextRevision.fetch_add(1);
    }

    void AdaptiveProbeVolumeComponent::GetWorldBounds(glm::vec3 &origin, glm::vec3 &size) const
    {
        const glm::vec3 centre = GetOwner() ? glm::vec3(GetOwner()->GetWorldTransform()[3]) : glm::vec3(0.0f);
        origin = centre - m_size * 0.5f;
        size = m_size;
    }

    void AdaptiveProbeVolumeComponent::Configure(float spacing, int levels, int budget, int directions, float clearance)
    {
        m_spacing = std::isfinite(spacing) ? std::clamp(spacing, kMinSpacing, kMaxSpacing) : 1.0f;
        m_levels = std::clamp(levels, 1, kAdaptiveProbeMaxLevels);
        m_budget = std::clamp(budget, 64, static_cast<int>(kAdaptiveProbeMaxCount));
        m_directions = std::clamp(directions, 64, 4096);
        m_clearance = std::isfinite(clearance) ? std::clamp(clearance, 0.001f, 0.1f) : 0.02f;
    }

    void AdaptiveProbeVolumeComponent::SetBlendDistance(float distance)
    {
        distance = std::isfinite(distance) ? std::max(distance, 0.0f) : 0.0f;
        if (distance == m_blendDistance)
            return;
        m_blendDistance = distance;
        m_revision = nextRevision.fetch_add(1);
    }

    void AdaptiveProbeVolumeComponent::SetReflectionOcclusion(float strength)
    {
        strength = std::isfinite(strength) ? std::clamp(strength, 0.0f, 1.0f) : 1.0f;
        if (strength == m_reflectionOcclusion)
            return;
        m_reflectionOcclusion = strength;
        m_revision = nextRevision.fetch_add(1);
    }

    bool AdaptiveProbeVolumeComponent::HasUsableBake() const
    {
        if (!IsEnabled() || (GetOwner() && !GetOwner()->IsActive()) || !m_baked || !m_baked->IsValid())
            return false;
        glm::vec3 origin, size;
        GetWorldBounds(origin, size);
        return glm::all(glm::lessThanEqual(glm::abs(origin - m_baked->origin), glm::vec3(0.001f))) &&
               glm::all(glm::lessThanEqual(glm::abs(size - m_baked->size), glm::vec3(0.001f)));
    }

    void AdaptiveProbeVolumeComponent::SetBakedVolume(AdaptiveProbeVolume volume)
    {
        m_baked = volume.IsValid() ? std::make_shared<const AdaptiveProbeVolume>(std::move(volume)) : nullptr;
        m_reference.clear();
        m_revision = nextRevision.fetch_add(1);
    }

    void AdaptiveProbeVolumeComponent::ClearBake()
    {
        m_baked.reset();
        m_reference.clear();
        m_revision = nextRevision.fetch_add(1);
    }

    void AdaptiveProbeVolumeComponent::SetDataReference(std::string reference)
    {
        // Saved data changes; the probes in memory do not.
        m_reference = std::move(reference);
    }

    bool AdaptiveProbeVolumeComponent::LoadData(std::string *error)
    {
        if (m_reference.empty())
            return false;
        const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(m_reference);
        if (path.empty())
        {
            if (error) *error = "Cannot resolve " + m_reference;
            return false;
        }
        auto volume = ReadAdaptiveProbeFile(path, error);
        if (!volume)
            return false;
        m_baked = std::make_shared<const AdaptiveProbeVolume>(std::move(*volume));
        m_revision = nextRevision.fetch_add(1);
        return true;
    }

    std::vector<Property> AdaptiveProbeVolumeComponent::SerializeEditableProperties() const
    {
        std::ostringstream size;
        size << m_size.x << ',' << m_size.y << ',' << m_size.z;
        return {{"Size", PropertyType::Vec3, size.str()},
                {"Probe Spacing", PropertyType::Float, std::to_string(m_spacing)},
                {"Detail Levels", PropertyType::Int, std::to_string(m_levels)},
                {"Probe Budget", PropertyType::Int, std::to_string(m_budget)},
                {"Direction Count", PropertyType::Int, std::to_string(m_directions)},
                {"Surface Clearance", PropertyType::Float, std::to_string(m_clearance)},
                {"Blend Distance", PropertyType::Float, std::to_string(m_blendDistance)},
                {"Sky Lighting", PropertyType::Enum, std::to_string(static_cast<int>(m_skyLighting)), {"Live", "Baked"}},
                {"Reflection Occlusion", PropertyType::Float, std::to_string(m_reflectionOcclusion)}};
    }

    std::vector<Property> AdaptiveProbeVolumeComponent::Serialize() const
    {
        auto properties = SerializeEditableProperties();
        if (!m_reference.empty())
            properties.push_back({"Baked Data", PropertyType::String, m_reference});
        return properties;
    }

    void AdaptiveProbeVolumeComponent::Deserialize(const std::vector<Property> &properties)
    {
        float spacing = m_spacing, clearance = m_clearance;
        int levels = m_levels, budget = m_budget, directions = m_directions;
        std::optional<std::string> reference;
        for (const auto &p : properties)
        {
            try
            {
                if (p.name == "Size")
                {
                    auto value = p.value;
                    std::replace(value.begin(), value.end(), ',', ' ');
                    std::istringstream in(value);
                    glm::vec3 size = m_size;
                    in >> size.x >> size.y >> size.z;
                    if (in) SetSize(size);
                }
                else if (p.name == "Probe Spacing") spacing = std::stof(p.value);
                else if (p.name == "Detail Levels") levels = std::stoi(p.value);
                else if (p.name == "Probe Budget") budget = std::stoi(p.value);
                else if (p.name == "Direction Count") directions = std::stoi(p.value);
                else if (p.name == "Surface Clearance") clearance = std::stof(p.value);
                else if (p.name == "Blend Distance") SetBlendDistance(std::stof(p.value));
                else if (p.name == "Sky Lighting") m_skyLighting = std::stoi(p.value) == 1 ? AmbientSkyLighting::Baked : AmbientSkyLighting::Live;
                else if (p.name == "Reflection Occlusion") SetReflectionOcclusion(std::stof(p.value));
                else if (p.name == "Baked Data") reference = p.Text();
            }
            catch (const std::exception &)
            {
                // Keep the previous value on malformed data.
            }
        }
        Configure(spacing, levels, budget, directions, clearance);
        // The same file keeps the probes already in memory (inspector edits re-deserialize). Lighting without its file
        // falls back to the other ambient terms: say so rather than fail the scene.
        if (reference && *reference != m_reference)
        {
            m_reference = *reference;
            m_baked.reset();
            m_revision = nextRevision.fetch_add(1);
            std::string error;
            if (!m_reference.empty() && !LoadData(&error))
                std::cerr << "Adaptive probe volume not loaded: " << error << std::endl;
        }
    }
}
