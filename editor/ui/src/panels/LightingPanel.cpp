#include "PlutoGE/ui/panels/LightingPanel.h"

#include "PlutoGE/ui/EditorIcons.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/EditorTheme.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/render/Mesh.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

namespace PlutoGE::ui
{
    namespace
    {
        // A status line: an icon and words, coloured, so the state never rests on colour alone.
        void StatusLine(EditorColor color, const char *icon, const std::string &text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(color));
            ImGui::TextUnformatted(icon);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
        }

        void Hint(const char *text)
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::TextMuted));
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }

        std::string Ago(std::chrono::system_clock::time_point when)
        {
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now() - when).count();
            if (seconds < 60)
                return "just now";
            if (seconds < 3600)
                return std::to_string(seconds / 60) + (seconds < 120 ? " minute ago" : " minutes ago");
            return std::to_string(seconds / 3600) + (seconds < 7200 ? " hour ago" : " hours ago");
        }

        std::string Duration(double seconds)
        {
            const int whole = static_cast<int>(std::lround(seconds));
            if (whole < 60)
                return std::to_string(std::max(whole, 1)) + " s";
            return std::to_string(whole / 60) + " min " + std::to_string(whole % 60) + " s";
        }

        std::string Megabytes(double megabytes)
        {
            if (megabytes < 0.1)
                return "under 0.1 MB";
            char text[32];
            std::snprintf(text, sizeof(text), megabytes < 10.0 ? "%.1f MB" : "%.0f MB", megabytes);
            return text;
        }

        std::string Plural(int count, const char *one, const char *many)
        {
            return std::to_string(count) + " " + (count == 1 ? one : many);
        }

        const char *QualityName(scene::LightmapQuality quality)
        {
            switch (quality)
            {
            case scene::LightmapQuality::Draft: return "Draft";
            case scene::LightmapQuality::Standard: return "Standard";
            case scene::LightmapQuality::High: return "High";
            default: return "Custom";
            }
        }

        void ForEachEntity(const scene::Scene &scene, const std::function<void(const scene::Entity &)> &visit)
        {
            const std::function<void(const scene::Entity &)> walk = [&](const scene::Entity &entity) {
                visit(entity);
                for (const auto *child : entity.GetChildren())
                    walk(*child);
            };
            for (const auto *root : scene.GetRootEntities())
                walk(*root);
        }

        // A full-width button that keeps a comfortable height for pointer and keyboard use.
        bool WideButton(const char *label, float height = 0.0f)
        {
            return ImGui::Button(label, ImVec2(-FLT_MIN, height > 0.0f ? height : ImGui::GetFrameHeight() * 1.5f));
        }
    }

    void LightingPanel::RefreshSummary(const scene::Scene &scene)
    {
        Summary summary;
        ForEachEntity(scene, [&](const scene::Entity &entity) {
            if (!entity.IsActive())
                return;
            if (const auto *mesh = entity.GetComponent<scene::MeshComponent>();
                mesh && mesh->IsEnabled() && mesh->IsStatic() && mesh->GetLightmapScale() > 0.0f && mesh->GetMesh())
            {
                if (mesh->GetMesh()->HasLightmapUvs())
                    ++summary.lightmappedMeshes;
                else
                {
                    summary.meshesWithoutUvs.push_back(entity.GetID());
                    if (summary.firstModelWithoutUvs.empty())
                        summary.firstModelWithoutUvs = mesh->GetMeshAssetReference();
                }
            }
            if (const auto *light = entity.GetComponent<scene::LightComponent>(); light && light->IsEnabled())
                ++(light->GetBakeMode() == render::LightBakeMode::Realtime ? summary.realtimeLights : summary.bakedLights);
            if (const auto *capture = entity.GetComponent<scene::IblCaptureComponent>(); capture && capture->IsEnabled())
                ++(capture->IsAutomaticallyPlaced() ? summary.automaticCaptures : summary.manualCaptures);
        });
        for (const auto *volume : scene.GetAdaptiveProbeVolumes())
            if (volume->IsEnabled() && volume->GetOwner() && volume->GetOwner()->IsActive())
                summary.adaptiveVolumes.push_back({volume->GetOwner()->GetID(), volume->GetOwner()->GetName(),
                                                   volume->HasUsableBake(), volume->GetBakedVolume() && !volume->HasUsableBake()});
        for (const auto *volume : scene.GetAmbientLightVolumes())
            if (volume->IsEnabled() && volume->GetOwner() && volume->GetOwner()->IsActive())
                summary.ambientVolumes.push_back({volume->GetOwner()->GetID(), volume->GetOwner()->GetName(), volume->HasUsableBake(),
                                                  volume->GetBakedVolume().IsValid() && !volume->HasUsableBake()});
        summary.fingerprint = scene::ComputeLightingFingerprint(scene);
        m_summary = std::move(summary);
    }

    void LightingPanel::Render()
    {
        if (!BeginPanel())
        {
            EndPanel();
            return;
        }
        auto &shell = EditorShell::GetInstance();
        auto *scene = shell.GetScene();
        if (!scene)
        {
            Hint("Open a scene to bake its lighting.");
            EndPanel();
            return;
        }
        RenderContent(*scene);
        EndPanel();
    }

    void LightingPanel::RenderContent(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        // The summary walks the scene: a few times a second is enough, and at once for another scene.
        const double now = ImGui::GetTime();
        if (m_summaryScene != &scene || m_summaryRevision != shell.GetSceneRevision() || now - m_summaryTime > 0.5 ||
            m_summaryTime < 0.0)
        {
            RefreshSummary(scene);
            m_summaryTime = now;
            m_summaryScene = &scene;
            m_summaryRevision = shell.GetSceneRevision();
        }
        ImGui::PushTextWrapPos(0.0f);
        RenderStatus(scene);
        const bool busy = shell.IsLightingBakeBusy();
        // Everything but Cancel stays readable and locked while a bake runs: the bake holds the scene's objects.
        ImGui::BeginDisabled(busy);
        RenderIssues(scene);
        RenderSceneSettings(scene);
        RenderContents(scene);
        RenderQuality(scene);
        RenderBakedData(scene);
        ImGui::EndDisabled();
        ImGui::PopTextWrapPos();
    }

    void LightingPanel::RenderStatus(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        const bool busy = shell.IsLightingBakeBusy();
        const bool lightmaps = baked && baked->HasBake();
        const bool probes = scene.HasBakedProbeVolume() ||
            std::ranges::any_of(m_summary.adaptiveVolumes, [](const NamedEntity &volume) { return volume.baked; }) ||
            std::ranges::any_of(m_summary.ambientVolumes, [](const NamedEntity &volume) { return volume.baked; });
        const bool movedVolume =
            std::ranges::any_of(m_summary.adaptiveVolumes, [](const NamedEntity &volume) { return volume.stale; }) ||
            std::ranges::any_of(m_summary.ambientVolumes, [](const NamedEntity &volume) { return volume.stale; });
        const bool changed = lightmaps && baked->GetBakeFingerprint() != 0 && baked->GetBakeFingerprint() != m_summary.fingerprint;

        if (busy)
            StatusLine(EditorColor::Accent, icons::History, "Baking lighting...");
        else if (!lightmaps && !probes)
            StatusLine(EditorColor::TextMuted, icons::Info, "Not baked yet. Static meshes and probes have no baked light.");
        else if (changed || movedVolume)
            StatusLine(EditorColor::Warning, icons::Warning,
                       changed ? "Out of date: lights or static objects changed since the last bake."
                               : "Out of date: a probe volume moved or was resized since its bake.");
        else
            StatusLine(EditorColor::Success, icons::Check, "Baked lighting is up to date.");

        if (const auto *report = shell.GetLastLightingBake(); report && !busy)
        {
            std::string line = report->result.succeeded
                ? "Last bake " + Ago(report->finishedAt) + ", took " + Duration(report->seconds) + "."
                : report->cancelled ? "The last bake was cancelled." : "The last bake failed: " + report->result.message;
            Hint(line.c_str());
        }

        ImGui::Spacing();
        if (busy)
        {
            const auto progress = shell.GetLightingBakeProgress();
            std::string label = progress.stage.empty() ? std::string("Working") : progress.stage;
            if (progress.stepCount > 1)
                label = "Step " + std::to_string(progress.step) + " of " + std::to_string(progress.stepCount) + ": " + label;
            if (progress.fraction >= 0.0f)
                label += " " + std::to_string(static_cast<int>(progress.fraction * 100.0f)) + "%";
            label += "  (" + Duration(shell.GetLightingBakeElapsedSeconds()) + ")";
            // Without a fraction the bar sweeps, so it still shows the editor is working.
            const float fraction = progress.fraction >= 0.0f ? progress.fraction : -1.0f * static_cast<float>(ImGui::GetTime());
            ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 1.5f), label.c_str());
            if (progress.preparing)
                Hint("Gathering the scene's geometry. The editor pauses for a moment on large scenes.");
            if (WideButton((std::string(icons::Close) + " Cancel Bake").c_str(), ImGui::GetFrameHeight() * 1.2f))
                shell.CancelLightingBake();
            return;
        }

        // The main action: everything, at the chosen quality.
        auto quality = baked ? scene::GetLightmapQuality(baked->GetBakeSettings()) : scene::LightmapQuality::Standard;
        const float qualityWidth = ImGui::CalcTextSize("Standard").x + ImGui::GetFrameHeight() * 2.5f;
        const float bakeWidth = ImGui::GetContentRegionAvail().x - qualityWidth - ImGui::GetStyle().ItemSpacing.x;
        ImGui::PushStyleColor(ImGuiCol_Button, GetEditorColor(EditorColor::Accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetEditorColor(EditorColor::AccentHovered));
        ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::AccentText));
        const bool bake = ImGui::Button((std::string(icons::EntityDirectionalLight) + "  Bake Lighting").c_str(),
                                        ImVec2(std::max(bakeWidth, ImGui::GetFrameHeight() * 6.0f), ImGui::GetFrameHeight() * 1.6f));
        ImGui::PopStyleColor(3);
        ImGui::SetItemTooltip("Bakes lightmaps for static meshes, the probe volumes that light moving objects, and\n"
                              "automatic reflection captures, from Mixed and Baked lights and the sky. Saves the scene\n"
                              "when done. Shortcut: Ctrl+Alt+B.");
        if (bake)
            shell.RequestLightingBake(EditorShell::LightingBakeScope::Everything);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(qualityWidth);
        ImGui::AlignTextToFramePadding();
        if (ImGui::BeginCombo("##Quality", QualityName(quality)))
        {
            for (const auto option : {scene::LightmapQuality::Draft, scene::LightmapQuality::Standard, scene::LightmapQuality::High})
            {
                if (ImGui::Selectable(QualityName(option), option == quality))
                {
                    auto &component = shell.EnsureBakedLighting();
                    auto settings = component.GetBakeSettings();
                    scene::ApplyLightmapQuality(settings, option);
                    component.SetBakeSettings(settings);
                    shell.MarkSceneDirty();
                }
                ImGui::SetItemTooltip("%s", option == scene::LightmapQuality::Draft ? "Fast and noisy: for checking light placement."
                                          : option == scene::LightmapQuality::Standard ? "Clean light for most scenes."
                                          : "Fewer artefacts in dim corners; bakes about four times longer than Standard.");
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Bake quality: how many rays each lightmap texel traces. Resolution is set under Lightmaps.");
        if (ImGui::SmallButton("Bake probes only"))
            shell.RequestLightingBake(EditorShell::LightingBakeScope::ProbesOnly);
        ImGui::SetItemTooltip("Faster: re-bakes the probe volumes and reflection captures that light moving objects,\n"
                              "and keeps the lightmaps. Lights of every Mode light the probes.");
    }

    void LightingPanel::RenderIssues(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        auto *baked = scene.GetBakedLighting();
        const auto *report = shell.GetLastLightingBake();
        struct Row
        {
            EditorColor color;
            const char *icon;
            std::string text;
            std::vector<std::uint32_t> select;
            std::function<void()> fix;
            const char *fixLabel = nullptr;
        };
        std::vector<Row> rows;
        if (baked && baked->GetLightingMode() == scene::SceneLightingMode::Realtime && baked->HasBake())
            rows.push_back({EditorColor::Warning, icons::Warning, "Lighting is set to Realtime, so the baked lightmaps are not used.", {},
                            [&] { baked->SetLightingMode(scene::SceneLightingMode::Baked); shell.MarkSceneDirty(); }, "Use Baked"});
        if (!m_summary.meshesWithoutUvs.empty())
        {
            Row row{EditorColor::Warning, icons::Warning,
                    Plural(static_cast<int>(m_summary.meshesWithoutUvs.size()), "static mesh has", "static meshes have") +
                        " no lightmap UVs and will be lit like moving objects. Turn on Generate Lightmap UVs in the "
                        "model's import settings.",
                    m_summary.meshesWithoutUvs};
            if (!m_summary.firstModelWithoutUvs.empty())
            {
                row.fix = [&shell, reference = m_summary.firstModelWithoutUvs] { shell.RevealAsset(reference); };
                row.fixLabel = "Show Model";
            }
            rows.push_back(std::move(row));
        }
        if (m_summary.bakedLights == 0 && m_summary.realtimeLights > 0)
            rows.push_back({EditorColor::TextMuted, icons::Info,
                            "Every light is Realtime: the bake adds bounce light from the sky only. Set a light's Mode to "
                            "Mixed or Baked to bake its light.", {}});
        if (const auto status = scene::DescribeMixedShadows(scene); status.warning)
            rows.push_back({EditorColor::Warning, icons::Warning, "Mixed shadows: " + status.message, {}});
        if (report && report->result.succeeded && report->sceneRevision == shell.GetSceneRevision())
            for (const auto &issue : report->result.issues)
            {
                // Missing UVs are reported live above.
                if (issue.kind == scene::SceneBakeIssue::Kind::MissingLightmapUvs)
                    continue;
                Row row{EditorColor::Warning, icons::Warning, issue.message, issue.entities};
                if (issue.kind == scene::SceneBakeIssue::Kind::LightmapDensityLowered && baked)
                {
                    row.fix = [&shell, baked] {
                        auto settings = baked->GetBakeSettings();
                        ++settings.maxPages;
                        baked->SetBakeSettings(settings);
                        shell.MarkSceneDirty();
                    };
                    row.fixLabel = "Allow One More Page";
                }
                rows.push_back(std::move(row));
            }
        if (rows.empty())
            return;
        ImGui::SeparatorText(("Issues (" + std::to_string(rows.size()) + ")").c_str());
        for (std::size_t index = 0; index < rows.size(); ++index)
        {
            auto &row = rows[index];
            ImGui::PushID(static_cast<int>(index));
            StatusLine(row.color, row.icon, row.text);
            if (!row.select.empty())
            {
                ImGui::Indent(ImGui::GetFrameHeight());
                if (ImGui::SmallButton(("Select " + Plural(static_cast<int>(row.select.size()), "Object", "Objects")).c_str()))
                    shell.SetSelectedEntities(row.select);
                if (row.fix)
                    ImGui::SameLine();
                ImGui::Unindent(ImGui::GetFrameHeight());
            }
            if (row.fix)
            {
                if (row.select.empty())
                    ImGui::Indent(ImGui::GetFrameHeight());
                if (ImGui::SmallButton(row.fixLabel))
                    row.fix();
                if (row.select.empty())
                    ImGui::Unindent(ImGui::GetFrameHeight());
            }
            ImGui::PopID();
        }
    }

    void LightingPanel::RenderSceneSettings(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        ImGui::SeparatorText("Scene");
        // Without a Baked Lighting object the scene behaves as one with the defaults; the first change adds it.
        const bool bakedMode = !baked || baked->GetLightingMode() == scene::SceneLightingMode::Baked;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Lighting");
        ImGui::SameLine();
        if (ImGui::RadioButton("Baked", bakedMode) && !bakedMode)
        {
            shell.EnsureBakedLighting().SetLightingMode(scene::SceneLightingMode::Baked);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("Static meshes use their lightmaps; each light follows its Mode.");
        ImGui::SameLine();
        if (ImGui::RadioButton("Realtime", !bakedMode) && bakedMode)
        {
            shell.EnsureBakedLighting().SetLightingMode(scene::SceneLightingMode::Realtime);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("Every light is realtime and lightmaps are ignored. Bounce light comes from realtime GI.");

        const bool shadowmask = !baked || baked->GetMixedShadows() == scene::MixedShadowMode::Shadowmask;
        const char *shadowNames[] = {"Moving objects only (faster)", "Every object (sharper)"};
        int shadowChoice = shadowmask ? 0 : 1;
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::TextUnformatted("Realtime shadows from Mixed lights");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##MixedShadows", &shadowChoice, shadowNames, 2))
        {
            shell.EnsureBakedLighting().SetMixedShadows(shadowChoice == 0 ? scene::MixedShadowMode::Shadowmask
                                                                          : scene::MixedShadowMode::Realtime);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("Moving objects only: static objects' shadows come from the bake, as sharp as the lightmap.\n"
                              "Every object: realtime shadows everywhere; the bake adds static shadows beyond the shadow\n"
                              "distance.");

        const bool giAlongside = baked && baked->GetRealtimeGi() == scene::RealtimeGiMode::AlongsideBake;
        bool realtimeGi = giAlongside;
        if (ImGui::Checkbox("Keep realtime GI with the bake", &realtimeGi))
        {
            shell.EnsureBakedLighting().SetRealtimeGi(realtimeGi ? scene::RealtimeGiMode::AlongsideBake
                                                                 : scene::RealtimeGiMode::OffWhileBaked);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("Off (recommended): DDGI and SSGI turn off while the scene uses its bake, which already\n"
                              "holds bounce light. On: they add bounce light from moving objects and lights on top.");
    }

    void LightingPanel::RenderContents(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        ImGui::SeparatorText("What a bake includes");

        // Lightmaps.
        StatusLine(m_summary.lightmappedMeshes ? EditorColor::Success : EditorColor::TextMuted,
                   m_summary.lightmappedMeshes ? icons::Check : icons::Info,
                   m_summary.lightmappedMeshes
                       ? "Lightmaps for " + Plural(m_summary.lightmappedMeshes, "static mesh", "static meshes") + "."
                       : std::string("No lightmaps: no static mesh with lightmap UVs. Mark meshes Static to bake them."));

        // Probes for moving objects.
        if (!m_summary.adaptiveVolumes.empty() || !m_summary.ambientVolumes.empty())
        {
            const auto volumes = static_cast<int>(m_summary.adaptiveVolumes.size() + m_summary.ambientVolumes.size());
            StatusLine(EditorColor::Success, icons::Check,
                       "Probes for moving objects from " + Plural(volumes, "probe volume", "probe volumes") + ":");
            ImGui::Indent(ImGui::GetFrameHeight());
            const auto row = [&](const NamedEntity &volume, const char *kind) {
                ImGui::PushID(static_cast<int>(volume.id));
                const char *state = volume.stale ? "moved, rebake" : volume.baked ? "baked" : "not baked";
                if (ImGui::Selectable((volume.name + " (" + kind + ", " + state + ")").c_str()))
                    shell.SetSelectedEntities({volume.id});
                ImGui::SetItemTooltip("Select it to edit its size and spacing in the Inspector.");
                ImGui::PopID();
            };
            for (const auto &volume : m_summary.adaptiveVolumes)
                row(volume, "adaptive");
            for (const auto &volume : m_summary.ambientVolumes)
                row(volume, "grid");
            ImGui::Unindent(ImGui::GetFrameHeight());
        }
        else
        {
            StatusLine(EditorColor::TextMuted, icons::Info,
                       "Probes for moving objects: an automatic grid around the static geometry. For a large or detailed "
                       "level, add an Adaptive Probe Volume: dense probes near surfaces, sparse ones in open air.");
            ImGui::Indent(ImGui::GetFrameHeight());
            if (ImGui::SmallButton("Add Adaptive Probe Volume"))
                shell.AddAdaptiveProbeVolumeFittedToScene();
            ImGui::SetItemTooltip("Adds a volume sized to the scene's static geometry and selects it.");
            ImGui::Unindent(ImGui::GetFrameHeight());
        }

        // Reflection captures.
        bool automatic = shell.GetAutomaticReflectionCaptures();
        if (ImGui::Checkbox("Place reflection captures automatically", &automatic))
            shell.SetAutomaticReflectionCaptures(automatic);
        ImGui::SetItemTooltip("Each bake places and captures reflection probes across the probe volumes.\n"
                              "Captures you placed or moved yourself are kept.");
        if (automatic)
        {
            ImGui::Indent(ImGui::GetFrameHeight());
            int count = shell.GetAutomaticReflectionCaptureCount();
            ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 6.0f);
            if (ImGui::SliderInt("Captures", &count, 1, scene::kMaxIblCaptureVolumes))
                shell.SetAutomaticReflectionCaptureCount(count);
            ImGui::SetItemTooltip("How many automatic captures to place. They share the scene's limit of %d with yours.",
                                  scene::kMaxIblCaptureVolumes);
            ImGui::Unindent(ImGui::GetFrameHeight());
        }
        if (m_summary.manualCaptures > 0)
            Hint((Plural(m_summary.manualCaptures, "reflection capture", "reflection captures") + " placed by hand.").c_str());

        // Streamed sections are listed on the Baked Lighting object.
        if (baked && !baked->GetStreamedSections().empty())
        {
            StatusLine(EditorColor::Success, icons::Check,
                       "Streamed sections: " + Plural(static_cast<int>(baked->GetStreamedSections().size()), "scene", "scenes") +
                           " baked with this one.");
            ImGui::Indent(ImGui::GetFrameHeight());
            if (ImGui::SmallButton("Edit Sections"))
                shell.SetSelectedEntities({baked->GetOwner()->GetID()});
            ImGui::SetItemTooltip("Selects the Baked Lighting object; its Streamed Sections list is in the Inspector.");
            ImGui::Unindent(ImGui::GetFrameHeight());
        }
    }

    void LightingPanel::RenderQuality(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        ImGui::SeparatorText("Lightmaps");
        auto settings = baked ? baked->GetBakeSettings() : scene::LightmapBakeSettings{};
        bool changed = false;
        ImGui::TextUnformatted("Resolution (texels per metre)");
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::SliderFloat("##Texels", &settings.texelsPerUnit, 0.25f, 32.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("Higher is sharper shadows and more memory. 2-4 suits most levels; raise a single mesh's\n"
                              "Lightmap Scale for detail where it matters. Ctrl+click to type a value.");
        if (ImGui::TreeNodeEx("Advanced", ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            const auto field = [&](const char *label, auto &&edit, const char *help) {
                ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 7.0f);
                changed |= edit(label);
                ImGui::SetItemTooltip("%s", help);
            };
            field("Max atlas size", [&](const char *l) { return ImGui::InputInt(l, &settings.maxAtlasSize, 512, 1024); },
                  "Width and height of one lightmap page, in texels.");
            field("Max pages", [&](const char *l) { return ImGui::InputInt(l, &settings.maxPages); },
                  "Pages the bake may fill before it lowers the resolution to fit.");
            ImGui::SameLine();
            ImGui::TextDisabled("(%d MB each)", scene::LightmapPageMegabytes(settings));
            field("Bounces", [&](const char *l) { return ImGui::SliderInt(l, &settings.bounces, 0, 4); },
                  "How many times light reflects off surfaces. 2 suits most scenes.");
            field("Bounce strength", [&](const char *l) { return ImGui::SliderFloat(l, &settings.bounceStrength, 0.0f, 2.0f, "%.2f"); },
                  "Scales bounce light. 1 is physically based.");
            field("Shadow samples", [&](const char *l) { return ImGui::InputInt(l, &settings.directShadowSamples); },
                  "Rays per texel towards each light: softer, cleaner shadow edges.");
            field("Bounce samples", [&](const char *l) { return ImGui::InputInt(l, &settings.indirectSamples); },
                  "Rays per texel for bounce light: less noise in dim areas.");
            field("Sky occlusion samples", [&](const char *l) { return ImGui::InputInt(l, &settings.skyVisibilitySamples); },
                  "Rays per texel for how much sky a surface sees (dims sky reflections indoors). 0 turns it off.");
            changed |= ImGui::Checkbox("Denoise", &settings.denoise);
            ImGui::SetItemTooltip("Smooths noise in the baked light while keeping edges.");
            bool directional = settings.directionality == render::LightmapDirectionality::DominantDirection;
            if (ImGui::Checkbox("Directional (normal maps respond to baked light)", &directional))
            {
                settings.directionality = directional ? render::LightmapDirectionality::DominantDirection
                                                      : render::LightmapDirectionality::None;
                changed = true;
            }
            int padding = settings.padding;
            field("Chart padding", [&](const char *l) { return ImGui::SliderInt(l, &padding, 1, 8); },
                  "Empty texels around each mesh's lightmap, so light never bleeds between them.");
            settings.padding = padding;
            ImGui::TreePop();
        }
        if (changed)
        {
            scene::SanitizeLightmapBakeSettings(settings);
            shell.EnsureBakedLighting().SetBakeSettings(settings);
            shell.MarkSceneDirty();
        }
    }

    void LightingPanel::RenderBakedData(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        ImGui::SeparatorText("Baked data");
        bool any = false;
        if (baked && baked->HasBake())
        {
            const auto &bake = baked->GetBake();
            if (bake.atlas)
            {
                const double megabytes = double(bake.atlas->PageValues() * bake.atlas->pages * bake.atlas->layers.size() * 2u) /
                                         (1024.0 * 1024.0);
                ImGui::Text("Lightmaps: %s of %ux%u, %s", Plural(int(bake.atlas->pages), "page", "pages").c_str(), bake.atlas->width,
                            bake.atlas->height, Megabytes(megabytes).c_str());
            }
            if (!bake.sections.empty())
                ImGui::Text("Streamed sections: %zu baked", bake.sections.size());
            const bool unsaved = (bake.atlas && bake.atlasReference.empty()) ||
                                 std::ranges::any_of(bake.sections, [](const auto &section) { return section.atlas && section.atlasReference.empty(); });
            if (unsaved)
                StatusLine(EditorColor::Warning, icons::Warning, "Not saved yet: save the scene inside a project to keep this bake.");
            any = true;
        }
        for (const auto *volume : scene.GetAdaptiveProbeVolumes())
            if (const auto &data = volume->GetBakedVolume())
            {
                ImGui::Text("Adaptive probes: %zu, %s", data->ProbeCount(), Megabytes(double(data->MemoryBytes()) / (1024.0 * 1024.0)).c_str());
                any = true;
            }
        if (!any && !scene.HasBakedProbeVolume())
        {
            Hint("Nothing baked.");
            return;
        }
        if (ImGui::Button((std::string(icons::Trash) + " Clear Baked Lighting...").c_str()))
            m_confirmClear = true;
        if (m_confirmClear)
        {
            ImGui::OpenPopup("Clear baked lighting?");
            m_confirmClear = false;
        }
        if (ImGui::BeginPopupModal("Clear baked lighting?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("Removes the lightmaps and every probe volume's bake from this scene.\n"
                                   "Static meshes and moving objects lose their baked light until you bake again.");
            ImGui::Spacing();
            if (ImGui::Button("Clear", ImVec2(ImGui::GetFrameHeight() * 5.0f, 0.0f)))
            {
                shell.ClearBakedLighting();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Keep", ImVec2(ImGui::GetFrameHeight() * 5.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
                ImGui::CloseCurrentPopup();
            ImGui::SetItemDefaultFocus();
            ImGui::EndPopup();
        }
    }
}
