#include "PlutoGE/platform/ContentPatching.h"
#include "PlutoGE/platform/ContentCipher.h"
#include "PlutoGE/asset_import/ModelImportTask.h"
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/platform/LoadingWork.h"
#include "PlutoGE/core/LoadProfile.h"
#include <atomic>
#include <optional>
#include "PlutoGE/assets/ProjectAssetLock.h"
#include "PlutoGE/asset_import/ImportFileTransaction.h"
#include "PlutoGE/ui/FileDialogs.h"
#include "PlutoGE/ui/EditorLoadingPresenter.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/audio/AudioSystem.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/ui/MultiEntityEdit.h"
#include "PlutoGE/ui/AssetReferencePicker.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/render/GpuLightmapBaker.h"
#include "PlutoGE/ui/FoliageEditing.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/TerrainWorldComponent.h"
#include "PlutoGE/ui/ProjectLauncher.h"
#include "PlutoGE/ui/EditorIcons.h"
#include "PlutoGE/ui/EditorCameraNavigation.h"
#include "PlutoGE/ui/EditorSettings.h"
#include "PlutoGE/ui/EntityNaming.h"
#include "PlutoGE/ui/ProjectScaffold.h"
#include "PlutoGE/ui/ExternalScriptEditor.h"
#include "PlutoGE/ui/EditorFonts.h"
#include "PlutoGE/ui/EditorPreferences.h"
#include "PlutoGE/ui/EditorTheme.h"
#include "PlutoGE/ui/EditorWidgets.h"
#include "PlutoGE/ui/EditorSceneRenderService.h"
#include "PlutoGE/ui/panels/ProfilerPanel.h"
#include "PlutoGE/ui/panels/ConsolePanel.h"
#include "PlutoGE/ui/panels/ContentBrowserPanel.h"
#include "PlutoGE/ui/panels/AnimationGraphEditorPanel.h"
#include "PlutoGE/ui/panels/AnimationClipEditorPanel.h"
#include "PlutoGE/ui/panels/FoliageEditorPanel.h"
#include "PlutoGE/ui/panels/TerrainEditorPanel.h"
#include "PlutoGE/ui/panels/SequencerEditorPanel.h"
#include "PlutoGE/ui/panels/MaterialEditorPanel.h"
#include "PlutoGE/ui/panels/ParticleSystemEditorPanel.h"
#include "PlutoGE/ui/panels/InputMappingEditorPanel.h"
#include "PlutoGE/ui/panels/PostProcessEditorPanel.h"
#include "PlutoGE/ui/panels/UIThemeEditorPanel.h"
#include "PlutoGE/ui/panels/QualitySettingsPanel.h"
#include "PlutoGE/ui/panels/LightingPanel.h"
#include "PlutoGE/ui/panels/LoadingScreenEditorPanel.h"
#include "PlutoGE/ui/panels/RmlDocumentEditorPanel.h"
#include "PlutoGE/ui/panels/MeshEditorPanel.h"
#include "PlutoGE/ui/panels/ShaderGraphEditorPanel.h"
#include "PlutoGE/ui/panels/ViewportPanel.h"
#include "PlutoGE/ui/panels/CanvasEditorPanel.h"
#include "PlutoGE/ui/panels/SceneHierarchyPanel.h"
#include "PlutoGE/ui/panels/InspectorPanel.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/NavigationSystem.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RmlUiRuntime.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/scripting/ScriptLogging.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/MapBake.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/ui/SceneSnapshots.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/ui/DebugDrawUI.h"
#include "PlutoGE/render/DebugDraw.h"
#include "PlutoGE/scene/Prefab.h"
#include "PlutoGE/scene/LegacyFogMigration.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/CameraStack.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_glfw.h>

#include <iostream>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <algorithm>
#include <functional>
#include <string_view>
#include <utility>
#include <memory>
#include <array>
#include <span>
#ifndef _WIN32
#include <cstdio>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#endif
#include <GLFW/glfw3.h>

namespace PlutoGE::ui
{
    bool EditorShell::EditorViewportCamera::SetPostProcessPresetAssetReference(std::string assetReference)
    {
        return postProcess.SetPreset(core::Engine::GetInstance().GetAssetManager(), std::move(assetReference));
    }

    bool EditorShell::EditorViewportCamera::RefreshPostProcessPreset()
    {
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        if (!postProcess.IsOutOfDate(assets))
            return false;
        return postProcess.Refresh(assets);
    }

    void EditorShell::SaveBakedLightmaps()
    {
        auto *bakedLighting = m_scene ? m_scene->GetBakedLighting() : nullptr;
        if (!bakedLighting || (!bakedLighting->GetBake().atlas && bakedLighting->GetBake().sections.empty()))
            return;
        if (!m_project)
        {
            m_statusMessage += " Lightmaps were not saved: no project is open.";
            return;
        }
        // One atlas per scene, named after it, beside the project's other baked data; each streamed section's beside
        // it, named after both (a section baked with another scene has other lighting).
        const std::filesystem::path scenePath = m_scene->GetFilePath();
        const std::string name = scenePath.empty() ? std::string("Untitled") : scenePath.stem().string();
        const auto save = [&](const render::LightmapAtlas &atlas, const std::string &atlasName) -> std::optional<std::string>
        {
            std::string error;
            if (auto reference = scene::SaveLightmapAsset(*m_project, atlas, atlasName, "Lightmaps", &error))
                return reference;
            m_statusMessage += " Lightmaps were not saved: " + error;
            Log(ConsoleSeverity::Error, "Lightmaps were not saved: " + error);
            return std::nullopt;
        };
        if (const auto &atlas = bakedLighting->GetBake().atlas)
            if (const auto reference = save(*atlas, name))
                bakedLighting->SetAtlasReference(*reference);
        for (std::size_t index = 0; index < bakedLighting->GetBake().sections.size(); ++index)
        {
            const auto &section = bakedLighting->GetBake().sections[index];
            if (!section.atlas)
                continue;
            std::string sectionName = std::filesystem::path(section.scene).stem().string();
            if (sectionName.empty())
                sectionName = "Section" + std::to_string(index + 1);
            if (const auto reference = save(*section.atlas, name + "_" + sectionName))
                bakedLighting->SetSectionAtlasReference(index, *reference);
        }
        MarkSceneDirty();
    }

    void EditorShell::SaveAdaptiveProbes()
    {
        if (!m_scene)
            return;
        std::vector<scene::AdaptiveProbeVolumeComponent *> unsaved;
        for (auto *volume : m_scene->GetAdaptiveProbeVolumes())
            if (volume->GetBakedVolume() && volume->GetDataReference().empty())
                unsaved.push_back(volume);
        auto *bakedLighting = m_scene->GetBakedLighting();
        const bool automaticUnsaved = bakedLighting && bakedLighting->GetAutomaticProbeVolume() &&
                                      bakedLighting->GetAutomaticProbeReference().empty();
        if (unsaved.empty() && !automaticUnsaved)
            return;
        if (!m_project)
        {
            m_statusMessage += " Adaptive probes were not saved: no project is open.";
            return;
        }
        const std::filesystem::path scenePath = m_scene->GetFilePath();
        const std::string name = (scenePath.empty() ? std::string("Untitled") : scenePath.stem().string()) + "_Probes";
        // The automatic probes (BakedLightingComponent) beside the lightmaps: <scene>_AutoProbes.plutoprobes.
        if (automaticUnsaved)
        {
            std::string error;
            const auto automaticName = (scenePath.empty() ? std::string("Untitled") : scenePath.stem().string()) + "_AutoProbes";
            if (const auto reference = scene::SaveAdaptiveProbeAsset(*m_project, *bakedLighting->GetAutomaticProbeVolume(),
                                                                     automaticName, "Lightmaps", &error))
                bakedLighting->SetAutomaticProbeReference(*reference);
            else
            {
                m_statusMessage += " Automatic probes were not saved: " + error;
                Log(ConsoleSeverity::Error, "Automatic probes were not saved: " + error);
            }
        }
        const auto volumes = m_scene->GetAdaptiveProbeVolumes();
        for (auto *volume : unsaved)
        {
            // The scene's first volume takes the plain name; any other is told apart by its entity.
            const std::string fileName = volume == volumes.front() ? name
                : name + "_" + std::to_string(volume->GetOwner() ? volume->GetOwner()->GetID() : 0);
            std::string error;
            if (const auto reference = scene::SaveAdaptiveProbeAsset(*m_project, *volume->GetBakedVolume(), fileName,
                                                                     "Lightmaps", &error))
                volume->SetDataReference(*reference);
            else
            {
                m_statusMessage += " Adaptive probes were not saved: " + error;
                Log(ConsoleSeverity::Error, "Adaptive probes were not saved: " + error);
            }
        }
        MarkSceneDirty();
    }

    void EditorShell::GenerateAmbientReflectionCaptures()
    {
        if (!m_scene) return;
        // Automatic captures the user moved, resized or pinned keep their
        // placement: they are recaptured and counted, but never repositioned.
        std::vector<scene::Entity *> generated, kept;
        int manualCount = 0;
        std::function<void(scene::Entity *)> visit = [&](scene::Entity *entity) {
            if (!entity) return;
            if (auto *capture = entity->GetComponent<scene::IblCaptureComponent>()) {
                if (!capture->IsAutomaticallyPlaced()) ++manualCount;
                else if (capture->KeepsPlacement()) kept.push_back(entity);
                else generated.push_back(entity);
            }
            for (auto *child : entity->GetChildren()) visit(child);
        };
        for (auto *root : m_scene->GetRootEntities()) visit(root);
        std::vector<scene::ReflectionProbePlacement> layout;
        const int budget=(std::min)(m_ambientReflectionCount,(std::max)(0,scene::kMaxIblCaptureVolumes-manualCount));
        const auto grids=m_scene->GetBakedProbeVolumes();
        float farPlane=1;
        for (auto *grid:grids) farPlane=(std::max)(farPlane,glm::length(grid->size));
        // The adaptive probes drawn (a placed volume or the automatic ones) are candidates as the grids are.
        const auto adaptive=m_scene->GetActiveAdaptiveProbes().volume;
        if (adaptive) farPlane=(std::max)(farPlane,glm::length(adaptive->size));
        std::vector<std::vector<scene::ReflectionProbePlacement>> perVolume;
        for (auto *grid:grids) perVolume.push_back(scene::SceneBaker::GenerateReflectionProbeLayout(*grid,budget));
        if (adaptive) perVolume.push_back(scene::SceneBaker::GenerateReflectionProbeLayout(*adaptive,budget));
        // Give each volume a capture before distributing the remaining budget.
        for (int round=0;round<budget && int(layout.size())<budget;++round)
            for (const auto &candidates:perVolume)
                if (round<int(candidates.size()) && int(layout.size())<budget) layout.push_back(candidates[round]);
        // Each kept capture replaces the automatic candidate closest to it.
        for (auto *entity : kept) {
            if (layout.empty()) break;
            const glm::vec3 position(entity->GetWorldTransform()[3]);
            const auto closest = std::min_element(layout.begin(), layout.end(), [&](const auto &a, const auto &b) {
                return glm::distance(a.position, position) < glm::distance(b.position, position); });
            layout.erase(closest);
        }
        for (auto *entity : kept) {
            auto *component = entity->GetComponent<scene::IblCaptureComponent>();
            component->SetFarPlane(farPlane);
            RequestIblCapture(component);
        }
        // Reuse generated entities and their previous results until recapture succeeds.
        int nextName = static_cast<int>(kept.size() + generated.size());
        for (std::size_t i = 0; i < layout.size(); ++i) {
            scene::Entity *entity;
            if (i < generated.size()) entity = generated[i];
            else {
                auto created = std::make_unique<scene::Entity>();
                created->SetName("Auto Ambient Reflection " + std::to_string(++nextName));
                created->AddComponent(new scene::IblCaptureComponent())->SetAutomaticallyPlaced(true);
                entity = m_scene->AddEntity(std::move(created));
            }
            glm::mat4 world(1.0f);
            world[3] = glm::vec4(layout[i].position, 1.0f);
            entity->SetLocalTransformMatrix(entity->GetParent()
                ? glm::inverse(entity->GetParent()->GetWorldTransform()) * world : world);
            auto *component = entity->GetComponent<scene::IblCaptureComponent>();
            component->SetSize(layout[i].size);
            component->RecordAutomaticPlacement(layout[i].position, component->GetSize());
            component->SetBlendDistance((std::min)({layout[i].size.x, layout[i].size.y, layout[i].size.z}) * 0.1f);
            if (!component->GetCaptureTexture()) component->SetResolution(128);
            component->SetFarPlane(farPlane);
            RequestIblCapture(component);
        }
        for (std::size_t i = generated.size(); i > layout.size(); --i) {
            auto *entity = generated[i-1];
            std::size_t componentCount = 0;
            for (const auto &bucket : entity->GetComponentBuckets()) componentCount += bucket.size();
            if (entity->GetChildren().empty() && componentCount == 1) m_scene->RemoveEntity(entity);
            else entity->RemoveComponent<scene::IblCaptureComponent>();
        }
        (void)GetSelectedEntity();
        m_saveAfterAmbientCaptures = !layout.empty() || !kept.empty();
    }

    namespace
    {
        constexpr const char *kAutoReflectionCapturesKey = "Lighting.AutoReflectionCaptures";
        constexpr const char *kReflectionCaptureCountKey = "Lighting.ReflectionCaptureCount";
    }

    void EditorShell::RequestLightingBake(LightingBakeScope scope, scene::EntityID volume)
    {
        if (!m_scene || IsLightingBakeBusy())
            return;
        if (m_engine.IsRuntimeRunning())
        {
            m_statusMessage = "Stop play mode to bake lighting.";
            Log(ConsoleSeverity::Warning, m_statusMessage);
            return;
        }
        m_pendingLightingBake = PendingLightingBake{scope, volume, 0};
        m_bakeStartedAt = std::chrono::steady_clock::now();
        m_statusMessage = "Preparing lighting bake...";
    }

    void EditorShell::StartPendingLightingBake()
    {
        // Wait one drawn frame, so the progress bar says "Preparing" before the scene is gathered on this thread.
        if (!m_pendingLightingBake || m_pendingLightingBake->framesWaited++ < 1)
            return;
        const auto request = *m_pendingLightingBake;
        m_pendingLightingBake.reset();
        if (!m_scene)
            return;

        auto settings = scene::SceneBakeSettings::Final();
        if (request.scope == LightingBakeScope::ProbesOnly)
        {
            settings.probesOnly = true;
            settings.probeDirectionCount = (std::max)(settings.probeDirectionCount, 64);
            settings.ambientVolumeEntity = request.volume;
        }
        // Lightmaps and probes both bake on the GPU when it has ray queries.
        EnsureGpuLightmapBaker();
        settings.gpuBaker = m_gpuLightmapBaker;
        m_activeBakeScope = request.scope;
        // An Auto Bake keeps the reflection captures: placing them saves the scene, which an Auto Bake leaves alone.
        m_generateAmbientReflections = settings.bakeProbeVolume && m_autoAmbientReflections && !request.automatic;
        m_autoBake.running = request.automatic;
        m_autoBake.superseded = false;
        m_autoBake.startKey = request.scope == LightingBakeScope::Everything ? ComputeAutoBakeKey(*m_scene) : 0;
        m_bakeStartedAt = std::chrono::steady_clock::now();

        scene::SceneBaker baker;
        scene::SceneBakeResult immediate;
        m_activeBakeTask = baker.BeginBake(*m_scene, settings, &immediate);
        if (!m_activeBakeTask)
        {
            m_generateAmbientReflections = false;
            m_statusMessage = (request.automatic ? "Auto Bake: " : "") + immediate.message;
            Log(ConsoleSeverity::Error, std::string(request.automatic ? "Auto Bake: " : "Lighting bake: ") + immediate.message);
            m_lastLightingBake = LightingBakeReport{std::move(immediate), std::chrono::system_clock::now(), 0.0, false,
                                                    m_sceneRevision, request.automatic};
            // An Auto Bake that cannot start waits for the scene to change rather than retrying every second.
            if (request.automatic)
                m_autoBake.doneKey = m_autoBake.startKey;
            m_autoBake.running = false;
            return;
        }
        m_statusMessage = m_activeBakeTask->GetStatusMessage();
        std::cout << m_statusMessage << std::endl;
    }

    void EditorShell::EnsureGpuLightmapBaker()
    {
        if (m_gpuLightmapBakerCreated || !m_engine.GetRenderDevice())
            return;
        m_gpuLightmapBakerCreated = true;
        std::string reason;
        m_gpuLightmapBaker = render::GpuLightmapBaker::Create(*m_engine.GetRenderDevice(), &reason);
        if (!m_gpuLightmapBaker)
            Log(ConsoleSeverity::Info, "Lighting bake: lightmaps and probes bake on the CPU (" + reason + ").");
        else
            m_gpuLightmapBaker->SetFrameBudget(1.0 / 30.0); // the editor stays usable while the GPU bakes
    }

    void EditorShell::FinishLightingBake()
    {
        const bool cancelled = m_activeBakeTask->IsCancelled();
        const bool automatic = m_autoBake.running;
        // An edit in the last moments may not have been seen yet (the key is checked four times a second).
        const bool superseded = automatic && (m_autoBake.superseded || ComputeAutoBakeKey(*m_scene) != m_autoBake.startKey);
        m_autoBake.running = false;
        if (superseded)
        {
            // The scene changed under an Auto Bake: its results are dropped, not applied, and it starts again once
            // edits settle, with nothing to report.
            m_generateAmbientReflections = false;
            m_activeBakeTask.reset();
            return;
        }
        // An Auto Bake is not an edit to undo: the user's pending change becomes a step of its own first, and the
        // bake's results join no step (see below). Inside a gesture they join the gesture's step.
        if (automatic && !m_sceneHistory.IsGestureActive())
            FlushUntrackedSceneEdit();
        auto bakeResult = m_activeBakeTask->Finalize(*m_scene);
        if (bakeResult.succeeded && m_generateAmbientReflections)
            GenerateAmbientReflectionCaptures();
        m_generateAmbientReflections = false;
        m_statusMessage = automatic ? "Auto Bake: " + bakeResult.message : bakeResult.message;
        std::cout << m_statusMessage << std::endl;
        // The status bar cuts long reports off; the Console keeps all of it.
        Log(!bakeResult.succeeded ? (cancelled ? ConsoleSeverity::Info : ConsoleSeverity::Error)
            : bakeResult.warnings ? ConsoleSeverity::Warning : ConsoleSeverity::Info,
            std::string(automatic ? "Auto Bake: " : "Lighting bake: ") + bakeResult.message);
        // An Auto Bake's files wait for the scene's save (SaveAutoBakedLighting); a manual bake writes them now.
        if (bakeResult.lightmappedDrawCount > 0 && !automatic)
            SaveBakedLightmaps();
        if (bakeResult.succeeded)
        {
            if (!automatic)
                SaveAdaptiveProbes();
            // A full bake is what the scene's lighting now matches; the Lighting panel compares against it.
            if (m_activeBakeScope == LightingBakeScope::Everything)
                if (auto *baked = m_scene->GetBakedLighting(); baked && baked->HasBake())
                    baked->SetBakeFingerprint(scene::ComputeLightingFingerprint(*m_scene));
            if (automatic)
            {
                m_autoBake.unsaved = true;
                // Dirty without a history note (MarkSceneDirty would make the bake an undo step), and the observed
                // state caught up, so the next edit's step does not hold the bake either. Undoing that step must not
                // take the lighting back to before the bake while Auto Bake thinks it is current.
                OnSceneEdited();
                m_statusMessage += " Saving the scene keeps it.";
                if (!m_sceneHistory.IsGestureActive())
                    m_sceneHistory.RefreshObservedState();
            }
            else if (m_activeBakeScope == LightingBakeScope::Everything)
                m_autoBake.unsaved = false;
        }
        // What Auto Bake compares against: the scene as this full bake saw it. A failed or cancelled Auto Bake counts
        // too, so it does not start again until the scene changes.
        if (m_activeBakeScope == LightingBakeScope::Everything && m_autoBake.startKey != 0 &&
            (bakeResult.succeeded || automatic))
            m_autoBake.doneKey = m_autoBake.startKey;

        if (bakeResult.succeeded && !automatic && !m_engine.IsRuntimeRunning() && !m_scene->GetFilePath().empty())
        {
            // An earlier Auto Bake's lightmaps (a probes-only bake keeps them) go into files first: the scene names
            // only saved ones, and would otherwise pair its new fingerprint with the older atlas.
            SaveAutoBakedLighting();
            std::string errorMessage;
            if (scene::SceneSerializer::Save(*m_scene, m_scene->GetFilePath(), &errorMessage))
            {
                m_statusMessage += " Saved scene.";
                MarkSceneClean(); // the file now holds every edit, as after Save
            }
            else if (!errorMessage.empty())
                m_statusMessage += " " + errorMessage;
        }
        m_lastLightingBake = LightingBakeReport{std::move(bakeResult), std::chrono::system_clock::now(),
                                                GetLightingBakeElapsedSeconds(), cancelled, m_sceneRevision, automatic};
        m_activeBakeTask.reset();
    }

    std::uint64_t EditorShell::ComputeAutoBakeKey(const scene::Scene &scene)
    {
        std::uint64_t hash = scene::ComputeLightingFingerprint(scene);
        const auto mix = [&](std::uint64_t value) { hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2); };
        const auto number = [&](float value) { mix(static_cast<std::uint64_t>(std::isfinite(value) ? std::llround(double(value) * 1000.0) : 0)); };
        const auto vector = [&](glm::vec3 value) { number(value.x); number(value.y); number(value.z); };
        if (const auto *baked = scene.GetBakedLighting())
        {
            const auto &settings = baked->GetBakeSettings();
            number(settings.texelsPerUnit);
            for (const int value : {settings.maxAtlasSize, settings.maxPages, settings.padding, settings.directShadowSamples,
                                    settings.indirectSamples, settings.skyVisibilitySamples, settings.bounces,
                                    settings.denoise ? 1 : 0, static_cast<int>(settings.directionality)})
                mix(static_cast<std::uint64_t>(value));
            number(settings.bounceStrength);
            mix(baked->GetAutomaticProbes() ? 1u : 0u);
            number(baked->GetAutomaticProbeSpacing());
            for (const auto &section : baked->GetStreamedSections())
                mix(std::hash<std::string>{}(section));
        }
        // Probe volumes: where they are and how dense (a moved volume's bake no longer fits it).
        const auto volume = [&](const auto *component, int levels) {
            const auto *owner = component->GetOwner();
            if (!component->IsEnabled() || !owner || !owner->IsActive())
                return;
            mix(owner->GetID());
            vector(glm::vec3(owner->GetWorldTransform()[3]));
            vector(component->GetSize());
            number(component->GetProbeSpacing());
            mix(static_cast<std::uint64_t>(levels));
        };
        for (const auto *adaptive : scene.GetAdaptiveProbeVolumes())
            volume(adaptive, adaptive->GetDetailLevels());
        for (const auto *grid : scene.GetAmbientLightVolumes())
            volume(grid, 0);
        return hash == 0 ? 1 : hash;
    }

    void EditorShell::UpdateAutoBake()
    {
        const auto now = std::chrono::steady_clock::now();
        if (m_autoBake.identity != m_sceneIdentityRevision)
        {
            // Another scene: its saved bake counts as done when it matches the scene as loaded.
            m_autoBake = {};
            m_autoBake.identity = m_sceneIdentityRevision;
            if (m_scene)
                if (const auto *baked = m_scene->GetBakedLighting();
                    baked && baked->HasBake() && baked->GetBakeFingerprint() == scene::ComputeLightingFingerprint(*m_scene))
                    m_autoBake.doneKey = ComputeAutoBakeKey(*m_scene);
        }
        if (!IsLightingBakeBusy())
            m_autoBake.running = false;
        m_autoBake.waiting = false;
        const auto *baked = m_scene ? m_scene->GetBakedLighting() : nullptr;
        if (!baked || !baked->GetAutoBake() || m_engine.IsRuntimeRunning())
            return;
        // The key walks the scene: four times a second is enough to notice edits.
        if (now >= m_autoBake.nextCheck)
        {
            m_autoBake.nextCheck = now + std::chrono::milliseconds(250);
            if (const auto key = ComputeAutoBakeKey(*m_scene); key != m_autoBake.key)
            {
                m_autoBake.key = key;
                m_autoBake.changedAt = now;
            }
        }
        if (m_autoBake.running)
        {
            // The scene changed under the Auto Bake: stop it; the next starts once edits settle.
            if (m_activeBakeTask && m_autoBake.key != m_autoBake.startKey && !m_autoBake.superseded)
            {
                m_autoBake.superseded = true;
                m_activeBakeTask->Cancel();
            }
            return;
        }
        if (IsLightingBakeBusy() || m_autoBake.key == m_autoBake.doneKey)
            return;
        m_autoBake.waiting = true;
        // Edits settle: a second without changes and no button held (a gizmo or slider drag in progress).
        if (now - m_autoBake.changedAt < std::chrono::seconds(1) || ImGui::IsAnyMouseDown())
            return;
        RequestLightingBake(LightingBakeScope::Everything);
        if (m_pendingLightingBake)
        {
            m_pendingLightingBake->automatic = true;
            m_autoBake.running = true;
            m_autoBake.waiting = false;
        }
    }

    void EditorShell::RecheckAutoBakeAfterRestore()
    {
        // Undo and redo restore whole-scene steps with the lighting they held, which can be an older bake while the
        // Auto Bake key (the scene's lights and geometry) matches the last bake: let Auto Bake see it as not done.
        if (!m_scene)
            return;
        if (const auto *baked = m_scene->GetBakedLighting();
            baked && baked->GetBakeFingerprint() != 0 && baked->GetBakeFingerprint() != scene::ComputeLightingFingerprint(*m_scene))
            m_autoBake.doneKey = 0;
    }

    void EditorShell::SaveAutoBakedLighting()
    {
        if (!m_autoBake.unsaved || !m_scene)
            return;
        m_autoBake.unsaved = false;
        SaveBakedLightmaps();
        SaveAdaptiveProbes();
    }

    void EditorShell::CancelLightingBake()
    {
        if (m_pendingLightingBake)
        {
            m_pendingLightingBake.reset();
            m_statusMessage = "Bake cancelled.";
        }
        else if (m_activeBakeTask)
        {
            m_activeBakeTask->Cancel();
            m_statusMessage = "Cancelling bake...";
        }
    }

    EditorShell::LightingBakeProgress EditorShell::GetLightingBakeProgress() const
    {
        LightingBakeProgress progress;
        if (m_activeBakeTask)
            static_cast<scene::SceneBakeProgress &>(progress) = m_activeBakeTask->GetProgress();
        else if (m_pendingLightingBake)
        {
            progress.preparing = true;
            progress.stage = "Preparing";
        }
        return progress;
    }

    double EditorShell::GetLightingBakeElapsedSeconds() const
    {
        if (!IsLightingBakeBusy() && !m_lastLightingBake)
            return 0.0;
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_bakeStartedAt).count();
    }

    scene::BakedLightingComponent &EditorShell::EnsureBakedLighting()
    {
        if (auto *existing = m_scene->GetBakedLighting())
            return *existing;
        // Switches a switched-off one back on rather than adding a second (Scene::EnsureBakedLighting).
        auto &component = m_scene->EnsureBakedLighting();
        MarkSceneDirty();
        return component;
    }

    void EditorShell::KeepOnlyBakedLighting(scene::BakedLightingComponent &keep)
    {
        if (!m_scene)
            return;
        ExecuteSceneEdit("Keep One Baked Lighting", [&] {
            bool sharedFile = false;
            for (auto *other : m_scene->GetSceneBakedLightingComponents())
            {
                if (other == &keep)
                    continue;
                sharedFile = sharedFile || (!keep.GetBake().atlasReference.empty() &&
                                            other->GetBake().atlasReference == keep.GetBake().atlasReference);
                auto *entity = other->GetOwner();
                std::size_t componentCount = 0;
                for (const auto &bucket : entity->GetComponentBuckets())
                    componentCount += bucket.size();
                // The object goes when Baked Lighting is all it holds; otherwise only the component.
                if (entity->GetChildren().empty() && componentCount == 1)
                    m_scene->RemoveEntity(entity);
                else
                    entity->RemoveComponent(other);
            }
            // Switched on if it was off: it is the one meant to be used.
            keep.SetEnabled(true);
            for (auto *entity = keep.GetOwner(); entity; entity = entity->GetParent())
                if (!entity->IsSelfActive())
                    entity->SetActive(true);
            // Every bake wrote the scene's one lightmap file, whichever object it went to: the kept rectangles may not
            // match it. A fingerprint that matches no scene shows the bake as out of date until the next one.
            if (sharedFile && keep.GetBakeFingerprint() != 0)
                keep.SetBakeFingerprint(scene::ComputeLightingFingerprint(*m_scene) ^ 0x9E3779B97F4A7C15ull);
        });
        if (auto *entity = keep.GetOwner())
            SetSelectedEntity(entity);
    }

    scene::Entity *EditorShell::AddAdaptiveProbeVolumeFittedToScene()
    {
        if (!m_scene)
            return nullptr;
        // Static meshes' bounding spheres, in world space: the box the bake lights.
        glm::vec3 minimum((std::numeric_limits<float>::max)()), maximum((std::numeric_limits<float>::lowest)());
        std::function<void(scene::Entity *)> visit = [&](scene::Entity *entity) {
            if (!entity->IsActive())
                return;
            if (const auto *mesh = entity->GetComponent<scene::MeshComponent>(); mesh && mesh->IsEnabled() && mesh->IsStatic() && mesh->GetMesh())
            {
                const auto &bounds = mesh->GetMesh()->GetBounds();
                const glm::mat4 world = entity->GetWorldTransform();
                const glm::vec3 centre(world * glm::vec4(bounds.center, 1.0f));
                const float scale = (std::max)({glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])),
                                                glm::length(glm::vec3(world[2]))});
                minimum = (glm::min)(minimum, centre - glm::vec3(bounds.radius * scale));
                maximum = (glm::max)(maximum, centre + glm::vec3(bounds.radius * scale));
            }
            for (auto *child : entity->GetChildren())
                visit(child);
        };
        for (auto *root : m_scene->GetRootEntities())
            visit(root);
        if (minimum.x > maximum.x)
        {
            minimum = glm::vec3(-10.0f, 0.0f, -10.0f);
            maximum = glm::vec3(10.0f, 10.0f, 10.0f);
        }
        glm::vec3 size = (glm::max)((maximum - minimum) * 1.05f, glm::vec3(1.0f));
        // The automatic probes' box, when baked, is already fitted without outliers (a kilometres-wide ground plane's
        // bounding sphere would swallow the level): start from it.
        if (const auto *baked = m_scene->GetBakedLighting(); baked && baked->GetAutomaticProbeVolume())
        {
            const auto &automatic = *baked->GetAutomaticProbeVolume();
            minimum = automatic.origin;
            maximum = automatic.origin + automatic.size;
            size = (glm::max)(automatic.size, glm::vec3(1.0f));
        }
        auto created = std::make_unique<scene::Entity>();
        created->SetName("Adaptive Probe Volume");
        created->SetLocalTransformMatrix(glm::translate(glm::mat4(1.0f), (minimum + maximum) * 0.5f));
        created->CreateComponent<scene::AdaptiveProbeVolumeComponent>()->SetSize(size);
        auto *entity = m_scene->AddEntity(std::move(created));
        MarkSceneDirty();
        SetSelectedEntities({entity->GetID()});
        return entity;
    }

    void EditorShell::SetAutomaticReflectionCaptures(bool enabled)
    {
        m_autoAmbientReflections = enabled;
        EditorSettings::Get().SetBool(kAutoReflectionCapturesKey, enabled);
    }

    void EditorShell::SetAutomaticReflectionCaptureCount(int count)
    {
        m_ambientReflectionCount = std::clamp(count, 0, scene::kMaxIblCaptureVolumes);
        EditorSettings::Get().SetInt(kReflectionCaptureCountKey, m_ambientReflectionCount);
    }

    void EditorShell::ClearBakedLighting()
    {
        if (!m_scene || IsLightingBakeBusy())
            return;
        int cleared = 0;
        if (m_scene->HasBakedProbeVolume())
        {
            m_scene->ClearBakedProbeVolume();
            ++cleared;
        }
        if (auto *baked = m_scene->GetBakedLighting(); baked && baked->HasBake())
        {
            baked->ClearBake();
            ++cleared;
        }
        if (auto *baked = m_scene->GetBakedLighting(); baked && baked->GetAutomaticProbeVolume())
        {
            baked->ClearAutomaticProbeVolume();
            ++cleared;
        }
        for (auto *volume : m_scene->GetAmbientLightVolumes())
            if (volume->GetBakedVolume().IsValid())
            {
                volume->ClearBake();
                ++cleared;
            }
        for (auto *volume : m_scene->GetAdaptiveProbeVolumes())
            if (volume->GetBakedVolume())
            {
                volume->ClearBake();
                ++cleared;
            }
        m_lastLightingBake.reset();
        MarkSceneDirty();
        m_statusMessage = cleared ? "Cleared the baked lighting." : "No baked lighting to clear.";
        Log(ConsoleSeverity::Info, m_statusMessage);
    }

    void EditorShell::OpenLightingPanel()
    {
        if (m_lightingPanel)
            m_lightingPanel->Focus();
    }

    void EditorShell::RequestIblCapture(scene::IblCaptureComponent *captureComponent)
    {
        auto *owner = captureComponent ? captureComponent->GetOwner() : nullptr;
        if (!owner)
        {
            return;
        }

        const auto entityId = owner->GetID();
        if (std::find(m_pendingIblCaptureEntities.begin(), m_pendingIblCaptureEntities.end(), entityId) == m_pendingIblCaptureEntities.end())
        {
            captureComponent->MarkDirty();
            m_pendingIblCaptureEntities.push_back(entityId);
            m_statusMessage = "IBL capture queued.";
        }
    }

    namespace
    {
        // Fog saved on a camera's post-process preset before it became a scene component moves onto a Height Fog
        // entity as the scene opens (an undoable edit that leaves the scene to be saved).
        void MoveLegacyCameraFogToScene(EditorShell &shell)
        {
            auto *scene = shell.GetScene();
            if (!scene || !scene->GetHeightFogComponents().empty())
                return;
            const auto &cameras = scene->GetCameraComponents();
            if (std::none_of(cameras.begin(), cameras.end(), [](const auto *camera) { return camera->GetLegacyHeightFog(); }))
                return;
            scene::Entity *moved = nullptr;
            shell.ExecuteSceneEdit("Move Camera Fog To Height Fog", [&] { moved = scene::MigrateLegacyCameraFog(*scene); });
            if (moved)
                shell.Log(EditorShell::ConsoleSeverity::Info,
                          "Volumetric Fog is now a scene component: the camera's post-process fog moved onto a new "
                          "'Height Fog' entity. Save the scene to keep it.");
        }

        class ProjectOperationTiming
        {
        public:
            using Clock = std::chrono::steady_clock;
            ProjectOperationTiming(std::string operation, std::function<void(std::string)> report)
                : m_operation(std::move(operation)), m_report(std::move(report)) {}
            void Stage(std::string_view name)
            {
                const auto now = Clock::now();
                m_report("[Project timing] " + m_operation + "/" + std::string(name) + ": " +
                    std::to_string(std::chrono::duration<double, std::milli>(now - m_previous).count()) + " ms");
                m_previous = now;
            }
            ~ProjectOperationTiming() noexcept
            {
                try
                {
                    m_report("[Project timing] " + m_operation + "/total: " +
                        std::to_string(std::chrono::duration<double, std::milli>(Clock::now() - m_started).count()) + " ms");
                }
                catch (...) {} // Diagnostics must not change operation success or exception handling.
            }
        private:
            std::string m_operation;
            std::function<void(std::string)> m_report;
            Clock::time_point m_started = Clock::now(), m_previous = m_started;
        };
        constexpr float kEditorCameraBoostMultiplier = 2.5f;
        constexpr float kEditorCameraScrollStepFactor = 1.2f;
        constexpr float kEditorCameraMinMoveSpeed = 0.1f;
        constexpr float kEditorCameraMaxMoveSpeed = 1000.0f;
        constexpr float kEditorCameraMinSpeedAdjustment = 0.1f;
        constexpr float kEditorCameraMaxSpeedAdjustment = 10.0f;
        constexpr float kEditorCameraMouseSensitivity = 0.12f;
        constexpr float kEditorCameraOrbitSensitivity = 0.25f;
        constexpr float kEditorCameraPitchLimitDegrees = 89.0f;
        constexpr std::array kSceneFileFilter{FileDialogFilter{"PlutoGE Scene", "*.plutoscene"}, FileDialogFilter{"All Files", "*"}};
        constexpr std::array kProjectFileFilter{FileDialogFilter{"PlutoGE Project", "*.plutoproject"}, FileDialogFilter{"All Files", "*"}};
        constexpr std::array kContentPackFilter{FileDialogFilter{"PlutoGE Content Pack", "*.plutopack"}, FileDialogFilter{"All Files", "*"}};
#ifdef _WIN32
        constexpr std::array kExecutableFileFilter{FileDialogFilter{"Executable", "*.exe"}, FileDialogFilter{"All Files", "*.*"}};
#else
        constexpr std::array kExecutableFileFilter{FileDialogFilter{"All Files", "*"}};
#endif
        constexpr const char *kRuntimeExecutableName =
#ifdef _WIN32
            "PlutoGERuntime.exe";
#else
            "PlutoGERuntime";
#endif
        constexpr const char *kDefaultProjectFileName = "UntitledProject.plutoproject";
        constexpr const char *kDefaultProjectSceneRelativePath = "Scenes/Main.plutoscene";
        constexpr std::string_view kDefaultProjectScriptDirectory = "Scripts";
        constexpr std::string_view kDefaultProjectManagedDirectory = "Managed";
        constexpr int kScriptCoreSearchAncestorLimit = 8;
        constexpr std::size_t kMaxRecentProjects = 10;

        std::filesystem::path GetEditorSettingsDirectory()
        {
#ifdef _WIN32
            if (const char *appData = std::getenv("APPDATA"); appData != nullptr && appData[0] != '\0')
            {
                return std::filesystem::path(appData) / "PlutoGE";
            }
#else
            if (const char *configHome = std::getenv("XDG_CONFIG_HOME"); configHome != nullptr && configHome[0] != '\0')
            {
                return std::filesystem::path(configHome) / "PlutoGE";
            }
            if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
            {
                return std::filesystem::path(home) / ".config" / "PlutoGE";
            }
#endif
            return std::filesystem::current_path();
        }

        std::filesystem::path GetRecentProjectsPath()
        {
            return GetEditorSettingsDirectory() / "recent-projects.txt";
        }

        bool LaunchExecutable(const std::filesystem::path &executablePath,
                              std::string *errorMessage,
                              const std::string &arguments = {})
        {
#ifdef _WIN32
            const auto operationResult = reinterpret_cast<std::intptr_t>(ShellExecuteA(nullptr,
                                                                                       "open",
                                                                                       executablePath.string().c_str(),
                                                                                       arguments.empty() ? nullptr : arguments.c_str(),
                                                                                       executablePath.parent_path().string().c_str(),
                                                                                       SW_SHOWNORMAL));
            if (operationResult <= 32)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to launch built project executable.";
                }
                return false;
            }

            return true;
#else
            const pid_t child = fork();
            if (child < 0)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to launch built project executable.";
                }
                return false;
            }
            if (child == 0)
            {
                const auto workingDirectory = executablePath.parent_path().string();
                if (!workingDirectory.empty())
                {
                    (void)chdir(workingDirectory.c_str());
                }
                const auto executable = executablePath.string();
                if (arguments.empty())
                    execl(executable.c_str(), executable.c_str(), static_cast<char *>(nullptr));
                else
                    execl(executable.c_str(), executable.c_str(), arguments.c_str(), static_cast<char *>(nullptr));
                _exit(127);
            }
            return true;
#endif
        }

        std::filesystem::path GetProcessDirectory()
        {
#ifdef _WIN32
            std::array<char, MAX_PATH> modulePath{};
            const DWORD modulePathLength = GetModuleFileNameA(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
            if (modulePathLength > 0 && modulePathLength < modulePath.size())
            {
                return std::filesystem::path(modulePath.data()).parent_path().lexically_normal();
            }
#else
            std::array<char, 4096> modulePath{};
            const auto modulePathLength = readlink("/proc/self/exe", modulePath.data(), modulePath.size() - 1);
            if (modulePathLength > 0)
            {
                modulePath[static_cast<std::size_t>(modulePathLength)] = '\0';
                return std::filesystem::path(modulePath.data()).parent_path().lexically_normal();
            }
#endif
            return std::filesystem::current_path();
        }

        std::string SanitizeIdentifier(std::string_view text)
        {
            std::string identifier;
            identifier.reserve(text.size());

            for (const char rawCharacter : text)
            {
                const unsigned char character = static_cast<unsigned char>(rawCharacter);
                if (std::isalnum(character) != 0 || rawCharacter == '_')
                {
                    if (identifier.empty() && std::isdigit(character) != 0)
                    {
                        identifier.push_back('_');
                    }

                    identifier.push_back(rawCharacter);
                }
                else if (!identifier.empty() && identifier.back() != '_')
                {
                    identifier.push_back('_');
                }
            }

            while (!identifier.empty() && identifier.back() == '_')
            {
                identifier.pop_back();
            }

            return identifier;
        }

        std::filesystem::path FindScriptCoreProjectPath(const std::filesystem::path &searchRoot)
        {
            auto candidateRoot = searchRoot.lexically_normal();
            for (int depth = 0; depth < kScriptCoreSearchAncestorLimit && !candidateRoot.empty(); ++depth)
            {
                const std::array<std::filesystem::path, 2> candidates{
                    candidateRoot / "SDK" / "PlutoGE.ScriptCore" / "PlutoGE.ScriptCore.csproj",
                    candidateRoot / "engine" / "scripting" / "managed" / "PlutoGE.ScriptCore" / "PlutoGE.ScriptCore.csproj",
                };
                for (const auto &candidate : candidates)
                {
                    if (std::filesystem::exists(candidate))
                    {
                        return candidate.lexically_normal();
                    }
                }

                const auto parentRoot = candidateRoot.parent_path();
                if (parentRoot.empty() || parentRoot == candidateRoot)
                {
                    break;
                }

                candidateRoot = parentRoot;
            }

            return {};
        }

        std::filesystem::path FindScriptCoreAssemblyPath(const std::filesystem::path &searchRoot)
        {
            const auto scriptCoreProjectPath = FindScriptCoreProjectPath(searchRoot);
            if (scriptCoreProjectPath.empty())
            {
                return {};
            }

            const auto scriptCoreDirectory = scriptCoreProjectPath.parent_path();
            const std::array<std::filesystem::path, 2> candidates{
                scriptCoreDirectory / "bin" / "Release" / "net8.0" / "PlutoGE.ScriptCore.dll",
                scriptCoreDirectory / "bin" / "Debug" / "net8.0" / "PlutoGE.ScriptCore.dll",
            };

            for (const auto &candidate : candidates)
            {
                if (std::filesystem::exists(candidate))
                {
                    return candidate.lexically_normal();
                }
            }

            return {};
        }

        std::string MakeRelativeOrAbsoluteGenericPath(const std::filesystem::path &targetPath, const std::filesystem::path &basePath)
        {
            std::error_code errorCode;
            const auto relativePath = std::filesystem::relative(targetPath, basePath, errorCode);
            if (!errorCode && !relativePath.empty())
            {
                return relativePath.generic_string();
            }

            return std::filesystem::absolute(targetPath).lexically_normal().generic_string();
        }

        bool WriteTextFile(const std::filesystem::path &filePath, std::string_view content, std::string *errorMessage)
        {
            std::error_code errorCode;
            std::filesystem::create_directories(filePath.parent_path(), errorCode);
            if (errorCode)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to create directory: " + filePath.parent_path().string();
                }
                return false;
            }

            std::ofstream output(filePath, std::ios::out | std::ios::trunc);
            if (!output.is_open())
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to open file for writing: " + filePath.string();
                }
                return false;
            }

            output << content;
            output.close();
            if (!output)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to write file: " + filePath.string();
                }
                return false;
            }

            return true;
        }

        bool CopyFileIfExists(const std::filesystem::path &sourcePath,
                              const std::filesystem::path &destinationPath,
                              std::string *errorMessage)
        {
            if (!std::filesystem::exists(sourcePath))
            {
                return true;
            }

            std::error_code errorCode;
            std::filesystem::create_directories(destinationPath.parent_path(), errorCode);
            if (errorCode)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to create SDK directory: " + destinationPath.parent_path().string();
                }
                return false;
            }

            std::filesystem::copy_file(sourcePath,
                                       destinationPath,
                                       std::filesystem::copy_options::overwrite_existing,
                                       errorCode);
            if (errorCode)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to copy SDK file: " + sourcePath.string();
                }
                return false;
            }

            return true;
        }

        bool IsCameraActiveInScene(scene::Scene *scene, scene::CameraComponent *cameraComponent)
        {
            if (!scene || !cameraComponent)
            {
                return false;
            }

            auto *owner = cameraComponent->GetOwner();
            if (!owner || !cameraComponent->GetCamera() || !owner->IsActive())
            {
                return false;
            }

            return scene->FindEntityByID(owner->GetID()) == owner;
        }

        glm::mat4 GetEditorCameraTransform(const EditorShell::EditorViewportCamera &camera)
        {
            glm::mat4 transform = glm::translate(glm::mat4(1.0f), camera.position);
            transform = glm::rotate(transform, glm::radians(camera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
            transform = glm::rotate(transform, glm::radians(camera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
            return transform;
        }

        glm::vec3 GetTransformForward(const glm::mat4 &transform)
        {
            return glm::normalize(-glm::vec3(transform[2]));
        }

        glm::vec3 GetTransformRight(const glm::mat4 &transform)
        {
            return glm::normalize(glm::vec3(transform[0]));
        }

        assets::ProjectEditorCameraSettings BuildProjectEditorCameraSettings(const EditorShell::EditorViewportCamera &camera)
        {
            return assets::ProjectEditorCameraSettings{
                .positionX = camera.position.x,
                .positionY = camera.position.y,
                .positionZ = camera.position.z,
                .moveSpeed = camera.moveSpeed,
                .yawDegrees = camera.yawDegrees,
                .pitchDegrees = camera.pitchDegrees,
                .fovY = camera.camera.GetFOV(),
                .nearPlane = camera.camera.GetNearPlane(),
                .farPlane = camera.camera.GetFarPlane(),
                .renderRuntimeUI = camera.renderRuntimeUI,
            };
        }

        std::vector<assets::ProjectPostProcessEffect> BuildProjectEditorPostProcessEffects(const EditorShell::EditorViewportCamera &camera)
        {
            std::vector<assets::ProjectPostProcessEffect> effects;
            effects.reserve(camera.GetPostProcessEffects().size());

            for (const auto &effect : camera.GetPostProcessEffects())
            {
                if (!effect)
                {
                    continue;
                }

                assets::ProjectPostProcessEffect serializedEffect;
                serializedEffect.typeName = effect->GetTypeName();
                serializedEffect.enabled = effect->IsEnabled();

                const auto parameters = effect->GetParameters();
                serializedEffect.parameters.reserve(parameters.size());
                for (const auto &parameter : parameters)
                {
                    serializedEffect.parameters.push_back(assets::ProjectPostProcessParameter{
                        .name = parameter.name,
                        .type = static_cast<int>(parameter.type),
                        .value = parameter.value,
                    });
                }

                effects.push_back(std::move(serializedEffect));
            }

            return effects;
        }

        void ApplyProjectEditorCameraSettings(const assets::ProjectEditorCameraSettings &settings,
                                              EditorShell::EditorViewportCamera &camera)
        {
            camera.position = glm::vec3(settings.positionX, settings.positionY, settings.positionZ);
            camera.moveSpeed = glm::clamp(settings.moveSpeed, kEditorCameraMinMoveSpeed, kEditorCameraMaxMoveSpeed);
            camera.speedAdjustment = 1.0f;
            camera.yawDegrees = settings.yawDegrees;
            camera.pitchDegrees = settings.pitchDegrees;
            camera.camera.SetFOV(settings.fovY);
            camera.camera.SetNearPlane(settings.nearPlane);
            camera.camera.SetFarPlane(settings.farPlane);
            camera.renderRuntimeUI = settings.renderRuntimeUI;
        }

        void ApplyProjectEditorPostProcessEffects(const std::vector<assets::ProjectPostProcessEffect> &serializedEffects,
                                                  EditorShell::EditorViewportCamera &camera)
        {
            if (serializedEffects.empty())
            {
                return;
            }

            camera.ClearPostProcessEffects();
            for (const auto &serializedEffect : serializedEffects)
            {
                if (!camera.AddPostProcessEffectByType(serializedEffect.typeName))
                {
                    continue;
                }

                auto *effect = camera.GetPostProcessEffect(camera.GetPostProcessEffects().size() - 1);
                if (!effect)
                {
                    continue;
                }

                effect->SetEnabled(serializedEffect.enabled);
                auto parameters = effect->GetParameters();
                for (const auto &serializedParameter : serializedEffect.parameters)
                {
                    auto parameterIt = std::find_if(parameters.begin(), parameters.end(),
                                                    [&serializedParameter](const render::PostProcessParameter &parameter)
                                                    {
                                                        return parameter.name == serializedParameter.name;
                                                    });
                    if (parameterIt == parameters.end())
                    {
                        continue;
                    }

                    parameterIt->type = static_cast<render::PostProcessParameterType>(serializedParameter.type);
                    parameterIt->value = serializedParameter.value;
                }

                effect->ApplyParameters(parameters);
            }
        }

        void UpdateEditorCamera(EditorShell::EditorViewportCamera &camera,
                                platform::Window &window,
                                GLFWwindow *windowHandle,
                                bool canActivate,
                                float deltaTime,
                                bool &isLookActive,
                                double &lastCursorX,
                                double &lastCursorY,
                                double &restoreCursorX,
                                double &restoreCursorY,
                                bool altDragOrbits,
                                const std::function<glm::vec3()> &pickOrbitPivot)
        {
            static bool isPanActive = false;
            static double lastPanCursorX = 0.0;
            static double lastPanCursorY = 0.0;
            static bool isOrbitActive = false;
            static double lastOrbitCursorX = 0.0;
            static double lastOrbitCursorY = 0.0;
            camera.speedToastSeconds = (std::max)(camera.speedToastSeconds - deltaTime, 0.0f);
            const auto leaveOrthographic = [&]
            {
                if (camera.orthographic && camera.hasPerspectivePosition)
                {
                    camera.position = camera.perspectivePosition;
                    camera.hasPerspectivePosition = false;
                }
                camera.orthographic = false;
            };

            // Frame Selected glides instead of jumping; looking, panning or orbiting takes control back.
            if (camera.flyTarget)
            {
                if (isLookActive || isPanActive || isOrbitActive)
                    camera.flyTarget.reset();
                else
                {
                    const float blend = 1.0f - std::exp(-14.0f * (std::max)(deltaTime, 0.0f));
                    camera.position = glm::mix(camera.position, *camera.flyTarget, blend);
                    if (glm::distance(camera.position, *camera.flyTarget) < 0.005f)
                    {
                        camera.position = *camera.flyTarget;
                        camera.flyTarget.reset();
                    }
                }
            }

            if (!windowHandle)
            {
                if (isLookActive)
                {
                    window.SetEditorCursorLocked(false);
                    isLookActive = false;
                }
                isPanActive = false;
                isOrbitActive = false;
                return;
            }

            const bool isRightMouseDown = glfwGetMouseButton(windowHandle, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
            const bool isMiddleMouseDown = glfwGetMouseButton(windowHandle, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
            const bool isLeftMouseDown = glfwGetMouseButton(windowHandle, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
            const bool isAltDown = glfwGetKey(windowHandle, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                   glfwGetKey(windowHandle, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
            const bool isShiftDown = glfwGetKey(windowHandle, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                                     glfwGetKey(windowHandle, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
            const bool isTrackpadPanDown = isLeftMouseDown && isAltDown && isShiftDown;
            // Alt + left drag orbits (or looks around, for trackpads, when the preference says so).
            const bool isAltLeftDrag = isLeftMouseDown && isAltDown && !isShiftDown;
            const bool isTrackpadLookDown = isAltLeftDrag && !altDragOrbits;
            const bool isOrbitDown = isAltLeftDrag && altDragOrbits && !isRightMouseDown;
            const bool isPanDown = isMiddleMouseDown || isTrackpadPanDown;
            const bool isLookDown = isRightMouseDown || isTrackpadLookDown;
            const double scrollDeltaY = window.GetInputState().mouseState.scrollDeltaY;
            if (camera.orthographic && canActivate && scrollDeltaY != 0.0)
            {
                camera.orthographicSize = glm::clamp(camera.orthographicSize *
                                                         std::pow(0.85f, static_cast<float>(scrollDeltaY)),
                                                     0.05f,
                                                     100000.0f);
            }
            else if (!camera.orthographic && canActivate && scrollDeltaY != 0.0 && !isLookDown && !isLookActive)
            {
                // The wheel dollies toward the focus point; while flying it changes speed instead (below).
                const auto dolly = DollyEditorCamera({camera.position, camera.yawDegrees, camera.pitchDegrees}, camera.focusPoint,
                                                     static_cast<float>(scrollDeltaY));
                camera.flyTarget.reset();
                camera.position = dolly.position;
                camera.focusPoint = dolly.pivot;
            }

            if (isOrbitDown && !isPanDown)
            {
                double cursorX = 0.0;
                double cursorY = 0.0;
                glfwGetCursorPos(windowHandle, &cursorX, &cursorY);
                if (!isOrbitActive)
                {
                    if (!canActivate)
                        return;
                    isOrbitActive = true;
                    lastOrbitCursorX = cursorX;
                    lastOrbitCursorY = cursorY;
                    leaveOrthographic();
                    const EditorCameraPose pose{camera.position, camera.yawDegrees, camera.pitchDegrees};
                    // Orbit what was framed last while it is still in view, otherwise what is under the view centre.
                    if (!IsUsableOrbitPivot(pose, camera.focusPoint, 50.0f, 5000.0f))
                        camera.focusPoint = pickOrbitPivot ? pickOrbitPivot()
                                                           : camera.position + GetEditorCameraForward(camera.yawDegrees, camera.pitchDegrees) * 8.0f;
                }
                const float deltaX = static_cast<float>(cursorX - lastOrbitCursorX);
                const float deltaY = static_cast<float>(cursorY - lastOrbitCursorY);
                lastOrbitCursorX = cursorX;
                lastOrbitCursorY = cursorY;
                const auto orbited = OrbitEditorCamera({camera.position, camera.yawDegrees, camera.pitchDegrees}, camera.focusPoint,
                                                       -deltaX * kEditorCameraOrbitSensitivity, -deltaY * kEditorCameraOrbitSensitivity,
                                                       kEditorCameraPitchLimitDegrees);
                camera.position = orbited.position;
                camera.yawDegrees = orbited.yawDegrees;
                camera.pitchDegrees = orbited.pitchDegrees;
                return;
            }
            isOrbitActive = false;
            if (isPanDown)
            {
                if (isLookActive)
                {
                    window.SetEditorCursorLocked(false);
                    glfwSetCursorPos(windowHandle, restoreCursorX, restoreCursorY);
                    isLookActive = false;
                }

                double cursorX = 0.0;
                double cursorY = 0.0;
                glfwGetCursorPos(windowHandle, &cursorX, &cursorY);
                if (!isPanActive)
                {
                    if (!canActivate)
                    {
                        return;
                    }
                    isPanActive = true;
                    lastPanCursorX = cursorX;
                    lastPanCursorY = cursorY;
                }

                const float deltaX = static_cast<float>(cursorX - lastPanCursorX);
                const float deltaY = static_cast<float>(cursorY - lastPanCursorY);
                lastPanCursorX = cursorX;
                lastPanCursorY = cursorY;

                const glm::mat4 transform = GetEditorCameraTransform(camera);
                const glm::vec3 right = GetTransformRight(transform);
                const glm::vec3 up = glm::normalize(glm::vec3(transform[1]));
                const float panScale = camera.orthographic
                                           ? (2.0f * camera.orthographicSize / 720.0f)
                                           : (camera.moveSpeed * camera.speedAdjustment / 500.0f);
                camera.position += (-right * deltaX + up * deltaY) * panScale;
                return;
            }
            isPanActive = false;

            if (!isLookDown)
            {
                if (isLookActive)
                {
                    window.SetEditorCursorLocked(false);
                    glfwSetCursorPos(windowHandle, restoreCursorX, restoreCursorY);
                    lastCursorX = restoreCursorX;
                    lastCursorY = restoreCursorY;
                    isLookActive = false;
                }
                return;
            }

            if (!isLookActive)
            {
                if (!canActivate)
                {
                    return;
                }

                isLookActive = true;
                glfwGetCursorPos(windowHandle, &restoreCursorX, &restoreCursorY);
                window.SetEditorCursorLocked(true);
                lastCursorX = restoreCursorX;
                lastCursorY = restoreCursorY;
            }

            double cursorX = 0.0;
            double cursorY = 0.0;
            glfwGetCursorPos(windowHandle, &cursorX, &cursorY);

            const float deltaX = static_cast<float>(cursorX - lastCursorX);
            const float deltaY = static_cast<float>(cursorY - lastCursorY);
            lastCursorX = cursorX;
            lastCursorY = cursorY;

            camera.yawDegrees -= deltaX * kEditorCameraMouseSensitivity;
            camera.pitchDegrees = glm::clamp(camera.pitchDegrees - deltaY * kEditorCameraMouseSensitivity,
                                             -kEditorCameraPitchLimitDegrees,
                                             kEditorCameraPitchLimitDegrees);
            if (deltaX != 0.0f || deltaY != 0.0f)
                leaveOrthographic();

            const glm::mat4 transform = GetEditorCameraTransform(camera);

            glm::vec3 movement(0.0f);
            const glm::vec3 forward = GetTransformForward(transform);
            const glm::vec3 right = GetTransformRight(transform);
            static constexpr glm::vec3 kWorldUp(0.0f, 1.0f, 0.0f);

            if (glfwGetKey(windowHandle, GLFW_KEY_W) == GLFW_PRESS)
            {
                movement += forward;
            }
            if (glfwGetKey(windowHandle, GLFW_KEY_S) == GLFW_PRESS)
            {
                movement -= forward;
            }
            if (glfwGetKey(windowHandle, GLFW_KEY_D) == GLFW_PRESS)
            {
                movement += right;
            }
            if (glfwGetKey(windowHandle, GLFW_KEY_A) == GLFW_PRESS)
            {
                movement -= right;
            }
            if (glfwGetKey(windowHandle, GLFW_KEY_E) == GLFW_PRESS)
            {
                movement += kWorldUp;
            }
            if (glfwGetKey(windowHandle, GLFW_KEY_Q) == GLFW_PRESS)
            {
                movement -= kWorldUp;
            }

            // Speed adjusts whenever fly-look is held, even while stationary.
            if (scrollDeltaY != 0.0)
            {
                camera.speedAdjustment = glm::clamp(camera.speedAdjustment * std::pow(kEditorCameraScrollStepFactor, static_cast<float>(scrollDeltaY)),
                                                    kEditorCameraMinSpeedAdjustment,
                                                    kEditorCameraMaxSpeedAdjustment);
                camera.speedToastSeconds = 1.5f; // The viewport shows the new speed briefly.
            }

            if (glm::dot(movement, movement) <= 0.0f)
            {
                return;
            }

            float moveSpeed = glm::clamp(camera.moveSpeed, kEditorCameraMinMoveSpeed, kEditorCameraMaxMoveSpeed) * camera.speedAdjustment;
            if (glfwGetKey(windowHandle, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS)
            {
                moveSpeed *= kEditorCameraBoostMultiplier;
            }

            camera.position += glm::normalize(movement) * moveSpeed * deltaTime;
        }

        void CollectEntitiesRecursive(scene::Entity *entity, std::vector<scene::Entity *> &entities)
        {
            if (!entity)
            {
                return;
            }

            entities.push_back(entity);
            for (auto *child : entity->GetChildren())
            {
                CollectEntitiesRecursive(child, entities);
            }
        }

        std::unique_ptr<scene::Scene> CreateEmptyScene()
        {
            return std::make_unique<scene::Scene>();
        }

        bool IsPrefabEditingPath(const std::filesystem::path &path)
        {
            return path.extension() == ".plutoprefab";
        }

        // Native dialogs report an empty path on cancel; a reason is logged when
        // no dialog is available so the menu action does not silently do nothing.
        std::string BrowseOpenPath(std::span<const FileDialogFilter> filters)
        {
            std::string error;
            const auto path = ShowOpenFileDialog(filters, &error);
            if (!error.empty()) EditorShell::GetInstance().Log(EditorShell::ConsoleSeverity::Error, error);
            return path.string();
        }

        std::string BrowseSavePath(std::span<const FileDialogFilter> filters, const std::string &initialPath, std::string_view defaultExtension)
        {
            std::string error;
            const auto path = ShowSaveFileDialog(filters, initialPath, defaultExtension, &error);
            if (!error.empty()) EditorShell::GetInstance().Log(EditorShell::ConsoleSeverity::Error, error);
            return path.string();
        }
    }

    EditorShell::EditorShell() : m_commands(&EditorSettings::Get())
    {
        RegisterBuiltinAuthoring(m_authoring);
        RegisterEditorCommands();
    }

    EditorShell::~EditorShell() { CancelModelImport(); }

    void EditorShell::InitializeEditorCamera()
    {
        m_editorCamera = EditorViewportCamera{};
        m_editorCamera.AddPostProcessEffectByType("AutoExposure");
        m_editorCamera.AddPostProcessEffectByType("ToneMapping");
        m_editorCamera.AddPostProcessEffectByType("ColorGrading");
        m_editorCamera.AddPostProcessEffectByType("SceneComposite");
    }

    void EditorShell::ApplyProjectContext()
    {
        CancelModelImport();
        m_importWatchPrimed = false;
        ++m_assetContextEpoch;
        m_modelImportErrors.clear();
        m_lastModelImportError.clear();
        m_activeModelAssetSnapshot = {};
        m_bookmarkPath.clear();
        // Hidden editors (tests, tools) must never overwrite a user's layout.
        m_panelManager.SetLayoutPath(m_project && m_persistEditorSettings
                                         ? m_project->GetRootDirectory() / ".plutoge-editor" / "editor-layout.ini"
                                         : std::filesystem::path{});
        auto &assetManager = m_engine.GetAssetManager();
        if (m_project)
        {
            m_engine.GetRhiRenderService().SetGraphicsQualityPresets(m_project->GetManifest().graphicsQualityPresets);
            assetManager.SetProjectContext(m_project->GetRootDirectory().string(), m_project->GetManifest().assetDirectory, m_project->GetManifest().assetPipelineVersion);
            const bool refreshed = RefreshProjectAssets();
            m_assetRefreshPending = !refreshed && IsModelImportRunning();
            m_assetReconciliationRequested = refreshed && m_project->GetManifest().assetPipelineVersion >= 2;

            return;
        }

        m_engine.GetRhiRenderService().SetGraphicsQualityPresets({});
        assetManager.ClearProjectContext();
    }

    bool EditorShell::RefreshProjectAssets()
    {
        if (!m_project) return false;
        if (IsModelImportRunning())
        {
            Log(ConsoleSeverity::Info, "Asset refresh will follow the active model import.");
            return false;
        }
        assets::AssetDatabase database;
        std::string error;
        assets::ProjectAssetLock lock;
        if (!lock.TryAcquire(m_project->GetRootDirectory(), &error))
        {
            Log(ConsoleSeverity::Error, "Cannot refresh asset catalog: " + error);
            return false;
        }
        if (!assetimport::ImportFileTransaction::Recover(m_project->GetRootDirectory(), m_project->GetAssetDirectoryPath(), &error) ||
            !database.Scan(*m_project, assets::AssetScanOptions{.hashContent=false, .collectDependencies=false, .importedFileChecks=assets::SharedImportedFileChecks(),
                .importedFileCheckPersistence=assets::ImportedFileCheckPersistence::ReadWrite, .allowUnavailableImportedStorage=true}, &error))
        {
            Log(ConsoleSeverity::Error, "Cannot refresh asset catalog: " + error);
            return false;
        }
        auto &assetManager = m_engine.GetAssetManager();
        assetManager.SetAssetSnapshot(database.GetCatalog(), database.GetStorageMap());
        m_modelInstancesNeedRefresh = true;
        if (m_project->GetManifest().assetPipelineVersion >= 2)
            assetManager.SetLogicalReferenceTypes({assets::ProjectAssetType::Mesh, assets::ProjectAssetType::Material,
                assets::ProjectAssetType::Texture, assets::ProjectAssetType::Animation, assets::ProjectAssetType::AnimationClip,
                assets::ProjectAssetType::AnimationGraph, assets::ProjectAssetType::ShaderGraph});
        else
            assetManager.SetLogicalReferenceTypes({});
        m_reconciliationChangedPaths.clear();
        m_assetReconciliationRequested = m_project->GetManifest().assetPipelineVersion >= 2;
        return true;
    }

    void EditorShell::LoadRecentProjects()
    {
        m_recentProjects.clear();
        std::ifstream input(GetRecentProjectsPath());
        std::string pathText;
        while (m_recentProjects.size() < kMaxRecentProjects && std::getline(input, pathText))
        {
            if (pathText.empty())
                continue;
            std::filesystem::path path(pathText);
            std::error_code error;
            if (std::filesystem::is_regular_file(path, error))
                m_recentProjects.push_back(std::move(path));
        }
    }

    void EditorShell::SaveRecentProjects() const
    {
        const auto settingsDirectory = GetEditorSettingsDirectory();
        std::error_code error;
        std::filesystem::create_directories(settingsDirectory, error);
        if (error)
            return;

        std::ofstream output(GetRecentProjectsPath(), std::ios::out | std::ios::trunc);
        for (const auto &path : m_recentProjects)
            output << path.string() << '\n';
    }

    void EditorShell::AddRecentProject(const std::filesystem::path &manifestPath)
    {
        if (!m_persistEditorSettings) return;
        std::error_code error;
        auto normalizedPath = std::filesystem::absolute(manifestPath, error).lexically_normal();
        if (error)
            normalizedPath = manifestPath.lexically_normal();

        m_recentProjects.erase(
            std::remove(m_recentProjects.begin(), m_recentProjects.end(), normalizedPath),
            m_recentProjects.end());
        m_recentProjects.insert(m_recentProjects.begin(), std::move(normalizedPath));
        if (m_recentProjects.size() > kMaxRecentProjects)
            m_recentProjects.resize(kMaxRecentProjects);
        SaveRecentProjects();
    }

    std::filesystem::path EditorShell::ResolveProjectScriptAssemblyPath() const
    {
        if (!m_project || m_project->GetManifest().scriptAssembly.empty())
        {
            return {};
        }

        return std::filesystem::path(m_engine.GetAssetManager().ResolveAssetPath(m_project->GetManifest().scriptAssembly)).lexically_normal();
    }

    std::filesystem::path EditorShell::GetProjectScriptSourceDirectory() const
    {
        if (!m_project)
        {
            return {};
        }

        return (m_project->GetAssetDirectoryPath() / std::filesystem::path(kDefaultProjectScriptDirectory)).lexically_normal();
    }

    std::filesystem::path EditorShell::GetProjectScriptProjectPath() const
    {
        if (!m_project)
        {
            return {};
        }

        std::string baseName = SanitizeIdentifier(m_project->GetManifest().name);
        if (baseName.empty())
        {
            baseName = SanitizeIdentifier(m_project->GetManifestPath().stem().string());
        }
        if (baseName.empty())
        {
            baseName = "PlutoGEProject";
        }

        return (m_project->GetRootDirectory() / (baseName + ".Scripts.csproj")).lexically_normal();
    }

    ExternalEditorProjectContext EditorShell::GetExternalEditorProjectContext() const
    {
        if (!m_project || IsRuntimeExportProject())
        {
            return {};
        }

        ExternalEditorProjectContext context{.projectRoot = m_project->GetRootDirectory()};
        std::error_code errorCode;
        if (auto solution = GetScriptSolutionPath(GetProjectScriptProjectPath()); std::filesystem::exists(solution, errorCode))
        {
            context.solution = std::move(solution);
        }
        return context;
    }

    std::filesystem::path EditorShell::GetEditorScriptCoreAssemblyPath() const
    {
        return FindScriptCoreAssemblyPath(GetProcessDirectory());
    }

    std::filesystem::path EditorShell::GetProjectScriptAssemblyOutputPath() const
    {
        if (!m_project)
        {
            return {};
        }

        const auto &manifest = m_project->GetManifest();
        if (!manifest.scriptAssembly.empty() && !assets::Project::IsEngineAssetReference(manifest.scriptAssembly))
        {
            const auto configuredPath = m_project->ResolveAssetReference(manifest.scriptAssembly).lexically_normal();
            const bool hasCollapsedProjectScheme =
                manifest.scriptAssembly.find("project:/") != std::string::npos &&
                !assets::Project::IsProjectAssetReference(manifest.scriptAssembly);
            if (!hasCollapsedProjectScheme && configuredPath.extension() == ".dll")
            {
                return configuredPath;
            }
        }

        std::string baseName = SanitizeIdentifier(manifest.name);
        if (baseName.empty())
        {
            baseName = "PlutoGEProject";
        }

        return (m_project->GetAssetDirectoryPath() / std::filesystem::path(kDefaultProjectManagedDirectory) / (baseName + ".Scripts.dll")).lexically_normal();
    }

    bool EditorShell::IsRuntimeExportProject() const
    {
        if (!m_project)
        {
            return false;
        }

        auto runtimeExecutablePath = m_project->GetManifestPath();
#ifdef _WIN32
        runtimeExecutablePath.replace_extension(".exe");
#else
        runtimeExecutablePath.replace_extension();
#endif
        return std::filesystem::exists(runtimeExecutablePath);
    }

    bool EditorShell::EnsureProjectScriptBuildScaffold(std::string *errorMessage)
    {
        if (!m_project)
        {
            if (errorMessage)
            {
                *errorMessage = "No project loaded.";
            }
            return false;
        }

        if (IsRuntimeExportProject())
        {
            if (errorMessage)
            {
                *errorMessage = "Script authoring is disabled for exported runtime bundles. Open the source project to edit or build scripts.";
            }
            return false;
        }

        const auto scriptCoreProjectPath = FindScriptCoreProjectPath(GetProcessDirectory());
        if (scriptCoreProjectPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not locate PlutoGE.ScriptCore.csproj for script compilation.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(GetProjectScriptSourceDirectory(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create project script source directory.";
            }
            return false;
        }

        std::filesystem::create_directories(GetProjectScriptAssemblyOutputPath().parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create project script output directory.";
            }
            return false;
        }

        const auto scriptProjectPath = GetProjectScriptProjectPath();
        const auto sourcePattern = std::filesystem::relative(GetProjectScriptSourceDirectory(), scriptProjectPath.parent_path(), errorCode).generic_string() + "/**/*.cs";
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create script project source path.";
            }
            return false;
        }

        const auto scriptCoreAssemblyPath = FindScriptCoreAssemblyPath(GetProcessDirectory());
        const auto scriptCoreReferencePath = scriptCoreAssemblyPath.empty() ? scriptCoreProjectPath : scriptCoreAssemblyPath;
        const auto scriptCoreReference = MakeRelativeOrAbsoluteGenericPath(scriptCoreReferencePath,
                                                                           scriptProjectPath.parent_path());
        if (scriptCoreReference.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create script project reference path.";
            }
            return false;
        }

        const auto scriptCoreRuntimeDirectoryPath =
            scriptCoreAssemblyPath.empty() ? scriptCoreProjectPath.parent_path() : scriptCoreAssemblyPath.parent_path();
        const auto scriptCoreDirectory = MakeRelativeOrAbsoluteGenericPath(scriptCoreRuntimeDirectoryPath,
                                                                           scriptProjectPath.parent_path());
        if (scriptCoreDirectory.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create script runtime copy path.";
            }
            return false;
        }

        const auto managedOutputPath = std::filesystem::relative(GetProjectScriptAssemblyOutputPath().parent_path(), scriptProjectPath.parent_path(), errorCode).generic_string();
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create script project output path.";
            }
            return false;
        }

        std::string rootNamespace = SanitizeIdentifier(m_project->GetManifest().name);
        if (rootNamespace.empty())
        {
            rootNamespace = "PlutoGEProject";
        }

        const ScriptProjectLayout layout{
            .rootNamespace = rootNamespace,
            .sourcePattern = sourcePattern,
            .managedOutputPath = managedOutputPath,
            .scriptCoreReference = scriptCoreReference,
            .scriptCoreRuntimeDirectory = scriptCoreDirectory,
            .scriptCoreIsProject = scriptCoreAssemblyPath.empty(),
        };
        const std::string scriptProjectContent = BuildScriptProjectText(layout);

        // This machine's engine location lives beside the project file, so the project file itself can be committed.
        const auto enginePropsPath = GetScriptEnginePropsPath(scriptProjectPath);
        const auto enginePropsContent = BuildScriptEnginePropsText(layout);
        std::ifstream existingEngineProps(enginePropsPath);
        const std::string existingEnginePropsContent((std::istreambuf_iterator<char>(existingEngineProps)), {});
        existingEngineProps.close();
        if (existingEnginePropsContent != enginePropsContent && !WriteTextFile(enginePropsPath, enginePropsContent, errorMessage))
        {
            return false;
        }

        // Preserve the timestamp for unchanged generated inputs; otherwise the
        // source watcher would trigger another build after every build.
        std::ifstream existingScriptProject(scriptProjectPath);
        const std::string existingScriptProjectContent((std::istreambuf_iterator<char>(existingScriptProject)), {});
        if (existingScriptProjectContent != scriptProjectContent && !WriteTextFile(scriptProjectPath, scriptProjectContent, errorMessage))
        {
            return false;
        }

        // A solution lets IDEs opening the project folder load the script project (and, in a source checkout,
        // the engine's ScriptCore sources). It is a convenience, so a failure is reported but does not stop the build.
        std::vector<SolutionProject> solutionProjects{
            {scriptProjectPath.stem().string(), scriptProjectPath.filename().generic_string()},
        };
        if (layout.scriptCoreIsProject)
        {
            solutionProjects.push_back({scriptCoreProjectPath.stem().string(), scriptCoreReference});
        }
        const std::array<std::string, 2> editorManagedProjects{
            scriptProjectPath.filename().string(),
            scriptCoreProjectPath.filename().string(),
        };
        if (std::string solutionError;
            !UpdateScriptSolution(GetScriptSolutionPath(scriptProjectPath), solutionProjects, editorManagedProjects, &solutionError))
        {
            Log(ConsoleSeverity::Warning, "Could not update the script solution: " + solutionError);
        }

        auto &manifest = m_project->GetManifest();
        // Always canonicalize this value. In particular, passing a project://
        // reference through std::filesystem::path on POSIX collapses it to
        // project:/ and turns it into an invalid relative filesystem path.
        manifest.scriptAssembly = m_project->MakeAssetReference(GetProjectScriptAssemblyOutputPath());

        return true;
    }

    bool EditorShell::SaveProjectManifest(std::string *errorMessage)
    {
        if (!m_project)
        {
            if (errorMessage)
            {
                *errorMessage = "No project loaded.";
            }
            return false;
        }

        m_project->RefreshAssetRegistry();
        return m_project->Save(errorMessage);
    }

    std::string EditorShell::GetEditorSceneReference(const std::filesystem::path &scenePath) const
    {
        // Only saved scenes inside the project are remembered; prefab editing sessions are not scenes to reopen.
        if (!m_project || IsRuntimeExportProject() || scenePath.empty() || IsPrefabEditingPath(scenePath))
            return {};
        std::string reference = m_project->MakeAssetReference(scenePath);
        return assets::Project::IsProjectAssetReference(reference) ? reference : std::string{};
    }

    void EditorShell::RememberSceneEditorCamera()
    {
        if (!m_scene)
            return;
        const std::string reference = GetEditorSceneReference(m_scene->GetFilePath());
        if (reference.empty())
            return;
        auto &cameras = m_project->GetManifest().editorSceneCameras;
        auto it = std::find_if(cameras.begin(), cameras.end(),
                               [&reference](const assets::ProjectEditorSceneCamera &camera) { return camera.scene == reference; });
        if (it == cameras.end())
            it = cameras.insert(cameras.end(), assets::ProjectEditorSceneCamera{.scene = reference});
        it->positionX = m_editorCamera.position.x;
        it->positionY = m_editorCamera.position.y;
        it->positionZ = m_editorCamera.position.z;
        it->yawDegrees = m_editorCamera.yawDegrees;
        it->pitchDegrees = m_editorCamera.pitchDegrees;
    }

    void EditorShell::RestoreSceneEditorCamera(const std::filesystem::path &scenePath)
    {
        const std::string reference = GetEditorSceneReference(scenePath);
        if (reference.empty())
            return;
        auto &manifest = m_project->GetManifest();
        manifest.editorLastScene = reference;
        const auto &cameras = manifest.editorSceneCameras;
        const auto it = std::find_if(cameras.begin(), cameras.end(),
                                     [&reference](const assets::ProjectEditorSceneCamera &camera) { return camera.scene == reference; });
        if (it == cameras.end())
            return;
        m_editorCamera.position = glm::vec3(it->positionX, it->positionY, it->positionZ);
        m_editorCamera.yawDegrees = it->yawDegrees;
        m_editorCamera.pitchDegrees = it->pitchDegrees;
        m_editorCamera.hasPerspectivePosition = false;
        m_editorCamera.flyTarget.reset();
    }

    void EditorShell::PersistEditorState()
    {
        if (!m_project || IsRuntimeExportProject())
            return;
        RememberSceneEditorCamera();
        auto &manifest = m_project->GetManifest();
        if (m_scene)
        {
            // Scenes saved under a new path since they were opened are reopened from that path.
            std::string openScene = GetEditorSceneReference(m_scene->GetFilePath());
            if (!openScene.empty())
                manifest.editorLastScene = std::move(openScene);
        }
        manifest.editorCamera = BuildProjectEditorCameraSettings(m_editorCamera);
        manifest.editorCameraPostProcessPreset = m_editorCamera.GetPostProcessPresetAssetReference();
        manifest.editorCameraPostProcessEffects = manifest.editorCameraPostProcessPreset.empty()
                                                      ? BuildProjectEditorPostProcessEffects(m_editorCamera)
                                                      : std::vector<assets::ProjectPostProcessEffect>{};
        if (!m_project->SaveEditorState())
            Log(ConsoleSeverity::Warning, "Could not write the editor state file.");
    }

    bool EditorShell::CreateScriptAsset(std::string_view requestedName,
                                        std::string *createdClassName,
                                        std::string *errorMessage)
    {
        if (!EnsureProjectScriptBuildScaffold(errorMessage))
        {
            return false;
        }

        const std::string className = SanitizeIdentifier(requestedName);
        if (className.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Enter a valid script name.";
            }
            return false;
        }

        const auto scriptPath = GetProjectScriptSourceDirectory() / (className + ".cs");
        if (std::filesystem::exists(scriptPath))
        {
            if (errorMessage)
            {
                *errorMessage = "A script with that name already exists.";
            }
            return false;
        }

        std::string scriptSource;
        scriptSource += "using PlutoGE.ScriptCore;\n\n";
        scriptSource += "public sealed class " + className + " : ScriptBehaviour\n";
        scriptSource += "{\n";
        scriptSource += "    public override void OnCreate()\n";
        scriptSource += "    {\n";
        scriptSource += "    }\n\n";
        scriptSource += "    public override void OnUpdate(float deltaTime)\n";
        scriptSource += "    {\n";
        scriptSource += "    }\n";
        scriptSource += "}\n";

        if (!WriteTextFile(scriptPath, scriptSource, errorMessage))
        {
            return false;
        }

        if (!SaveProjectManifest(errorMessage))
        {
            return false;
        }

        if (createdClassName)
        {
            *createdClassName = className;
        }

        m_statusMessage = "Created script: " + scriptPath.filename().string();
        return true;
    }

    bool EditorShell::BuildProjectScripts(const std::string &configuration)
    {
        ProjectOperationTiming timing("scripts", [this](std::string message) { Log(ConsoleSeverity::Info, message); });
        if (m_scriptBuildFuture.valid())
        {
            m_statusMessage = "An automatic script build is in progress.";
            return false;
        }
        std::string errorMessage;
        if (!EnsureProjectScriptBuildScaffold(&errorMessage))
        {
            m_statusMessage = errorMessage;
            return false;
        }

        auto &scriptEngine = m_engine.GetScriptEngine();
        const bool wasRuntimeRunning = m_engine.IsRuntimeRunning();
        if (wasRuntimeRunning)
        {
            m_engine.StopRuntime();
        }

        // Release the currently loaded assembly before invoking MSBuild so the
        // output DLL in Assets/Managed is not locked by the editor process.
        scriptEngine.Shutdown();

        auto buildConfig = scripting::ScriptBuildConfig{};
        buildConfig.projectPath = GetProjectScriptProjectPath();
        buildConfig.configuration = configuration;
        buildConfig.framework = "net8.0";
        buildConfig.echoOutputToLog = false;

        timing.Stage("prepare");
        const auto buildResult = scriptEngine.BuildProject(buildConfig);
        timing.Stage("dotnet build");
        m_scriptBuildOutput = buildResult.output;
        ReportScriptBuildDiagnostics(m_scriptBuildOutput, buildResult.succeeded);
        if (!buildResult.succeeded)
        {
            m_statusMessage = "Failed to build scripts (exit code " + std::to_string(buildResult.exitCode) + "). See the Console.";

            std::string restoreErrorMessage;
            if (ReloadProjectScriptAssembly(&restoreErrorMessage) && wasRuntimeRunning)
            {
                m_engine.StartRuntime();
            }

            return false;
        }

        if (!SaveProjectManifest(&errorMessage))
        {
            m_statusMessage = errorMessage.empty() ? "Built scripts but failed to refresh project assets." : errorMessage;
            return false;
        }

        std::string reloadErrorMessage;
        if (!ReloadProjectScriptAssembly(&reloadErrorMessage))
        {
            m_statusMessage = reloadErrorMessage.empty() ? "Built scripts but failed to reload the script assembly." : reloadErrorMessage;
            return false;
        }

        if (wasRuntimeRunning)
        {
            m_engine.StartRuntime();
        }

        m_statusMessage = "Built and reloaded scripts: " + GetProjectScriptAssemblyOutputPath().filename().string();
        return true;
    }

    bool EditorShell::ReloadProjectScriptAssembly(std::string *errorMessage)
    {
        auto &scriptEngine = m_engine.GetScriptEngine();
        const bool wasRuntimeRunning = m_engine.IsRuntimeRunning();
        if (wasRuntimeRunning)
        {
            m_engine.StopRuntime();
        }

        scriptEngine.Shutdown();
        scriptEngine.Initialize();

        const auto assemblyPath = ResolveProjectScriptAssemblyPath();
        if (!m_project || assemblyPath.empty())
        {
            const auto scriptCoreAssemblyPath = FindScriptCoreAssemblyPath(GetProcessDirectory());
            if (!scriptCoreAssemblyPath.empty())
            {
                (void)scriptEngine.LoadAssembly(scriptCoreAssemblyPath);
            }

            if (wasRuntimeRunning)
            {
                m_engine.StartRuntime();
            }

            return true;
        }

        if (!std::filesystem::exists(assemblyPath))
        {
            const auto scriptCoreAssemblyPath = FindScriptCoreAssemblyPath(GetProcessDirectory());
            if (!scriptCoreAssemblyPath.empty() && scriptEngine.LoadAssembly(scriptCoreAssemblyPath))
            {
                if (errorMessage)
                {
                    errorMessage->clear();
                }

                if (wasRuntimeRunning)
                {
                    m_engine.StartRuntime();
                }

                return true;
            }

            if (errorMessage)
            {
                *errorMessage = "Project script assembly was not found: " + assemblyPath.string();
            }
            return false;
        }

        if (!scriptEngine.LoadAssembly(assemblyPath))
        {
            if (errorMessage)
            {
                const auto &runtimeError = scriptEngine.GetLastError();
                *errorMessage = runtimeError.empty()
                                    ? ("Failed to load project script assembly: " + assemblyPath.string())
                                    : ("Failed to load project script assembly: " + assemblyPath.string() + " (" + runtimeError + ")");
            }
            return false;
        }

        if (wasRuntimeRunning)
        {
            m_engine.StartRuntime();
        }

        return true;
    }

    void EditorShell::MarkSceneDirty()
    {
        MarkSceneDirty(m_sceneEditReach);
    }

    void EditorShell::MarkSceneDirty(SceneEditReach reach)
    {
        m_sceneHistory.NoteEdit(reach);
        OnSceneEdited();
    }

    void EditorShell::OnSceneEdited()
    {
        ++m_sceneEditRevision;
        if (!m_sceneDirty)
        {
            m_sceneDirty = true;
            UpdateWindowTitle();
        }
    }

    void EditorShell::OnEntitiesChangedInPlace()
    {
        ++m_sceneEditRevision;
        // Restoring can destroy entities: drop any the selection still names, and let panels see that it may have changed.
        SetSelectedEntities(m_entitySelection.Ids());
    }

    bool EditorShell::IsHistorySuspended() const
    {
        return m_engine.IsRuntimeRunning();
    }

    std::vector<scene::EntityID> EditorShell::GetEditableSelection() const
    {
        return m_isEditorCameraSelected ? std::vector<scene::EntityID>{} : m_entitySelection.Ids();
    }

    bool EditorShell::CaptureSceneSnapshot(SceneSnapshot &snapshot, std::string &error)
    {
        std::string text;
        if (!CaptureSceneState(text, &error, &snapshot.generations)) return false;
        snapshot.text = MakeSceneStateText(std::move(text));
        return true;
    }

    bool EditorShell::RestoreSceneSnapshot(const SceneSnapshot &snapshot, bool &exact, std::string &error)
    {
        return RestoreSceneState(*snapshot.text, &error, false, &exact);
    }

    void EditorShell::RefreshDirtyFromHistory()
    {
        ++m_sceneEditRevision;
        m_sceneDirty = m_scene->GetFilePath().empty() || !m_sceneHistory.IsAtSavedPosition();
        UpdateWindowTitle();
    }

    void EditorShell::MarkProjectDirty()
    {
        if (!m_projectDirty)
        {
            m_projectDirty = true;
            UpdateWindowTitle();
        }
    }

    void EditorShell::MarkSceneClean()
    {
        EndSceneEdit();
        FlushUntrackedSceneEdit();
        // Scenes get built without reporting edits (project templates, kits), and the next edit's before-state must not
        // predate them. Saving just serialized the scene, so this costs next to nothing by comparison.
        SynchronizeHistoryState();
        m_sceneHistory.MarkSaved();
        if (m_sceneDirty)
        {
            m_sceneDirty = false;
            UpdateWindowTitle();
        }
    }

    void EditorShell::MarkProjectClean()
    {
        if (m_projectDirty)
        {
            m_projectDirty = false;
            UpdateWindowTitle();
        }
    }

    bool EditorShell::CaptureSceneState(std::string &state, std::string *errorMessage, SceneGenerationRetention *retained) const
    {
        core::CpuScope scope("Scene State Capture", core::CpuCategory::UI);
        if (!m_scene)
        {
            if (errorMessage)
            {
                *errorMessage = "No scene is loaded.";
            }
            return false;
        }

        if (!scene::SceneSerializer::SaveToString(*m_scene, state, errorMessage)) return false;
        if (retained) *retained = CaptureSceneGenerationRetention(*m_scene);
        return true;
    }

    bool EditorShell::RestoreSceneState(const std::string &state, std::string *errorMessage, bool markDirty, bool *exact)
    {
        core::CpuScope scope("Scene State Restore", core::CpuCategory::UI);
        std::string snapshotError;
        auto restoredScene = LoadSceneSnapshot(state, snapshotError);
        if (errorMessage) *errorMessage = snapshotError;
        if (!restoredScene)
        {
            return false;
        }

        const std::string previousPath = m_scene ? m_scene->GetFilePath() : std::string{};
        restoredScene->SetFilePath(previousPath);
        PreparedModelInstanceRefresh refreshed;
        if (m_project && m_project->GetManifest().assetPipelineVersion >= 5 && !restoredScene->GetStaticModelInstances().empty())
        {
            if (!PrepareModelInstanceRefresh(*restoredScene, *m_project, m_engine.GetAssetManager(), refreshed, errorMessage)) return false;
            if (refreshed.scene) restoredScene = std::move(refreshed.scene);
        }
        const auto selectedIds = m_entitySelection.Ids();
        // A refresh rewrites what the snapshot recorded, so history has to read that scene for itself.
        if (exact) *exact = refreshed.scene == nullptr;
        SetScene(std::move(restoredScene), false, exact ? SceneHistorySync::Deferred : SceneHistorySync::Resynchronize);
        if (refreshed.publicationLock)
        {
            m_modelInstancesNeedRefresh = false;
            RecordModelInstanceRefresh(refreshed);
        }
        SetSelectedEntities(selectedIds);
        if (markDirty)
        {
            MarkSceneDirty();
        }
        return true;
    }

    bool EditorShell::StartEditorRuntime(ViewportPanel &gameViewport)
    {
        if (IsModelImportRunning())
        {
            // Drain the read-only watcher before runtime captures generation leases.
            // Keep the user's Play request until validation/import publication finishes.
            m_importWatchStop.request_stop();
            m_pendingRuntimeStart = true;
            m_statusMessage = "Play queued until asset processing finishes.";
            return false;
        }
        if (m_engine.IsRuntimeRunning())
        {
            return true;
        }

        // Play would get an Auto Bake's results, and lose them on Stop: it bakes again afterwards instead.
        if (m_activeBakeTask && m_autoBake.running && !m_autoBake.superseded)
        {
            m_autoBake.superseded = true;
            m_activeBakeTask->Cancel();
        }

        std::string errorMessage;
        EndSceneEdit();
        FlushUntrackedSceneEdit();
        if (!CaptureSceneSnapshot(m_runtimeSceneSnapshot, errorMessage))
        {
            m_statusMessage = errorMessage.empty() ? "Failed to snapshot scene before Play." : errorMessage;
            Log(ConsoleSeverity::Error, m_statusMessage);
            return false;
        }

        m_playModeBaseline = PlayModeChanges::Capture(*m_scene);
        m_playModeChanges.clear();
        m_runtimeSceneReplaced = false;
        m_sceneHistory.Suspend();
        m_runtimeSceneWasDirty = m_sceneDirty;
        m_runtimeSceneSnapshotPath = m_scene ? m_scene->GetFilePath() : std::string{};
        m_engine.GetWindow().SetCursorLockOverride(false);
        EditorLoadingPresenter presenter(m_engine, m_panelManager, gameViewport.GetPresentationRegion(),
            m_engine.GetLoadingScreens().Resolve({}, m_project ? m_project->GetManifest().loadingScreen : std::string{}));
        if (!m_engine.GetSceneLoading().Activate([this] { m_engine.StartRuntime(); },
            [&presenter](const core::SceneLoadStatus &status) { presenter.Present(status); },
            [&presenter](const core::SceneLoadStatus &status) { return presenter.IsReadyToFinish(status); }))
        {
            StopEditorRuntime(false);
            m_statusMessage = "Runtime start failed: " + m_engine.GetSceneLoading().Status().error;
            return false;
        }
        m_statusMessage = "Runtime started.";
        m_scriptErrorPauseRequested = false;
        // Input reaches the game only through a focused Game view; focus it so keys work without a click first.
        if (EditorSettings::Get().GetBool(kFocusGameViewOnPlayKey, true))
            gameViewport.Focus();
        return true;
    }

    bool EditorShell::StopEditorRuntime(bool reviewChanges)
    {
        if (!m_engine.IsRuntimeRunning())
        {
            return true;
        }

        SetRuntimePaused(false);
        // Capture before OnDestroy and physics teardown can change the values.
        m_playModeChanges.clear();
        if (reviewChanges && !m_runtimeSceneReplaced && m_scene)
            m_playModeChanges = PlayModeChanges::Compare(m_playModeBaseline, PlayModeChanges::Capture(*m_scene));
        CancelSceneEdit();
        m_engine.StopRuntime();
        render::RmlUiRuntime::Get().ResetRuntimeState();
        auto &window = m_engine.GetWindow();
        window.SetCursorLockOverride(false);
        window.SetScriptInputEnabled(false);
        window.SetCursorLocked(false);

        if (m_runtimeSceneSnapshot.text)
        {
            std::string errorMessage;
            bool exact = false;
            if (!RestoreSceneState(*m_runtimeSceneSnapshot.text, &errorMessage, false, &exact))
            {
                m_statusMessage = errorMessage.empty() ? "Runtime stopped, but failed to restore pre-Play scene state." : errorMessage;
                Log(ConsoleSeverity::Error, m_statusMessage);
                return false;
            }

            if (exact) m_sceneHistory.AdoptObservedSnapshot(std::move(m_runtimeSceneSnapshot));
            else m_sceneHistory.Resynchronize();
            m_runtimeSceneSnapshot = {};
            if (m_scene)
            {
                m_scene->SetFilePath(m_runtimeSceneSnapshotPath);
            }
        }

        m_runtimeSceneSnapshotPath.clear();

        m_sceneHistory.Resume();
        m_playModeBaseline.clear();
        m_openPlayModeChanges = reviewChanges && !m_runtimeSceneReplaced;
        m_playModeChangesError.clear();

        m_sceneDirty = m_runtimeSceneWasDirty;
        UpdateWindowTitle();
        m_statusMessage = "Runtime stopped. Restored pre-Play scene state.";
        return true;
    }

    PlayState EditorShell::GetPlayState() const
    {
        if (!m_engine.IsRuntimeRunning())
            return PlayState::Editing;
        return m_runtimePaused ? PlayState::Paused : PlayState::Playing;
    }

    void EditorShell::SetRuntimePaused(bool paused)
    {
        paused = paused && m_engine.IsRuntimeRunning();
        if (paused == m_runtimePaused)
            return;
        m_runtimePaused = paused;
        // A paused scene stops feeding the mixer; silence what is already playing.
        auto &audio = m_engine.GetAudioSystem();
        if (paused)
        {
            m_pausedOutputVolume = audio.GetOutputVolume();
            audio.SetOutputVolume(0.0f);
        }
        else
        {
            audio.SetOutputVolume(m_pausedOutputVolume);
        }
        m_statusMessage = paused ? "Paused." : "Resumed.";
    }

    void EditorShell::StepRuntime()
    {
        if (m_runtimePaused && m_scene)
            m_scene->StepRuntime();
    }

    void EditorShell::ApplyPlayModeActions(const PlayModeToolbarActions &actions)
    {
        if (actions.play)
            m_pendingRuntimeStart = true;
        if (actions.stop)
        {
            StopEditorRuntime();
            return;
        }
        if (actions.togglePause)
            SetRuntimePaused(!m_runtimePaused);
        if (actions.step)
            StepRuntime();
    }

    void EditorShell::HandleRuntimeSceneLoadRequest(ViewportPanel &gameViewport)
    {
        const auto request = m_engine.ConsumeSceneLoadRequest();
        if (!request)
            return;
        if (!m_project)
        {
            Log(ConsoleSeverity::Error, "Cannot load a scene from script without an open project.");
            return;
        }

        const std::string reference = m_project->FindSceneAssetReference(request->scene);
        const std::string path = reference.empty() ? std::string{} : m_engine.GetAssetManager().ResolveAssetPath(reference);
        EditorLoadingPresenter presenter(m_engine, m_panelManager, gameViewport.GetPresentationRegion(),
            m_engine.GetLoadingScreens().Resolve(request->loadingScreen, m_project->GetManifest().loadingScreen));
        if (!m_engine.GetSceneLoading().Load(path,
            [this](auto loadedScene) { SetScene(std::move(loadedScene)); },
            [&presenter](const core::SceneLoadStatus &status) { presenter.Present(status); },
            [&presenter](const core::SceneLoadStatus &status) { return presenter.IsReadyToFinish(status); }))
        {
            Log(ConsoleSeverity::Error, "Scene transition failed: " + m_engine.GetSceneLoading().Status().error);
            return;
        }
        m_statusMessage = "Runtime loaded scene: " + std::filesystem::path(path).filename().string();
    }

    void EditorShell::ExecuteSceneEdit(std::string label, const std::function<void()> &edit, const SceneEditScope &scope)
    {
        m_sceneHistory.ExecuteEdit(std::move(label), edit, scope);
    }

    void EditorShell::SynchronizeHistoryState()
    {
        m_sceneHistory.Resynchronize();
    }

    void EditorShell::FlushUntrackedSceneEdit()
    {
        m_sceneHistory.Flush();
    }

    void EditorShell::PushSceneEditCommand(std::string label,
                                           std::function<bool()> undo,
                                           std::function<bool()> redo,
                                           std::size_t retainedBytes)
    {
        m_sceneHistory.PushCommand(std::move(label), std::move(undo), std::move(redo), retainedBytes);
    }

    bool EditorShell::BeginSceneEdit(std::string label, SceneEditReach reach)
    {
        return m_sceneHistory.BeginGesture(std::move(label), reach);
    }

    bool EditorShell::EndSceneEdit()
    {
        return m_sceneHistory.EndGesture();
    }

    void EditorShell::CancelSceneEdit()
    {
        m_sceneHistory.CancelGesture();
    }

    bool EditorShell::Undo()
    {
        if (m_engine.IsRuntimeRunning() || IsSceneLockedByBake()) return false;
        std::string label, errorMessage;
        if (!m_sceneHistory.Undo(label, errorMessage))
        {
            // No label means there was nothing to undo.
            if (!label.empty()) Log(ConsoleSeverity::Error, errorMessage.empty() ? "Undo failed." : errorMessage);
            return false;
        }
        RefreshDirtyFromHistory();
        RecheckAutoBakeAfterRestore();
        Log(ConsoleSeverity::Info, "Undo: " + label);
        return true;
    }

    bool EditorShell::Redo()
    {
        if (m_engine.IsRuntimeRunning() || IsSceneLockedByBake()) return false;
        std::string label, errorMessage;
        if (!m_sceneHistory.Redo(label, errorMessage))
        {
            if (!label.empty()) Log(ConsoleSeverity::Error, errorMessage.empty() ? "Redo failed." : errorMessage);
            return false;
        }
        RefreshDirtyFromHistory();
        RecheckAutoBakeAfterRestore();
        Log(ConsoleSeverity::Info, "Redo: " + label);
        return true;
    }

    bool EditorShell::CopySelectedEntity()
    {
        const auto roots = GetSelectedEntities(true);
        if (roots.empty())
            return false;

        auto clipboardScene = std::make_unique<scene::Scene>();
        std::vector<scene::EntityID> copiedRoots;
        for (const auto *source : roots)
            if (auto *copy = scene::Prefab::DuplicateEntity(*clipboardScene, *source, nullptr, true))
                copiedRoots.push_back(copy->GetID());
        if (copiedRoots.empty())
            return false;

        m_entityClipboardRootIds = std::move(copiedRoots);
        m_entityClipboardScene = std::move(clipboardScene);
        m_statusMessage = roots.size() == 1 ? "Copied " + roots.front()->GetName() + "."
                                            : "Copied " + std::to_string(roots.size()) + " entities.";
        return true;
    }

    bool EditorShell::PasteCopiedEntity()
    {
        if (!m_scene || !HasCopiedEntity())
        {
            return false;
        }

        // Pasted entities become siblings of the current selection (or scene roots) and keep their names and
        // transforms, so copy and paste between scenes lands where the originals were.
        scene::Entity *parent = GetSelectedEntity() ? m_selectedEntity->GetParent() : nullptr;
        std::vector<std::uint32_t> created;
        ExecuteSceneEdit(m_entityClipboardRootIds.size() == 1 ? "Paste Entity" : "Paste Entities", [&]()
        {
            for (const auto id : m_entityClipboardRootIds)
                if (const auto *source = m_entityClipboardScene->FindEntityByID(id))
                    if (auto *copy = scene::Prefab::DuplicateEntity(*m_scene, *source, parent, true))
                        created.push_back(copy->GetID());
        }, SceneEditScope::Additive());

        if (created.empty())
            return false;
        SetSelectedEntities(created);
        return true;
    }

    bool EditorShell::DuplicateSelectedEntity()
    {
        const auto roots = GetSelectedEntities(true);
        if (roots.empty()) return false;
        std::vector<std::uint32_t> created;
        ExecuteSceneEdit("Duplicate Selection", [&]()
        {
            for (auto *source : roots)
                if (auto *copy = scene::Prefab::DuplicateEntity(*m_scene, *source, source->GetParent(), true))
                {
                    // "Crate" -> "Crate (1)", numbered past whatever siblings already use.
                    std::vector<std::string> siblingNames;
                    const auto &siblings = source->GetParent() ? source->GetParent()->GetChildren() : m_scene->GetRootEntities();
                    for (const auto *sibling : siblings)
                        if (sibling && sibling != copy)
                            siblingNames.push_back(sibling->GetName());
                    copy->SetName(NextDuplicateName(source->GetName(), siblingNames));
                    created.push_back(copy->GetID());
                }
        }, SceneEditScope::Additive());
        SetSelectedEntities(created);
        return !created.empty();
    }

    bool EditorShell::DeleteSelectedEntity()
    {
        const auto roots = GetSelectedEntities(true);
        if (roots.empty()) return false;
        std::vector<scene::EntityID> rootIds;
        rootIds.reserve(roots.size());
        for (const auto *entity : roots) rootIds.push_back(entity->GetID());
        ExecuteSceneEdit("Delete Selection", [&]()
        {
            for (auto *entity : roots) m_scene->RemoveEntity(entity);
        }, SceneEditScope::Subtrees(std::move(rootIds)));
        SetSelectedEntity(nullptr);
        return true;
    }

    void EditorShell::UpdateOutdatedPrefabInstances()
    {
        if (!m_scene || m_engine.IsRuntimeRunning())
            return;
        const auto outdated = scene::Prefab::FindOutdatedInstances(*m_scene);
        if (outdated.empty())
            return;
        scene::Prefab::InstanceSyncResult result;
        // One undoable edit, so Ctrl+Z restores the instances as they were saved.
        ExecuteSceneEdit("Update Prefab Instances", [&] { result = scene::Prefab::UpdateOutdatedInstances(*m_scene, outdated); });
        if (result.updated > 0)
        {
            m_statusMessage = "Updated " + std::to_string(result.updated) + (result.updated == 1 ? " prefab instance" : " prefab instances") +
                              " whose prefab changed. Save the scene to keep the update.";
            Log(ConsoleSeverity::Info, m_statusMessage);
        }
        for (const auto &error : result.errors)
            Log(ConsoleSeverity::Warning, "Could not update prefab instance " + error);
    }

    void EditorShell::UpdatePrefabInstancesInAllScenes()
    {
        if (!m_project || m_engine.IsRuntimeRunning())
            return;
        const auto openScenePath = m_scene ? std::filesystem::path(m_scene->GetFilePath()).lexically_normal() : std::filesystem::path{};
        int scenesChanged = 0;
        int instancesUpdated = 0;
        for (const auto &entry : m_project->GetManifest().assetEntries)
        {
            if (entry.type != assets::ProjectAssetType::Scene)
                continue;
            const auto path = m_project->ResolveAssetReference(entry.reference).lexically_normal();
            if (!openScenePath.empty() && path == openScenePath)
            {
                UpdateOutdatedPrefabInstances();
                continue;
            }
            std::string error;
            auto scene = scene::SceneSerializer::Load(path.string(), &error);
            if (!scene)
            {
                Log(ConsoleSeverity::Warning, "Skipped " + entry.reference + ": " + error);
                continue;
            }
            const auto result = scene::Prefab::SyncInstances(*scene);
            for (const auto &instanceError : result.errors)
                Log(ConsoleSeverity::Warning, "Could not update prefab instance in " + entry.reference + ": " + instanceError);
            if (result.updated == 0 && result.adopted == 0)
                continue;
            if (!scene::SceneSerializer::Save(*scene, path.string(), &error))
            {
                Log(ConsoleSeverity::Error, "Could not save " + entry.reference + ": " + error);
                continue;
            }
            ++scenesChanged;
            instancesUpdated += result.updated;
        }
        m_statusMessage = "Prefab instances: updated " + std::to_string(instancesUpdated) + " in " + std::to_string(scenesChanged) +
                          " saved scene" + (scenesChanged == 1 ? "" : "s") + ".";
        Log(ConsoleSeverity::Info, m_statusMessage);
    }

    bool EditorShell::IsSceneShortcutContext() const
    {
        const auto *context = ImGui::GetCurrentContext();
        if (!context || !context->NavWindow)
            return true;
        if (m_sceneHierarchyPanel && m_sceneHierarchyPanel->HasKeyboardFocus())
            return true;
        return m_editorViewportPanel && (m_editorViewportPanel->HasKeyboardFocus() || m_editorViewportPanel->IsViewportHovered());
    }

    void EditorShell::OpenRmlDocument(std::string reference)
    {
        if (m_rmlDocumentEditor) m_rmlDocumentEditor->RequestOpen(reference);
    }

    void EditorShell::OpenUIThemeEditor(const UIThemeTarget &target, const std::string &style)
    {
        if (m_uiThemeEditor) m_uiThemeEditor->Open(target, style);
    }

    bool EditorShell::ConfirmContinueWithUnsavedChanges()
    {
        const auto documents = CollectEditorDocuments();
        std::string error;
        const bool proceed = ResolveUnsavedDocuments(documents, [&](std::span<const std::string> names)
        {
            std::string dialogError;
            const auto choice = AskToSaveChanges(names, &dialogError);
            if (!dialogError.empty())
                error = dialogError;
            return choice;
        }, error);
        if (!error.empty())
        {
            m_statusMessage = error;
            Log(ConsoleSeverity::Warning, error);
        }
        return proceed;
    }

    std::vector<IEditorDocument *> EditorShell::CollectEditorDocuments()
    {
        std::vector<IEditorDocument *> documents{&m_sceneDocument};
        for (auto *panel : m_panelManager.GetPanels())
            if (auto *document = dynamic_cast<IEditorDocument *>(panel))
                documents.push_back(document);
        return documents;
    }

    bool EditorShell::SaveFocusedDocument()
    {
        for (auto *panel : m_panelManager.GetPanels())
        {
            auto *document = dynamic_cast<IEditorDocument *>(panel);
            if (!document || !panel->HasKeyboardFocus() || !document->HasUnsavedChanges())
                continue;
            std::string error;
            if (document->SaveDocument(error))
                m_statusMessage = "Saved " + document->GetDocumentName() + ".";
            else
            {
                m_statusMessage = "Could not save " + document->GetDocumentName() + (error.empty() ? "." : ": " + error);
                Log(ConsoleSeverity::Error, m_statusMessage);
            }
            return true;
        }
        return false;
    }

    std::string EditorShell::SceneDocument::GetDocumentName() const
    {
        if (!m_shell.m_sceneDirty)
            return "Project settings";
        const auto *scene = m_shell.m_scene.get();
        const auto path = scene ? std::filesystem::path(scene->GetFilePath()) : std::filesystem::path{};
        return path.empty() ? std::string("Untitled scene") : "Scene " + path.filename().string();
    }

    bool EditorShell::SceneDocument::HasUnsavedChanges() const
    {
        return m_shell.m_project && (m_shell.m_sceneDirty || m_shell.m_projectDirty);
    }

    bool EditorShell::SceneDocument::SaveDocument(std::string &error)
    {
        if (m_shell.SaveProjectToDisk())
            return true;
        error = m_shell.m_statusMessage;
        return false;
    }

    void EditorShell::SceneDocument::DiscardChanges()
    {
        // The caller is about to replace or close the scene; only the flags need clearing.
        m_shell.MarkSceneClean();
        m_shell.MarkProjectClean();
    }

    void EditorShell::UpdateWindowTitle()
    {
        std::string windowTitle = "PlutoGE Editor";
        if (m_project && !m_project->GetManifest().name.empty())
        {
            windowTitle += " - ";
            windowTitle += m_project->GetManifest().name;
        }
        const bool modified = m_sceneDirty || m_projectDirty;
        if (modified)
        {
            windowTitle += " *";
        }

        m_engine.GetWindow().SetTitle(windowTitle);
        m_panelManager.GetTitleBar().SetDocumentTitle(m_project ? m_project->GetManifest().name : std::string{}, modified);
    }

    void EditorShell::ResetSelection()
    {
        m_entitySelection.Clear();
        m_selectedEntity = nullptr;
        m_isEditorCameraSelected = false;
    }

    void EditorShell::SetSelectedEntity(scene::Entity *entity)
    {
        SetSelectedEntities(entity ? std::vector<std::uint32_t>{entity->GetID()} : std::vector<std::uint32_t>{});
    }

    void EditorShell::SetSelectedEntities(const std::vector<std::uint32_t> &ids)
    {
        m_entitySelection.Set(ids);
        m_isEditorCameraSelected = false;
        (void)GetSelectedEntity();
    }

    void EditorShell::ClickEntity(scene::Entity *entity, bool control, bool shift,
                                  const std::vector<std::uint32_t> &visible)
    {
        m_entitySelection.Click(entity ? entity->GetID() : 0, control, shift, visible);
        m_isEditorCameraSelected = false;
        (void)GetSelectedEntity();
    }

    bool EditorShell::HandleFoliageToolKeys()
    {
        auto *entity = GetSelectedEntity();
        auto *foliage = entity ? entity->GetComponent<scene::FoliageComponent>() : nullptr;
        if (!foliage || !m_foliageTool.IsActiveFor(entity->GetID()) || ImGui::GetIO().WantTextInput) return false;

        if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            // One step at a time: the selection first, then the tool.
            if (!m_foliageTool.selection.Empty()) m_foliageTool.selection.Clear();
            else m_foliageTool.SetMode(FoliageToolMode::Off, entity->GetID());
            return true;
        }
        const bool deletePressed = ImGui::IsKeyPressed(ImGuiKey_Delete);
        if (deletePressed)
        {
            // Never falls through to deleting the entity while the tool is on.
            DeleteSelectedFoliageInstances(*this, m_foliageTool, *entity, *foliage);
            return true;
        }
        return false;
    }

    bool EditorShell::RevealAsset(const std::string &reference)
    {
        if (!m_contentBrowser) return false;
        m_contentBrowser->RevealAsset(reference);
        return true;
    }

    std::uint64_t EditorShell::GetAssetThumbnail(const std::string &reference)
    {
        return m_contentBrowser ? m_contentBrowser->GetAssetThumbnail(reference) : 0;
    }

    glm::vec3 EditorShell::GetEditorCameraForward() const
    {
        const auto &camera = m_editorCamera;
        glm::mat4 rotation = glm::rotate(glm::mat4(1.0f), glm::radians(camera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
        rotation = glm::rotate(rotation, glm::radians(camera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
        return glm::normalize(-glm::vec3(rotation[2]));
    }

    glm::vec3 EditorShell::GetSpawnPointInView() const
    {
        constexpr float kMaxSurfaceDistance = 50.0f;
        constexpr float kFallbackDistance = 8.0f;
        const glm::vec3 origin = m_editorCamera.position;
        const glm::vec3 forward = GetEditorCameraForward();
        scene::PhysicsRaycastHit hit;
        if (m_scene && m_scene->Raycast(origin, forward, kMaxSurfaceDistance, hit))
            return hit.point;
        return origin + forward * kFallbackDistance;
    }

    void EditorShell::FrameWorldSphere(const glm::vec3 &center, float radius)
    {
        auto &camera = m_editorCamera;
        camera.flyTarget = center - GetEditorCameraForward() * (std::max)(radius * 2.5f, 2.0f);
        camera.focusPoint = center;
    }

    void EditorShell::FrameSelectedEntity()
    {
        auto *selectedEntity = GetSelectedEntity();
        if (!selectedEntity)
        {
            return;
        }

        if (auto *foliage = selectedEntity->GetComponent<scene::FoliageComponent>();
            foliage && m_foliageTool.IsActiveFor(selectedEntity->GetID()))
        {
            const auto locations = m_foliageTool.selection.Resolve(*foliage);
            if (!locations.empty())
            {
                glm::vec3 low((std::numeric_limits<float>::max)());
                glm::vec3 high(-(std::numeric_limits<float>::max)());
                for (const auto &location : locations)
                    if (const auto bounds = foliage->GetInstanceBounds(location))
                    {
                        low = (glm::min)(low, bounds->worldCenter - glm::vec3(bounds->worldRadius));
                        high = (glm::max)(high, bounds->worldCenter + glm::vec3(bounds->worldRadius));
                    }
                FrameWorldSphere((low + high) * 0.5f, (std::max)(glm::length(high - low) * 0.5f, 0.5f));
                return;
            }
        }

        // Frame everything selected, including the meshes under each selected entity (an imported model's root
        // has none of its own). Entities without meshes count as a small sphere around their position.
        glm::vec3 low((std::numeric_limits<float>::max)());
        glm::vec3 high(-(std::numeric_limits<float>::max)());
        bool foundMesh = false;
        const auto include = [&](const glm::vec3 &center, float radius)
        {
            low = (glm::min)(low, center - glm::vec3(radius));
            high = (glm::max)(high, center + glm::vec3(radius));
        };
        const std::function<void(const scene::Entity &)> visit = [&](const scene::Entity &entity)
        {
            if (const auto *meshComponent = entity.GetComponent<scene::MeshComponent>())
            {
                if (const auto *mesh = meshComponent->GetMesh())
                {
                    const glm::mat4 world = entity.GetWorldTransform();
                    const glm::vec3 scale = entity.GetWorldScale();
                    const float maxScale = (std::max)(std::abs(scale.x), (std::max)(std::abs(scale.y), std::abs(scale.z)));
                    include(glm::vec3(world * glm::vec4(mesh->GetBounds().center, 1.0f)), mesh->GetBounds().radius * maxScale);
                    foundMesh = true;
                }
            }
            for (const auto *child : entity.GetChildren())
                if (child)
                    visit(*child);
        };
        const auto selection = GetSelectedEntities(true);
        for (const auto *entity : selection)
            if (entity)
                visit(*entity);
        if (!foundMesh)
            for (const auto *entity : selection)
                if (entity)
                    include(entity->GetWorldPosition(), 2.5f);
        if (low.x > high.x)
            return;
        FrameWorldSphere((low + high) * 0.5f, (std::max)(glm::length(high - low) * 0.5f, 0.5f));
    }

    scene::Entity *EditorShell::GetSelectedEntity()
    {
        m_entitySelection.Prune([&](std::uint32_t id) { return m_scene && m_scene->FindEntityByID(id); });
        const auto &ids = m_entitySelection.Ids();
        m_selectedEntity = ids.empty() ? nullptr : m_scene->FindEntityByID(ids.back());
        return m_selectedEntity;
    }

    std::vector<scene::Entity *> EditorShell::GetSelectedEntities(bool rootsOnly)
    {
        (void)GetSelectedEntity();
        std::vector<scene::Entity *> entities;
        for (auto id : m_entitySelection.Ids()) entities.push_back(m_scene->FindEntityByID(id));
        return rootsOnly ? SelectionRoots(entities) : entities;
    }

    void EditorShell::SetScene(std::unique_ptr<scene::Scene> scene, bool updatePrefabs, SceneHistorySync historySync)
    {
        m_timelinePreview.Stop();
        CancelSceneEdit();
        if (updatePrefabs)
        {
            m_recoveredSceneNeedsSaveAs = false;
            ++m_sceneIdentityRevision;
        }
        if (m_engine.IsRuntimeRunning())
            m_runtimeSceneReplaced = true;
        if (m_activeBakeTask)
        {
            m_activeBakeTask->Cancel();
            m_activeBakeTask.reset();
        }

        if (!scene)
        {
            scene = CreateEmptyScene();
        }

        m_pendingIblCaptureEntities.clear();
        m_generateAmbientReflections = false;
        m_saveAfterAmbientCaptures = false;
        m_pendingLightingBake.reset();
        m_lastLightingBake.reset();

        // Keep the previous scene alive until Engine::SetScene has stopped its
        // runtime and switched the non-owning scene pointer.
        auto previousScene = std::move(m_scene);
        ++m_sceneRevision;
        m_entityLocks.Clear();
        m_requestedModelInstanceUnpack = 0;
        m_modelInstanceUnpackErrorRoot = 0;
        m_modelInstanceUnpackError.clear();
        m_modelInstancesNeedRefresh = true;
        m_modelInstanceConflicts.clear();
        m_modelInstanceMessages.clear();
        m_modelInstanceSourceDiagnostics.clear();
        m_modelInstanceRefreshError.clear();
        m_scene = std::move(scene);
        // In-place replacements (play restore, model refresh) keep the previous preview state.
        m_scene->SetPreviewLightingEnabled(IsPrefabEditingPath(m_scene->GetFilePath()) ||
                                           (!updatePrefabs && previousScene && previousScene->IsPreviewLightingEnabled()));
        std::string prefabErrorMessage;
        const int updatedPrefabCount = updatePrefabs ? scene::Prefab::UpdateInstances(*m_scene, {}, &prefabErrorMessage) : 0;
        if (updatedPrefabCount > 0)
        {
            Log(ConsoleSeverity::Info, "Updated " + std::to_string(updatedPrefabCount) + " prefab instance(s).");
        }
        m_engine.SetScene(m_scene.get());
        ResetSelection();
        if (historySync == SceneHistorySync::Resynchronize) SynchronizeHistoryState();
    }

    std::filesystem::path EditorShell::GetDefaultProjectScenePath() const
    {
        if (!m_project)
        {
            return {};
        }

        if (m_scene && !m_scene->GetFilePath().empty())
        {
            const auto currentScenePath = std::filesystem::path(m_scene->GetFilePath()).lexically_normal();
            if (m_project->IsInAssetDirectory(currentScenePath))
            {
                return currentScenePath;
            }
        }

        return (m_project->GetAssetDirectoryPath() / std::filesystem::path(kDefaultProjectSceneRelativePath)).lexically_normal();
    }

    std::filesystem::path EditorShell::GetDefaultExportExecutablePath() const
    {
        if (!m_project)
        {
            return {};
        }

        if (const auto &remembered = m_project->GetManifest().buildOutput; !remembered.empty())
        {
            std::filesystem::path path(remembered);
            return (path.is_relative() ? m_project->GetRootDirectory() / path : path).lexically_normal();
        }
        std::string projectName = m_project->GetManifest().name.empty() ? "PlutoGEProject" : m_project->GetManifest().name;
        std::filesystem::path executablePath = m_project->GetRootDirectory() / "Build" / projectName;
#ifdef _WIN32
        executablePath.replace_extension(".exe");
#endif
        return executablePath.lexically_normal();
    }

    bool EditorShell::SaveSceneToPath(const std::filesystem::path &scenePath)
    {
        if (m_engine.IsRuntimeRunning())
        {
            m_statusMessage = "Stop Play before saving the scene. Use Keep Play Mode Changes to retain selected edits.";
            Log(ConsoleSeverity::Warning, m_statusMessage);
            return false;
        }
        if (!m_scene)
        {
            m_statusMessage = "No scene to save.";
            return false;
        }

        const auto normalizedScenePath = std::filesystem::absolute(scenePath).lexically_normal();
        std::error_code errorCode;
        std::filesystem::create_directories(normalizedScenePath.parent_path(), errorCode);
        if (errorCode)
        {
            m_statusMessage = "Failed to create scene directory: " + normalizedScenePath.parent_path().string();
            return false;
        }

        // An Auto Bake's atlas and probes go into files first: the scene only names saved ones.
        SaveAutoBakedLighting();
        std::string errorMessage;
        if (!scene::SceneSerializer::Save(*m_scene, normalizedScenePath.string(), &errorMessage))
        {
            m_statusMessage = errorMessage.empty() ? "Failed to save scene" : errorMessage;
            return false;
        }

        m_scene->SetFilePath(normalizedScenePath.string());
        m_recoveredSceneNeedsSaveAs = false;
        m_statusMessage = "Saved scene: " + normalizedScenePath.filename().string();
        MarkSceneClean();
        Log(ConsoleSeverity::Info, m_statusMessage);
        return true;
    }

    bool EditorShell::SaveActiveSceneIntoProject()
    {
        if (!m_project)
        {
            return true;
        }

        if (!m_scene)
        {
            SetScene(CreateEmptyScene());
        }

        auto projectScenePath = GetDefaultProjectScenePath();
        if (m_recoveredSceneNeedsSaveAs)
        {
            const auto chosen = BrowseSavePath(kSceneFileFilter,
                (m_project->GetAssetDirectoryPath() / "Recovered.plutoscene").string(), "plutoscene");
            if (chosen.empty()) return false;
            projectScenePath = chosen;
        }
        if (projectScenePath.empty())
        {
            m_statusMessage = "Project scene path could not be determined.";
            return false;
        }

        if (!SaveSceneToPath(projectScenePath))
        {
            return false;
        }

        return true;
    }

    bool EditorShell::OpenSceneFromPath(const std::filesystem::path &scenePath)
    {
        if (!ConfirmContinueWithUnsavedChanges())
        {
            return false;
        }

        // Refresh before deserialization so saved scene-specific overrides still
        // take precedence over the asset's configuration.
        m_engine.GetAssetManager().ReloadMaterialAssets();
        std::string errorMessage;
        auto loadedScene = scene::SceneSerializer::Load(scenePath.string(), &errorMessage);
        if (!loadedScene)
        {
            m_statusMessage = errorMessage.empty() ? "Failed to open scene." : errorMessage;
            Log(ConsoleSeverity::Error, m_statusMessage);
            return false;
        }

        // Opening a prefab from another prefab keeps the original scene as the way back.
        std::filesystem::path returnScenePath;
        if (IsPrefabEditingPath(scenePath))
            returnScenePath = IsEditingPrefab() || !m_scene ? m_prefabReturnScenePath
                                                            : std::filesystem::path(m_scene->GetFilePath());

        // Instances saved before prefab fingerprints adopt the current prefab as their baseline. This is part of
        // the loaded state, so the scene still opens clean.
        if (!IsPrefabEditingPath(scenePath))
            scene::Prefab::AdoptFingerprints(*loadedScene);

        RememberSceneEditorCamera();
        SetScene(std::move(loadedScene));
        RestoreSceneEditorCamera(scenePath);
        PersistEditorState();
        m_prefabReturnScenePath = std::move(returnScenePath);
        m_sceneHistory.Clear();
        MarkSceneClean();
        m_statusMessage = "Opened scene: " + scenePath.filename().string();
        Log(ConsoleSeverity::Info, m_statusMessage);
        if (!errorMessage.empty())
        {
            m_statusMessage = errorMessage;
            Log(ConsoleSeverity::Warning, errorMessage);
        }
        if (!IsPrefabEditingPath(scenePath))
        {
            UpdateOutdatedPrefabInstances();
            MoveLegacyCameraFogToScene(*this);
        }
        return true;
    }

    bool EditorShell::IsEditingPrefab() const
    {
        return m_scene && IsPrefabEditingPath(m_scene->GetFilePath());
    }

    bool EditorShell::ReturnFromPrefab()
    {
        if (!IsEditingPrefab() || m_prefabReturnScenePath.empty())
            return false;
        if (m_engine.IsRuntimeRunning())
        {
            m_statusMessage = "Stop Play before leaving the prefab.";
            Log(ConsoleSeverity::Warning, m_statusMessage);
            return false;
        }
        // Copy: a successful open clears the member.
        const auto returnScenePath = m_prefabReturnScenePath;
        return OpenSceneFromPath(returnScenePath);
    }

    void EditorShell::OpenMaterialAsset(std::string materialAssetReference)
    {
        if (materialAssetReference.empty())
        {
            return;
        }

        m_activeMaterialAssetReference = std::move(materialAssetReference);
        m_openMaterialEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened material: " + m_activeMaterialAssetReference);
    }

    bool EditorShell::OpenScriptSource(const std::filesystem::path &sourcePath)
    {
        std::error_code errorCode;
        if (sourcePath.empty() || !std::filesystem::is_regular_file(sourcePath, errorCode))
        {
            m_statusMessage = "Script file not found: " + sourcePath.string();
            Log(ConsoleSeverity::Error, m_statusMessage);
            return false;
        }

#ifdef _WIN32
        // Prefer the user's .cs association (Visual Studio, Rider, VS Code);
        // fall back to Notepad when nothing is registered for the extension.
        bool opened = reinterpret_cast<std::intptr_t>(ShellExecuteW(nullptr, L"open", sourcePath.c_str(), nullptr,
                                                                    sourcePath.parent_path().c_str(), SW_SHOWNORMAL)) > 32;
        if (!opened)
        {
            const std::wstring quotedPath = L"\"" + sourcePath.wstring() + L"\"";
            opened = reinterpret_cast<std::intptr_t>(ShellExecuteW(nullptr, L"open", L"notepad.exe", quotedPath.c_str(),
                                                                   nullptr, SW_SHOWNORMAL)) > 32;
        }
#else
        std::string launchError;
        const bool opened = LaunchExecutable("/usr/bin/xdg-open", &launchError, sourcePath.string());
#endif
        m_statusMessage = (opened ? "Opened script: " : "Could not open script: ") + sourcePath.string();
        Log(opened ? ConsoleSeverity::Info : ConsoleSeverity::Error, m_statusMessage);
        return opened;
    }

    void EditorShell::OpenMeshAsset(std::string meshAssetReference)
    {
        if (meshAssetReference.empty())
        {
            return;
        }

        m_activeMeshAssetReference = std::move(meshAssetReference);
        m_openMeshEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened mesh: " + m_activeMeshAssetReference);
    }

    void EditorShell::OpenShaderGraphAsset(std::string shaderGraphAssetReference)
    {
        if (shaderGraphAssetReference.empty())
        {
            return;
        }

        m_activeShaderGraphAssetReference = std::move(shaderGraphAssetReference);
        m_openShaderGraphEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened shader graph: " + m_activeShaderGraphAssetReference);
    }

    void EditorShell::OpenAnimationGraphAsset(std::string animationGraphAssetReference)
    {
        if (animationGraphAssetReference.empty())
        {
            return;
        }

        m_activeAnimationGraphAssetReference = std::move(animationGraphAssetReference);
        m_openAnimationGraphEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened animation graph: " + m_activeAnimationGraphAssetReference);
    }

    void EditorShell::OpenAnimationClipAsset(std::string animationClipAssetReference)
    {
        if (animationClipAssetReference.empty())
            return;
        m_activeAnimationClipAssetReference = std::move(animationClipAssetReference);
        m_openAnimationClipEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened animation clip: " + m_activeAnimationClipAssetReference);
    }

    void EditorShell::OpenParticleSystemAsset(std::string particleSystemAssetReference)
    {
        if (particleSystemAssetReference.empty())
        {
            return;
        }

        m_activeParticleSystemAssetReference = std::move(particleSystemAssetReference);
        m_openParticleSystemEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened particle system: " + m_activeParticleSystemAssetReference);
    }

    void EditorShell::OpenInputMappingAsset(std::string reference)
    {
        if (reference.empty())
            return;
        m_activeInputMappingAssetReference = std::move(reference);
        m_openInputMappingEditorRequested = true;
        Log(ConsoleSeverity::Info, "Opened input mapping: " + m_activeInputMappingAssetReference);
    }

    void EditorShell::RefreshPostProcessPresets()
    {
        m_editorCamera.RefreshPostProcessPreset();
        if (m_scene)
            scene::RefreshCameraPostProcessPresets(*m_scene);
    }

    void EditorShell::OpenTerrainEditor()
    {
        if (m_terrainEditor) m_terrainEditor->Focus();
    }

    void EditorShell::OpenFoliageTypeAsset(const std::string &reference)
    {
        if (m_foliageEditor) m_foliageEditor->OpenAsset(reference);
    }

    void EditorShell::OpenPostProcessPresetAsset(std::string reference)
    {
        if (reference.empty())
            return;
        m_activePostProcessPresetAssetReference = std::move(reference);
        m_openPostProcessEditorRequested = true;
    }

    bool EditorShell::LoadProjectFromPath(const std::filesystem::path &manifestPath)
    {
        const core::LoadProfile::Phase phase("Project open", true);
        ProjectOperationTiming timing("open", [this](std::string message) { Log(ConsoleSeverity::Info, message); });
        constexpr std::string_view kMissingScriptAssemblyPrefix = "Project script assembly was not found: ";
        std::optional<core::CpuScope> stage(std::in_place, "Project manifest");

        std::string errorMessage;
        auto loadedProject = assets::Project::Load(manifestPath, &errorMessage);
        if (!loadedProject)
        {
            m_statusMessage = errorMessage.empty() ? "Failed to open project." : errorMessage;
            return false;
        }

        timing.Stage("manifest");
        // Finish the editor play session while its original asset context is active.
        if (!StopEditorRuntime())
            return false;

        // Keep the outgoing project's camera and open scene before it is replaced.
        PersistEditorState();
        m_project = std::move(loadedProject);
        m_activeMaterialAssetReference.clear();
        m_activeLoadingScreenAssetReference.clear();
        m_openLoadingScreenEditorRequested = false;
        m_panelManager.OnProjectChanged();
        ClearCachedMaterialPreviews();
        m_sceneHistory.Clear();
        stage.emplace("Project context");
        ApplyProjectContext();
        timing.Stage("asset catalog");
        stage.emplace("Project settings and script assembly");

        const auto &manifest = m_project->GetManifest();
        m_panelManager.SetEditorFontSize(manifest.editorFontSize);
        m_panelManager.SetEditorFont(fonts::FromName(manifest.editorFont));
        ApplyProjectEditorCameraSettings(manifest.editorCamera, m_editorCamera);
        if (manifest.editorCameraPostProcessPreset.empty() ||
            !m_editorCamera.SetPostProcessPresetAssetReference(manifest.editorCameraPostProcessPreset))
        {
            ApplyProjectEditorPostProcessEffects(manifest.editorCameraPostProcessEffects, m_editorCamera);
        }
        static_cast<void>(m_engine.SetVSyncEnabled(manifest.vSyncEnabled));

        std::string scriptErrorMessage;
        bool scriptScaffoldReady = true;
        if (!IsRuntimeExportProject())
        {
            scriptScaffoldReady = EnsureProjectScriptBuildScaffold(&scriptErrorMessage);
        }

        if (scriptScaffoldReady)
        {
            ReloadProjectScriptAssembly(&scriptErrorMessage);
        }

        timing.Stage("settings and script assembly");
        stage.emplace("Startup scene deserialization");
        std::unique_ptr<scene::Scene> loadedScene;
        std::string loadedScenePath;
        // The editor reopens the scene that was open last; exported games always start in the startup scene.
        if (!IsRuntimeExportProject() && !manifest.editorLastScene.empty())
        {
            const std::string lastScenePath = m_engine.GetAssetManager().ResolveAssetPath(manifest.editorLastScene);
            std::error_code existsError;
            if (!lastScenePath.empty() && std::filesystem::is_regular_file(lastScenePath, existsError))
            {
                std::string lastSceneError;
                loadedScene = scene::SceneSerializer::Load(lastScenePath, &lastSceneError);
                if (loadedScene)
                    loadedScenePath = lastScenePath;
                else
                    Log(ConsoleSeverity::Warning, "Could not reopen the last scene; opening the startup scene. " + lastSceneError);
            }
        }
        if (!loadedScene && !manifest.startupScene.empty())
        {
            const std::string startupScenePath = m_engine.GetAssetManager().ResolveAssetPath(manifest.startupScene);
            if (!startupScenePath.empty() && std::filesystem::exists(startupScenePath))
            {
                loadedScene = scene::SceneSerializer::Load(startupScenePath, &errorMessage);
                if (loadedScene)
                    loadedScenePath = startupScenePath;
            }
        }

        timing.Stage("scene deserialization");
        stage.emplace("Startup scene installation");
        if (loadedScene)
        {
            SetScene(std::move(loadedScene));
            RestoreSceneEditorCamera(loadedScenePath);
            m_statusMessage = "Opened project: " + manifest.name;
        }
        else
        {
            SetScene(CreateEmptyScene());
            if (!errorMessage.empty())
            {
                m_statusMessage = errorMessage;
            }
            else
            {
                m_statusMessage = "Opened project without a startup scene.";
            }
        }

        if (!scriptErrorMessage.empty())
        {
            const bool isMissingScriptAssembly = scriptErrorMessage.rfind(kMissingScriptAssemblyPrefix.data(), 0) == 0;
            if (!isMissingScriptAssembly && !m_statusMessage.empty())
            {
                m_statusMessage += " ";
            }
            if (!isMissingScriptAssembly)
            {
                m_statusMessage += scriptErrorMessage;
            }
        }

        MarkSceneClean();
        MarkProjectClean();
        UpdateWindowTitle();
        AddRecentProject(m_project->GetManifestPath());
        return true;
    }

    bool EditorShell::CreateProjectAtPath(const std::filesystem::path &manifestPath, const std::string &templateId)
    {
        if (!StopEditorRuntime())
            return false;
        std::string errorMessage;
        std::string projectName = manifestPath.stem().string();
        if (projectName.empty())
        {
            projectName = "UntitledProject";
        }

        auto createdProject = assets::Project::Create(manifestPath, projectName, &errorMessage);
        if (!createdProject)
        {
            m_statusMessage = errorMessage.empty() ? "Failed to create project." : errorMessage;
            return false;
        }

        PersistEditorState();
        m_project = std::move(createdProject);
        m_activeMaterialAssetReference.clear();
        m_activeLoadingScreenAssetReference.clear();
        m_openLoadingScreenEditorRequested = false;
        m_panelManager.OnProjectChanged();
        ClearCachedMaterialPreviews();
        ApplyProjectContext();
        m_project->GetManifest().editorFontSize = m_panelManager.GetEditorFontSize();
        m_project->GetManifest().editorFont = fonts::Name(m_panelManager.GetEditorFont());
        SetScene(CreateEmptyScene());

        // Choose the initial startup scene once; ordinary saves preserve this setting.
        m_project->GetManifest().startupScene = m_project->MakeAssetReference(GetDefaultProjectScenePath());

        std::string scriptErrorMessage;
        if (!EnsureProjectScriptBuildScaffold(&scriptErrorMessage))
        {
            m_statusMessage = scriptErrorMessage.empty() ? "Failed to prepare project scripting." : scriptErrorMessage;
            return false;
        }

        ReloadProjectScriptAssembly();

        try
        {
            const auto templates = m_authoring.List(AuthoringRegistry::Kind::ProjectTemplate);
            const auto selected = std::find_if(templates.begin(), templates.end(), [&](const auto &entry) { return entry.id == templateId; });
            if (selected == templates.end()) throw std::runtime_error("Unknown project template: " + templateId);
            selected->execute(*this);
        }
        catch (const std::exception &error)
        {
            m_statusMessage = "Project template failed: " + std::string(error.what());
            return false;
        }

        if (!SaveProjectToDisk())
        {
            return false;
        }

        // .gitignore, .gitattributes and a debugger attach configuration; a failure here is not fatal.
        if (std::string scaffoldError; !WriteNewProjectFiles(manifestPath.parent_path(), &scaffoldError))
            Log(ConsoleSeverity::Warning, scaffoldError);

        if (templateId != "pluto.empty" && !BuildProjectScripts()) return false;

        m_statusMessage = "Created project: " + m_project->GetManifest().name;
        m_sceneHistory.Clear();
        MarkSceneClean();
        MarkProjectClean();
        Log(ConsoleSeverity::Info, m_statusMessage);
        UpdateWindowTitle();
        AddRecentProject(m_project->GetManifestPath());
        return true;
    }

    bool EditorShell::SaveProjectToDisk()
    {
        ProjectOperationTiming timing("save", [this](std::string message) { Log(ConsoleSeverity::Info, message); });
        if (!m_project)
        {
            m_statusMessage = "No project loaded.";
            return false;
        }

        // Saving does not change the project context. Keep the live catalog,
        // import watcher and resource caches intact.
        if (!IsRuntimeExportProject())
        {
            std::string scriptErrorMessage;
            if (!EnsureProjectScriptBuildScaffold(&scriptErrorMessage))
            {
                m_statusMessage = scriptErrorMessage.empty() ? "Failed to prepare project scripting." : scriptErrorMessage;
                return false;
            }
        }

        auto &manifest = m_project->GetManifest();
        manifest.editorCamera = BuildProjectEditorCameraSettings(m_editorCamera);
        manifest.editorCameraPostProcessPreset = m_editorCamera.GetPostProcessPresetAssetReference();
        manifest.editorCameraPostProcessEffects = manifest.editorCameraPostProcessPreset.empty()
                                                      ? BuildProjectEditorPostProcessEffects(m_editorCamera)
                                                      : std::vector<assets::ProjectPostProcessEffect>{};
        if (manifest.windowTitle.empty())
        {
            manifest.windowTitle = manifest.name;
        }

        if (!SaveActiveSceneIntoProject())
        {
            return false;
        }

        timing.Stage("scene save");
        // The scene may have just been given a path; remember it and its camera with the editor state.
        if (m_scene && !GetEditorSceneReference(m_scene->GetFilePath()).empty())
        {
            RememberSceneEditorCamera();
            manifest.editorLastScene = GetEditorSceneReference(m_scene->GetFilePath());
        }
        std::string errorMessage;
        if (m_scene && m_project->IsInAssetDirectory(m_scene->GetFilePath()) &&
            !m_project->RefreshAssetEntry(m_scene->GetFilePath(), &errorMessage))
        {
            m_statusMessage = errorMessage;
            return false;
        }
        timing.Stage("registry");

        if (!m_project->Save(&errorMessage))
        {
            m_statusMessage = errorMessage.empty() ? "Failed to save project." : errorMessage;
            return false;
        }

        timing.Stage("manifest save");
        m_statusMessage = "Saved project: " + m_project->GetManifestPath().filename().string();
        // SaveActiveSceneIntoProject already captured the clean scene state.
        MarkProjectClean();
        Log(ConsoleSeverity::Info, m_statusMessage);
        UpdateWindowTitle();
        return true;
    }

    void EditorShell::SetBuildProgress(float progress, std::string stage)
    {
        if (!m_buildExecuting) return;
        m_buildProgress = progress;
        m_buildStage = std::move(stage);
        platform::LoadingWork::Checkpoint(true);
    }

    void EditorShell::PresentBuildProgress()
    {
        auto &window = m_engine.GetWindow();
        window.PollEvents();
        const auto extents = window.GetExtents();
        if (extents.width <= 0 || extents.height <= 0) return;
        m_panelManager.BeginPanelUpdate(true);
        const auto *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(.5f, .5f));
        ImGui::SetNextWindowSize(ImVec2(480, 0));
        ImGui::Begin("Building project", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
        constexpr const char *activity[] = {"|", "/", "-", "\\"};
        ImGui::Text("%s  %s", activity[static_cast<int>(ImGui::GetTime() * 5) % 4], m_buildStage.c_str());
        ImGui::Spacing();
        ImGui::ProgressBar(m_buildProgress, ImVec2(-1, 0), "");
        ImGui::TextDisabled("Elapsed: %.1f s", ImGui::GetTime() - m_buildStartedAt);
        ImGui::TextWrapped("Please wait while the build finishes.");
        ImGui::End();
        m_panelManager.EndPanelUpdate();
        static_cast<void>(m_panelManager.Present(m_engine.GetRhiRenderService()));
    }

    bool EditorShell::BuildProjectToPath(const std::filesystem::path &destinationExecutablePath, bool headless,
                                         bool rememberOutput)
    {
        if (!m_buildExecuting)
        {
            if (m_pendingBuild) return false;
            m_pendingBuild = [=, this] { BuildProjectToPath(destinationExecutablePath, headless, rememberOutput); };
            return true;
        }
        ProjectOperationTiming timing("export", [this](std::string message) { Log(ConsoleSeverity::Info, message); });
        // Every way out of a failed build reports to the Console, not only the status bar the next message replaces.
        bool buildSucceeded = false;
        struct ReportFailure
        {
            EditorShell &shell;
            const bool &succeeded;
            ~ReportFailure()
            {
                if (!succeeded)
                    shell.Log(ConsoleEntry{.severity = ConsoleSeverity::Error, .source = ConsoleSource::Build,
                                           .text = "Build failed: " + (shell.m_statusMessage.empty() ? std::string("unknown error") : shell.m_statusMessage)});
            }
        } reportFailure{*this, buildSucceeded};
        if (IsModelImportRunning())
        {
            m_statusMessage = "Finish or cancel the active model import before exporting.";
            return false;
        }
        if (!m_project)
        {
            m_statusMessage = "No project loaded.";
            return false;
        }

        SetBuildProgress(.02f, headless ? "Saving dedicated server project..." : "Saving game project...");
        if (!SaveProjectToDisk())
        {
            return false;
        }

        timing.Stage("save");
        const auto &manifest = m_project->GetManifest();
        if (!manifest.scriptAssembly.empty())
        {
            const auto scriptProjectPath = GetProjectScriptProjectPath();
            const auto scriptSourceDirectory = GetProjectScriptSourceDirectory();
            if (std::filesystem::exists(scriptProjectPath) || std::filesystem::exists(scriptSourceDirectory))
            {
                SetBuildProgress(.10f, manifest.buildShipping && !headless ? "Compiling optimised project scripts..." : "Compiling project scripts...");
                if (!BuildProjectScripts(manifest.buildShipping && !headless ? "Release" : "Debug"))
                {
                    m_statusMessage = "Game export stopped because project scripts failed to build. " + m_statusMessage;
                    return false;
                }
            }

            const auto scriptAssemblyPath = ResolveProjectScriptAssemblyPath();
            if (scriptAssemblyPath.empty() || !std::filesystem::exists(scriptAssemblyPath))
            {
                m_statusMessage = "Game export stopped because the configured script assembly was not found: " +
                                  (scriptAssemblyPath.empty() ? manifest.scriptAssembly : scriptAssemblyPath.string());
                return false;
            }
        }

        timing.Stage("scripts");
        if (headless)
        {
            std::string error;
            if (!assets::ValidateServerSettings(*m_project, &error))
            { m_statusMessage = error; return false; }
            for (const auto &script : manifest.server.scripts)
                if (!m_engine.GetScriptEngine().HasClass(script))
                { m_statusMessage = "Unknown server script: " + script; return false; }
        }
        SetBuildProgress(.30f, "Validating project assets...");
        if (!RunProjectValidation(false, headless))
        {
            m_showProjectValidation = true;
            m_statusMessage = "Export stopped: resolve errors in Project Validation and build again.";
            return false;
        }

        timing.Stage("validation");
        const auto runtimeExecutablePath = headless ? assets::FindServerExecutable(GetProcessDirectory()) :
                                                     assets::FindRuntimeExecutable(GetProcessDirectory());
        if (runtimeExecutablePath.empty())
        {
            m_statusMessage = headless ? "Could not find PlutoGEServer. Build or install the engine server host first." :
                                        "Could not find PlutoGERuntime executable to export. Build the engine runtime first.";
            return false;
        }

        timing.Stage("runtime discovery");
        std::string errorMessage;
        assets::ExportOptions exportOptions;
        exportOptions.pruneUnused = manifest.buildUsedAssetsOnly;
        exportOptions.alwaysInclude = manifest.buildAlwaysInclude;
        SetBuildProgress(.45f, "Exporting runtime and packaging assets...");
        std::atomic<float> exportProgress{0};
        exportOptions.progress = [&](float progress) { exportProgress.store(progress); };
        const assets::Project exportProject(m_project->GetManifestPath(), manifest);
        const bool exported = [&]
        {
            platform::LoadingWork exportWork([&]
            {
                const float progress = exportProgress.load();
                m_buildProgress = .45f + .48f * progress;
                m_buildStage = progress < .15f ? "Copying runtime files..." :
                    progress < .30f ? "Copying shaders and .NET runtime..." :
                    progress < .70f ? "Cooking project assets..." :
                    progress < .80f ? "Writing asset catalog..." : "Compressing content pack...";
                PresentBuildProgress();
            }, std::chrono::milliseconds(33));
            return platform::LoadingWork::Prepare([&]
            {
                return headless ?
                    assets::ExportHeadlessProject(exportProject, destinationExecutablePath, runtimeExecutablePath, &errorMessage, exportOptions) :
                    assets::ExportStandaloneProject(exportProject, destinationExecutablePath, runtimeExecutablePath, &errorMessage, exportOptions);
            });
        }();
        if (!exported)
        {
            m_statusMessage = errorMessage.empty() ? "Failed to build project." : errorMessage;
            return false;
        }

        SetBuildProgress(.95f, "Finishing build...");
        // The script SDK lets players and modders build against the game; Shipping builds leave it out.
        if (!headless && !manifest.buildShipping && !ExportScriptAuthoringSdk(destinationExecutablePath, &errorMessage))
        {
            m_statusMessage = errorMessage.empty() ? "Built project but failed to export the script SDK." : errorMessage;
            return false;
        }

        if (!headless && rememberOutput)
        {
            // Remember where the game was built, relative to the project when inside it.
            auto remembered = destinationExecutablePath.lexically_normal();
            const auto relative = remembered.lexically_relative(m_project->GetRootDirectory());
            if (!relative.empty() && *relative.begin() != "..")
                remembered = relative;
            if (m_project->GetManifest().buildOutput != remembered.generic_string())
            {
                m_project->GetManifest().buildOutput = remembered.generic_string();
                MarkProjectDirty();
            }
        }

        buildSucceeded = true;
        m_statusMessage = std::string(headless ? "Built dedicated server: " : manifest.buildShipping ? "Built project (Shipping): " : "Built project (Development): ") +
                          destinationExecutablePath.string();
        Log(ConsoleEntry{.severity = ConsoleSeverity::Info, .source = ConsoleSource::Build, .text = m_statusMessage});
        return true;
    }

    std::filesystem::path EditorShell::GetServerOutputPath() const
    {
        if (!m_project || m_project->GetManifest().server.outputExecutable.empty()) return {};
        auto output = std::filesystem::path(m_project->GetManifest().server.outputExecutable);
        if (output.is_relative()) output = m_project->GetRootDirectory() / output;
#ifndef _WIN32
        if (output.extension() == ".exe") output.replace_extension();
#endif
        return output.lexically_normal();
    }

    bool EditorShell::BuildServer(bool runAfterBuild)
    {
        if (!m_buildExecuting)
        {
            if (m_pendingBuild) return false;
            m_pendingBuild = [=, this] { BuildServer(runAfterBuild); };
            return true;
        }
        const auto output = GetServerOutputPath();
        if (output.empty()) { m_statusMessage = "Configure the server output executable in Project Settings."; return false; }
        if (!BuildProjectToPath(output, true)) return false;
        return !runAfterBuild || RunServerBuild();
    }

    bool EditorShell::RunServerBuild()
    {
        const auto output = GetServerOutputPath();
        if (output.empty() || !std::filesystem::is_regular_file(output) ||
            !std::filesystem::is_regular_file(assets::GetRuntimeContentPackPathForExecutable(output)))
        { m_statusMessage = "Build the dedicated server before running it."; return false; }
        std::string error;
        if (!LaunchExecutable(output, &error)) { m_statusMessage = error; return false; }
        m_statusMessage = "Dedicated server launched: " + output.string() + ". Stop it with Ctrl+C in its console.";
        Log(ConsoleSeverity::Info, m_statusMessage);
        return true;
    }

    bool EditorShell::ExportScriptAuthoringSdk(const std::filesystem::path &destinationExecutablePath, std::string *errorMessage) const
    {
        if (!m_project)
        {
            if (errorMessage)
            {
                *errorMessage = "No project loaded.";
            }
            return false;
        }

        const auto scriptCoreAssemblyPath = FindScriptCoreAssemblyPath(GetProcessDirectory());
        if (scriptCoreAssemblyPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not locate PlutoGE.ScriptCore.dll for the exported script SDK.";
            }
            return false;
        }

        const auto scriptCoreDirectory = scriptCoreAssemblyPath.parent_path();
        const auto exportDirectory = std::filesystem::absolute(destinationExecutablePath).lexically_normal().parent_path();
        const auto sdkDirectory = exportDirectory / "Sdk";
        const auto sdkReferenceDirectory = sdkDirectory / "PlutoGE.ScriptCore";

        const std::array<std::filesystem::path, 5> sdkFiles{
            scriptCoreDirectory / "PlutoGE.ScriptCore.dll",
            scriptCoreDirectory / "PlutoGE.ScriptCore.xml",
            scriptCoreDirectory / "PlutoGE.ScriptCore.pdb",
            scriptCoreDirectory / "PlutoGE.ScriptCore.deps.json",
            scriptCoreDirectory / "PlutoGE.ScriptCore.runtimeconfig.json",
        };

        for (const auto &sdkFile : sdkFiles)
        {
            if (!CopyFileIfExists(sdkFile, sdkReferenceDirectory / sdkFile.filename(), errorMessage))
            {
                return false;
            }
        }

        const auto executableName = destinationExecutablePath.filename().generic_string();
        const auto manifestName = assets::GetRuntimeManifestPathForExecutable(destinationExecutablePath).filename().generic_string();
        const auto projectRoot = std::filesystem::absolute(m_project->GetRootDirectory()).lexically_normal();
        const auto scriptSourceDirectory = std::filesystem::absolute(GetProjectScriptSourceDirectory()).lexically_normal();
        const auto scriptOutputDirectory = exportDirectory / m_project->GetManifest().assetDirectory / std::filesystem::path(kDefaultProjectManagedDirectory);
        const std::string sourcePattern = MakeRelativeOrAbsoluteGenericPath(scriptSourceDirectory, sdkDirectory) + "/**/*.cs";
        const std::string outputPath = MakeRelativeOrAbsoluteGenericPath(scriptOutputDirectory, sdkDirectory);

        std::string rootNamespace = SanitizeIdentifier(m_project->GetManifest().name);
        if (rootNamespace.empty())
        {
            rootNamespace = "PlutoGEProject";
        }

        std::string propsContent;
        propsContent += "<Project>\n";
        propsContent += "  <ItemGroup>\n";
        propsContent += "    <Reference Include=\"PlutoGE.ScriptCore\">\n";
        propsContent += "      <HintPath>PlutoGE.ScriptCore/PlutoGE.ScriptCore.dll</HintPath>\n";
        propsContent += "      <Private>false</Private>\n";
        propsContent += "    </Reference>\n";
        propsContent += "  </ItemGroup>\n";
        propsContent += "</Project>\n";

        if (!WriteTextFile(sdkDirectory / "PlutoGE.ScriptCore.props", propsContent, errorMessage))
        {
            return false;
        }

        std::string scriptProjectContent;
        scriptProjectContent += "<Project Sdk=\"Microsoft.NET.Sdk\">\n";
        scriptProjectContent += "  <Import Project=\"PlutoGE.ScriptCore.props\" />\n";
        scriptProjectContent += "  <PropertyGroup>\n";
        scriptProjectContent += "    <TargetFramework>net8.0</TargetFramework>\n";
        scriptProjectContent += "    <ImplicitUsings>enable</ImplicitUsings>\n";
        scriptProjectContent += "    <Nullable>enable</Nullable>\n";
        scriptProjectContent += "    <EnableDefaultItems>false</EnableDefaultItems>\n";
        scriptProjectContent += "    <CopyLocalLockFileAssemblies>true</CopyLocalLockFileAssemblies>\n";
        scriptProjectContent += "    <AssemblyName>" + rootNamespace + ".Scripts</AssemblyName>\n";
        scriptProjectContent += "    <RootNamespace>" + rootNamespace + ".Scripts</RootNamespace>\n";
        scriptProjectContent += "    <OutputPath>" + outputPath + "/</OutputPath>\n";
        scriptProjectContent += "    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>\n";
        scriptProjectContent += "    <StartAction>Program</StartAction>\n";
        scriptProjectContent += "    <StartProgram>../" + executableName + "</StartProgram>\n";
        scriptProjectContent += "    <StartArguments>../" + manifestName + "</StartArguments>\n";
        scriptProjectContent += "    <StartWorkingDirectory>..</StartWorkingDirectory>\n";
        scriptProjectContent += "  </PropertyGroup>\n";
        scriptProjectContent += "  <ItemGroup>\n";
        scriptProjectContent += "    <Compile Include=\"" + sourcePattern + "\" />\n";
        scriptProjectContent += "  </ItemGroup>\n";
        scriptProjectContent += "  <Target Name=\"CopyScriptCoreRuntimeFiles\" AfterTargets=\"Build\">\n";
        scriptProjectContent += "    <ItemGroup>\n";
        scriptProjectContent += "      <ScriptCoreRuntimeFiles Include=\"PlutoGE.ScriptCore/PlutoGE.ScriptCore.dll\" />\n";
        scriptProjectContent += "      <ScriptCoreRuntimeFiles Include=\"PlutoGE.ScriptCore/PlutoGE.ScriptCore.runtimeconfig.json\" />\n";
        scriptProjectContent += "      <ScriptCoreRuntimeFiles Include=\"PlutoGE.ScriptCore/PlutoGE.ScriptCore.deps.json\" Condition=\"Exists('PlutoGE.ScriptCore/PlutoGE.ScriptCore.deps.json')\" />\n";
        scriptProjectContent += "    </ItemGroup>\n";
        scriptProjectContent += "    <Copy SourceFiles=\"@(ScriptCoreRuntimeFiles)\" DestinationFolder=\"$(OutputPath)\" SkipUnchangedFiles=\"true\" />\n";
        scriptProjectContent += "  </Target>\n";
        scriptProjectContent += "</Project>\n";

        if (!WriteTextFile(sdkDirectory / (rootNamespace + ".Scripts.csproj"), scriptProjectContent, errorMessage))
        {
            return false;
        }

        std::string readmeContent;
        readmeContent += "# PlutoGE Script SDK\n\n";
        readmeContent += "Open `" + rootNamespace + ".Scripts.csproj` in Visual Studio to edit project scripts against this exported engine build.\n";
        readmeContent += "The project builds into `../" + m_project->GetManifest().assetDirectory + "/" + std::string(kDefaultProjectManagedDirectory) + "` and launches `../" + executableName + "` for debugging.\n";
        readmeContent += "Use Visual Studio's Debug > Attach to Process command to attach to a running `" + executableName + "` process when you prefer manual attach.\n";
        readmeContent += "\nSource project root at export time: `" + projectRoot.generic_string() + "`\n";

        return WriteTextFile(sdkDirectory / "README.md", readmeContent, errorMessage);
    }

    void EditorShell::RunProjectBenchmark()
    {
        if (!m_project || m_projectBenchmark.valid() || m_engine.IsRuntimeRunning() ||
            m_activeBakeTask || IsModelImportRunning() || m_scriptBuildFuture.valid() || m_assetReconciliation.valid()) return;
        const auto root = m_project->GetRootDirectory();
        const auto tool = root / "Tools" / "benchmark_render.py";
        const auto profile = root / "Tools" / "Benchmarks" / "opaque.json";
        const auto runtime = assets::FindRuntimeExecutable(GetProcessDirectory());
        if (!std::filesystem::is_regular_file(tool) || !std::filesystem::is_regular_file(profile) || runtime.empty())
        {
            m_statusMessage = "Benchmark requires Tools/benchmark_render.py, Tools/Benchmarks/opaque.json and a built PlutoGERuntime.";
            Log(ConsoleSeverity::Error, m_statusMessage);
            return;
        }
        m_projectBenchmarkOutput = root / "BenchmarkResults" /
            ("editor-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()));
        // Argument vectors use the existing direct process runner: no shell
        // interpolation, visible console, or changes to the editor working directory.
        const std::vector<std::string> arguments{
#ifdef _WIN32
            "python",
#else
            "python3",
#endif
            "-X", "utf8", "-u", tool.string(), "run", "--runtime", runtime.string(),
            "--profile", profile.string(), "--output", m_projectBenchmarkOutput.string()};
        try
        {
            m_projectBenchmark = std::async(std::launch::async, [arguments] { return scripting::RunBuildProcess(arguments); });
            m_statusMessage = "Benchmark running from saved profile and scene. Editor rendering is paused until it finishes.";
            Log(ConsoleSeverity::Info, m_statusMessage);
        }
        catch (const std::exception &error)
        {
            m_statusMessage = "Could not start benchmark: " + std::string(error.what());
            Log(ConsoleSeverity::Error, m_statusMessage);
        }
    }

    bool EditorShell::PollProjectBenchmark()
    {
        if (!m_projectBenchmark.valid()) return false;
        if (m_projectBenchmark.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return true;
        try
        {
            const auto result = m_projectBenchmark.get();
            if (std::filesystem::is_directory(m_projectBenchmarkOutput))
            {
                std::ofstream log(m_projectBenchmarkOutput / "launcher.log");
                log << result.text;
            }
            const bool succeeded = result.exitCode == 0 && std::filesystem::is_regular_file(m_projectBenchmarkOutput / "COMPLETE");
            m_statusMessage = std::string(succeeded ? "Benchmark complete: " : "Benchmark failed: ") + m_projectBenchmarkOutput.string();
            Log(succeeded ? ConsoleSeverity::Info : ConsoleSeverity::Error, m_statusMessage + "\n" + result.text);
        }
        catch (const std::exception &error)
        {
            m_statusMessage = "Benchmark failed: " + std::string(error.what());
            Log(ConsoleSeverity::Error, m_statusMessage);
        }
        return false;
    }

    void EditorShell::RenderProjectBenchmarkMenu()
    {
        if (!m_project) return;
        const auto root = m_project->GetRootDirectory();
        if (!std::filesystem::is_regular_file(root / "Tools" / "benchmark_render.py")) return;
        if (!ImGui::BeginMenu("Project Benchmark")) return;
        const bool available = !m_engine.IsRuntimeRunning() && !m_activeBakeTask && !IsModelImportRunning() &&
            !m_scriptBuildFuture.valid() && !m_assetReconciliation.valid();
        if (ImGui::MenuItem("Run Render Benchmark", nullptr, false, available)) RunProjectBenchmark();
        ImGui::SetItemTooltip("Uses the saved benchmark profile and scene. Pauses editor rendering to avoid competing for GPU time. Results and errors appear in Console.");
        const auto open = [&](const std::filesystem::path &path)
        {
#ifdef _WIN32
            const auto result = reinterpret_cast<std::intptr_t>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            if (result > 32) return;
#else
            std::string error;
            if (LaunchExecutable("/usr/bin/xdg-open", &error, path.string())) return;
#endif
            m_statusMessage = "Could not open " + path.string();
            Log(ConsoleSeverity::Error, m_statusMessage);
        };
        const auto results = root / "BenchmarkResults";
        if (ImGui::MenuItem("Open Results Folder", nullptr, false, std::filesystem::is_directory(results))) open(results);
        const auto profile = root / "Tools" / "Benchmarks" / "opaque.json";
        if (ImGui::MenuItem("Open Benchmark Profile", nullptr, false, std::filesystem::is_regular_file(profile))) open(profile);
        ImGui::EndMenu();
    }

    bool EditorShell::RunTestBuild()
    {
        if (!m_buildExecuting)
        {
            if (m_pendingBuild) return false;
            m_pendingBuild = [=, this] { RunTestBuild(); };
            return true;
        }
        if (!m_project)
            return false;

        std::error_code error;
        const auto temporaryRoot = std::filesystem::temp_directory_path(error);
        if (error)
        {
            m_statusMessage = "Could not locate temporary directory: " + error.message();
            return false;
        }
        const auto directory = temporaryRoot / ("PlutoGE-TestBuild-" +
            std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
        if (!std::filesystem::create_directory(directory, error))
        {
            m_statusMessage = "Could not create test build directory: " + directory.string() + " " + error.message();
            return false;
        }
        const auto executable = directory / GetDefaultExportExecutablePath().filename();
        // A temporary folder: the project keeps the build location the user chose.
        if (!BuildProjectToPath(executable, false, false))
        {
            std::filesystem::remove_all(directory, error);
            return false;
        }
        std::string launchError;
        if (!LaunchExecutable(executable, &launchError, "--profiler"))
        {
            m_statusMessage = launchError;
            std::filesystem::remove_all(directory, error);
            return false;
        }
        // Keep successful builds available while the external runtime is using them.
        m_statusMessage = "Test build running with profiler: " + directory.string();
        Log(ConsoleSeverity::Info, m_statusMessage);
        return true;
    }

    bool EditorShell::CreatePatch()
    {
        // The pack players have, the new build's, and where the patch goes (beside the new pack by default).
        const auto base = BrowseOpenPath(kContentPackFilter);
        if (base.empty()) return false;
        const auto updated = BrowseOpenPath(kContentPackFilter);
        if (updated.empty()) return false;
        const auto updatedPath = std::filesystem::path(updated);
        const auto suggested = (updatedPath.parent_path() / (updatedPath.stem().string() + "_P1.plutopack")).string();
        const auto output = BrowseSavePath(kContentPackFilter, suggested, "plutopack");
        if (output.empty()) return false;
        content::PackOptions options;
        options.level = 19;
        content::PatchStatistics statistics;
        std::string error;
        if (!content::WritePatchPack(base, updated, output, options, &error, &statistics))
        {
            m_statusMessage = "Could not create the patch: " + error;
            Log(ConsoleSeverity::Error, m_statusMessage);
            return false;
        }
        m_statusMessage = "Created patch " + output + ": " + std::to_string(statistics.added) + " added, " +
                          std::to_string(statistics.changed) + " changed, " + std::to_string(statistics.removed) + " removed.";
        Log(ConsoleEntry{.severity = ConsoleSeverity::Info, .source = ConsoleSource::Build, .text = m_statusMessage});
        return true;
    }

    bool EditorShell::BuildAndRunProjectToPath(const std::filesystem::path &destinationExecutablePath)
    {
        if (!m_buildExecuting)
        {
            if (m_pendingBuild) return false;
            m_pendingBuild = [=, this] { BuildAndRunProjectToPath(destinationExecutablePath); };
            return true;
        }
        if (!BuildProjectToPath(destinationExecutablePath))
        {
            return false;
        }

        std::string errorMessage;
        if (!LaunchExecutable(destinationExecutablePath, &errorMessage))
        {
            m_statusMessage = errorMessage;
            return false;
        }

        m_statusMessage = "Built and launched project: " + std::filesystem::path(destinationExecutablePath).filename().string();
        return true;
    }

    bool EditorShell::Initialize(const std::filesystem::path &startupProject, bool visible)
    {
        // PLUTO_LOAD_PROFILE=<file> reports where opening the editor and its project spends time (LoadProfile.h).
        if (core::LoadProfile::Get().EnableFromEnvironment()) core::LoadProfile::Get().Mark("Editor initialization started");
        const core::LoadProfile::Phase phase("Editor initialization", true);
        m_persistEditorSettings = visible;
        auto config = core::EngineConfig{
            platform::WindowConfig{
                .title = "PlutoGE Editor",
                .width = 1280,
                .height = 720,
                .minWidth = 1024,
                .minHeight = 600,
                .resizable = true,
                .visible = visible,
                .fullscreen = false,
                .customTitleBar = true,
            }};
        config.vSync = false;
        config.isEditorHost = true;
        if (!startupProject.empty())
        {
            std::string projectError;
            if (const auto project = assets::Project::Load(startupProject, &projectError))
            {
                config.graphicsApi = project->GetManifest().graphicsApi;
                config.vSync = project->GetManifest().vSyncEnabled;
            }
        }
        if (!m_engine.Initialize(config))
        {
            std::cerr << "Failed to initialize Engine in EditorShell" << std::endl;
            return false;
        }
        m_editorSceneRenderService = std::make_unique<EditorSceneRenderService>();
        m_gameSceneRenderService = std::make_unique<EditorSceneRenderService>();

        scripting::SetScriptLogSink(
            [this](scripting::ScriptLogSeverity severity, std::string_view message)
            {
                ConsoleSeverity consoleSeverity = ConsoleSeverity::Info;
                switch (severity)
                {
                case scripting::ScriptLogSeverity::Warning:
                    consoleSeverity = ConsoleSeverity::Warning;
                    break;
                case scripting::ScriptLogSeverity::Error:
                    consoleSeverity = ConsoleSeverity::Error;
                    break;
                case scripting::ScriptLogSeverity::Info:
                default:
                    consoleSeverity = ConsoleSeverity::Info;
                    break;
                }

                Log(ConsoleEntry{.severity = consoleSeverity, .source = ConsoleSource::Script, .text = std::string(message)});
            });
        scripting::SetScriptErrorListener([this](const scripting::ScriptErrorReport &report) { OnScriptError(report); });
        scripting::SetScriptLogContextSink(
            [this](scripting::ScriptLogSeverity severity, std::string_view message, const scripting::ScriptLogContext &context)
            {
                const auto consoleSeverity = severity == scripting::ScriptLogSeverity::Error     ? ConsoleSeverity::Error
                                             : severity == scripting::ScriptLogSeverity::Warning ? ConsoleSeverity::Warning
                                                                                                 : ConsoleSeverity::Info;
                OnScriptLog(consoleSeverity, message, context.entityId, context.file, context.line);
            });

        InitializeEditorCamera();
        LoadRecentProjects();
        ApplyProjectContext();
        m_statusMessage = "Open or create a project to begin.";
        UpdateWindowTitle();

        core::CpuScope imguiScope("Editor UI initialization");
        if (!m_panelManager.InitializeImGui(&m_engine.GetWindow(), m_engine.GetRenderDevice(), m_engine.GetSwapchain()))
        {
            m_editorCamera.ClearPostProcessEffects();
            m_scene.reset();
            ++m_sceneRevision;
            m_gameSceneRenderService.reset();
            m_editorSceneRenderService.reset();
            m_engine.Shutdown();
            return false;
        }

        return true;
    }

    bool EditorShell::RunProjectLauncher()
    {
        ProjectLauncher launcher;
        std::string launcherError;
        // A separate frame loop keeps scene updates, shortcuts and workspace panels dormant.
        while (!m_project)
        {
            auto &window = m_engine.GetWindow();
            window.PollEvents();
            if (window.ShouldClose()) return false;
            window.SetScriptInputEnabled(false);

            std::vector<ProjectTemplateOption> templates;
            for (const auto &entry : m_authoring.List(AuthoringRegistry::Kind::ProjectTemplate))
                templates.push_back({entry.id, entry.label, entry.description, !entry.available || entry.available(*this)});

            m_panelManager.BeginPanelUpdate(false);
            const auto actions = launcher.Draw(m_recentProjects, templates, launcherError);
            m_panelManager.EndPanelUpdate();
            static_cast<void>(m_panelManager.Present(m_engine.GetRhiRenderService()));
            if (window.ShouldClose()) return false;

            if (actions.quit)
            {
                window.RequestClose();
                continue;
            }
            if (!actions.forget.empty())
            {
                std::erase(m_recentProjects, actions.forget);
                SaveRecentProjects();
            }
            if (!actions.reveal.empty())
            {
#ifdef _WIN32
                const std::wstring arguments = L"/select,\"" + actions.reveal.wstring() + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
#else
                std::string error;
                LaunchExecutable("/usr/bin/xdg-open", &error, actions.reveal.parent_path().string());
#endif
            }

            // Dialogs and project loads run after presentation: they block, and
            // project changes can replace the native window/backend.
            std::filesystem::path openPath = actions.open;
            std::filesystem::path createPath;
            if (actions.browse) openPath = BrowseOpenPath(kProjectFileFilter);
            if (!actions.createTemplateId.empty())
                createPath = BrowseSavePath(kProjectFileFilter, kDefaultProjectFileName, "plutoproject");

            if (!openPath.empty())
            {
                std::string error;
                const auto project = assets::Project::Load(openPath, &error);
                if (!project) { launcherError = error.empty() ? "Failed to open project." : error; continue; }
                if (!LoadProjectFromPath(openPath)) launcherError = m_statusMessage;
            }
            else if (!createPath.empty())
            {
                if (!CreateProjectAtPath(createPath, actions.createTemplateId)) launcherError = m_statusMessage;
            }
            else glfwWaitEventsTimeout(1.0 / 60.0);
        }
        return true;
    }

    void EditorShell::Render()
    {
        // Do not create workspace panels or viewport targets before project selection.
        if (!m_project && !RunProjectLauncher()) return;
        std::optional<core::LoadProfile::Phase> panelPhase(std::in_place, "Editor panels", true);
        auto &window = m_engine.GetWindow();
        auto &renderScene = m_engine.GetRenderScene();
        auto deltaTime = std::chrono::duration<float>::zero();
        auto lastTime = std::chrono::high_resolution_clock::now();
#ifdef _WIN32
        const auto threadCpuTicks = []() -> std::uint64_t
        {
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) return 0;
            return (std::uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
                   (std::uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime);
        };
        PROCESS_MEMORY_COUNTERS_EX processMemory{};
        auto lastMemorySample = std::chrono::steady_clock::time_point{};
        auto lastStallLog = lastMemorySample;
#endif

        ViewportPanelConfig viewportConfig;
        viewportConfig.name = "Editor Viewport";
        viewportConfig.clearColor = glm::vec4(0.1f, 0.1f, 0.15f, 1.0f);
        viewportConfig.initialRenderScale = 1.0f;
        viewportConfig.editorViewport = true;
        viewportConfig.graphicsApi = m_project ? m_project->GetManifest().graphicsApi
                                               : m_engine.GetConfig().graphicsApi;
        viewportConfig.sharedRenderDevice = m_engine.GetRenderDevice();
        auto *viewportPanel = new ViewportPanel(viewportConfig, m_editorSceneRenderService.get());
        viewportPanel->Initialize();

        auto *sceneHierarchyPanel = new SceneHierarchyPanel(PanelConfig{"Scene Hierarchy"});
        sceneHierarchyPanel->Initialize();

        m_panelManager.AddPanel(viewportPanel);
        m_panelManager.AddPanel(sceneHierarchyPanel);
        m_editorViewportPanel = viewportPanel;
        m_sceneHierarchyPanel = sceneHierarchyPanel;

        ViewportPanelConfig viewportConfig2;
        viewportConfig2.name = "Game Viewport";
        viewportConfig2.openByDefault = true;
        viewportConfig2.clearColor = glm::vec4(0.15f, 0.1f, 0.1f, 1.0f);
        viewportConfig2.graphicsApi = m_project ? m_project->GetManifest().graphicsApi
                                                : m_engine.GetConfig().graphicsApi;
        viewportConfig2.sharedRenderDevice = m_engine.GetRenderDevice();
        if (m_project && m_project->GetManifest().runtimeUpscaler == assets::RuntimeUpscalerMode::Spatial)
            viewportConfig2.initialRenderScale = m_project->GetManifest().runtimeRenderScale;
        auto viewportPanel2 = new ViewportPanel(viewportConfig2, m_gameSceneRenderService.get());
        viewportPanel2->Initialize();
        m_panelManager.AddPanel(viewportPanel2);
        m_gameViewportPanel = viewportPanel2;

        auto inspectorPanel = new InspectorPanel(PanelConfig{"Inspector"});
        inspectorPanel->Initialize();
        m_panelManager.AddPanel(inspectorPanel);

        auto canvasEditorPanel = new CanvasEditorPanel(PanelConfig{"Canvas Editor", true});
        canvasEditorPanel->Initialize();
        m_panelManager.AddPanel(canvasEditorPanel);

        auto contentBrowserPanel = new ContentBrowserPanel(PanelConfig{"Content Browser"});
        contentBrowserPanel->Initialize();
        m_panelManager.AddPanel(contentBrowserPanel);
        m_contentBrowser = contentBrowserPanel;

        auto consolePanel = new ConsolePanel(PanelConfig{"Console"});
        consolePanel->Initialize();
        m_panelManager.AddPanel(consolePanel);

        auto materialEditorPanel = new MaterialEditorPanel(PanelConfig{"Material Editor", false});
        materialEditorPanel->Initialize();
        m_panelManager.AddPanel(materialEditorPanel);

        auto meshEditorPanel = new MeshEditorPanel(PanelConfig{"Mesh Editor", false});
        meshEditorPanel->Initialize();
        m_panelManager.AddPanel(meshEditorPanel);

        auto shaderGraphEditorPanel = new ShaderGraphEditorPanel(PanelConfig{"Shader Graph Editor", false});
        shaderGraphEditorPanel->Initialize();
        m_panelManager.AddPanel(shaderGraphEditorPanel);

        m_animationGraphEditor = new AnimationGraphEditorPanel(PanelConfig{"Animation Graph Editor", false});
        m_animationGraphEditor->Initialize();
        m_panelManager.AddPanel(m_animationGraphEditor);
        m_uiThemeEditor = new UIThemeEditorPanel(PanelConfig{"UI Theme Editor", false});
        m_uiThemeEditor->Initialize();
        m_panelManager.AddPanel(m_uiThemeEditor);

        auto sequencerEditorPanel = new SequencerEditorPanel(PanelConfig{"Sequencer Editor", false});
        sequencerEditorPanel->Initialize();
        m_panelManager.AddPanel(sequencerEditorPanel);

        auto animationClipEditorPanel = new AnimationClipEditorPanel(PanelConfig{"Animation Clip Editor", false});
        animationClipEditorPanel->Initialize();
        m_panelManager.AddPanel(animationClipEditorPanel);

        auto particleSystemEditorPanel = new ParticleSystemEditorPanel(PanelConfig{"Particle System Editor", false});
        particleSystemEditorPanel->Initialize();
        m_panelManager.AddPanel(particleSystemEditorPanel);

        auto qualitySettingsPanel = new QualitySettingsPanel(PanelConfig{"Quality Settings", false},
            [this](const render::GraphicsQuality &quality) {
                if (m_editorSceneRenderService) m_editorSceneRenderService->SetGraphicsQuality(quality);
            });
        m_panelManager.AddPanel(qualitySettingsPanel);

        m_lightingPanel = new LightingPanel(PanelConfig{"Lighting", false});
        m_panelManager.AddPanel(m_lightingPanel);
        m_autoAmbientReflections = EditorSettings::Get().GetBool(kAutoReflectionCapturesKey, true);
        m_ambientReflectionCount = std::clamp(EditorSettings::Get().GetInt(kReflectionCaptureCountKey, 4), 0, scene::kMaxIblCaptureVolumes);

        auto loadingScreenEditorPanel = new LoadingScreenEditorPanel(PanelConfig{"Loading Screen Editor", false});
        m_panelManager.AddPanel(loadingScreenEditorPanel);
        m_rmlDocumentEditor = new RmlDocumentEditorPanel(PanelConfig{"UI Document Editor", false});
        m_panelManager.AddPanel(m_rmlDocumentEditor);

        m_inputMappingEditor = new InputMappingEditorPanel(PanelConfig{"Input Mapping Editor", false});
        m_inputMappingEditor->Initialize();
        m_panelManager.AddPanel(m_inputMappingEditor);

        m_postProcessEditor = new PostProcessEditorPanel(PanelConfig{"Post Process Editor", false});
        m_postProcessEditor->Initialize();
        m_panelManager.AddPanel(m_postProcessEditor);

        m_terrainEditor = new TerrainEditorPanel(PanelConfig{"Terrain Editor", false});
        m_panelManager.AddPanel(m_terrainEditor);

        m_foliageEditor = new FoliageEditorPanel(PanelConfig{"Foliage Editor", false});
        m_foliageEditor->Initialize();
        m_panelManager.AddPanel(m_foliageEditor);

        auto profilerPanel = new ProfilerPanel(PanelConfig{"Profiler"}, &m_profiler, &m_panelManager, &renderScene);
        profilerPanel->Initialize();
        m_panelManager.AddPanel(profilerPanel);
        panelPhase.reset();
        // The first frames build the viewports' GPU resources: a load profile records them (written after the third).
        int profiledLoadFrames = 0;

        auto *windowHandle = static_cast<GLFWwindow *>(window.GetWindow());
        bool isEditorCameraLookActive = false;
        bool forceEditorCursorVisible = false;
        bool cursorOverrideShortcutWasDown = false;
        double lastEditorCameraCursorX = 0.0;
        double lastEditorCameraCursorY = 0.0;
        double restoreEditorCameraCursorX = 0.0;
        double restoreEditorCameraCursorY = 0.0;
        std::array<char, 256> projectNameBuffer{};
        std::array<char, 256> projectWindowTitleBuffer{};
        std::array<char, 512> projectScriptAssemblyBuffer{};
        std::string projectStartupScene;
        bool projectBuildUsedAssetsOnly = false;
        bool projectBuildShipping = false;
        assets::ProjectPackagingSettings projectPackaging;
        std::vector<std::string> projectBuildAlwaysInclude;
        assets::ProjectServerSettings projectServer;
        std::string projectLoadingScreen;
        int projectWindowWidth = 1280;
        int projectWindowHeight = 720;
        bool projectVSyncEnabled = true;
        render::rhi::DisplayOutputMode projectDisplayOutput = render::rhi::DisplayOutputMode::Sdr;
        render::rhi::DisplayOutputLuminance projectDisplayLuminance;
        int projectMaxFrameRate = 0;
        assets::RuntimeUpscalerMode projectRuntimeUpscaler = assets::RuntimeUpscalerMode::None;
        float projectRuntimeRenderScale = 1.0f;
        float projectRuntimeUpscaleSharpness = 0.25f;
        render::rhi::UpscalerQuality projectRuntimeUpscalerQuality = render::rhi::UpscalerQuality::Quality;
        render::RenderingSettings projectRendering;
        float projectEditorFontSize = m_panelManager.GetEditorFontSize();
        fonts::EditorFont projectEditorFont = m_panelManager.GetEditorFont();
        bool shouldOpenProjectSettingsPopup = false;
        enum class ProjectSettingsPage { General, Display, Rendering, Editor, Scripting, Build, Server };
        ProjectSettingsPage projectSettingsPage = ProjectSettingsPage::General;

        auto loadProjectSettingsDraft = [&]()
        {
            if (!m_project)
            {
                return;
            }

            m_project->RefreshAssetRegistry();
            const auto &manifest = m_project->GetManifest();
            projectStartupScene = manifest.startupScene;
            projectBuildUsedAssetsOnly = manifest.buildUsedAssetsOnly;
            projectBuildShipping = manifest.buildShipping;
            projectPackaging = manifest.packaging;
            projectBuildAlwaysInclude = manifest.buildAlwaysInclude;
            projectServer = manifest.server;
            projectLoadingScreen = manifest.loadingScreen;
            std::memset(projectNameBuffer.data(), 0, projectNameBuffer.size());
            std::memset(projectWindowTitleBuffer.data(), 0, projectWindowTitleBuffer.size());
            std::memset(projectScriptAssemblyBuffer.data(), 0, projectScriptAssemblyBuffer.size());

            const std::size_t projectNameLength = (std::min)(manifest.name.size(), projectNameBuffer.size() - 1);
            std::memcpy(projectNameBuffer.data(), manifest.name.c_str(), projectNameLength);

            const std::size_t windowTitleLength = (std::min)(manifest.windowTitle.size(), projectWindowTitleBuffer.size() - 1);
            std::memcpy(projectWindowTitleBuffer.data(), manifest.windowTitle.c_str(), windowTitleLength);

            const std::size_t scriptAssemblyLength = (std::min)(manifest.scriptAssembly.size(), projectScriptAssemblyBuffer.size() - 1);
            std::memcpy(projectScriptAssemblyBuffer.data(), manifest.scriptAssembly.c_str(), scriptAssemblyLength);

            projectWindowWidth = manifest.windowWidth;
            projectWindowHeight = manifest.windowHeight;
            projectVSyncEnabled = manifest.vSyncEnabled;
            projectDisplayOutput = manifest.displayOutput;
            projectDisplayLuminance = manifest.displayLuminance;
            projectMaxFrameRate = static_cast<int>(std::lround(manifest.maxFrameRate));
            projectRuntimeUpscaler = manifest.runtimeUpscaler;
            projectRuntimeRenderScale = manifest.runtimeRenderScale;
            projectRuntimeUpscaleSharpness = manifest.runtimeUpscaleSharpness;
            projectRuntimeUpscalerQuality = manifest.runtimeUpscalerQuality;
            projectRendering = manifest.rendering;
            projectEditorFontSize = manifest.editorFontSize;
            projectEditorFont = fonts::FromName(manifest.editorFont);
        };

        bool editorVSyncEnabled = m_project ? m_project->GetManifest().vSyncEnabled : false;
        static_cast<void>(m_engine.SetVSyncEnabled(editorVSyncEnabled));

        while (true)
        {
            // Keep processing native window messages without submitting editor
            // GPU work or running authoring/import polls during external captures.
            if (m_projectBenchmark.valid())
            {
                window.PollEvents();
                if (PollProjectBenchmark())
                {
                    glfwWaitEventsTimeout(0.05);
                    lastTime = std::chrono::high_resolution_clock::now();
                    continue;
                }
                lastTime = std::chrono::high_resolution_clock::now();
            }
            if (window.ShouldClose())
            {
                if (ConfirmContinueWithUnsavedChanges()) break;
                glfwSetWindowShouldClose(static_cast<GLFWwindow *>(window.GetWindow()), GLFW_FALSE);
            }
            const auto viewportUpscaler = m_project
                                               ? m_project->GetManifest().GetTemporalUpscalerOptions()
                                               : render::rhi::TemporalUpscalerOptions{};
            // Both hosted views should match the project's runtime image
            // reconstruction path. Their renderers retain independent history.
            // During play the game view follows the game's own choice (the
            // player's settings), as a built game's renderer does; the engine
            // drops that choice when play stops.
            const auto &gameUpscaler = m_engine.GetRuntimeTemporalUpscaler();
            viewportPanel->SetTemporalUpscalerOptions(viewportUpscaler);
            viewportPanel2->SetTemporalUpscalerOptions(gameUpscaler ? gameUpscaler->ApplyTo(viewportUpscaler)
                                                                    : viewportUpscaler);
            core::CpuTrace cpuTrace(m_profiler.IsRecording());
            std::optional<core::LoadProfile::Phase> loadFramePhase;
            if (profiledLoadFrames < 3)
                loadFramePhase.emplace("Editor frame " + std::to_string(++profiledLoadFrames), true);
            else if (profiledLoadFrames == 3)
            {
                ++profiledLoadFrames;
                (void)core::LoadProfile::Get().Write();
            }
            // The viewports render with the project's rendering settings, as the runtime does; the profiler can
            // override occlusion culling for the session.
            auto renderingSettings = m_project ? m_project->GetManifest().rendering : render::RenderingSettings{};
            if (m_profiler.occlusionOverride)
                renderingSettings.occlusionCulling = *m_profiler.occlusionOverride;
            if (m_editorSceneRenderService)
            {
                m_editorSceneRenderService->SetAmbientProbeDebugEnabled(true);
                m_editorSceneRenderService->SetGeometryDiagnosticMode(m_profiler.geometryDiagnosticMode);
                m_editorSceneRenderService->SetRenderingSettings(renderingSettings);
            }
            if (m_gameSceneRenderService)
            {
                m_gameSceneRenderService->SetGeometryDiagnosticMode(m_profiler.geometryDiagnosticMode);
                m_gameSceneRenderService->SetRenderingSettings(renderingSettings);
            }
            core::CpuScope frameScope("EditorLoop");
            auto currentTime = std::chrono::high_resolution_clock::now();
            const auto loadingSequence = m_engine.GetSceneLoading().Sequence();
            deltaTime = currentTime - lastTime;
            const float deltaSeconds = deltaTime.count();
            EditorFrameTimingStats frameTimingStats{};
            core::CpuScope eventsScope("PollEvents", core::CpuCategory::Other);
            const auto pollEventsStart = std::chrono::high_resolution_clock::now();
            window.PollEvents();
            UpdateAuthoring();
            RefreshPostProcessPresets();
            eventsScope.End();
            const auto pollEventsEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.eventPollingMs = std::chrono::duration<float, std::milli>(pollEventsEnd - pollEventsStart).count();
            frameTimingStats.mouseReports = window.GetLastPollMouseReports();
#ifdef _WIN32
            const auto threadCpuStart = threadCpuTicks();
            ULONG64 threadCyclesStart = 0;
            QueryThreadCycleTime(GetCurrentThread(), &threadCyclesStart);
#endif
            core::CpuScope profilingScope("Profiler.BeginFrame", core::CpuCategory::Other);
            const auto profilingBeginStart = std::chrono::high_resolution_clock::now();
            renderScene.BeginStatsFrame();
            profilingScope.End();
            const auto profilingBeginEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.profilingBeginMs = std::chrono::duration<float, std::milli>(profilingBeginEnd - profilingBeginStart).count();

            const bool isRuntimeRunning = m_engine.IsRuntimeRunning();
            const bool cursorOverrideShortcutDown = isRuntimeRunning &&
                                                    (glfwGetKey(windowHandle, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                                                     glfwGetKey(windowHandle, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS) &&
                                                    glfwGetKey(windowHandle, GLFW_KEY_F1) == GLFW_PRESS;
            if (cursorOverrideShortcutDown && !cursorOverrideShortcutWasDown)
            {
                forceEditorCursorVisible = true;
                m_statusMessage = "Cursor lock overridden. Disable it from Runtime > Force Show Cursor.";
            }
            cursorOverrideShortcutWasDown = cursorOverrideShortcutDown;
            if (!isRuntimeRunning)
            {
                forceEditorCursorVisible = false;
            }
            // Pausing hands the cursor back to the editor.
            window.SetCursorLockOverride(forceEditorCursorVisible || m_runtimePaused);
            if (!isRuntimeRunning)
            {
                window.SetCursorLocked(false);
            }

            viewportPanel->SetPanelControlsEnabled(true);
            viewportPanel->SetPlayState(GetPlayState());
            viewportPanel2->SetPlayState(GetPlayState());
            viewportPanel2->SetPanelControlsEnabled(!isRuntimeRunning);

            const auto viewportExtent = viewportPanel->GetOutputExtent();
            const auto viewport2Extent = viewportPanel2->GetOutputExtent();
            const auto editorViewportWidth = (std::max)(viewportExtent.width, 1);
            const auto editorViewportHeight = (std::max)(viewportExtent.height, 1);
            const auto gameViewportWidth = (std::max)(viewport2Extent.width, 1);
            const auto gameViewportHeight = (std::max)(viewport2Extent.height, 1);
            UpdateEditorCamera(m_editorCamera,
                               window,
                               windowHandle,
                               viewportPanel->IsViewportHovered(),
                               deltaSeconds,
                               isEditorCameraLookActive,
                               lastEditorCameraCursorX,
                               lastEditorCameraCursorY,
                               restoreEditorCameraCursorX,
                               restoreEditorCameraCursorY,
                               EditorSettings::Get().GetBool(kAltDragOrbitsKey, true),
                               [this] { return GetSpawnPointInView(); });
            viewportPanel->SetEditorMovementEnabled(isEditorCameraLookActive);
            auto shouldEnableRuntimeInput = [&]()
            {
                return m_engine.IsRuntimeRunning() &&
                       !isEditorCameraLookActive &&
                       (window.IsCursorLocked() ||
                        window.IsCursorLockRequested() ||
                        viewportPanel2->IsViewportFocused() ||
                        viewportPanel2->IsViewportHovered());
            };

            window.SetScriptInputEnabled(shouldEnableRuntimeInput());

            // The game view renders the same camera stack as a built game.
            auto gameCameraStack = m_scene ? scene::ResolveCameraStack(*m_scene) : scene::CameraStack{};
            auto *cameraComponent2 = gameCameraStack.base;
            const bool shouldRenderViewport1 = viewportPanel->ShouldRenderFrame();
            bool shouldRenderViewport2 = viewportPanel2->ShouldRenderFrame() && IsCameraActiveInScene(m_scene.get(), cameraComponent2);
            render::CameraData editorCameraData{};
            bool hasEditorCameraData = false;
            render::CameraData gameCameraData{};
            bool hasGameCameraData = false;

            if (shouldRenderViewport1)
            {
                const glm::mat4 editorCameraTransform = GetEditorCameraTransform(m_editorCamera);
                editorCameraData = m_editorCamera.camera.GetCameraDataForTransform(editorCameraTransform,
                                                                                   editorViewportWidth,
                                                                                   editorViewportHeight);
                editorCameraData.renderRuntimeUI = m_editorCamera.renderRuntimeUI;
                if (m_editorCamera.orthographic)
                {
                    const int safeEditorViewportHeight = editorViewportHeight > 1 ? editorViewportHeight : 1;
                    const float aspect = static_cast<float>(editorViewportWidth) / static_cast<float>(safeEditorViewportHeight);
                    const float halfHeight = m_editorCamera.orthographicSize > 0.01f ? m_editorCamera.orthographicSize : 0.01f;
                    editorCameraData.projection = glm::ortho(-halfHeight * aspect,
                                                             halfHeight * aspect,
                                                             -halfHeight,
                                                             halfHeight,
                                                             m_editorCamera.camera.GetFarPlane(),
                                                             m_editorCamera.camera.GetNearPlane());
                }
                hasEditorCameraData = true;
                viewportPanel->SetEditorCameraData(editorCameraData);
            }
            else
            {
                viewportPanel->ClearEditorCameraData();
            }

            if (shouldRenderViewport2 && cameraComponent2)
            {
                gameCameraData = cameraComponent2->GetCameraData(gameViewportWidth, gameViewportHeight);
                hasGameCameraData = true;
            }

            // A scene with baked lighting is likely to be baked: the baker's pipeline compiles in the background
            // meanwhile (about 3 s on first use), rather than in the first bake.
            if (!m_gpuLightmapBakerCreated && m_scene && !isRuntimeRunning && m_scene->GetBakedLighting())
                EnsureGpuLightmapBaker();
            if (!isRuntimeRunning)
                UpdateAutoBake();
            StartPendingLightingBake();
            // The GPU baker records its share of the work on this thread, between the editor's own frames.
            if (m_gpuLightmapBaker && m_gpuLightmapBaker->Busy())
                m_gpuLightmapBaker->PumpFrame();
            if (m_activeBakeTask && m_activeBakeTask->IsFinished() && m_scene)
                FinishLightingBake();

            const bool bakeTaskRunning = m_activeBakeTask && m_activeBakeTask->IsRunning();
            if (bakeTaskRunning)
            {
                m_statusMessage = m_activeBakeTask->GetStatusMessage();
            }
            // Whether a bake locks the scene this frame (IsSceneLockedByBake): an Auto Bake leaves it editable.
            const bool isBakeRunning = bakeTaskRunning && IsSceneLockedByBake();

            // Scene update

            core::CpuScope sceneScope("Scene.Update", core::CpuCategory::Other);
            const auto sceneUpdateStart = std::chrono::high_resolution_clock::now();
            frameTimingStats.editorSetupMs = std::chrono::duration<float, std::milli>(sceneUpdateStart - profilingBeginEnd).count();
            if (!isBakeRunning)
            {
                if (m_scene)
                {
                    if (!isRuntimeRunning)
                    {
                        std::vector<render::CameraData> submissionCullingCameras;
                        if (hasEditorCameraData)
                        {
                            submissionCullingCameras.push_back(editorCameraData);
                        }
                        if (hasGameCameraData)
                        {
                            submissionCullingCameras.push_back(gameCameraData);
                        }
                        renderScene.SetSubmissionCullingCameras(submissionCullingCameras);
                    }
                    else
                    {
                        renderScene.ClearSubmissionCullingCameras();

                        const glm::vec2 viewportMin = viewportPanel2->GetViewportMin();
                        const glm::vec2 viewportSize = viewportPanel2->GetViewportSize();
                        const auto gameExtent = viewportPanel2->GetOutputExtent();
                        const bool hasViewport = !gameExtent.IsEmpty() && viewportSize.x > 0.0f && viewportSize.y > 0.0f;
                        // Scene updates precede ImGui::NewFrame. IO.MousePos still
                        // belongs to the previous UI frame here; sample GLFW now.
                        double cursorX = 0, cursorY = 0;
                        glfwGetCursorPos(windowHandle, &cursorX, &cursorY);
                        glm::vec2 windowOrigin(0.0f);
                        if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
                        {
                            int windowX = 0, windowY = 0;
                            glfwGetWindowPos(windowHandle, &windowX, &windowY);
                            cursorX += windowX; cursorY += windowY;
                            windowOrigin = glm::vec2(windowX, windowY);
                        }
                        const ImVec2 mouse(static_cast<float>(cursorX), static_cast<float>(cursorY));
                        const glm::vec2 normalizedMouse = hasViewport
                                                              ? glm::vec2((mouse.x - viewportMin.x) / viewportSize.x,
                                                                          (mouse.y - viewportMin.y) / viewportSize.y)
                                                              : glm::vec2(-1.0f);
                        const bool pointerInside = hasViewport && viewportPanel2->IsViewportHovered() &&
                                                   normalizedMouse.x >= 0.0f && normalizedMouse.x <= 1.0f &&
                                                   normalizedMouse.y >= 0.0f && normalizedMouse.y <= 1.0f;
                        const glm::vec2 canvasSize = hasViewport
                                                         ? glm::vec2(static_cast<float>(gameExtent.width),
                                                                     static_cast<float>(gameExtent.height))
                                                         : glm::vec2(0.0f);
                        const glm::vec2 canvasMouse(normalizedMouse.x * canvasSize.x,
                                                    (1.0f - normalizedMouse.y) * canvasSize.y);
                        m_scene->SetRuntimeUIInputOverride(canvasSize, canvasMouse, pointerInside,
                            glm::vec4(viewportMin - windowOrigin, viewportSize));
                    }
                    // Per-component and per-script timing costs frame time; only the profiler reads it.
                    m_scene->SetDetailedTimingEnabled(m_profiler.IsRecording() || (profilerPanel && profilerPanel->IsOpen()));
                    m_scene->SetRuntimePaused(m_runtimePaused);
                    // Terrain worlds stream around the editor's camera while the game is not running.
                    scene::TerrainWorldComponent::SetEditorViewer(m_editorCamera.position);
                    m_scene->SetSimulationDetail(m_engine.GetRhiRenderService().GetGraphicsQuality().GetSimulationDetail());
                    m_scene->Update(deltaTime.count());
                    const auto &sceneTimingStats = m_scene->GetUpdateTimingStats();
                    frameTimingStats.scenePreparationMs = sceneTimingStats.preparationMs;
                    frameTimingStats.sceneRuntimeUiMs = sceneTimingStats.runtimeUiMs;
                    frameTimingStats.sceneComponentsMs = sceneTimingStats.componentsMs;
                    frameTimingStats.sceneLateScriptsMs = sceneTimingStats.lateScriptsMs;
                    frameTimingStats.sceneAudioMs = sceneTimingStats.audioMs;
                    frameTimingStats.componentTimings = sceneTimingStats.componentTimings;
                    frameTimingStats.animationTimings = sceneTimingStats.animationTimings;
                    frameTimingStats.scriptUpdateTimings = sceneTimingStats.scriptUpdateTimings;
                    frameTimingStats.scriptLateUpdateTimings = sceneTimingStats.scriptLateUpdateTimings;
                    frameTimingStats.sceneRenderSubmissionMs = sceneTimingStats.renderSubmissionMs;
                    frameTimingStats.sceneMeshSubmissionMs = sceneTimingStats.meshSubmissionMs;
                    frameTimingStats.sceneTerrainSubmissionMs = sceneTimingStats.terrainSubmissionMs;
                    frameTimingStats.sceneFoliageSubmissionMs = sceneTimingStats.foliageSubmissionMs;
                    frameTimingStats.scenePhysicsMs = sceneTimingStats.physicsMs;
                }
                if (isRuntimeRunning)
                {
                    if (m_engine.ConsumeApplicationQuitRequest())
                    {
                        StopEditorRuntime();
                    }
                }
            }
            sceneScope.End();
            const auto sceneUpdateEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.sceneUpdateMs = std::chrono::duration<float, std::milli>(sceneUpdateEnd - sceneUpdateStart).count();

            // Scripts may destroy the active camera or replace the entire scene
            // during Update. Any component pointer captured before Update is stale.
            gameCameraStack = m_scene ? scene::ResolveCameraStack(*m_scene) : scene::CameraStack{};
            cameraComponent2 = gameCameraStack.base;
            shouldRenderViewport2 = viewportPanel2->ShouldRenderFrame() &&
                                    IsCameraActiveInScene(m_scene.get(), cameraComponent2);

            if (!isBakeRunning && m_scene && !m_pendingIblCaptureEntities.empty())
            {
                // One six-face capture per frame keeps large batches responsive.
                const std::array pendingCaptures{m_pendingIblCaptureEntities.front()};
                m_pendingIblCaptureEntities.erase(m_pendingIblCaptureEntities.begin());
                for (const auto entityId : pendingCaptures)
                {
                    auto *entity = m_scene->FindEntityByID(entityId);
                    auto *iblCaptureComponent = entity ? entity->GetComponent<scene::IblCaptureComponent>() : nullptr;
                    if (!entity || !entity->IsActive() || !iblCaptureComponent || !iblCaptureComponent->IsEnabled())
                    {
                        continue;
                    }

                    const auto *previousTexture = iblCaptureComponent->GetCaptureTexture();
                    auto previousVolumes = m_scene->GetIblCaptureVolumes();
                    bool storedCapturePixels = false;
                    if (m_editorSceneRenderService && m_editorSceneRenderService->IsInitialized())
                    {
                        auto pixels = m_editorSceneRenderService->CaptureIbl(entity->GetWorldPosition(),
                            iblCaptureComponent->GetResolution(), iblCaptureComponent->GetFarPlane(),
                            renderScene.GetSceneRenderCommandView(), *m_scene);
                        storedCapturePixels = iblCaptureComponent->SetCapturePixels(pixels);
                    }
                    if (!storedCapturePixels)
                    {
                        m_statusMessage = "IBL capture failed; previous capture retained.";
                        continue;
                    }
                    iblCaptureComponent->ClearDirty();
                    // Replace borrowers before the next draw; preserve other authored volumes.
                    m_scene->ClearIblCaptureVolumes();
                    bool replaced = false;
                    for (auto &volume : previousVolumes)
                    {
                        if (previousTexture && volume.environmentMapTexture == previousTexture)
                        {
                            volume = iblCaptureComponent->BuildCaptureVolume();
                            replaced = true;
                        }
                        m_scene->AddIblCaptureVolume(std::move(volume));
                    }
                    if (!replaced) m_scene->AddIblCaptureVolume(iblCaptureComponent->BuildCaptureVolume());
                    m_statusMessage = storedCapturePixels ? "IBL capture complete." : "IBL capture complete, but could not store pixels.";
                }
            }

            if (m_saveAfterAmbientCaptures && m_pendingIblCaptureEntities.empty() && m_scene) {
                m_saveAfterAmbientCaptures = false;
                if (!m_scene->GetFilePath().empty()) {
                    SaveAutoBakedLighting(); // the scene names only saved lighting files
                    std::string error;
                    if (scene::SceneSerializer::Save(*m_scene, m_scene->GetFilePath(), &error)) MarkSceneClean();
                    else m_statusMessage += " " + error;
                }
            }
            std::unique_ptr<scene::ScopedTimelinePose> timelinePose;
            if (m_scene && !isBakeRunning && !m_engine.IsRuntimeRunning())
            {
                timelinePose = m_timelinePreview.RenderPose(*m_scene, deltaSeconds);
                if (timelinePose)
                {
                    renderScene.ClearRenderCommands();
                    m_scene->SubmitRenderCommands();
                }
            }
            else m_timelinePreview.Stop();

            core::CpuScope viewportScope("Viewport.Render", core::CpuCategory::Rendering);
            const auto viewportRenderStart = std::chrono::high_resolution_clock::now();
            // Render textures are drawn once and shared by both viewports, which
            // use the same device whenever a project selects the RHI path.
            // The game preview follows scripts during play; the editing view
            // retains its selected preview quality. Restore preview quality on stop.
            if (m_gameSceneRenderService)
                m_gameSceneRenderService->SetRuntimeGraphicsQuality(m_engine.IsRuntimeRunning()
                    ? std::optional(m_engine.GetRhiRenderService().GetGraphicsQuality()) : std::nullopt);
            // An empty pass also expires the previous frame's skinning lease
            // when texture cameras are disabled or the game view was hidden.
            if (m_scene)
            {
                auto *textureService = m_gameSceneRenderService && m_gameSceneRenderService->IsInitialized()
                    ? m_gameSceneRenderService.get()
                    : m_editorSceneRenderService && m_editorSceneRenderService->IsInitialized()
                        ? m_editorSceneRenderService.get() : nullptr;
                if (textureService)
                {
                    if (!m_renderTextureViews)
                        m_renderTextureViews = std::make_unique<scene::RenderTextureViewBuilder>();
                    const auto views = m_renderTextureViews->Build(*m_scene, gameCameraStack.textureCameras,
                                                                   renderScene.GetSceneRenderCommandView());
                    textureService->RenderTextures(views, m_scene.get());
                }
            }
            if (shouldRenderViewport1)
            {
                ++frameTimingStats.renderedViewportCount;
                frameTimingStats.editorViewportWidth = editorViewportWidth;
                frameTimingStats.editorViewportHeight = editorViewportHeight;
                // What the scene renders at: the panel scaled by its render scale (Supersample renders 2.25x).
                frameTimingStats.renderedViewportPixels +=
                    static_cast<std::uint64_t>((std::max)(viewportPanel->GetRenderExtent().width, 0)) *
                    static_cast<std::uint64_t>((std::max)(viewportPanel->GetRenderExtent().height, 0));
                std::vector<render::IPostProcessEffect *> editorPostProcessEffects;
                editorPostProcessEffects.reserve(m_editorCamera.GetPostProcessEffects().size());
                for (const auto &effect : m_editorCamera.GetPostProcessEffects())
                {
                    editorPostProcessEffects.push_back(effect.get());
                }

                renderScene.PrepareVisibleRenderCommands(editorCameraData, editorViewportHeight,
                    m_editorSceneRenderService ? m_editorSceneRenderService->GetGraphicsQuality().GetViewDetail()
                                               : render::ViewDetail{});
                viewportPanel->RenderRhiFrame(editorCameraData, renderScene.GetVisibleRenderCommandView(),
                                              renderScene.GetSceneRenderCommandView(),
                                              editorPostProcessEffects);
            }
            else
            {
                viewportPanel->ClearFrame();
                viewportPanel->ClearEditorCameraData();
            }

            if (shouldRenderViewport2 && cameraComponent2)
            {
                ++frameTimingStats.renderedViewportCount;
                frameTimingStats.gameViewportWidth = gameViewportWidth;
                frameTimingStats.gameViewportHeight = gameViewportHeight;
                // What the scene renders at: the panel scaled by its render scale (Supersample renders 2.25x).
                frameTimingStats.renderedViewportPixels +=
                    static_cast<std::uint64_t>((std::max)(viewportPanel2->GetRenderExtent().width, 0)) *
                    static_cast<std::uint64_t>((std::max)(viewportPanel2->GetRenderExtent().height, 0));
                viewportPanel2->RenderFrame(*cameraComponent2, gameCameraStack.overlays);
            }
            else
            {
                viewportPanel2->ClearFrame();
            }
            viewportScope.End();
            const auto viewportRenderEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.viewportRenderMs = std::chrono::duration<float, std::milli>(viewportRenderEnd - viewportRenderStart).count();
            // Match the last rendered viewport, just like the device's Scene
            // submission. The editor renderer may be idle while playing.
            auto *profiledSceneService = shouldRenderViewport2 && cameraComponent2
                ? m_gameSceneRenderService.get() : m_editorSceneRenderService.get();
            if (profiledSceneService && profiledSceneService->GetRenderDevice())
            {
                frameTimingStats.rhiTimingStats = profiledSceneService->GetRenderDevice()->GetTimingStats("Scene");
                frameTimingStats.rhiSceneTimingStats = profiledSceneService->GetTimingStats();
            }

            timelinePose.reset(); // Authoring state is restored before any UI, save or history work.
            renderScene.ClearRenderCommands();

            // UI

            loadingScreenEditorPanel->PreparePreview();
            m_rmlDocumentEditor->PreparePreview();
            canvasEditorPanel->PreparePreview();
            core::CpuScope uiScope("Editor.UI", core::CpuCategory::UI);
            const auto editorUiStart = std::chrono::high_resolution_clock::now();

            // Reserve controller input for the game throughout play mode, even
            // when an editor window has focus or the cursor is unlocked.
            if (m_engine.IsRuntimeRunning())
                ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
            else
                ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            m_panelManager.BeginPanelUpdate();
            const auto editorChromeStart = std::chrono::high_resolution_clock::now();

            m_commands.BeginFrame();
            BindEditorCommands(isRuntimeRunning, profilerPanel);

            // Title bar and main menu, tinted while playing so play mode is hard to miss.
            auto &titleBar = m_panelManager.GetTitleBar();
            titleBar.SetTint(PlayModeToolbar::GetAccent(GetPlayState()));
            if (titleBar.BeginMenuBar())
            {
                if (ConsumeMaterialEditorOpenRequest())
                {
                    materialEditorPanel->SetOpen(true);
                }
                if (ConsumeMeshEditorOpenRequest())
                {
                    meshEditorPanel->SetOpen(true);
                }
                if (ConsumeShaderGraphEditorOpenRequest())
                {
                    shaderGraphEditorPanel->SetOpen(true);
                }
                if (ConsumeAnimationGraphEditorOpenRequest())
                {
                    m_animationGraphEditor->SetOpen(true);
                }
                if (ConsumeSequencerEditorOpenRequest())
                    sequencerEditorPanel->SetOpen(true);
                if (ConsumeAnimationClipEditorOpenRequest())
                    animationClipEditorPanel->SetOpen(true);
                if (ConsumeParticleSystemEditorOpenRequest())
                {
                    particleSystemEditorPanel->SetOpen(true);
                }
                if (m_openLoadingScreenEditorRequested)
                { loadingScreenEditorPanel->SetOpen(true); m_openLoadingScreenEditorRequested = false; }
                if (ConsumeInputMappingEditorOpenRequest())
                    m_inputMappingEditor->SetOpen(true);
                if (ConsumePostProcessEditorOpenRequest())
                    m_postProcessEditor->SetOpen(true);

                const auto newProject = [&](const std::string &templateId = "pluto.empty")
                {
                    if (ConfirmContinueWithUnsavedChanges())
                    {
                        const std::string projectPath = BrowseSavePath(kProjectFileFilter, kDefaultProjectFileName, "plutoproject");
                        if (!projectPath.empty())
                        {
                            CreateProjectAtPath(projectPath, templateId);
                        }
                    }
                };
                const auto openProject = [&]()
                {
                    if (ConfirmContinueWithUnsavedChanges())
                    {
                        const std::string projectPath = BrowseOpenPath(kProjectFileFilter);
                        if (!projectPath.empty())
                        {
                            LoadProjectFromPath(projectPath);
                        }
                    }
                };
                const auto saveProject = [&]()
                {
                    SaveProjectToDisk();
                };
                const auto buildProject = [&]()
                {
                    const std::string suggestedPath = GetDefaultExportExecutablePath().empty()
                                                          ? std::string(kRuntimeExecutableName)
                                                          : GetDefaultExportExecutablePath().string();
                    const std::string exportPath = BrowseSavePath(kExecutableFileFilter, suggestedPath,
#ifdef _WIN32
                                                                      "exe"
#else
                                                                      nullptr
#endif
                    );
                    if (!exportPath.empty())
                    {
                        BuildProjectToPath(exportPath);
                    }
                };
                const auto buildAndRunProject = [&]()
                {
                    const std::string suggestedPath = GetDefaultExportExecutablePath().empty()
                                                          ? std::string(kRuntimeExecutableName)
                                                          : GetDefaultExportExecutablePath().string();
                    const std::string exportPath = BrowseSavePath(kExecutableFileFilter, suggestedPath,
#ifdef _WIN32
                                                                      "exe"
#else
                                                                      nullptr
#endif
                    );
                    if (!exportPath.empty())
                    {
                        BuildAndRunProjectToPath(exportPath);
                    }
                };
                const auto newScene = [&]()
                {
                    if (ConfirmContinueWithUnsavedChanges())
                    {
                        RememberSceneEditorCamera();
                        SetScene(CreateEmptyScene());
                        m_sceneHistory.Clear();
                        MarkSceneDirty();
                        m_statusMessage = "Created new scene";
                        Log(ConsoleSeverity::Info, m_statusMessage);
                    }
                };
                const auto openScene = [&]()
                {
                    const std::string filePath = BrowseOpenPath(kSceneFileFilter);
                    if (!filePath.empty())
                    {
                        OpenSceneFromPath(filePath);
                    }
                };
                const auto saveScene = [&]()
                {
                    if (m_scene)
                    {
                        std::string savePath = m_scene->GetFilePath();
                        if (savePath.empty())
                        {
                            savePath = BrowseSavePath(kSceneFileFilter,
                                                          m_project ? GetDefaultProjectScenePath().string() : std::string("scene.plutoscene"),
                                                          "plutoscene");
                        }

                        if (!savePath.empty())
                        {
                            SaveSceneToPath(savePath);
                        }
                    }
                };
                const auto saveSceneAs = [&]()
                {
                    if (m_scene)
                    {
                        const std::string suggestedPath = m_scene->GetFilePath().empty() ? "scene.plutoscene" : m_scene->GetFilePath();
                        const std::string savePath = BrowseSavePath(kSceneFileFilter, suggestedPath, "plutoscene");
                        if (!savePath.empty())
                        {
                            SaveSceneToPath(savePath);
                        }
                    }
                };

                // Menu clicks, keyboard shortcuts and the command palette run the same actions.
                {
                    const bool canEditFiles = !isBakeRunning;
                    m_commands.Bind("file.newProject", [&] { newProject(); }, canEditFiles);
                    m_commands.Bind("file.openProject", [&] { openProject(); }, canEditFiles);
                    m_commands.Bind("file.save", [&] { if (!SaveFocusedDocument()) saveProject(); }, canEditFiles && m_project);
                    m_commands.Bind("file.newScene", [&] { newScene(); }, canEditFiles);
                    m_commands.Bind("file.openScene", [&] { openScene(); }, canEditFiles);
                    m_commands.Bind("file.saveScene", [&] { saveScene(); }, canEditFiles && m_scene);
                    m_commands.Bind("file.saveSceneAs", [&] { saveSceneAs(); }, canEditFiles && m_scene);
                    m_commands.Bind("build.build", [&] { buildProject(); }, canEditFiles && m_project);
                    m_commands.Bind("build.buildAndRun", [&] { buildAndRunProject(); }, canEditFiles && m_project);
                }
                DispatchEditorCommands();

                const bool hasProject = m_project != nullptr;
                const auto panelToggle = [](const char *label, Panel *panel)
                {
                    if (ImGui::MenuItem(label, nullptr, panel->IsOpen())) panel->SetOpen(!panel->IsOpen());
                };

                if (ImGui::BeginMenu("File"))
                {
                    ImGui::BeginDisabled(isBakeRunning);
                    if (ImGui::MenuItem("New Project...", m_commands.GetShortcutText("file.newProject").c_str()))
                    {
                        newProject();
                    }
                    if (ImGui::BeginMenu("New Project from Template"))
                    {
                        for (const auto &entry : m_authoring.List(AuthoringRegistry::Kind::ProjectTemplate))
                        {
                            if (ImGui::MenuItem(entry.label.c_str())) newProject(entry.id);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.description.c_str());
                        }
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Open Project...", m_commands.GetShortcutText("file.openProject").c_str()))
                    {
                        openProject();
                    }
                    std::filesystem::path recentProjectToOpen;
                    if (ImGui::BeginMenu("Open Recent", !m_recentProjects.empty()))
                    {
                        for (const auto &recentProject : m_recentProjects)
                        {
                            const std::string label = recentProject.filename().string() + "##" + recentProject.string();
                            if (ImGui::MenuItem(label.c_str()))
                                recentProjectToOpen = recentProject;
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("%s", recentProject.string().c_str());
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Clear Recent Projects"))
                        {
                            m_recentProjects.clear();
                            SaveRecentProjects();
                        }
                        ImGui::EndMenu();
                    }
                    if (!recentProjectToOpen.empty() && ConfirmContinueWithUnsavedChanges())
                        LoadProjectFromPath(recentProjectToOpen);
                    if (ImGui::MenuItem("Save Project", m_commands.GetShortcutText("file.save").c_str(), false, hasProject))
                    {
                        saveProject();
                    }

                    ImGui::Separator();
                    if (ImGui::MenuItem("New Scene", m_commands.GetShortcutText("file.newScene").c_str()))
                    {
                        newScene();
                    }
                    if (ImGui::MenuItem("Open Scene...", m_commands.GetShortcutText("file.openScene").c_str()))
                    {
                        openScene();
                    }
                    if (ImGui::MenuItem("Save Scene", m_commands.GetShortcutText("file.saveScene").c_str()))
                    {
                        saveScene();
                    }
                    if (ImGui::MenuItem("Save Scene As...", m_commands.GetShortcutText("file.saveSceneAs").c_str()))
                    {
                        saveSceneAs();
                    }

                    ImGui::Separator();
                    if (ImGui::MenuItem("Project Settings...", nullptr, false, hasProject))
                    {
                        loadProjectSettingsDraft();
                        shouldOpenProjectSettingsPopup = true;
                    }
                    if (ImGui::MenuItem("Autosave and Recovery...", nullptr, false, hasProject))
                        m_showSceneRecovery = true;
                    ImGui::EndDisabled();

                    ImGui::Separator();
                    if (ImGui::MenuItem("Exit"))
                    {
                        if (ConfirmContinueWithUnsavedChanges())
                        {
                            window.RequestClose();
                        }
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Edit"))
                {
                    if (ImGui::MenuItem("Undo", m_commands.GetShortcutText("edit.undo").c_str(), false, CanUndo()))
                    {
                        Undo();
                    }
                    if (ImGui::MenuItem("Redo", m_commands.GetShortcutText("edit.redo").c_str(), false, CanRedo()))
                    {
                        Redo();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Drop Selection onto Ground...", nullptr, false,
                                        GetSelectedEntity() && !m_engine.IsRuntimeRunning() && !isBakeRunning))
                        m_showGroundPlacement = true;
                    ImGui::Separator();
                    if (ImGui::MenuItem("Preferences...", m_commands.GetShortcutText("editor.preferences").c_str()))
                        m_showPreferences = true;
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Window"))
                {
                    panelToggle("Editor Viewport", viewportPanel);
                    panelToggle("Game Viewport", viewportPanel2);
                    if (ImGui::MenuItem("Fullscreen Game Viewport", m_commands.GetShortcutText("view.gameViewportFullscreen").c_str(),
                                        viewportPanel2->IsFullscreen()))
                        viewportPanel2->ToggleFullscreen();
                    panelToggle("Scene Hierarchy", sceneHierarchyPanel);
                    panelToggle("Inspector", inspectorPanel);
                    panelToggle("Content Browser", contentBrowserPanel);
                    panelToggle("Console", consolePanel);
                    ImGui::Separator();
                    if (ImGui::BeginMenu("Asset Editors"))
                    {
                        panelToggle("Material Editor", materialEditorPanel);
                        panelToggle("Mesh Editor", meshEditorPanel);
                        panelToggle("Shader Graph Editor", shaderGraphEditorPanel);
                        ImGui::Separator();
                        panelToggle("Animation Graph Editor", m_animationGraphEditor);
                        panelToggle("Animation Clip Editor", animationClipEditorPanel);
                        panelToggle("Sequencer Editor", sequencerEditorPanel);
                        panelToggle("Particle System Editor", particleSystemEditorPanel);
                        panelToggle("Foliage Editor", m_foliageEditor);
                        ImGui::Separator();
                        panelToggle("Canvas Editor", canvasEditorPanel);
                        panelToggle("UI Document Editor", m_rmlDocumentEditor);
                        panelToggle("UI Theme Editor", m_uiThemeEditor);
                        panelToggle("Loading Screen Editor", loadingScreenEditorPanel);
                        panelToggle("Input Mapping Editor", m_inputMappingEditor);
                        panelToggle("Post Process Editor", m_postProcessEditor);
                        ImGui::EndMenu();
                    }
                    if (ImGui::BeginMenu("Tools"))
                    {
                        panelToggle("Profiler", profilerPanel);
                        panelToggle("Quality Settings", qualitySettingsPanel);
                        panelToggle("Lighting", m_lightingPanel);
                        ImGui::MenuItem("Viewport Bookmarks", nullptr, &m_showViewportBookmarks);
                        if (ImGui::MenuItem("Debug Drawing...")) OpenDebugDrawControls();
                        if (bool verifyUndo = m_sceneHistory.IsVerificationEnabled();
                            ImGui::MenuItem("Verify Scene Undo", nullptr, &verifyUndo))
                            m_sceneHistory.SetVerificationEnabled(verifyUndo);
                        ImGui::SetItemTooltip("Compares the whole scene against every undo step and logs any difference. Slow: for finding edits that undo misses.");
                        ImGui::EndMenu();
                    }
                    ImGui::Separator();
                    if (ImGui::BeginMenu("Theme"))
                    {
                        RenderEditorThemeMenu();
                        ImGui::Separator();
                        if (ImGui::MenuItem("Customize..."))
                            m_showPreferences = true;
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Reset Layout"))
                    {
                        for (Panel *panel : {static_cast<Panel *>(viewportPanel), static_cast<Panel *>(viewportPanel2),
                                             static_cast<Panel *>(sceneHierarchyPanel), static_cast<Panel *>(inspectorPanel),
                                             static_cast<Panel *>(contentBrowserPanel), static_cast<Panel *>(consolePanel)})
                            panel->SetOpen(true);
                        m_panelManager.ResetLayout();
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Scene"))
                {
                    ImGui::BeginDisabled(isBakeRunning);
                    if (ImGui::MenuItem("Update Prefab Instances in All Scenes", nullptr, false, m_project && !m_engine.IsRuntimeRunning()))
                        UpdatePrefabInstancesInAllScenes();
                    ImGui::SetItemTooltip("Rebuilds instances whose prefab changed in every scene file, keeping their overrides.\n"
                                          "Scenes update automatically when opened; use this before a build.");
                    ImGui::Separator();
                    ImGui::EndDisabled();
                    // Lighting stays usable during a bake: it is where the bake is cancelled.
                    if (ImGui::BeginMenu("Lighting", m_scene != nullptr))
                    {
                        const bool bakeBusy = IsLightingBakeBusy();
                        if (bakeBusy)
                        {
                            if (ImGui::MenuItem("Cancel Bake"))
                                CancelLightingBake();
                        }
                        else
                        {
                            if (ImGui::MenuItem("Bake Lighting", m_commands.GetShortcutText("lighting.bake").c_str(), false, !m_engine.IsRuntimeRunning()))
                                RequestLightingBake(LightingBakeScope::Everything);
                            ImGui::SetItemTooltip("Bakes lightmaps, probe volumes and reflection captures, then saves the scene.");
                            if (ImGui::MenuItem("Bake Probes Only", nullptr, false, !m_engine.IsRuntimeRunning()))
                                RequestLightingBake(LightingBakeScope::ProbesOnly);
                            ImGui::SetItemTooltip("Re-bakes the probes that light moving objects and keeps the lightmaps.");
                        }
                        ImGui::Separator();
                        if (ImGui::MenuItem("Lighting Panel..."))
                            OpenLightingPanel();
                        ImGui::SetItemTooltip("Bake status, problems to fix, quality and what the bake includes.");
                        ImGui::EndMenu();
                    }
                    ImGui::BeginDisabled(isBakeRunning);
                    if (ImGui::MenuItem("Bake Top-Down Map", nullptr, false, m_scene != nullptr && hasProject))
                    {
                        // Outline map from solid box colliders, for minimaps (Gameplay.MapLayout).
                        const std::filesystem::path scenePath = m_scene->GetFilePath();
                        const std::string mapName = scenePath.empty() ? std::string("Untitled") : scenePath.stem().string();
                        const auto result = scene::BakeTopDownMap(*m_scene);
                        scene::MapBakeOutput output;
                        std::string bakeError;
                        if (scene::SaveMapBake(*m_project, result, mapName, "Maps", &output, &bakeError))
                        {
                            m_statusMessage = "Baked map " + output.layoutReference + " (" + result.message + ").";
                            Log(ConsoleSeverity::Info, m_statusMessage);
                        }
                        else
                        {
                            m_statusMessage = "Map bake failed: " + bakeError;
                            Log(ConsoleSeverity::Error, m_statusMessage);
                        }
                    }
                    ImGui::Separator();
                    RenderAuthoringMenuItems();
                    ImGui::EndDisabled();
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Build"))
                {
                    ImGui::BeginDisabled(isBakeRunning || !hasProject);
                    if (ImGui::MenuItem("Build Project...", m_commands.GetShortcutText("build.build").c_str()))
                    {
                        buildProject();
                    }
                    if (ImGui::MenuItem("Build and Run Project...", m_commands.GetShortcutText("build.buildAndRun").c_str()))
                    {
                        buildAndRunProject();
                    }
                    if (ImGui::MenuItem("Run Test Build"))
                    {
                        RunTestBuild();
                    }
                    if (ImGui::MenuItem("Create Patch..."))
                    {
                        CreatePatch();
                    }
                    ImGui::Separator();
                    if (ImGui::BeginMenu("Dedicated Server"))
                    {
                        if (ImGui::MenuItem("Build")) BuildServer(false);
                        if (ImGui::MenuItem("Build and Run")) BuildServer(true);
                        if (ImGui::MenuItem("Run Last Build")) RunServerBuild();
                        ImGui::EndMenu();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Project Validation..."))
                        m_showProjectValidation = true;
                    RenderProjectBenchmarkMenu();
                    ImGui::EndDisabled();
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Play"))
                {
                    const bool canRunRuntime = m_scene != nullptr;
                    const bool runtimeRunning = m_engine.IsRuntimeRunning();
                    if (ImGui::MenuItem("Play", m_commands.GetShortcutText("play.play").c_str(), false, canRunRuntime && !runtimeRunning))
                    {
                        m_pendingRuntimeStart = true;
                    }
                    if (ImGui::MenuItem("Stop", m_commands.GetShortcutText("play.stop").c_str(), false, runtimeRunning))
                    {
                        StopEditorRuntime();
                        forceEditorCursorVisible = false;
                        window.SetCursorLockOverride(false);
                        window.SetScriptInputEnabled(false);
                        window.SetCursorLocked(false);
                    }
                    if (ImGui::MenuItem("Stop and Keep Changes...", nullptr, false, runtimeRunning && !m_runtimeSceneReplaced))
                    {
                        StopEditorRuntime(true);
                        forceEditorCursorVisible = false;
                    }
                    if (runtimeRunning && m_runtimeSceneReplaced)
                        ImGui::SetItemTooltip("Keeping changes is unavailable after replacing the play scene.");
                    if (ImGui::MenuItem("Pause", m_commands.GetShortcutText("play.pause").c_str(), m_runtimePaused, runtimeRunning))
                        SetRuntimePaused(!m_runtimePaused);
                    if (ImGui::MenuItem("Step Frame", m_commands.GetShortcutText("play.step").c_str(), false, runtimeRunning && m_runtimePaused))
                        StepRuntime();
                    ImGui::Separator();
                    if (ImGui::BeginMenu("Simulation Speed", canRunRuntime))
                    {
                        constexpr std::array<float, 6> timeScales{0.0f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f};
                        constexpr std::array<const char *, 6> timeScaleLabels{"Paused", "0.25x", "0.5x", "1x", "2x", "4x"};
                        for (std::size_t index = 0; index < timeScales.size(); ++index)
                        {
                            const bool selected = std::abs(m_scene->GetTimeScale() - timeScales[index]) < 0.001f;
                            if (ImGui::MenuItem(timeScaleLabels[index], nullptr, selected))
                            {
                                m_scene->SetTimeScale(timeScales[index]);
                            }
                        }
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Force Show Cursor", "Shift+F1", forceEditorCursorVisible, runtimeRunning))
                    {
                        forceEditorCursorVisible = !forceEditorCursorVisible;
                        window.SetCursorLockOverride(forceEditorCursorVisible);
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Scripts"))
                {
                    ImGui::BeginDisabled(!hasProject || IsRuntimeExportProject());
                    if (ImGui::MenuItem("Build Scripts"))
                    {
                        BuildProjectScripts();
                    }
                    if (ImGui::MenuItem("Reload Script Assembly"))
                    {
                        std::string scriptErrorMessage;
                        if (ReloadProjectScriptAssembly(&scriptErrorMessage))
                        {
                            m_statusMessage = "Reloaded script assembly.";
                        }
                        else
                        {
                            m_statusMessage = scriptErrorMessage.empty() ? "Failed to reload script assembly." : scriptErrorMessage;
                        }
                    }
                    ImGui::EndDisabled();
                    ImGui::Separator();
                    if (ImGui::MenuItem("Automatically Build Changed Scripts", nullptr, &m_autoBuildScripts))
                    {
                        m_scriptWatch.Reset();
                        m_nextScriptScan = {};
                    }
                    ImGui::MenuItem("Script Build Diagnostics", nullptr, &m_showScriptBuildDiagnostics);
                    if (hasProject && IsRuntimeExportProject())
                    {
                        ImGui::Separator();
                        ImGui::TextDisabled("Open the source project to edit or build scripts.");
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Help"))
                {
                    if (ImGui::MenuItem("Command Palette...", m_commands.GetShortcutText("editor.commandPalette").c_str()))
                        m_openCommandPalette = true;
                    if (ImGui::MenuItem("Keyboard Shortcuts..."))
                    {
                        SelectKeyboardPreferencesPage();
                        m_showPreferences = true;
                    }
                    ImGui::EndMenu();
                }

                titleBar.EndMenus();
                ApplyPlayModeActions(PlayModeToolbar::Draw(GetPlayState(), m_scene != nullptr));
                titleBar.AddInteractiveItem();
                titleBar.Status(m_statusMessage);
                titleBar.EndMenuBar();
            }
            if (!m_engine.IsRuntimeRunning() && (m_assetReconciliation.valid() || m_assetReconciliationRequested || !m_pendingModelImports.empty() ||
                (m_modelImportTask && m_modelImportTask->GetState() != assetimport::ModelImportTaskState::Ready)))
            {
                ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->WorkPos.x + 20, ImGui::GetMainViewport()->WorkPos.y + 40), ImGuiCond_FirstUseEver);
                ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_FirstUseEver);
                if (ImGui::Begin("Asset processing", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
                {
                    ImGui::TextWrapped("%s", GetModelImportProgress().c_str());
                    if (m_assetAuditProgress && m_assetReconciliation.valid())
                    {
                        std::lock_guard lock(m_assetAuditProgress->mutex);
                        const auto &p = *m_assetAuditProgress;
                        ImGui::ProgressBar(p.total ? float(p.completed) / float(p.total) : 0.0f, ImVec2(500, 0));
                    }
                    ImGui::Text("Queued imports: %zu", m_pendingModelImports.size());
                    if (m_pendingRuntimeStart) ImGui::TextUnformatted("Play will start automatically when processing finishes.");
                    ImGui::TextDisabled("Large models can take longer; remaining time is not yet known.");
                    if (ImGui::Button("Cancel processing")) { m_pendingRuntimeStart = false; CancelModelImport(); }
                }
                ImGui::End();
            }
            RenderScriptBuildDiagnostics();

            RenderPlayModeChanges();
            RenderViewportBookmarks();
            RenderGroundPlacement();
            RenderEditorPreferences(&m_showPreferences, &m_commands);
            RenderCommandPalette();

            const std::string projectSettingsTitle = std::string(icons::Settings) + "  Project Settings###ProjectSettings";
            if (shouldOpenProjectSettingsPopup)
            {
                ImGui::OpenPopup(projectSettingsTitle.c_str());
                shouldOpenProjectSettingsPopup = false;
            }

            // Settings are modal to the editor, not an independent native window.
            // Explicitly override saved viewport placement: the GLFW backend does
            // not handle native window creation failure before using its handle.
            const auto *settingsViewport = ImGui::GetMainViewport();
            const ImVec2 settingsMaxSize((std::max)(1.0f, settingsViewport->WorkSize.x - 32.0f),
                                         (std::max)(1.0f, settingsViewport->WorkSize.y - 32.0f));
            ImGui::SetNextWindowViewport(settingsViewport->ID);
            ImGui::SetNextWindowPos(settingsViewport->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2((std::min)(960.0f, settingsMaxSize.x), (std::min)(680.0f, settingsMaxSize.y)), ImGuiCond_Appearing);
            ImGui::SetNextWindowSizeConstraints(ImVec2((std::min)(640.0f, settingsMaxSize.x), (std::min)(420.0f, settingsMaxSize.y)), settingsMaxSize);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            const bool projectSettingsVisible = ImGui::BeginPopupModal(projectSettingsTitle.c_str(), nullptr,
                                                                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                                                          ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();
            if (projectSettingsVisible)
            {
                if (!m_project)
                {
                    ImGui::SetCursorPos(ImVec2(28.0f, ImGui::GetCursorPosY() + 22.0f));
                    ImGui::TextUnformatted("No project loaded.");
                    ImGui::SetCursorPosX(28.0f);
                    if (ImGui::Button("Close"))
                    {
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndPopup();
                }
                else
                {
                    auto &manifest = m_project->GetManifest();
                    projectWindowWidth = (std::max)(projectWindowWidth, 64);
                    projectWindowHeight = (std::max)(projectWindowHeight, 64);

                    const float footerHeight = ImGui::GetFrameHeight() + 28.0f;
                    const float bodyHeight = (std::max)(1.0f, ImGui::GetContentRegionAvail().y - footerHeight);

                    // Sidebar, matching the Preferences window.
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, GetEditorColor(EditorColor::Background));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 14.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
                    ImGui::BeginChild("##ProjectSettingsNav", ImVec2(210.0f, bodyHeight), ImGuiChildFlags_AlwaysUseWindowPadding);
                    ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::TextMuted));
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
                    ImGui::TextUnformatted("PROJECT");
                    ImGui::PopStyleColor();
                    ImGui::Dummy(ImVec2(0.0f, 6.0f));
                    const auto nav = [&](const char *icon, const char *label, ProjectSettingsPage page)
                    {
                        if (widgets::NavItem(icon, label, projectSettingsPage == page))
                            projectSettingsPage = page;
                    };
                    nav(icons::Settings, "General", ProjectSettingsPage::General);
                    nav(icons::RmlDocumentAsset, "Display", ProjectSettingsPage::Display);
                    nav(icons::Quality, "Rendering", ProjectSettingsPage::Rendering);
                    nav(icons::Font, "Editor", ProjectSettingsPage::Editor);
                    nav(icons::ScriptAsset, "Scripting", ProjectSettingsPage::Scripting);
                    ImGui::Dummy(ImVec2(0.0f, 10.0f));
                    ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::TextMuted));
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
                    ImGui::TextUnformatted("DEPLOYMENT");
                    ImGui::PopStyleColor();
                    ImGui::Dummy(ImVec2(0.0f, 6.0f));
                    nav(icons::PrefabAsset, "Build", ProjectSettingsPage::Build);
                    nav(icons::Space, "Dedicated Server", ProjectSettingsPage::Server);
                    ImGui::EndChild();
                    ImGui::PopStyleVar(2);
                    ImGui::PopStyleColor();

                    ImGui::SameLine(0.0f, 0.0f);
                    const ImVec2 dividerTop = ImGui::GetCursorScreenPos();
                    ImGui::GetWindowDrawList()->AddLine(dividerTop, ImVec2(dividerTop.x, dividerTop.y + bodyHeight),
                                                        GetEditorColorU32(EditorColor::Border));

                    const auto mutedText = [](const char *text)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::TextMuted));
                        ImGui::TextWrapped("%s", text);
                        ImGui::PopStyleColor();
                    };
                    const auto warningText = [](const char *text)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, GetEditorColor(EditorColor::Warning));
                        ImGui::TextWrapped("%s", text);
                        ImGui::PopStyleColor();
                    };
                    const auto textField = [](const char *id, std::string &value)
                    {
                        std::vector<char> buffer((std::max)(value.size() + 1, std::size_t(4096)), '\0');
                        std::copy(value.begin(), value.end(), buffer.begin());
                        if (ImGui::InputText(id, buffer.data(), buffer.size())) value = buffer.data();
                    };
                    // Value column of a list row: the control fills the space left of a trailing remove button.
                    const auto listControlWidth = [] { return -(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x); };

                    // Page content.
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f, 22.0f));
                    ImGui::BeginChild("##ProjectSettingsPage", ImVec2(0.0f, bodyHeight), ImGuiChildFlags_AlwaysUseWindowPadding);
                    ImGui::PopStyleVar();
                    switch (projectSettingsPage)
                    {
                    case ProjectSettingsPage::General:
                    {
                        widgets::PageTitle("General", "Identity and entry point of the project.");
                        widgets::SectionHeading("Project");
                        widgets::BeginCard("##ProjectCard");
                        if (widgets::BeginSettingsTable("##ProjectTable"))
                        {
                            widgets::SettingsRow("Project name");
                            ImGui::InputText("##ProjectName", projectNameBuffer.data(), projectNameBuffer.size());
                            widgets::SettingsRow("Startup scene", "Used when opening the project and launching the runtime. Saving another scene does not change it.");
                            (void)RenderProjectAssetPicker("##StartupScene", m_project.get(), assets::ProjectAssetType::Scene,
                                                           projectStartupScene, {.noneLabel = "<none>", .includeEngineAssets = true});
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        widgets::SectionHeading("Location");
                        widgets::BeginCard("##LocationCard");
                        if (widgets::BeginSettingsTable("##LocationTable"))
                        {
                            widgets::SettingsRow("Manifest");
                            mutedText(m_project->GetManifestPath().string().c_str());
                            widgets::SettingsRow("Asset directory");
                            mutedText(manifest.assetDirectory.c_str());
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();
                        break;
                    }
                    case ProjectSettingsPage::Display:
                    {
                        widgets::PageTitle("Display", "How the game window looks when the runtime starts.");
                        widgets::SectionHeading("Window");
                        widgets::BeginCard("##WindowCard");
                        if (widgets::BeginSettingsTable("##WindowTable"))
                        {
                            widgets::SettingsRow("Window title");
                            ImGui::InputText("##WindowTitle", projectWindowTitleBuffer.data(), projectWindowTitleBuffer.size());
                            widgets::SettingsRow("Resolution", "Initial window size in pixels.");
                            const float halfWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                            ImGui::SetNextItemWidth(halfWidth);
                            ImGui::InputInt("##WindowWidth", &projectWindowWidth, 0);
                            ImGui::SameLine();
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            ImGui::InputInt("##WindowHeight", &projectWindowHeight, 0);
                            widgets::SettingsRow("VSync", "Synchronise presentation with the display refresh rate. Also applies to the editor.");
                            widgets::ToggleSwitch("##VSync", &projectVSyncEnabled);
                            widgets::SettingsRow("Frame rate limit",
                                                 "Caps the built game's frame rate (0 = unlimited). Frames start evenly paced "
                                                 "and input is read after the wait; prefer this to driver limiters.");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::InputInt("##MaxFrameRate", &projectMaxFrameRate, 0))
                                projectMaxFrameRate = (std::max)(projectMaxFrameRate, 0);
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        // HDR output (docs/HDR_OUTPUT.md). The editor itself always presents in SDR.
                        widgets::SectionHeading("HDR Output");
                        widgets::BeginCard("##HdrOutputCard");
                        if (widgets::BeginSettingsTable("##HdrOutputTable"))
                        {
                            using render::rhi::DisplayOutputMode;
                            widgets::SettingsRow("HDR output",
                                "How the built game presents on an HDR display. HDR10 is the usual choice; scRGB suits "
                                "displays and capture tools that prefer linear output. Needs Windows' Use HDR turned on: "
                                "elsewhere the game presents in SDR and logs why. Players can change it from scripts "
                                "(GraphicsSettings.TrySetHdrOutput). The editor always shows SDR.");
                            constexpr const char *modeLabels[] = {"Off (SDR)", "HDR10", "scRGB"};
                            int mode = static_cast<int>(projectDisplayOutput);
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::Combo("##HdrOutput", &mode, modeLabels, IM_ARRAYSIZE(modeLabels)))
                                projectDisplayOutput = static_cast<DisplayOutputMode>(mode);
                            if (projectDisplayOutput != DisplayOutputMode::Sdr)
                            {
                                // Say up front whether this monitor would show it, rather than leave a silent fallback.
                                const auto *swapchain = m_engine.GetSwapchain();
                                const bool offered = swapchain && swapchain->SupportsOutputMode(projectDisplayOutput);
                                ImGui::TextDisabled(offered ? "This display offers %s."
                                                            : "This display does not offer %s now; the game would present in SDR.",
                                                    modeLabels[mode]);
                                widgets::SettingsRow("Paper white (nits)",
                                    "Brightness of white UI and of the SDR range. 200 suits most rooms; raise it in bright ones.");
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                ImGui::SliderFloat("##HdrPaperWhite", &projectDisplayLuminance.paperWhiteNits, 80.0f, 500.0f, "%.0f");
                                widgets::SettingsRow("Peak brightness (nits)",
                                    "The brightest highlight tone mapping reaches: the display's rated peak (often 400 to 1000). "
                                    "Too high clips highlights the display cannot show.");
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                ImGui::SliderFloat("##HdrPeak", &projectDisplayLuminance.peakNits, 80.0f, 4000.0f, "%.0f",
                                                   ImGuiSliderFlags_Logarithmic);
                                projectDisplayLuminance.peakNits =
                                    (std::max)(projectDisplayLuminance.peakNits, projectDisplayLuminance.paperWhiteNits);
                            }
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        widgets::SectionHeading("Loading");
                        widgets::BeginCard("##LoadingCard");
                        if (widgets::BeginSettingsTable("##LoadingTable"))
                        {
                            widgets::SettingsRow("Loading screen",
                                "Shown while scenes load unless a script chooses another. None presents a black frame.");
                            (void)RenderProjectAssetPicker("##LoadingScreen", m_project.get(), assets::ProjectAssetType::LoadingScreen,
                                                           projectLoadingScreen, {.noneLabel = "None", .includeEngineAssets = true});
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();
                        break;
                    }
                    case ProjectSettingsPage::Rendering:
                    {
                        widgets::PageTitle("Rendering", "Upscaling and performance. Saved settings apply to the Editor Viewport, Game Viewport and runtime.");
                        widgets::SectionHeading("Upscaling");
                        widgets::BeginCard("##UpscalingCard");
                        if (widgets::BeginSettingsTable("##UpscalingTable"))
                        {
                            const bool temporal = projectRuntimeUpscaler == assets::RuntimeUpscalerMode::Dlss ||
                                                  projectRuntimeUpscaler == assets::RuntimeUpscalerMode::Fsr2 ||
                                                  projectRuntimeUpscaler == assets::RuntimeUpscalerMode::Fsr3;
                            widgets::SettingsRow("Upscaler", "Applies to the viewports and the runtime.");
                            constexpr std::array<const char *, 5> upscalerLabels = {"None", "Spatial", "DLSS", "FSR 2", "FSR 3.1"};
                            int modeIndex = static_cast<int>(projectRuntimeUpscaler);
                            if (widgets::SegmentedControl("##Upscaler", &modeIndex, upscalerLabels))
                                projectRuntimeUpscaler = static_cast<assets::RuntimeUpscalerMode>(modeIndex);
                            if (projectRuntimeUpscaler == assets::RuntimeUpscalerMode::Spatial)
                                warningText("Spatial upscaling applies to the Game Viewport only; the standalone runtime renders at native resolution.");

                            widgets::SettingsRow("Render scale", "Internal resolution for the spatial upscaler, stretched bilinearly.");
                            ImGui::BeginDisabled(projectRuntimeUpscaler != assets::RuntimeUpscalerMode::Spatial);
                            ImGui::SliderFloat("##RenderScale", &projectRuntimeRenderScale, 0.5f, 1.0f, "%.2fx");
                            ImGui::EndDisabled();

                            widgets::SettingsRow("Sharpness", "Sharpens the reconstructed image of every temporal upscaler.");
                            ImGui::BeginDisabled(!temporal);
                            ImGui::SliderFloat("##Sharpness", &projectRuntimeUpscaleSharpness, 0.0f, 1.0f, "%.2f");
                            ImGui::EndDisabled();

                            widgets::SettingsRow("Temporal quality", "Reconstruction ratio for DLSS, FSR 2 and FSR 3.1. DLAA is native-resolution anti-aliasing.");
                            ImGui::BeginDisabled(!temporal);
                            constexpr std::array<const char *, 5> qualityLabels = {
                                "Performance", "Balanced", "Quality", "Ultra Performance", "DLAA"};
                            const auto qualityIndex = static_cast<std::size_t>(
                                std::clamp(static_cast<int>(projectRuntimeUpscalerQuality), 0, 4));
                            if (ImGui::BeginCombo("##TemporalQuality", qualityLabels[qualityIndex]))
                            {
                                for (std::size_t index = 0; index < qualityLabels.size(); ++index)
                                {
                                    const bool selected = qualityIndex == index;
                                    if (ImGui::Selectable(qualityLabels[index], selected))
                                        projectRuntimeUpscalerQuality = static_cast<render::rhi::UpscalerQuality>(index);
                                    if (selected)
                                        ImGui::SetItemDefaultFocus();
                                }
                                ImGui::EndCombo();
                            }
                            ImGui::EndDisabled();
                            if (temporal && projectRuntimeUpscalerQuality == render::rhi::UpscalerQuality::UltraPerformance)
                                warningText("Ultra Performance is a 3x mode for very high output resolutions. Use Quality or Balanced for docked editor viewports.");
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        widgets::SectionHeading("Performance");
                        widgets::BeginCard("##PerformanceCard");
                        if (widgets::BeginSettingsTable("##PerformanceTable"))
                        {
                            widgets::SettingsRow("Occlusion culling",
                                "Skips opaque draws hidden behind nearer surfaces. The image is unchanged; it saves GPU time in "
                                "occluded scenes and costs a little in open ones. Applies to the viewports and the runtime.");
                            bool occlusionCulling = projectRendering.occlusionCulling == render::OcclusionMode::Cull;
                            if (widgets::ToggleSwitch("##OcclusionCulling", &occlusionCulling))
                                projectRendering.occlusionCulling = occlusionCulling ? render::OcclusionMode::Cull : render::OcclusionMode::Off;
                            if (projectRendering.occlusionCulling == render::OcclusionMode::Measure)
                                warningText("Saved in Measure mode: hidden draws are counted but still drawn.");
                            widgets::SettingsRow("Retain shadow cascades",
                                "Cascaded shadow maps keep their placement while it still covers the view, so they "
                                "redraw when casters change rather than whenever the camera moves. Shadows look the same.");
                            widgets::ToggleSwitch("##RetainShadowCascades", &projectRendering.retainShadowCascades);
                            widgets::SettingsRow("Smallest shadow caster",
                                "Cascades skip casters narrower than this many of their texels, such as grass in the far "
                                "cascades. 0 draws every caster.");
                            ImGui::SliderFloat("##ShadowCasterMinTexels", &projectRendering.shadowCasterMinimumTexels,
                                               0.0f, 4.0f, "%.1f texels");
                            widgets::SettingsRow("Smallest ray-traced instance",
                                "Hardware ray-traced GI leaves out objects whose bounding radius is below this, such as "
                                "grass and debris, which cost far more to trace than the light they bounce. 0 traces "
                                "everything.");
                            ImGui::SliderFloat("##RayTracedMinRadius", &projectRendering.rayTracedMinimumInstanceRadius,
                                               0.0f, 4.0f, "%.2f m");
                            widgets::SettingsRow("Ray-traced geometry",
                                "Which triangles hardware ray-traced GI traces. Coarsest LOD traces foliage and other "
                                "instanced models at their coarsest LOD: GI is diffuse, and dense canopies at full detail "
                                "make every ray test far more triangles. As Drawn traces what the camera draws.");
                            int geometryDetail = static_cast<int>(projectRendering.rayTracedGeometryDetail);
                            if (ImGui::Combo("##RayTracedGeometryDetail", &geometryDetail, "As Drawn\0Coarsest LOD\0"))
                                projectRendering.rayTracedGeometryDetail = static_cast<render::RayTracedGeometryDetail>(geometryDetail);
                            widgets::SettingsRow("Traced shadow lights",
                                "Local lights without a shadow map that are traced against the world each frame, so their "
                                "light stops at walls, floors and terrain. Uses the ray-traced or voxel scene DDGI keeps; "
                                "each light costs a ray per pixel it lights. 0 turns traced shadows off.");
                            int tracedShadowLights = static_cast<int>(projectRendering.tracedShadowLights);
                            if (ImGui::SliderInt("##TracedShadowLights", &tracedShadowLights, 0,
                                                 static_cast<int>(render::RenderingSettings::MaxTracedShadowLights)))
                                projectRendering.tracedShadowLights = static_cast<std::uint32_t>(tracedShadowLights);
                            widgets::SettingsRow("Texture streaming",
                                "Block-compressed material textures keep only the mip levels their objects show on "
                                "screen, within a video memory budget. Far and unseen textures give their largest levels "
                                "back and stream them in again when needed, so large worlds fit in less video memory.");
                            ImGui::Checkbox("##TextureStreaming", &projectRendering.textureStreaming);
                            ImGui::BeginDisabled(!projectRendering.textureStreaming);
                            widgets::SettingsRow("Streaming budget",
                                "Video memory streamed textures may use. Auto sizes it from what the graphics card "
                                "reports free, less 256 MB of headroom.");
                            int streamingBudget = static_cast<int>(projectRendering.textureStreamingBudgetMB);
                            if (ImGui::SliderInt("##TextureStreamingBudget", &streamingBudget, 0, 16384,
                                                 streamingBudget == 0 ? "Auto" : "%d MB"))
                                projectRendering.textureStreamingBudgetMB = static_cast<std::uint32_t>((std::max)(streamingBudget, 0));
                            ImGui::EndDisabled();
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();
                        break;
                    }
                    case ProjectSettingsPage::Editor:
                    {
                        widgets::PageTitle("Editor", "Editor text settings stored with this project. Changes preview immediately; Cancel reverts them.");
                        widgets::SectionHeading("Text");
                        widgets::BeginCard("##EditorTextCard");
                        if (widgets::BeginSettingsTable("##EditorTextTable"))
                        {
                            widgets::SettingsRow("Font");
                            if (ImGui::BeginCombo("##EditorFont", fonts::Name(projectEditorFont).data()))
                            {
                                for (const auto &font : fonts::All())
                                {
                                    const bool selected = projectEditorFont == font.font;
                                    if (ImGui::Selectable(font.name.data(), selected))
                                    {
                                        projectEditorFont = font.font;
                                        m_panelManager.SetEditorFont(projectEditorFont);
                                    }
                                    if (selected)
                                        ImGui::SetItemDefaultFocus();
                                }
                                ImGui::EndCombo();
                            }
                            widgets::SettingsRow("Font size");
                            if (ImGui::SliderFloat("##EditorFontSize", &projectEditorFontSize, fonts::kMinSize, fonts::kMaxSize, "%.1f px"))
                                m_panelManager.SetEditorFontSize(projectEditorFontSize);
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();
                        mutedText("Theme, colours and spacing are per user: see Edit > Preferences.");
                        break;
                    }
                    case ProjectSettingsPage::Scripting:
                    {
                        widgets::PageTitle("Scripting", "Managed code loaded by the editor and runtime.");
                        widgets::SectionHeading("Assembly");
                        widgets::BeginCard("##ScriptingCard");
                        if (widgets::BeginSettingsTable("##ScriptingTable"))
                        {
                            widgets::SettingsRow("Script assembly", "Leave empty to use the assembly built from the project's scripts.");
                            ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
                            ImGui::InputText("##ScriptAssembly", projectScriptAssemblyBuffer.data(), projectScriptAssemblyBuffer.size());
                            ImGui::SameLine();
                            if (widgets::IconButton("##BrowseScriptAssembly", icons::Folder, "Browse for a managed assembly"))
                            {
                                constexpr std::array kAssemblyFilter{FileDialogFilter{"Managed Assemblies", "*.dll"}, FileDialogFilter{"All Files", "*"}};
                                if (const auto chosen = BrowseOpenPath(kAssemblyFilter); !chosen.empty())
                                {
                                    projectScriptAssemblyBuffer.fill('\0');
                                    chosen.copy(projectScriptAssemblyBuffer.data(), projectScriptAssemblyBuffer.size() - 1);
                                }
                            }
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();
                        break;
                    }
                    case ProjectSettingsPage::Build:
                    {
                        widgets::PageTitle("Build", "What gets packaged when you build the project. Project Validation still checks all assets.");
                        widgets::SectionHeading("Packaging");
                        widgets::BeginCard("##PackagingCard");
                        if (widgets::BeginSettingsTable("##PackagingTable"))
                        {
                            widgets::SettingsRow("Profile",
                                                 "Development keeps debug scripts and the script SDK for testing; Shipping compiles optimised scripts for release.");
                            constexpr std::array<const char *, 2> buildProfiles = {"Development", "Shipping"};
                            int buildProfile = projectBuildShipping ? 1 : 0;
                            if (widgets::SegmentedControl("##BuildProfile", &buildProfile, buildProfiles))
                                projectBuildShipping = buildProfile == 1;
                            widgets::SettingsRow("Build used assets only",
                                                 "Package only the startup scene, loading screen, scripts and their dependencies.");
                            widgets::ToggleSwitch("##BuildUsedAssetsOnly", &projectBuildUsedAssetsOnly);
                            widgets::SettingsRow("Include NVIDIA DLSS",
                                                 "Ships DLSS (about 60 MB) so players can choose it in your game's settings. Turn off if the game never offers DLSS.");
                            widgets::ToggleSwitch("##PackagingDlss", &projectPackaging.includeDlss);
                            widgets::SettingsRow("Encrypt content",
                                                 "Encrypts the game's content packs so players cannot browse or extract assets with ordinary tools. "
                                                 "The key ships inside the game: a deterrent, not protection from reverse engineering.");
                            if (widgets::ToggleSwitch("##PackagingEncrypt", &projectPackaging.encrypt) && projectPackaging.encrypt &&
                                !content::PackKeyFromHex(projectPackaging.encryptionKey))
                                projectPackaging.encryptionKey = content::PackKeyToHex(content::GeneratePackKey());
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        widgets::SectionHeading("Always include", "Content loaded dynamically by scripts, which dependency scanning cannot find.");
                        widgets::BeginCard("##IncludeCard");
                        std::array<assets::ProjectAssetType, static_cast<std::size_t>(assets::ProjectAssetType::Count)> buildAssetTypes;
                        for (std::size_t i = 0; i < buildAssetTypes.size(); ++i)
                            buildAssetTypes[i] = static_cast<assets::ProjectAssetType>(i);
                        if (projectBuildAlwaysInclude.empty())
                            mutedText("No extra assets.");
                        for (std::size_t i = 0; i < projectBuildAlwaysInclude.size();)
                        {
                            ImGui::PushID(static_cast<int>(i));
                            ImGui::SetNextItemWidth(listControlWidth());
                            (void)RenderProjectAssetPicker("##Asset", m_project.get(), buildAssetTypes,
                                                           projectBuildAlwaysInclude[i], {.noneLabel = "<select asset>"});
                            ImGui::SameLine();
                            const bool remove = widgets::IconButton("##Remove", icons::Trash, "Remove");
                            ImGui::PopID();
                            if (remove) projectBuildAlwaysInclude.erase(projectBuildAlwaysInclude.begin() + i);
                            else ++i;
                        }
                        if (ImGui::Button((std::string(icons::Plus) + "  Add asset").c_str())) projectBuildAlwaysInclude.emplace_back();
                        widgets::EndCard();

                        widgets::SectionHeading("Content groups",
                            "Folders that ship in their own pack (<Game>-<name>.plutopack), mounted when present: downloadable content and optional downloads.");
                        widgets::BeginCard("##GroupsCard");
                        if (projectPackaging.groups.empty())
                            mutedText("Everything ships in the game's pack.");
                        for (std::size_t i = 0; i < projectPackaging.groups.size();)
                        {
                            auto &group = projectPackaging.groups[i];
                            ImGui::PushID(static_cast<int>(i));
                            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.3f);
                            textField("##GroupName", group.name);
                            ImGui::SameLine();
                            ImGui::SetNextItemWidth(listControlWidth());
                            textField("##GroupFolder", group.folder);
                            ImGui::SameLine();
                            const bool remove = widgets::IconButton("##Remove", icons::Trash, "Remove");
                            if (!assets::IsValidContentGroupName(group.name))
                                warningText("Group names are letters, digits and underscores.");
                            ImGui::PopID();
                            if (remove) projectPackaging.groups.erase(projectPackaging.groups.begin() + i);
                            else ++i;
                        }
                        if (ImGui::Button((std::string(icons::Plus) + "  Add group").c_str()))
                            projectPackaging.groups.push_back({"dlc", "project://DLC"});
                        widgets::EndCard();
                        break;
                    }
                    case ProjectSettingsPage::Server:
                    {
                        widgets::PageTitle("Dedicated Server", "Headless simulation build. Use Build > Dedicated Server to export and run it.");
                        widgets::SectionHeading("Server");
                        widgets::BeginCard("##ServerCard");
                        if (widgets::BeginSettingsTable("##ServerTable"))
                        {
                            widgets::SettingsRow("Startup scene", "Simulation scene the server loads.");
                            (void)RenderProjectAssetPicker("##ServerStartupScene", m_project.get(), assets::ProjectAssetType::Scene,
                                                           projectServer.startupScene,
                                                           {.noneLabel = "<select simulation scene>", .includeEngineAssets = true});
                            widgets::SettingsRow("Output executable",
                                                 "Relative paths use the project directory. Build and Run starts the console application; Ctrl+C stops it.");
                            textField("##ServerOutput", projectServer.outputExecutable);
                            widgets::SettingsRow("Tick rate");
                            ImGui::SliderInt("##ServerTickRate", &projectServer.tickRate, 10, 240, "%d Hz");
                            widgets::EndSettingsTable();
                        }
                        widgets::EndCard();

                        widgets::SectionHeading("Allowed scripts",
                                                "Only these simulation scripts run, including on spawned prefabs. Include session, bots and gameplay scripts; leave out player input, menus and cameras.");
                        widgets::BeginCard("##ServerScriptsCard");
                        if (projectServer.scripts.empty())
                            mutedText("No scripts allowed yet.");
                        for (std::size_t i = 0; i < projectServer.scripts.size();)
                        {
                            ImGui::PushID(static_cast<int>(i));
                            auto &script = projectServer.scripts[i];
                            ImGui::SetNextItemWidth(listControlWidth());
                            if (ImGui::BeginCombo("##Script", script.empty() ? "<select script>" : script.c_str()))
                            {
                                const auto scriptClasses = m_engine.GetScriptEngine().GetClassNames();
                                for (const auto &name : scriptClasses)
                                    if (ImGui::Selectable(name.c_str(), script == name)) script = name;
                                ImGui::EndCombo();
                            }
                            ImGui::SameLine();
                            const bool remove = widgets::IconButton("##Remove", icons::Trash, "Remove");
                            ImGui::PopID();
                            if (remove) projectServer.scripts.erase(projectServer.scripts.begin() + i); else ++i;
                        }
                        if (ImGui::Button((std::string(icons::Plus) + "  Add script").c_str())) projectServer.scripts.emplace_back();
                        widgets::EndCard();

                        widgets::SectionHeading("Environment",
                                                "Defaults such as port, match mode or bot count. The deployment environment or --env NAME=VALUE overrides them. Values are stored in the project and package; keep secrets in deployment settings.");
                        widgets::BeginCard("##ServerEnvironmentCard");
                        if (projectServer.environment.empty())
                            mutedText("No variables.");
                        else
                        {
                            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4.0f, 3.0f));
                            if (ImGui::BeginTable("##ServerEnvironment", 3, ImGuiTableFlags_SizingStretchProp))
                            {
                                ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.4f);
                                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.6f);
                                ImGui::TableSetupColumn("##Remove", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                                ImGui::TableHeadersRow();
                                for (std::size_t i = 0; i < projectServer.environment.size();)
                                {
                                    ImGui::PushID(static_cast<int>(i));
                                    ImGui::TableNextRow();
                                    ImGui::TableSetColumnIndex(0);
                                    ImGui::SetNextItemWidth(-FLT_MIN);
                                    textField("##Name", projectServer.environment[i].name);
                                    ImGui::TableSetColumnIndex(1);
                                    ImGui::SetNextItemWidth(-FLT_MIN);
                                    textField("##Value", projectServer.environment[i].value);
                                    ImGui::TableSetColumnIndex(2);
                                    const bool remove = widgets::IconButton("##Remove", icons::Trash, "Remove variable");
                                    ImGui::PopID();
                                    if (remove) projectServer.environment.erase(projectServer.environment.begin() + i); else ++i;
                                }
                                ImGui::EndTable();
                            }
                            ImGui::PopStyleVar();
                        }
                        if (ImGui::Button((std::string(icons::Plus) + "  Add variable").c_str())) projectServer.environment.emplace_back();
                        widgets::EndCard();
                        break;
                    }
                    }
                    ImGui::EndChild();

                    // Footer.
                    const ImVec2 footerTop = ImGui::GetCursorScreenPos();
                    ImGui::GetWindowDrawList()->AddLine(footerTop, ImVec2(footerTop.x + ImGui::GetContentRegionAvail().x, footerTop.y),
                                                        GetEditorColorU32(EditorColor::Border));
                    const ImGuiStyle &footerStyle = ImGui::GetStyle();
                    const float saveWidth = ImGui::CalcTextSize("Save").x + footerStyle.FramePadding.x * 2.0f + 24.0f;
                    const float cancelWidth = ImGui::CalcTextSize("Cancel").x + footerStyle.FramePadding.x * 2.0f + 16.0f;
                    ImGui::SetCursorPos(ImVec2(28.0f, ImGui::GetCursorPosY() + 14.0f));
                    ImGui::AlignTextToFramePadding();
                    mutedText("Changes apply when you save.");
                    ImGui::SameLine(ImGui::GetWindowWidth() - 28.0f - saveWidth - cancelWidth - footerStyle.ItemSpacing.x);
                    if (ImGui::Button("Cancel", ImVec2(cancelWidth, 0.0f)))
                    {
                        m_panelManager.SetEditorFontSize(manifest.editorFontSize);
                        m_panelManager.SetEditorFont(fonts::FromName(manifest.editorFont));
                        projectEditorFontSize = manifest.editorFontSize;
                        projectEditorFont = fonts::FromName(manifest.editorFont);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    if (widgets::PrimaryButton("Save", ImVec2(saveWidth, 0.0f)))
                    {
                        manifest.name = projectNameBuffer.data();
                        manifest.startupScene = projectStartupScene;
                        manifest.buildUsedAssetsOnly = projectBuildUsedAssetsOnly;
                        manifest.buildShipping = projectBuildShipping;
                        manifest.packaging = projectPackaging;
                        manifest.buildAlwaysInclude = projectBuildAlwaysInclude;
                        manifest.server = projectServer;
                        std::erase(manifest.buildAlwaysInclude, std::string{});
                        manifest.windowTitle = projectWindowTitleBuffer.data();
                        manifest.loadingScreen = projectLoadingScreen;
                        manifest.windowWidth = (std::max)(projectWindowWidth, 64);
                        manifest.windowHeight = (std::max)(projectWindowHeight, 64);
                        manifest.vSyncEnabled = projectVSyncEnabled;
                        manifest.displayOutput = projectDisplayOutput;
                        manifest.displayLuminance = projectDisplayLuminance;
                        manifest.maxFrameRate = static_cast<float>(core::FramePacingSettings::SanitizeFrameRate(projectMaxFrameRate));
                        manifest.runtimeUpscaler = projectRuntimeUpscaler;
                        manifest.runtimeRenderScale = std::clamp(projectRuntimeRenderScale, 0.5f, 1.0f);
                        manifest.runtimeUpscaleSharpness = std::clamp(projectRuntimeUpscaleSharpness, 0.0f, 1.0f);
                        manifest.runtimeUpscalerQuality = projectRuntimeUpscalerQuality;
                        manifest.rendering = projectRendering;
                        manifest.editorFontSize = std::clamp(projectEditorFontSize, fonts::kMinSize, fonts::kMaxSize);
                        manifest.editorFont = fonts::Name(projectEditorFont);
                        const std::string configuredScriptAssembly = projectScriptAssemblyBuffer.data();
                        manifest.scriptAssembly = configuredScriptAssembly.empty()
                                                      ? std::string{}
                                                      : (assets::Project::IsProjectAssetReference(configuredScriptAssembly) ||
                                                                 assets::Project::IsEngineAssetReference(configuredScriptAssembly)
                                                             ? configuredScriptAssembly
                                                             : m_project->MakeAssetReference(configuredScriptAssembly));

                        if (SaveProjectToDisk())
                        {
                            std::string scriptErrorMessage;
                            ReloadProjectScriptAssembly(&scriptErrorMessage);
                            if (!scriptErrorMessage.empty())
                            {
                                m_statusMessage = scriptErrorMessage;
                            }
                            editorVSyncEnabled = manifest.vSyncEnabled;
                            static_cast<void>(m_engine.SetVSyncEnabled(editorVSyncEnabled));
                            m_panelManager.SetEditorFontSize(manifest.editorFontSize);
                            m_panelManager.SetEditorFont(fonts::FromName(manifest.editorFont));
                            ImGui::CloseCurrentPopup();
                        }
                    }

                    ImGui::EndPopup();
                }
            }


            // Keep the editor responsive while a bake the user started runs: block
            // the panels that can change the scene without disabling the entire
            // ImGui interface (which made the application appear frozen). The bake
            // itself reads copies, so an Auto Bake leaves them enabled.
            const bool allowSceneInteraction = !isBakeRunning;
            viewportPanel->SetInteractionEnabled(allowSceneInteraction);
            viewportPanel->SetVisualAlpha(allowSceneInteraction ? 1.0f : 0.65f);
            sceneHierarchyPanel->SetInteractionEnabled(allowSceneInteraction);
            sceneHierarchyPanel->SetVisualAlpha(allowSceneInteraction ? 1.0f : 0.65f);
            inspectorPanel->SetInteractionEnabled(allowSceneInteraction);
            inspectorPanel->SetVisualAlpha(allowSceneInteraction ? 1.0f : 0.65f);
            profilerPanel->SetInteractionEnabled(true);
            profilerPanel->SetVisualAlpha(1.0f);
            viewportPanel2->SetInteractionEnabled(allowSceneInteraction);
            viewportPanel2->SetVisualAlpha(allowSceneInteraction ? 1.0f : 0.65f);

            const auto editorChromeEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.editorChromeMs = std::chrono::duration<float, std::milli>(editorChromeEnd - editorChromeStart).count();
            // Before anything in the panels can edit the scene.
            {
                // Waiting out a pause keeps this save away from anything the user is doing.
                constexpr auto kIdleBeforeRefresh = std::chrono::seconds(2);
                const auto now = std::chrono::steady_clock::now();
                const bool interacting = ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left);
                if (interacting || m_idleRefreshEditRevision != m_sceneEditRevision)
                {
                    m_idleRefreshEditRevision = m_sceneEditRevision;
                    m_idleRefreshChangedAt = now;
                }
                else if (!IsSceneLockedByBake() && now - m_idleRefreshChangedAt >= kIdleBeforeRefresh)
                    m_sceneHistory.RefreshObservedState();
            }
            m_sceneHistory.PrepareForEdits();
            m_panelManager.UpdatePanels();

            window.SetScriptInputEnabled(shouldEnableRuntimeInput());

            if (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
                FlushUntrackedSceneEdit();
            UpdateSceneRecovery();
            RenderSceneRecovery();
            RenderProjectValidation([&](const std::string &reference) { contentBrowserPanel->RevealAsset(reference); });
            RenderDebugDrawControls();
            m_panelManager.EndPanelUpdate();
            if (m_scene && m_engine.IsRuntimeRunning() && !m_activeBakeTask)
                render::DebugDraw::Get().Advance(deltaSeconds * m_scene->GetTimeScale());
            uiScope.End();
            const auto editorUiEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.editorUiMs = std::chrono::duration<float, std::milli>(editorUiEnd - editorUiStart).count();

            // Presentation includes GPU submission-fence waits even with VSync off.
            core::CpuScope presentScope("Present / swap", core::CpuCategory::Wait);
            const auto presentStart = std::chrono::high_resolution_clock::now();
            frameTimingStats.vSyncEnabled = m_engine.IsVSyncEnabled();
            static_cast<void>(m_panelManager.Present(m_engine.GetRhiRenderService()));
            presentScope.End();
            const auto presentEnd = std::chrono::high_resolution_clock::now();
            frameTimingStats.presentMs = std::chrono::duration<float, std::milli>(presentEnd - presentStart).count();
            if (m_engine.GetRenderDevice())
                frameTimingStats.presentationTimingStats =
                    m_engine.GetRenderDevice()->GetTimingStats("Presentation");

            frameScope.End();
            const auto frameEndTime = std::chrono::high_resolution_clock::now();
#ifdef _WIN32
            const auto diagnosticTime = std::chrono::steady_clock::now();
            ULONG64 threadCyclesEnd = 0;
            QueryThreadCycleTime(GetCurrentThread(), &threadCyclesEnd);
            frameTimingStats.mainThreadCpuMs = float(threadCpuTicks() - threadCpuStart) / 10000.0f;
            frameTimingStats.mainThreadMillionCycles = double(threadCyclesEnd - threadCyclesStart) / 1000000.0;
            frameTimingStats.debuggerAttached = IsDebuggerPresent() != FALSE;
            if (diagnosticTime - lastMemorySample >= std::chrono::seconds(1))
            {
                GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&processMemory), sizeof(processMemory));
                lastMemorySample = diagnosticTime;
            }
            frameTimingStats.processPrivateMiB = double(processMemory.PrivateUsage) / (1024.0 * 1024.0);
            frameTimingStats.processWorkingSetMiB = double(processMemory.WorkingSetSize) / (1024.0 * 1024.0);
            frameTimingStats.processPageFaults = processMemory.PageFaultCount;
            const auto elapsedFrameMs = std::chrono::duration<double, std::milli>(frameEndTime - currentTime).count();
            if (elapsedFrameMs >= 100.0 && diagnosticTime - lastStallLog >= std::chrono::seconds(1))
            {
                std::clog << "Editor stall: wall=" << elapsedFrameMs << "ms thread_cpu=" << frameTimingStats.mainThreadCpuMs
                          << "ms cycles=" << frameTimingStats.mainThreadMillionCycles << "M private=" << frameTimingStats.processPrivateMiB
                          << "MiB resident=" << frameTimingStats.processWorkingSetMiB << "MiB faults=" << frameTimingStats.processPageFaults
                          << " debugger=" << frameTimingStats.debuggerAttached << '\n' << std::flush;
                lastStallLog = diagnosticTime;
            }
#endif
            m_profiler.CompleteFrame(std::chrono::duration<float, std::milli>(frameEndTime - currentTime).count(),
                                     frameTimingStats, m_panelManager.GetTimingStats(), renderScene.GetStats(),
                                     render::RmlUiRuntime::Get().GetCpuTiming(), cpuTrace.TakeSamples(), cpuTrace.GetDroppedCount());

            // Scene transitions may pump loading frames. Defer them until all UI
            // and scene commands have been submitted, so the presenter can replay
            // this completed frame without re-entering panels or gameplay.
            if (!window.ShouldClose())
            {
                if (std::exchange(m_pendingRuntimeStart, false) && StartEditorRuntime(*viewportPanel2))
                {
                    forceEditorCursorVisible = false;
                    window.SetCursorLockOverride(false);
                    window.SetScriptInputEnabled(shouldEnableRuntimeInput());
                }
                if (m_engine.IsRuntimeRunning()) HandleRuntimeSceneLoadRequest(*viewportPanel2);
                if (m_scriptErrorPauseRequested.exchange(false) && m_engine.IsRuntimeRunning() && !m_runtimePaused)
                {
                    SetRuntimePaused(true);
                    m_statusMessage = "Paused on script error. See the Console.";
                }
            }
            // Per-user settings are written once per frame at most, and never mid-drag.
            if (EditorSettings::Get().IsDirty() && !ImGui::IsAnyItemActive())
                EditorSettings::Get().Flush();

            if (m_pendingBuild && !window.ShouldClose())
            {
                auto build = std::exchange(m_pendingBuild, {});
                m_buildExecuting = true;
                m_buildStartedAt = ImGui::GetTime();
                m_buildStage = "Preparing build...";
                m_buildProgress = 0;
                const bool scriptInput = window.IsScriptInputEnabled();
                window.SetScriptInputEnabled(false);
                {
                    platform::LoadingWork work([this] { PresentBuildProgress(); }, std::chrono::milliseconds(33));
                    platform::LoadingWork::Checkpoint(true);
                    try { build(); }
                    catch (const std::exception &error)
                    {
                        m_statusMessage = std::string("Build failed: ") + error.what();
                        Log(ConsoleSeverity::Error, m_statusMessage);
                    }
                }
                auto &io = ImGui::GetIO();
                io.ClearEventsQueue(); io.ClearInputKeys(); io.ClearInputMouse();
                window.SetScriptInputEnabled(scriptInput);
                m_buildExecuting = false;
                currentTime = std::chrono::high_resolution_clock::now();
            }

            lastTime = loadingSequence == m_engine.GetSceneLoading().Sequence()
                ? currentTime : std::chrono::high_resolution_clock::now();
        }

        if (isEditorCameraLookActive)
        {
            window.SetEditorCursorLocked(false);
            glfwSetCursorPos(windowHandle, restoreEditorCameraCursorX, restoreEditorCameraCursorY);
        }
        window.SetCursorLockOverride(false);
    }

    void EditorShell::Shutdown()
    {
        // Compiler logging captures this editor; join before tearing down its sink.
        if (m_scriptBuildFuture.valid()) m_scriptBuildFuture.wait();
        if (m_scriptWatchFuture.valid()) m_scriptWatchFuture.wait();
        if (m_assetWatchFuture.valid()) m_assetWatchFuture.wait();
        if (m_activeBakeTask)
        {
            m_activeBakeTask->Cancel();
            m_activeBakeTask.reset();
        }
        // Before the device: the baker's buffers and acceleration structures are the device's.
        m_gpuLightmapBaker.reset();
        PersistEditorState();
        m_entitySelection.Clear();
        m_selectedEntity = nullptr;
        m_engine.SetScene(nullptr);
        m_scene.reset();
        ++m_sceneRevision;
        m_entityLocks.Clear();
        m_project.reset();
        m_editorCamera.ClearPostProcessEffects();
        m_engine.GetAssetManager().ClearProjectContext();
        scripting::ClearScriptLogSink();
        scripting::ClearScriptErrorListener();
        EditorSettings::Get().Flush();
        SceneRecovery::EndSession(m_recoveryDirectory);
        m_panelManager.ShutdownPanels();
        m_gameSceneRenderService.reset();
        m_editorSceneRenderService.reset();
        m_panelManager.ShutdownImGui();
        m_panelManager.SetLayoutPath({});
        m_engine.Shutdown();
    }
}
