// The Settlement inspector: the building types (a table over the Foliage component's types), the layout's numbers,
// and Generate. The numeric settings stay in the generic property editor. Building edits change one scene property,
// so they are ordinary undoable scene edits; generating replaces the Foliage component's placed buildings and records
// its own undo step.
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/SettlementComponent.h"
#include "PlutoGE/scene/procedural/SettlementLayout.h"
#include "PlutoGE/ui/ComponentInspectors.h"
#include "PlutoGE/ui/EditorShell.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>

namespace PlutoGE::ui
{
    namespace
    {
        namespace procedural = scene::procedural;
        const ImVec4 WarningColour(1.0f, 0.75f, 0.3f, 1.0f);

        void GenerateSettlementWithUndo(EditorShell &shell, scene::Entity &entity, scene::SettlementComponent &settlement)
        {
            auto *foliage = settlement.GetFoliage();
            shell.FlushPendingSceneEdits();
            using Snapshot = std::optional<scene::FoliageInstanceSnapshot>;
            const auto capture = [&] { return std::make_shared<Snapshot>(foliage ? Snapshot(foliage->CaptureInstanceSnapshot()) : std::nullopt); };
            auto before = capture();
            const auto result = settlement.Generate();
            auto after = capture();
            const auto id = entity.GetID();
            const auto restore = [id](const Snapshot &snapshot) {
                auto *scene = EditorShell::GetInstance().GetScene();
                auto *owner = scene ? scene->FindEntityByID(id) : nullptr;
                auto *target = owner ? owner->GetComponent<scene::FoliageComponent>() : nullptr;
                if (!target || !snapshot)
                    return false;
                target->RestoreInstanceSnapshot(*snapshot);
                return true;
            };
            std::size_t bytes = 0;
            for (const auto *snapshot : {before.get(), after.get()})
                if (*snapshot)
                    for (const auto &type : **snapshot)
                        bytes += type.size() * sizeof(scene::FoliageInstance);
            shell.PushSceneEditCommand("Generate Settlement", [restore, before] { return restore(*before); },
                                       [restore, after] { return restore(*after); }, bytes);
            // The buildings are not saved (they come back on load), so the scene only changes for the undo history.
            shell.MarkSceneDirty();
            shell.Log(EditorShell::ConsoleSeverity::Info,
                      "Settlement " + entity.GetName() + ": " + std::to_string(result.buildings) + " buildings placed.");
            for (const auto &warning : result.warnings)
                shell.Log(EditorShell::ConsoleSeverity::Warning, "Settlement " + entity.GetName() + ": " + warning);
        }

        bool EditFoliageType(const char *label, std::string &value, const std::vector<std::string> &names)
        {
            bool changed = false;
            const bool known = std::find(names.begin(), names.end(), value) != names.end();
            const std::string preview = value.empty() ? "(none)" : (known ? value : value + " (missing)");
            if (ImGui::BeginCombo(label, preview.c_str()))
            {
                for (const auto &name : names)
                    if (ImGui::Selectable(name.c_str(), name == value))
                        value = name, changed = true;
                ImGui::EndCombo();
            }
            return changed;
        }

        // One row per building type: which foliage type, what it is for, its footprint, where in town and how often.
        bool EditBuildings(std::vector<procedural::SettlementBuildingType> &buildings, const std::vector<std::string> &foliageTypes)
        {
            static constexpr std::array<const char *, procedural::SettlementBuildingRoleCount> Roles{"Terrace", "House", "Tower",
                                                                                                     "Industrial", "Landmark"};
            bool changed = false;
            std::optional<std::size_t> remove;
            constexpr ImGuiTableFlags Flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
            if (!buildings.empty() && ImGui::BeginTable("##Buildings", 6, Flags))
            {
                ImGui::TableSetupColumn("Foliage Type", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                ImGui::TableSetupColumn("Role", ImGuiTableColumnFlags_WidthStretch, 1.2f);
                ImGui::TableSetupColumn("Footprint (m)", ImGuiTableColumnFlags_WidthStretch, 1.6f);
                ImGui::TableSetupColumn("Density", ImGuiTableColumnFlags_WidthStretch, 1.6f);
                ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthStretch, 0.9f);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 20.0f);
                ImGui::TableHeadersRow();
                for (std::size_t index = 0; index < buildings.size(); ++index)
                {
                    auto &building = buildings[index];
                    ImGui::PushID(static_cast<int>(index));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= EditFoliageType("##Type", building.foliageType, foliageTypes);
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    int role = static_cast<int>(building.role);
                    if (ImGui::Combo("##Role", &role, Roles.data(), static_cast<int>(Roles.size())))
                        building.role = static_cast<procedural::SettlementBuildingRole>(role), changed = true;
                    ImGui::SetItemTooltip("Terrace: rows lining a block's streets. House: detached, set back, the outskirts.\n"
                                          "Tower: slabs inside a block. Industrial: halls at the edge. Landmark: on squares.");
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= ImGui::DragFloat2("##Footprint", &building.footprint.x, 0.1f, 2.0f, 400.0f, "%.1f");
                    ImGui::SetItemTooltip("Width along the street (the model's x) and depth (its z), at scale 1.");
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= ImGui::DragFloatRange2("##Density", &building.density.x, &building.density.y, 0.01f, 0.0f, 1.0f, "%.2f", "%.2f");
                    ImGui::SetItemTooltip("Where in town it is used: 0 the edge, 1 the old core.");
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= ImGui::DragFloat("##Weight", &building.weight, 0.01f, 0.0f, 100.0f, "%.2f");
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("x"))
                        remove = index;
                    ImGui::SetItemTooltip("Remove this building type.");
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (remove)
                buildings.erase(buildings.begin() + static_cast<std::ptrdiff_t>(*remove)), changed = true;
            if (ImGui::Button("Add Building Type"))
            {
                procedural::SettlementBuildingType building;
                // The first foliage type not used yet, so a new row is useful at once.
                for (const auto &name : foliageTypes)
                    if (std::none_of(buildings.begin(), buildings.end(), [&](const auto &other) { return other.foliageType == name; }))
                    {
                        building.foliageType = name;
                        break;
                    }
                buildings.push_back(std::move(building));
                changed = true;
            }
            return changed;
        }

        void DrawSettlementInspector(scene::Component &component, ComponentInspectorContext &context, std::vector<scene::Property> &properties)
        {
            auto &settlement = static_cast<scene::SettlementComponent &>(component);
            auto &shell = context.shell;
            auto &entity = context.entity;
            std::erase_if(properties, [](const scene::Property &property) { return property.name == "Buildings"; });

            auto *foliage = settlement.GetFoliage();
            if (!foliage)
                ImGui::TextColored(WarningColour, "Add a Foliage component with a type per building model.");

            if (ImGui::Button("Generate"))
                GenerateSettlementWithUndo(shell, entity, settlement);
            ImGui::SameLine();
            if (!settlement.HasGenerated())
                ImGui::TextDisabled("Not generated yet.");
            else if (!settlement.IsUpToDate())
                ImGui::TextColored(WarningColour, "Settings or position changed: Generate to apply.");
            else if (const auto layout = settlement.GetBuiltLayout())
            {
                const auto &stats = layout->Stats();
                ImGui::TextDisabled("%zu buildings, %zu blocks, %zu squares, %zu parks", stats.buildings, stats.blocks, stats.plazas,
                                    stats.parks);
                ImGui::SetItemTooltip("%zu cells left open (water, steep ground, past the edge); %zu lots dropped.", stats.openCells,
                                      stats.rejected);
            }
            for (const auto &warning : settlement.GetLastWarnings())
                ImGui::TextColored(WarningColour, "%s", warning.c_str());

            std::vector<std::string> foliageTypes;
            if (foliage)
                for (std::size_t index = 0; index < foliage->GetTypeCount(); ++index)
                    foliageTypes.push_back(foliage->GetType(index)->name);
            ImGui::SeparatorText("Buildings");
            auto settings = settlement.GetSettings();
            if (EditBuildings(settings.buildings, foliageTypes))
            {
                settlement.SetSettings(std::move(settings));
                entity.AddPrefabOverride("Component:SettlementComponent:Buildings");
                shell.MarkSceneDirty();
            }
            ImGui::TextDisabled("Terrain rules read this town through the Settlement input (%s:Streets).", entity.GetName().c_str());
        }
    }

    void RegisterSettlementInspectors()
    {
        RegisterComponentInspector(scene::GetComponentTypeID<scene::SettlementComponent>(), &DrawSettlementInspector);
    }
}
