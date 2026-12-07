#include "PlutoGE/scene/components/SettlementComponent.h"

#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/TerrainWorldComponent.h"
#include "PlutoGE/scene/procedural/ProceduralNoise.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <sstream>

namespace PlutoGE::scene
{
    namespace
    {
        template <typename Visit>
        void ForEachEntity(const Scene &scene, Visit &&visit)
        {
            const auto walk = [&](auto &&self, const Entity *entity) -> void {
                visit(*entity);
                for (const auto *child : entity->GetChildren())
                    self(self, child);
            };
            for (const auto *root : scene.GetRootEntities())
                walk(walk, root);
        }

        std::string Number(float value)
        {
            std::ostringstream out;
            out.precision(9);
            out << value;
            return out.str();
        }

        float ParseFloat(const Property &property, float fallback)
        {
            try
            {
                return std::stof(property.value);
            }
            catch (...)
            {
                return fallback;
            }
        }

        int ParseInt(const Property &property, int fallback)
        {
            try
            {
                return std::stoi(property.value);
            }
            catch (...)
            {
                return fallback;
            }
        }

        glm::vec3 ParseVec3(const std::string &text, glm::vec3 fallback)
        {
            glm::vec3 value = fallback;
            std::string normalized = text;
            std::replace(normalized.begin(), normalized.end(), ',', ' ');
            std::istringstream in(normalized);
            if (!(in >> value.x >> value.y >> value.z))
                return fallback;
            return value;
        }

        // The settings as named numbers, shared by Serialize and the layout signature.
        struct Field
        {
            const char *name;
            float procedural::SettlementSettings::*member;
        };
        constexpr Field Fields[]{
            {"Radius", &procedural::SettlementSettings::radius},
            {"Core", &procedural::SettlementSettings::core},
            {"BlockSize", &procedural::SettlementSettings::blockSize},
            {"OuterBlockSize", &procedural::SettlementSettings::outerBlockSize},
            {"StreetWidth", &procedural::SettlementSettings::streetWidth},
            {"OuterStreetWidth", &procedural::SettlementSettings::outerStreetWidth},
            {"AvenueWidth", &procedural::SettlementSettings::avenueWidth},
            {"RingRadius", &procedural::SettlementSettings::ringRadius},
            {"Irregularity", &procedural::SettlementSettings::irregularity},
            {"EdgeBreakup", &procedural::SettlementSettings::edgeBreakup},
            {"PlazaChance", &procedural::SettlementSettings::plazaChance},
            {"ParkChance", &procedural::SettlementSettings::parkChance},
            {"IndustryChance", &procedural::SettlementSettings::industryChance},
            {"TowerChance", &procedural::SettlementSettings::towerChance},
            {"MaxSlope", &procedural::SettlementSettings::maxSlope},
            {"WaterLevel", &procedural::SettlementSettings::waterLevel},
        };
    }

    void SettlementComponent::SetSettings(procedural::SettlementSettings settings)
    {
        m_settings = std::move(settings);
    }

    void SettlementComponent::Update(float)
    {
        if (!m_generateOnLoad || m_generated || !GetOwner())
            return;
        const auto result = Generate();
        // Generated without anyone watching: what went wrong is only seen here.
        std::clog << "Settlement " << GetOwner()->GetName() << ": " << result.buildings << " buildings\n";
        for (const auto &warning : result.warnings)
            std::clog << "Settlement " << GetOwner()->GetName() << ": " << warning << "\n";
    }

    std::vector<Property> SettlementComponent::Serialize() const
    {
        std::vector<Property> properties;
        properties.push_back({"Seed", PropertyType::Int, std::to_string(m_settings.seed)});
        for (const auto &field : Fields)
            properties.push_back({field.name, PropertyType::Float, Number(m_settings.*field.member)});
        properties.push_back({"Avenues", PropertyType::Int, std::to_string(m_settings.avenues)});
        properties.push_back({"RoofColour", PropertyType::Vec3,
                              Number(m_settings.roofColour.r) + "," + Number(m_settings.roofColour.g) + "," + Number(m_settings.roofColour.b)});
        properties.push_back({"Buildings", PropertyType::String, procedural::EncodeSettlementBuildings(m_settings.buildings)});
        properties.push_back({"GenerateOnLoad", PropertyType::Bool, m_generateOnLoad ? "true" : "false"});
        return properties;
    }

    void SettlementComponent::Deserialize(const std::vector<Property> &properties)
    {
        auto settings = m_settings;
        for (const auto &property : properties)
        {
            if (property.name == "Seed")
                settings.seed = static_cast<std::uint32_t>(std::max(ParseInt(property, static_cast<int>(settings.seed)), 0));
            else if (property.name == "Avenues")
                settings.avenues = ParseInt(property, settings.avenues);
            else if (property.name == "RoofColour")
                settings.roofColour = ParseVec3(property.value, settings.roofColour);
            else if (property.name == "Buildings")
                settings.buildings = procedural::DecodeSettlementBuildings(property.Text());
            else if (property.name == "GenerateOnLoad")
                m_generateOnLoad = property.value == "true" || property.value == "1";
            else
                for (const auto &field : Fields)
                    if (property.name == field.name)
                        settings.*field.member = ParseFloat(property, settings.*field.member);
        }
        SetSettings(std::move(settings));
    }

    FoliageComponent *SettlementComponent::GetFoliage() const
    {
        return GetOwner() ? GetOwner()->GetComponent<FoliageComponent>() : nullptr;
    }

    std::uint64_t SettlementComponent::Signature() const
    {
        std::ostringstream text;
        for (const auto &property : Serialize())
            text << property.name << '=' << property.Text() << ';';
        if (const auto *owner = GetOwner())
        {
            const glm::vec3 position(owner->GetWorldTransform()[3]);
            text << std::lround(position.x * 100.0f) << ',' << std::lround(position.y * 100.0f) << ',' << std::lround(position.z * 100.0f);
        }
        return std::hash<std::string>{}(text.str()) | 1u;
    }

    procedural::SettlementGround SettlementComponent::MakeGround(glm::vec2 centre, std::vector<std::string> &warnings) const
    {
        const auto *owner = GetOwner();
        const Scene *scene = owner ? owner->GetScene() : nullptr;
        const auto &s = m_settings;
        const float reach = s.radius * (1.0f + s.edgeBreakup) + s.outerBlockSize * 2.0f;
        const glm::vec2 low = centre - reach, high = centre + reach;

        // Terrain worlds: their tiles' files, read once for the whole settlement.
        std::vector<std::shared_ptr<const TerrainWorldComponent::WorldHeights>> worlds;
        // Plain terrains (not a world's tiles): sampled where they are.
        struct Plain
        {
            const TerrainComponent *terrain;
            glm::mat4 world;
            glm::mat4 inverse;
        };
        std::vector<Plain> plains;
        if (scene)
            ForEachEntity(*scene, [&](const Entity &entity) {
                if (!entity.IsActive())
                    return;
                if (const auto *world = entity.GetComponent<TerrainWorldComponent>(); world && world->IsEnabled())
                {
                    std::string error;
                    if (auto heights = world->ReadWorldHeights(low, high, &error))
                        worlds.push_back(std::make_shared<const TerrainWorldComponent::WorldHeights>(std::move(*heights)));
                    return;
                }
                const auto *terrain = entity.GetComponent<TerrainComponent>();
                const auto *parent = entity.GetParent();
                if (!terrain || (parent && parent->GetComponent<TerrainWorldComponent>()) || TerrainWorldComponent::IsTileTemplate(entity))
                    return;
                const glm::mat4 world = entity.GetWorldTransform();
                plains.push_back({terrain, world, glm::inverse(world)});
            });
        if (worlds.empty() && plains.empty())
        {
            warnings.push_back("No terrain under the settlement: it is laid out flat at its entity's height.");
            const float height = owner ? owner->GetWorldTransform()[3].y : 0.0f;
            return [height](glm::vec2) { return std::optional<float>(height); };
        }
        // Plain terrains read their heights on the calling thread, so the ground copies what it needs from them now.
        struct PlainCopy
        {
            int width, depth;
            float cell;
            glm::mat4 world, inverse;
            std::vector<float> heights;
        };
        std::vector<PlainCopy> copies;
        for (const auto &plain : plains)
        {
            PlainCopy copy{plain.terrain->GetWidth(), plain.terrain->GetDepth(), plain.terrain->GetCellSize(), plain.world, plain.inverse, {}};
            copy.heights.reserve(static_cast<std::size_t>(copy.width) * copy.depth);
            for (int z = 0; z < copy.depth; ++z)
                for (int x = 0; x < copy.width; ++x)
                    copy.heights.push_back(plain.terrain->GetSurfaceSampleHeight(x, z));
            copies.push_back(std::move(copy));
        }
        return [worlds = std::move(worlds), copies = std::move(copies)](glm::vec2 point) -> std::optional<float> {
            for (const auto &world : worlds)
                if (auto height = world->Sample(point))
                    return height;
            for (const auto &copy : copies)
            {
                const glm::vec3 local = glm::vec3(copy.inverse * glm::vec4(point.x, 0.0f, point.y, 1.0f)) / copy.cell;
                if (local.x < 0.0f || local.z < 0.0f || local.x > static_cast<float>(copy.width - 1) || local.z > static_cast<float>(copy.depth - 1))
                    continue;
                const int x = std::min(static_cast<int>(local.x), copy.width - 2), z = std::min(static_cast<int>(local.z), copy.depth - 2);
                const float tx = local.x - static_cast<float>(x), tz = local.z - static_cast<float>(z);
                const auto at = [&](int ix, int iz) { return copy.heights[static_cast<std::size_t>(iz) * copy.width + ix]; };
                const float h = glm::mix(glm::mix(at(x, z), at(x + 1, z), tx), glm::mix(at(x, z + 1), at(x + 1, z + 1), tx), tz);
                return (copy.world * glm::vec4(local.x * copy.cell, h, local.z * copy.cell, 1.0f)).y;
            }
            return std::nullopt;
        };
    }

    std::shared_ptr<const procedural::SettlementLayout> SettlementComponent::GetLayout() const
    {
        const auto *owner = GetOwner();
        if (!owner)
            return nullptr;
        const std::uint64_t signature = Signature();
        std::lock_guard lock(m_layoutMutex);
        if (m_layout && m_layoutSignature == signature)
            return m_layout;
        const glm::vec3 position(owner->GetWorldTransform()[3]);
        const glm::vec2 centre(position.x, position.z);
        m_layoutWarnings.clear();
        const auto ground = MakeGround(centre, m_layoutWarnings);
        m_layout = procedural::SettlementLayout::Generate(m_settings, centre, ground);
        m_layoutSignature = signature;
        ++m_layoutBuilds;
        if (m_settings.buildings.empty())
            m_layoutWarnings.push_back("The settlement has no building types: only its streets and blocks are laid out.");
        return m_layout;
    }

    SettlementComponent::GenerateResult SettlementComponent::Generate()
    {
        GenerateResult result;
        m_generated = true; // generate-on-load does not retry every frame
        const auto layoutBuildsBefore = m_layoutBuilds;
        const auto layout = GetLayout();
        auto *owner = GetOwner();
        if (!layout || !owner)
        {
            result.warnings.push_back("A settlement needs an entity in a scene.");
            m_lastWarnings = result.warnings;
            return result;
        }
        {
            std::lock_guard lock(m_layoutMutex);
            result.warnings = m_layoutWarnings;
        }

        auto *foliage = GetFoliage();
        if (!foliage)
            result.warnings.push_back("A settlement places its buildings in a Foliage component on its entity: add one, with a type "
                                      "for each building model.");
        else
        {
            const auto &types = layout->Settings().buildings;
            std::vector<int> typeIndex(types.size(), -1);
            for (std::size_t index = 0; index < types.size(); ++index)
            {
                for (std::size_t type = 0; type < foliage->GetTypeCount(); ++type)
                    if (foliage->GetType(type)->name == types[index].foliageType)
                        typeIndex[index] = static_cast<int>(type);
                if (typeIndex[index] < 0)
                    result.warnings.push_back("Building \"" + types[index].foliageType + "\" is not a type of the Foliage component.");
            }
            auto snapshot = foliage->CaptureInstanceSnapshot();
            for (auto &instances : snapshot)
                std::erase_if(instances, [](const FoliageInstance &instance) { return IsProceduralFoliageInstanceId(instance.id); });
            const glm::mat4 ownerWorld = owner->GetWorldTransform();
            const glm::mat4 toLocal = glm::inverse(ownerWorld);
            const glm::vec3 forward(ownerWorld * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));
            const float ownerYaw = std::atan2(forward.x, forward.z);
            for (const auto &building : layout->Buildings())
            {
                const int type = building.type < typeIndex.size() ? typeIndex[building.type] : -1;
                if (type < 0 || static_cast<std::size_t>(type) >= snapshot.size())
                    continue;
                const glm::vec3 local(toLocal * glm::vec4(building.position, 1.0f));
                snapshot[static_cast<std::size_t>(type)].push_back(
                    {building.id, local, glm::vec3(0.0f, glm::degrees(building.yaw - ownerYaw), 0.0f), building.scale});
                ++result.buildings;
            }
            // The buildings come back on every load: the scene does not keep them.
            foliage->SetSaveProceduralInstances(false);
            foliage->RestoreInstanceSnapshot(snapshot);
        }

        // Tiles that painted streets from an older layout paint them again.
        const std::uint64_t signature = m_layoutSignature;
        if (m_layoutBuilds > 1 && (m_layoutBuilds != layoutBuildsBefore || signature != m_appliedSignature) && owner->GetScene())
            ForEachEntity(*owner->GetScene(), [](const Entity &entity) {
                if (auto *world = const_cast<Entity &>(entity).GetComponent<TerrainWorldComponent>(); world && entity.IsActive())
                    world->RefreshTiles();
            });
        m_appliedSignature = signature;
        m_lastWarnings = result.warnings;
        return result;
    }

    std::shared_ptr<const procedural::SettlementSet> SettlementComponent::Collect(const Scene &scene)
    {
        std::shared_ptr<procedural::SettlementSet> set;
        ForEachEntity(scene, [&](const Entity &entity) {
            if (!entity.IsActive())
                return;
            for (const auto *settlement : entity.GetComponents<SettlementComponent>())
            {
                if (!settlement->IsEnabled())
                    continue;
                if (auto layout = settlement->GetLayout())
                {
                    if (!set)
                        set = std::make_shared<procedural::SettlementSet>();
                    set->Add(entity.GetName(), std::move(layout));
                }
            }
        });
        return set;
    }
}
