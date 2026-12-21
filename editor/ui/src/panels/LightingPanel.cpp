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

        // Small buttons under a line of text, indented to the text; a button that does not fit starts a new line.
        template <typename Button>
        void ButtonRow(std::size_t count, const Button &button)
        {
            if (count == 0)
                return;
            ImGui::Indent(ImGui::GetFrameHeight());
            const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
            for (std::size_t index = 0; index < count; ++index)
            {
                ImGui::PushID(static_cast<int>(index));
                if (index > 0)
                {
                    const float x = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
                    if (x + button(index, true) <= right)
                        ImGui::SameLine();
                }
                button(index, false);
                ImGui::PopID();
            }
            ImGui::Unindent(ImGui::GetFrameHeight());
        }

        float SmallButtonWidth(const std::string &label)
        {
            return ImGui::CalcTextSize(label.c_str(), nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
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
        // The renderer's sun is the first directional light it is given (scene::DescribeMixedShadows does the same).
        const scene::Light *sunLight = nullptr;
        for (const auto *light : scene.GetLights())
            if (light && light->type == scene::LightType::Directional)
            {
                sunLight = light;
                break;
            }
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
            {
                const bool realtime = light->GetBakeMode() == render::LightBakeMode::Realtime;
                ++(realtime ? summary.realtimeLights : summary.bakedLights);
                if (&light->GetLight() == sunLight)
                    summary.sun = Summary::Sun{entity.GetID(), entity.GetName(), light->GetBakeMode(), light->GetLight().castsShadows};
                else
                {
                    ++summary.otherLights;
                    if (realtime)
                        summary.realtimeLamps.push_back(entity.GetID());
                }
            }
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
        if (const auto *baked = scene.GetBakedLighting())
        {
            summary.automaticProbes = baked->GetAutomaticProbes();
            if (const auto &volume = baked->GetAutomaticProbeVolume())
            {
                summary.automaticProbeCount = volume->ProbeCount();
                summary.automaticProbeSpacing = volume->spacing;
            }
        }
        // Volumes switched off (component or object): listed so the guide can point at them.
        const auto inactive = [&](const scene::Component *volume) {
            if (!volume->IsEnabled() || !volume->GetOwner() || !volume->GetOwner()->IsActive())
                summary.inactiveVolumes.push_back(volume->GetOwner() ? volume->GetOwner()->GetID() : 0u);
        };
        for (const auto *volume : scene.GetAdaptiveProbeVolumes())
            inactive(volume);
        for (const auto *volume : scene.GetAmbientLightVolumes())
            inactive(volume);
        std::erase(summary.inactiveVolumes, 0u);
        summary.hasSky = !scene.GetPhysicalSkyComponents().empty() || scene.GetEnvironmentMapTexture() != nullptr;
        summary.fingerprint = scene::ComputeLightingFingerprint(scene);
        m_summary = std::move(summary);
    }

    void LightingPanel::RefreshSummaryIfStale(const scene::Scene &scene)
    {
        // The summary walks the scene: a few times a second is enough, and at once for another scene.
        const auto revision = EditorShell::GetInstance().GetSceneRevision();
        const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
        if (m_summaryScene != &scene || m_summaryRevision != revision || now - m_summaryTime > 0.5 || m_summaryTime < 0.0)
        {
            RefreshSummary(scene);
            m_summaryTime = now;
            m_summaryScene = &scene;
            m_summaryRevision = revision;
        }
    }

    LightingPanel::BakeState LightingPanel::GetBakeState(const scene::Scene &scene) const
    {
        const auto *baked = scene.GetBakedLighting();
        const bool lightmaps = baked && baked->HasBake();
        const auto baked_ = [](const NamedEntity &volume) { return volume.baked; };
        const auto stale = [](const NamedEntity &volume) { return volume.stale; };
        const bool probes = scene.HasBakedProbeVolume() || std::ranges::any_of(m_summary.adaptiveVolumes, baked_) ||
                            std::ranges::any_of(m_summary.ambientVolumes, baked_);
        if (!lightmaps && !probes)
            return BakeState::NotBaked;
        if (lightmaps && baked->GetBakeFingerprint() != 0 && baked->GetBakeFingerprint() != m_summary.fingerprint)
            return BakeState::Changed;
        if (std::ranges::any_of(m_summary.adaptiveVolumes, stale) || std::ranges::any_of(m_summary.ambientVolumes, stale))
            return BakeState::VolumeMoved;
        return BakeState::UpToDate;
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
        RefreshSummaryIfStale(scene);
        ImGui::PushTextWrapPos(0.0f);
        RenderStatus(scene);
        // Everything but Cancel stays readable and locked while a bake the user started runs, as the scene is. An Auto
        // Bake leaves it all usable: a change cancels it and it starts again (EditorShell::IsSceneLockedByBake).
        const bool locked = shell.IsLightingBakeBusy() && !shell.IsAutoBakeRunning();
        ImGui::BeginDisabled(locked);
        RenderGuide(scene);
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
        const auto state = GetBakeState(scene);
        const bool realtimeMode = baked && baked->GetLightingMode() == scene::SceneLightingMode::Realtime;
        // The object (or its component) switched off: the scene shows realtime lighting, with or without a bake.
        auto *switchedOff = baked ? nullptr : scene.FindBakedLighting();

        if (busy)
            StatusLine(EditorColor::Accent, icons::History, shell.IsAutoBakeRunning() ? "Auto Bake: baking lighting..." : "Baking lighting...");
        else if (shell.IsAutoBakeWaiting())
            StatusLine(EditorColor::Accent, icons::History, "Auto Bake: lighting rebakes once your edits settle.");
        else if (realtimeMode)
            // Whatever the bake's state, the scene does not show it: say that first.
            StatusLine(EditorColor::Warning, icons::Warning,
                       state == BakeState::NotBaked ? "Realtime lighting: nothing is baked, and a bake would not be used "
                                                      "until Lighting is Baked (step 1 below)."
                                                    : "Baked lighting is off: the scene's Lighting is Realtime (step 1 below).");
        else if (switchedOff)
        {
            StatusLine(EditorColor::Warning, icons::Warning,
                       "Baked lighting is switched off: the '" + switchedOff->GetOwner()->GetName() +
                           "' object or its component is off, so the scene shows realtime lighting. Baking or changing a "
                           "setting here switches it back on.");
            if (ImGui::SmallButton("Switch On"))
                shell.EnsureBakedLighting();
            ImGui::SetItemTooltip("Switches the Baked Lighting object and its component back on, so the scene uses its bake.");
        }
        else if (state == BakeState::NotBaked)
            StatusLine(EditorColor::TextMuted, icons::Info, "Not baked yet. Static meshes and probes have no baked light.");
        else if (state != BakeState::UpToDate)
            StatusLine(EditorColor::Warning, icons::Warning,
                       state == BakeState::Changed ? "Out of date: lights or static objects changed since the last bake."
                                                   : "Out of date: a probe volume moved or was resized since its bake.");
        else
            StatusLine(EditorColor::Success, icons::Check, "Baked lighting is up to date.");

        if (const auto *report = shell.GetLastLightingBake(); report && !busy)
        {
            const std::string bake = report->automatic ? "auto bake" : "bake";
            std::string line = report->result.succeeded
                ? "Last " + bake + " " + Ago(report->finishedAt) + ", took " + Duration(report->seconds) + "."
                : report->cancelled ? "The last " + bake + " was cancelled." : "The last " + bake + " failed: " + report->result.message;
            Hint(line.c_str());
        }
        if (shell.HasUnsavedAutoBake())
            Hint("The auto-baked lighting is not in files yet: saving the scene writes it.");

        // Auto Bake: the scene's setting, usable while a bake runs (turning it off stops an Auto Bake).
        bool autoBake = baked && baked->GetAutoBake();
        if (ImGui::Checkbox("Auto Bake", &autoBake))
        {
            shell.EnsureBakedLighting().SetAutoBake(autoBake);
            shell.MarkSceneDirty();
            if (!autoBake && shell.IsAutoBakeRunning())
                shell.CancelLightingBake();
        }
        ImGui::SetItemTooltip("Rebakes the lighting by itself a second after you stop changing static objects, Mixed or\n"
                              "Baked lights, bake settings or probe volumes, at the chosen quality. The result shows at\n"
                              "once and is written with the scene when you save it. Saved with the scene.");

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

    std::vector<LightingPanel::SetupStep> LightingPanel::DescribeSetup(scene::Scene &scene)
    {
        RefreshSummaryIfStale(scene);
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        std::vector<SetupStep> steps;
        const auto setLights = [&shell, &scene](std::string label, std::vector<std::uint32_t> ids, render::LightBakeMode mode,
                                                bool shadows) {
            const std::vector<scene::EntityID> entities(ids.begin(), ids.end());
            // The edit keeps its own copy of the ids: it runs inside ExecuteSceneEdit, after the arguments are built.
            shell.ExecuteSceneEdit(std::move(label), [&scene, entities, mode, shadows] {
                for (const auto id : entities)
                    if (auto *entity = scene.FindEntityByID(id))
                        if (auto *light = entity->GetComponent<scene::LightComponent>())
                        {
                            light->SetBakeMode(mode);
                            if (shadows)
                                light->SetCastsShadows(true);
                        }
            }, SceneEditScope::Entities(entities));
        };

        // 1. The scene uses its bake.
        {
            const bool bakedMode = !baked || baked->GetLightingMode() == scene::SceneLightingMode::Baked;
            SetupStep step{"Use baked lighting", bakedMode ? StepState::Done : StepState::ToDo};
            if (bakedMode)
                step.text = "Lighting is Baked: static meshes use their lightmaps and each light follows its Mode.";
            else
            {
                step.text = "Lighting is Realtime: every light and all bounce light are realtime, and a bake is ignored.";
                step.actions.push_back({"Use Baked Lighting", "Sets the scene's Lighting to Baked (Scene settings below).", [&shell] {
                    shell.EnsureBakedLighting().SetLightingMode(scene::SceneLightingMode::Baked);
                    shell.MarkSceneDirty();
                }});
            }
            steps.push_back(std::move(step));
        }

        // 2. Static geometry, with lightmap UVs.
        {
            const int withoutUvs = static_cast<int>(m_summary.meshesWithoutUvs.size());
            SetupStep step{"Mark level geometry Static"};
            if (m_summary.lightmappedMeshes == 0 && withoutUvs == 0)
            {
                step.state = StepState::ToDo;
                step.text = "No static meshes yet. Select the walls, floors and props that never move and tick Static in "
                            "the Inspector: they get lightmaps, and cast and receive baked shadows.";
            }
            else if (withoutUvs > 0)
            {
                step.state = StepState::ToDo;
                step.text = Plural(withoutUvs, "static mesh has", "static meshes have") +
                            " no lightmap UVs, so they get the coarser probe light instead of a lightmap. Turn on "
                            "Generate Lightmap UVs in the model's import settings, or set their Lightmap Scale to 0.";
                step.actions.push_back({"Select " + Plural(withoutUvs, "Object", "Objects"), "Selects them in the scene.",
                                        [&shell, ids = m_summary.meshesWithoutUvs] { shell.SetSelectedEntities(ids); }});
                if (!m_summary.firstModelWithoutUvs.empty())
                    step.actions.push_back({"Show Model", "Shows the first one's model, whose import settings make lightmap UVs.",
                                            [&shell, reference = m_summary.firstModelWithoutUvs] { shell.RevealAsset(reference); }});
            }
            else
                step.text = Plural(m_summary.lightmappedMeshes, "static mesh gets", "static meshes get") + " lightmaps.";
            steps.push_back(std::move(step));
        }

        // 3. The sun's shadows: only a Mixed or Baked sun's are baked.
        {
            SetupStep step{"Bake the sun's shadows"};
            if (!m_summary.sun)
            {
                step.state = StepState::Optional;
                step.text = "No directional light: the bake lights the scene from its lamps and the sky.";
            }
            else
            {
                const auto &sun = *m_summary.sun;
                const std::string name = sun.name.empty() ? std::string("The sun") : "The sun (" + sun.name + ")";
                const std::vector<std::uint32_t> id{sun.id};
                if (sun.mode == render::LightBakeMode::Realtime)
                {
                    step.state = StepState::ToDo;
                    step.text = name + " is Realtime, so neither its shadows nor its bounce light bake. Mixed bakes static "
                                       "objects' shadows and bounce light, and moving objects still cast realtime shadows.";
                    step.actions.push_back({"Make Sun Mixed", "Sets the sun's Mode to Mixed with Casts Shadows on.",
                                            [setLights, id] { setLights("Make Sun Mixed", id, render::LightBakeMode::Mixed, true); }});
                }
                else if (sun.mode == render::LightBakeMode::Mixed && !sun.castsShadows)
                {
                    step.state = StepState::ToDo;
                    step.text = name + " is Mixed but casts no shadows, so none bake.";
                    step.actions.push_back({"Turn On Sun Shadows", "Turns on the sun's Casts Shadows.",
                                            [setLights, id] { setLights("Turn On Sun Shadows", id, render::LightBakeMode::Mixed, true); }});
                }
                else if (sun.mode == render::LightBakeMode::Mixed)
                    step.text = name + " is Mixed: static objects' shadows and its bounce light bake, and moving objects "
                                       "cast realtime shadows. For static shadows as sharp as realtime ones near the "
                                       "camera, choose \"Every object (sharper)\" under Scene.";
                else
                {
                    // Baked suns suit low-end targets; for looks, engines bake a sun's bounce light and keep its direct
                    // light realtime (Mixed here, Stationary or Mixed elsewhere).
                    step.state = StepState::Optional;
                    step.text = name + " is Baked: its light and shadows come only from the lightmap, so its shadows are "
                                       "no sharper than a lightmap texel, surfaces get no sun highlights, and moving objects "
                                       "cast no sun shadows. Cheapest at runtime. Mixed keeps the sun's direct light and "
                                       "highlights realtime, as in realtime lighting, and still bakes its bounce light.";
                    step.actions.push_back({"Make Sun Mixed", "Sets the sun's Mode to Mixed with Casts Shadows on. Bake again.",
                                            [setLights, id] { setLights("Make Sun Mixed", id, render::LightBakeMode::Mixed, true); }});
                }
                step.actions.push_back({"Select Sun", "Selects it: its Mode is in the Inspector.",
                                        [&shell, id] { shell.SetSelectedEntities(id); }});
            }
            steps.push_back(std::move(step));
        }

        // 4. Other lights: Realtime ones are left out of the bake, which can be what is wanted.
        if (m_summary.otherLights > 0)
        {
            const int realtime = static_cast<int>(m_summary.realtimeLamps.size());
            SetupStep step{"Choose the other lights' Mode", realtime > 0 ? StepState::Optional : StepState::Done};
            if (realtime > 0)
            {
                step.text = Plural(realtime, "light is", "lights are") +
                            " Realtime and add nothing to the bake. Mixed: baked bounce light, realtime light and shadows "
                            "(for lamps that should shadow characters). Baked: all baked, no runtime cost, no realtime "
                            "shadows (for fill lights).";
                const auto ids = m_summary.realtimeLamps;
                step.actions.push_back({"Select Them", "Selects them: each light's Mode is in the Inspector.",
                                        [&shell, ids] { shell.SetSelectedEntities(ids); }});
                step.actions.push_back({"Make Them Mixed", "Sets every Realtime light other than the sun to Mixed.",
                                        [setLights, ids] { setLights("Make Lights Mixed", ids, render::LightBakeMode::Mixed, false); }});
            }
            else
                step.text = "Every other light is Mixed or Baked, so its light bakes.";
            steps.push_back(std::move(step));
        }

        // 5. Something to bake bounce light from.
        {
            const int bounces = baked ? baked->GetBakeSettings().bounces : scene::LightmapBakeSettings{}.bounces;
            SetupStep step{"Bounce light (GI)"};
            if (!m_summary.hasSky && m_summary.bakedLights == 0)
            {
                step.state = StepState::ToDo;
                step.text = "Nothing to bake light from: add a Physical Sky, or make a light Mixed or Baked.";
            }
            else
            {
                std::string sources = m_summary.hasSky ? "the sky" : "";
                if (m_summary.bakedLights > 0)
                    sources += (sources.empty() ? "" : " and ") + Plural(m_summary.bakedLights, "Mixed or Baked light", "Mixed or Baked lights");
                step.text = "Light from " + sources + " bakes with " + Plural(bounces, "bounce", "bounces") +
                            " (Lightmaps > Advanced): into lightmaps for static meshes and probes for moving objects.";
                if (!m_summary.hasSky)
                {
                    step.state = StepState::Optional;
                    step.text += " There is no sky: a Physical Sky adds sky light and its bounce.";
                }
            }
            steps.push_back(std::move(step));
        }

        // 6. Probes, for what is not lightmapped: automatic unless a volume is placed or they are turned off.
        {
            SetupStep step{"Light moving objects with probes"};
            const bool placedAdaptive = !m_summary.adaptiveVolumes.empty();
            if (placedAdaptive)
            {
                const auto count = static_cast<int>(m_summary.adaptiveVolumes.size() + m_summary.ambientVolumes.size());
                step.text = Plural(count, "placed probe volume lights", "placed probe volumes light") +
                            " characters, dynamic props and meshes without lightmaps (listed below), in place of the "
                            "automatic probes.";
            }
            else if (!m_summary.automaticProbes)
            {
                step.state = m_summary.ambientVolumes.empty() ? StepState::ToDo : StepState::Done;
                step.text = m_summary.ambientVolumes.empty()
                    ? "Automatic probes are off and no probe volume is placed, so moving objects get no baked light or "
                      "static shadows."
                    : "Automatic probes are off: only the Ambient Light Volumes listed below light moving objects.";
                step.actions.push_back({"Turn On Automatic Probes",
                                        "The bake places probes over all static geometry by itself: no volume to place.",
                                        [&shell] {
                                            shell.EnsureBakedLighting().SetAutomaticProbes(true);
                                            shell.MarkSceneDirty();
                                        }});
            }
            else if (!m_summary.ambientVolumes.empty())
            {
                // Scenes baked before automatic probes got a grid volume over the whole level, which takes precedence
                // inside its box and hides the automatic probes there.
                step.state = StepState::Optional;
                step.text = Plural(static_cast<int>(m_summary.ambientVolumes.size()), "Ambient Light Volume (a grid) takes",
                                   "Ambient Light Volumes (grids) take") +
                            " precedence over the automatic probes inside its box. Older bakes added one over the whole "
                            "level: delete it to let the automatic probes light everything.";
                std::vector<std::uint32_t> ids;
                for (const auto &volume : m_summary.ambientVolumes)
                    ids.push_back(volume.id);
                step.actions.push_back({"Select Them", "Selects them: delete or disable them in the Hierarchy.",
                                        [&shell, ids] { shell.SetSelectedEntities(ids); }});
            }
            else
                step.text = "Automatic probes cover all static geometry, dense near surfaces and sparse in open air, and "
                            "light characters, dynamic props and meshes without lightmaps. Nothing to place: the bake fits "
                            "them to the scene.";
            steps.push_back(std::move(step));
        }

        // 7. Bake.
        {
            const auto state = GetBakeState(scene);
            SetupStep step{"Bake", state == BakeState::UpToDate ? StepState::Done : StepState::ToDo};
            step.text = state == BakeState::UpToDate ? "Baked and up to date."
                      : state == BakeState::NotBaked ? "Press Bake Lighting above, or turn on Auto Bake to bake as you edit. "
                                                       "Draft quality is quick for checking light placement."
                                                     : "The bake is out of date: bake again, or turn on Auto Bake to keep it "
                                                       "up to date as you edit.";
            steps.push_back(std::move(step));
        }
        return steps;
    }

    void LightingPanel::RenderGuide(scene::Scene &scene)
    {
        const auto steps = DescribeSetup(scene);
        int done = 0, required = 0;
        for (const auto &step : steps)
            if (step.state != StepState::Optional)
            {
                ++required;
                done += step.state == StepState::Done;
            }
        const std::string header = "Setup guide: " + std::to_string(done) + " of " + std::to_string(required) + " done###SetupGuide";
        ImGui::Spacing();
        if (!ImGui::CollapsingHeader(header.c_str(), done < required ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None))
            return;
        ImGui::SetItemTooltip("Click to fold the guide away. It ticks each step off as the scene meets it.");
        Hint("Static objects get soft shadows and bounce light (GI) from lightmaps; moving objects get theirs from probes. "
             "Each step ticks itself off as the scene meets it.");
        for (std::size_t index = 0; index < steps.size(); ++index)
        {
            const auto &step = steps[index];
            ImGui::PushID(static_cast<int>(index));
            const auto color = step.state == StepState::Done ? EditorColor::Success
                             : step.state == StepState::ToDo ? EditorColor::Warning
                                                             : EditorColor::TextMuted;
            const char *icon = step.state == StepState::Done ? icons::Check : step.state == StepState::ToDo ? icons::ArrowRight : icons::Info;
            StatusLine(color, icon, std::to_string(index + 1) + ". " + step.title);
            ImGui::Indent(ImGui::GetFrameHeight());
            Hint(step.text.c_str());
            ImGui::Unindent(ImGui::GetFrameHeight());
            ButtonRow(step.actions.size(), [&](std::size_t action, bool measure) {
                if (measure)
                    return SmallButtonWidth(step.actions[action].label);
                if (ImGui::SmallButton(step.actions[action].label.c_str()))
                    step.actions[action].run();
                ImGui::SetItemTooltip("%s", step.actions[action].tooltip.c_str());
                return 0.0f;
            });
            ImGui::PopID();
        }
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
            // Buttons after "Select": label, action, tooltip.
            struct Fix
            {
                std::string label;
                std::function<void()> action;
                std::string tooltip;
            };
            std::vector<Fix> fixes;
        };
        std::vector<Row> rows;
        // More than one Baked Lighting: only the first switched-on one is used, the others' settings are ignored, and
        // every bake writes the scene's one lightmap file, so the one in use can be shown another's bake (garbled
        // light). Keeping one and baking again is the fix; which one is the user's choice.
        if (const auto components = scene.GetSceneBakedLightingComponents(); components.size() > 1)
        {
            Row row{EditorColor::Warning, icons::Warning,
                    std::to_string(components.size()) + " Baked Lighting objects. The scene uses only " +
                        (baked ? "the first one switched on" : "one") + "; the others' settings are ignored, and every "
                        "bake writes the same lightmap file, so the light can come out garbled. Keep one, then bake again.",
                    {}};
            for (std::size_t index = 0; index < components.size(); ++index)
            {
                auto *component = components[index];
                row.select.push_back(component->GetOwner()->GetID());
                const bool inUse = component == baked;
                const bool off = !component->IsEnabled() || !component->GetOwner()->IsActive();
                const char *ordinal = index == 0 ? "First" : index == 1 ? "Second" : index == 2 ? "Third" : nullptr;
                std::string label = ordinal ? std::string("Keep ") + ordinal : "Keep #" + std::to_string(index + 1);
                if (inUse)
                    label += " (in use)";
                else if (off)
                    label += " (off)";
                const auto &settings = component->GetBakeSettings();
                std::string tooltip = "Keeps '" + component->GetOwner()->GetName() + "' (number " + std::to_string(index + 1) +
                                      " in the Hierarchy) and removes the others. Its settings: atlas " +
                                      std::to_string(settings.maxAtlasSize) + ", " + [&] { char text[32]; std::snprintf(text, sizeof(text), "%g", settings.texelsPerUnit); return std::string(text); }() +
                                      " texels per metre, Mixed shadows: " +
                                      (component->GetMixedShadows() == scene::MixedShadowMode::Shadowmask ? "moving objects only"
                                                                                                         : "every object") +
                                      ".\nBake again afterwards: the lightmap file may hold another one's bake.";
                row.fixes.push_back({std::move(label), [&shell, component] { shell.KeepOnlyBakedLighting(*component); },
                                     std::move(tooltip)});
            }
            rows.push_back(std::move(row));
        }
        // Lighting Mode, lightmap UVs, light modes and probes being off are the guide's steps; this lists
        // what the bake itself reports. Shadowmask's state matters once the guide's sun step is done and a bake is in
        // use; without probes (Automatic Probes off, no volume), "bake again" cannot give moving objects static shadows.
        const bool probeVolumesOff = m_summary.adaptiveVolumes.empty() && m_summary.ambientVolumes.empty() &&
                                     !m_summary.automaticProbes;
        const bool sunReady = m_summary.sun && m_summary.sun->mode == render::LightBakeMode::Mixed && m_summary.sun->castsShadows;
        if (const auto status = scene::DescribeMixedShadows(scene);
            status.warning && sunReady && baked && baked->HasBake() && baked->GetLightingMode() == scene::SceneLightingMode::Baked &&
            !(status.shadowmask && probeVolumesOff))
            rows.push_back({EditorColor::Warning, icons::Warning, "Mixed shadows: " + status.message, {}});
        if (report && report->result.succeeded && report->sceneRevision == shell.GetSceneRevision())
            for (const auto &issue : report->result.issues)
            {
                // Missing UVs, and no probes with Automatic Probes off, are the guide's steps.
                if (issue.kind == scene::SceneBakeIssue::Kind::MissingLightmapUvs ||
                    (issue.kind == scene::SceneBakeIssue::Kind::Probes && probeVolumesOff))
                    continue;
                Row row{EditorColor::Warning, icons::Warning, issue.message, issue.entities};
                if (issue.kind == scene::SceneBakeIssue::Kind::LightmapDensityLowered && baked)
                    row.fixes.push_back({"Allow One More Page", [&shell, baked] {
                        auto settings = baked->GetBakeSettings();
                        ++settings.maxPages;
                        baked->SetBakeSettings(settings);
                        shell.MarkSceneDirty();
                    }, "Raises Max Atlas Pages by one, so the next bake keeps the resolution you asked for."});
                // Lightmap UVs the bake cannot use: lighting the meshes from probes, as moving objects are, is what
                // engines do for foliage and small props; new UVs need the model reimported.
                if ((issue.kind == scene::SceneBakeIssue::Kind::UnusableLightmapUvs ||
                     issue.kind == scene::SceneBakeIssue::Kind::CutoutLightmapped) && !issue.entities.empty())
                    row.fixes.push_back({"Light With Probes", [&shell, &scene, entities = issue.entities] {
                        shell.ExecuteSceneEdit("Light With Probes", [&] {
                            for (const auto id : entities)
                                if (auto *entity = scene.FindEntityByID(id))
                                    for (auto *mesh : entity->GetComponents<scene::MeshComponent>())
                                        mesh->SetLightmapScale(0.0f);
                        });
                    }, "Sets their Lightmap Scale to 0: they are lit by the probes, like moving objects, and still\n"
                       "cast shadows and bounce light in the bake. Best for foliage, grates and small props. Undo\n"
                       "(Ctrl+Z) takes it back; one mesh's Lightmap Scale is in the Inspector. Bake again afterwards."});
                // Too large for a page: accept the resolution they got, which clears the warning and changes nothing.
                if (issue.kind == scene::SceneBakeIssue::Kind::OversizedDraws &&
                    issue.fittingLightmapScales.size() == issue.entities.size() && !issue.entities.empty())
                    row.fixes.push_back({"Use Lower Lightmap Scale", [&shell, &scene, entities = issue.entities,
                                                                      scales = issue.fittingLightmapScales] {
                        shell.ExecuteSceneEdit("Lower Lightmap Scale", [&] {
                            for (std::size_t index = 0; index < entities.size(); ++index)
                                if (auto *entity = scene.FindEntityByID(entities[index]))
                                    for (auto *mesh : entity->GetComponents<scene::MeshComponent>())
                                        mesh->SetLightmapScale(scales[index]);
                        });
                    }, "Sets their Lightmap Scale to the resolution they were baked at, so the warning goes. The\n"
                       "lighting stays as it is. For sharper light on a huge ground plane, split it into smaller meshes."});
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
            std::vector<std::pair<std::string, std::function<void()>>> buttons;
            if (!row.select.empty())
                buttons.emplace_back("Select " + Plural(static_cast<int>(row.select.size()), "Object", "Objects"),
                                     [&shell, select = row.select] { shell.SetSelectedEntities(select); });
            std::vector<std::string> tooltips(buttons.size());
            for (const auto &fix : row.fixes)
            {
                buttons.emplace_back(fix.label, fix.action);
                tooltips.push_back(fix.tooltip);
            }
            ButtonRow(buttons.size(), [&](std::size_t button, bool measure) {
                if (measure)
                    return SmallButtonWidth(buttons[button].first);
                if (ImGui::SmallButton(buttons[button].first.c_str()))
                    buttons[button].second();
                if (!tooltips[button].empty())
                    ImGui::SetItemTooltip("%s", tooltips[button].c_str());
                return 0.0f;
            });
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
        // The rest describes how a bake combines with realtime lighting: nothing to choose while Lighting is Realtime.
        ImGui::BeginDisabled(!bakedMode);
        if (!bakedMode)
            Hint("These apply when Lighting is Baked.");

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

        bool smooth = !baked || baked->GetLightmapFilter() == scene::LightmapFilter::Bicubic;
        if (ImGui::Checkbox("Smooth lightmap filtering", &smooth))
        {
            shell.EnsureBakedLighting().SetLightmapFilter(smooth ? scene::LightmapFilter::Bicubic
                                                                 : scene::LightmapFilter::Bilinear);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("On (recommended): lightmaps are read with a bicubic filter, so texels and the steps along\n"
                              "baked shadow edges do not show. Off: one bilinear read, slightly cheaper and sharper.\n"
                              "Takes effect at once; no rebake needed.");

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
        ImGui::EndDisabled();
    }

    void LightingPanel::RenderContents(scene::Scene &scene)
    {
        auto &shell = EditorShell::GetInstance();
        const auto *baked = scene.GetBakedLighting();
        ImGui::SeparatorText("Probes and reflections");

        // Probes for moving objects: automatic, unless an Adaptive Probe Volume is placed.
        const bool placedAdaptive = !m_summary.adaptiveVolumes.empty();
        ImGui::BeginDisabled(placedAdaptive);
        bool automaticProbes = m_summary.automaticProbes;
        if (ImGui::Checkbox("Automatic probes", &automaticProbes))
        {
            shell.EnsureBakedLighting().SetAutomaticProbes(automaticProbes);
            shell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("The bake places probes over all static geometry by itself, dense near surfaces and sparse\n"
                              "in open air, so characters and dynamic props are lit everywhere. No volume to place.");
        if (automaticProbes)
        {
            ImGui::Indent(ImGui::GetFrameHeight());
            float spacing = baked ? baked->GetAutomaticProbeSpacing() : 1.0f;
            ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 6.0f);
            if (ImGui::SliderFloat("Probe spacing", &spacing, scene::BakedLightingComponent::kMinAutomaticProbeSpacing, 8.0f,
                                   "%.2g m", ImGuiSliderFlags_Logarithmic))
            {
                shell.EnsureBakedLighting().SetAutomaticProbeSpacing(spacing);
                shell.MarkSceneDirty();
            }
            ImGui::SetItemTooltip("Distance between probes near surfaces; open air gets 3 and 9 times it. Smaller is more\n"
                                  "detailed and takes longer to bake. Large scenes widen it to stay within the probe budget.");
            if (m_summary.automaticProbeCount > 0)
            {
                char text[160];
                std::snprintf(text, sizeof(text), "Baked: %zu probes, %.2g m apart near surfaces%s.", m_summary.automaticProbeCount,
                              m_summary.automaticProbeSpacing,
                              m_summary.automaticProbeSpacing > spacing * 1.01f ? " (widened to fit the budget)" : "");
                Hint(text);
            }
            else if (!placedAdaptive)
                Hint("Not baked yet: the next bake places them.");
            ImGui::Unindent(ImGui::GetFrameHeight());
        }
        ImGui::EndDisabled();
        if (placedAdaptive)
            Hint("A placed Adaptive Probe Volume lights moving objects instead of the automatic probes.");

        if (!m_summary.adaptiveVolumes.empty() || !m_summary.ambientVolumes.empty())
        {
            const auto volumes = static_cast<int>(m_summary.adaptiveVolumes.size() + m_summary.ambientVolumes.size());
            ImGui::TextUnformatted((Plural(volumes, "placed probe volume", "placed probe volumes") + ":").c_str());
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
                row(volume, "grid, takes precedence inside its box");
            ImGui::Unindent(ImGui::GetFrameHeight());
        }

        // Reflection captures.
        bool automatic = shell.GetAutomaticReflectionCaptures();
        if (ImGui::Checkbox("Place reflection captures automatically", &automatic))
            shell.SetAutomaticReflectionCaptures(automatic);
        ImGui::SetItemTooltip("Each bake places and captures reflection probes across the probes that light moving objects.\n"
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
            if (unsaved && !shell.HasUnsavedAutoBake())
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
