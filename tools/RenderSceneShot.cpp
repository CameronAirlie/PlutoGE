#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/assets/Json.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/render/AmbientProbeDebug.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/GpuLightmapBaker.h"
#include "PlutoGE/scene/MapBake.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RenderCommand.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/render/ShaderArtifacts.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/OutfitComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cstdio>
#include <filesystem>
#include <limits>
#include <vector>
#include <fstream>
#include <iostream>
#include <chrono>
#include <functional>
#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <string>

// Headless scene capture for content review: like PlutoGERenderVisualLab, with a configurable
// size, optional particle pre-simulation, and it can bake ambient light volumes into a scene
// copy. Managed scripts, physics, UI and audio do not run.
//   PlutoGERenderSceneShot <project-root> <scene> <output.ppm> <camera-name> [--simulate seconds] [--time seconds] [--size WxH]
//   PlutoGERenderSceneShot <project-root> <scene> --bake-ambient <output.plutoscene> [--fit-adaptive spacing [levels]] [--cpu-bake]
//     Adaptive probe volumes are written beside the output (<output>.plutoprobes); --fit-adaptive first adds one fitted
//     to the static meshes (docs/ADAPTIVE_PROBE_VOLUMES.md), for trying one on a level without editing it. Probes bake
//     on the GPU when it has ray queries, with --cpu-bake on the CPU.
//   PlutoGERenderSceneShot <project-root> <scene> --bake-lighting <output.plutoscene> [--cpu-bake]
//       (lightmaps + probe volumes; on the GPU when it has ray queries, --cpu-bake on the CPU)
//   PlutoGERenderSceneShot <project-root> <scene> <output.tga|ppm> --top-down <layout.plutomap> [--size N]
// --top-down renders a north-up orthographic view of exactly the square a baked .plutomap covers,
// for a photographic map image that lines up with the outline bake and MapLayout projection.
// --time poses time-driven vertex animation (foliage wind, shader graphs) at that shader-clock time; shots at
// different times show the motion.
// --pose plays every animator for that many seconds (from its graph's entry state) and draws skinned meshes posed, as
// MeshComponent submits them at runtime (outfits dressing their bodies, worn items following them). Without it characters
// stand in bind pose.
int main(int argc, char **argv) try
{
    using namespace PlutoGE;
    if (argc < 5)
        throw std::invalid_argument("Usage: PlutoGERenderSceneShot <project-root> <scene> <output.ppm> <camera-name> [--simulate seconds] [--time seconds] [--size WxH] [--debug-view lightmap|lightmap-coverage] [--probe-debug radius] [--upscaler dlss|fsr2|fsr3] [--sequence N [--pan degrees] [--move x,y,z]]\n"
                                    "       PlutoGERenderSceneShot <project-root> <scene> --bake-lighting <output.plutoscene> [--cpu-bake]\n"
                                    "       PlutoGERenderSceneShot <project-root> <scene> --bake-ambient <output.plutoscene>\n"
                                    "       PlutoGERenderSceneShot <project-root> <scene> <output.tga|ppm> --top-down <layout.plutomap> [--size N]");
    auto &assets = core::Engine::GetInstance().GetAssetManager();
    const auto projectRoot = std::filesystem::absolute(argv[1]);
    assets.SetProjectContext(projectRoot.string());
    std::string error;
    // Saved scenes reference assets by stable asset:// identity. Resolve them through the same
    // read-only source-project catalog scan the runtime uses; lab scenes without a manifest still work.
    std::unique_ptr<assets::Project> project;
    for (const auto &entry : std::filesystem::directory_iterator(projectRoot))
        if (entry.path().extension() == ".plutoproject" && !entry.path().stem().string().starts_with("ReviewShot-"))
        {
            project = assets::Project::Load(entry.path(), &error);
            if (!project) throw std::runtime_error(error);
            break;
        }
    if (project)
    {
        assets.SetProjectContext(project->GetRootDirectory().string(), project->GetManifest().assetDirectory,
                                 project->GetManifest().assetPipelineVersion);
        assets::AssetDatabase database;
        assets::AssetScanOptions scan;
        scan.createMissingMetadata = false; scan.hashContent = false; scan.collectDependencies = false;
        if (!database.Scan(*project, scan, &error)) throw std::runtime_error(error);
        assets.SetAssetSnapshot(database.GetCatalog(), database.GetStorageMap());
    }
    auto world = scene::SceneSerializer::Load(std::filesystem::absolute(argv[2]).string(), &error);
    if (!world) throw std::runtime_error(error);

    // The automatic probes a bake fitted (BakedLightingComponent), beside the output: <output>_auto.plutoprobes.
    const auto writeAutomaticProbes = [&error](scene::Scene &baked, const std::filesystem::path &output) {
        auto *component = baked.GetBakedLighting();
        if (!component || !component->GetAutomaticProbeVolume())
            return;
        const auto &volume = *component->GetAutomaticProbeVolume();
        auto path = output;
        path.replace_filename(output.stem().string() + "_auto" + scene::kAdaptiveProbeFileExtension);
        if (!scene::WriteAdaptiveProbeFile(path, volume, &error))
            throw std::runtime_error(error);
        component->SetAutomaticProbeReference(path.generic_string());
        std::cout << "Saved automatic probes " << path.string() << ": " << volume.ProbeCount() << " probes in "
                  << volume.bricks.size() << " bricks, finest spacing " << volume.spacing << ", box " << volume.size.x << " x "
                  << volume.size.y << " x " << volume.size.z << ", " << double(volume.MemoryBytes()) / (1024.0 * 1024.0) << " MB\n";
    };
    if (std::string_view(argv[3]) == "--bake-lighting")
    {
        // A full bake as the editor's Bake Lighting runs it: lightmaps and ambient volumes. The atlas is written beside
        // the output scene (<output>.plutolightmap), which references it by path, and each streamed section's
        // (<output>_<section>.plutolightmap).
        auto settings = scene::SceneBakeSettings::Final();
        // The device outlives the baker (declared first, destroyed last).
        std::unique_ptr<render::rhi::vulkan::VulkanDevice> bakeDevice;
        const bool cpuBake = argc > 5 && std::string_view(argv[5]) == "--cpu-bake";
        if (!cpuBake)
        {
            bakeDevice = std::make_unique<render::rhi::vulkan::VulkanDevice>();
            std::string reason;
            settings.gpuBaker = render::GpuLightmapBaker::Create(*bakeDevice, &reason);
            std::cout << (settings.gpuBaker ? "Lightmaps and probes bake on the GPU (" + bakeDevice->GetDeviceName() + ")."
                                            : "Lightmaps and probes bake on the CPU: " + reason) << '\n';
        }
        const auto start = std::chrono::steady_clock::now();
        const auto result = scene::SceneBaker().Bake(*world, settings);
        settings.gpuBaker.reset();
        std::cout << result.message << '\n';
        for (const auto &issue : result.issues)
            std::cout << "Issue: " << issue.message << '\n';
        std::cout << "Bake wall time: " << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
        if (auto *baked = world->GetBakedLighting(); baked && result.lightmappedDrawCount > 0)
        {
            const auto output = std::filesystem::absolute(argv[4]);
            const auto write = [&](const render::LightmapAtlas &atlas, const std::string &suffix) {
                auto atlasPath = output;
                atlasPath.replace_filename(output.stem().string() + suffix + scene::kLightmapFileExtension);
                if (!scene::WriteLightmapFile(atlasPath, atlas, &error))
                    throw std::runtime_error(error);
                std::cout << "Saved lightmap atlas " << atlasPath.string() << '\n';
                return atlasPath.generic_string();
            };
            if (baked->GetBake().atlas)
                baked->SetAtlasReference(write(*baked->GetBake().atlas, ""));
            // Streamed sections' atlases beside it: <output>_<section>.plutolightmap.
            for (std::size_t index = 0; index < baked->GetBake().sections.size(); ++index)
                if (const auto &section = baked->GetBake().sections[index]; section.atlas)
                    baked->SetSectionAtlasReference(index, write(*section.atlas, "_" + std::filesystem::path(section.scene).stem().string()));
        }
        writeAutomaticProbes(*world, std::filesystem::absolute(argv[4]));
        if (!scene::SceneSerializer::Save(*world, std::filesystem::absolute(argv[4]).string(), &error))
            throw std::runtime_error(error);
        std::cout << "Saved baked scene " << argv[4] << '\n';
        return result.succeeded ? 0 : 2;
    }
    if (std::string_view(argv[3]) == "--bake-ambient")
    {
        auto settings = scene::SceneBakeSettings::Final();
        settings.probesOnly = true;
        settings.bakeProbeVolume = true;
        settings.ambientVolumeEntity = 0;
        settings.probeBounceStrength = std::max(settings.probeBounceStrength, 1.0f);
        std::unique_ptr<render::rhi::vulkan::VulkanDevice> bakeDevice; // outlives the baker
        if (std::none_of(argv + 5, argv + argc, [](const char *argument) { return std::string_view(argument) == "--cpu-bake"; }))
        {
            bakeDevice = std::make_unique<render::rhi::vulkan::VulkanDevice>();
            std::string reason;
            settings.gpuBaker = render::GpuLightmapBaker::Create(*bakeDevice, &reason);
            std::cout << (settings.gpuBaker ? "Probes bake on the GPU (" + bakeDevice->GetDeviceName() + ")."
                                            : "Probes bake on the CPU: " + reason) << '\n';
        }
        if (argc > 6 && std::string_view(argv[5]) == "--fit-adaptive")
        {
            glm::vec3 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
            const std::function<void(const scene::Entity *)> visit = [&](const scene::Entity *entity) {
                if (const auto *meshComponent = entity->GetComponent<scene::MeshComponent>();
                    meshComponent && meshComponent->IsStatic() && meshComponent->GetMesh())
                {
                    const auto transform = entity->GetWorldTransform();
                    const auto &bounds = meshComponent->GetMesh()->GetBounds();
                    const float scale = std::max({glm::length(glm::vec3(transform[0])), glm::length(glm::vec3(transform[1])),
                                                  glm::length(glm::vec3(transform[2]))});
                    const glm::vec3 center(transform * glm::vec4(bounds.center, 1.0f));
                    low = glm::min(low, center - bounds.radius * scale);
                    high = glm::max(high, center + bounds.radius * scale);
                }
                for (const auto *child : entity->GetChildren()) visit(child);
            };
            for (const auto *root : world->GetRootEntities()) visit(root);
            if (glm::any(glm::greaterThan(low, high)))
                throw std::runtime_error("--fit-adaptive: the scene has no static meshes");
            auto entity = std::make_unique<scene::Entity>();
            entity->SetName("Adaptive Probe Volume");
            entity->SetPosition((low + high) * 0.5f);
            auto *adaptive = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
            adaptive->SetSize(high - low);
            adaptive->Configure(std::stof(argv[6]), argc > 7 ? std::stoi(argv[7]) : 3,
                                scene::AdaptiveProbeVolumeComponent::kDefaultBudget, 128, 0.02f);
            world->AddEntity(std::move(entity));
            std::cout << "Fitted an adaptive probe volume of " << (high - low).x << " x " << (high - low).y << " x "
                      << (high - low).z << '\n';
        }
        const auto start = std::chrono::steady_clock::now();
        const auto result = scene::SceneBaker().Bake(*world, settings);
        settings.gpuBaker.reset();
        std::cout << result.message << '\n';
        for (const auto &issue : result.issues)
            std::cout << "Issue: " << issue.message << '\n';
        std::cout << "Bake wall time: " << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
        {
            const auto output = std::filesystem::absolute(argv[4]);
            int count = 0;
            for (auto *adaptive : world->GetAdaptiveProbeVolumes())
            {
                const auto &volume = adaptive->GetBakedVolume();
                if (!volume) continue;
                auto path = output;
                path.replace_filename(output.stem().string() + (count++ ? "_" + std::to_string(count) : std::string()) +
                                      scene::kAdaptiveProbeFileExtension);
                if (!scene::WriteAdaptiveProbeFile(path, *volume, &error))
                    throw std::runtime_error(error);
                adaptive->SetDataReference(path.generic_string());
                std::cout << "Saved adaptive probes " << path.string() << ": " << volume->ProbeCount() << " probes in "
                          << volume->bricks.size() << " bricks, " << volume->levels << " level(s), finest spacing "
                          << volume->spacing << ", " << double(volume->MemoryBytes()) / (1024.0 * 1024.0) << " MB\n";
            }
        }
        writeAutomaticProbes(*world, std::filesystem::absolute(argv[4]));
        if (!scene::SceneSerializer::Save(*world, std::filesystem::absolute(argv[4]).string(), &error))
            throw std::runtime_error(error);
        std::cout << "Saved baked scene " << argv[4] << '\n';
        return 0;
    }

    float simulateSeconds = 0, shaderTime = 0, poseSeconds = -1;
    render::PostProcessDebugView debugView = render::PostProcessDebugView::None;
    float panDegrees = 0; // --pan: yaw the camera this much per sequence frame, to check temporal effects in motion
    glm::vec3 moveStep{0.0f}; // --move x,y,z: translate the camera this far (world units) per sequence frame
    int sequenceFrames = 0; // --sequence: N more frames after settling, each written as <output>_NN.ppm
    int settleFrames = 16; // --frames: raise it for virtual shadow pages and DDGI to converge in large scenes
    render::rhi::TemporalUpscalerOptions upscaler; // --upscaler dlss|fsr2|fsr3: Quality mode, as a project's runtime upscaler
    unsigned width = 1280, height = 800;
    float probeDebugRadius = 0; // --probe-debug radius: the editor's ambient probe spheres (render/AmbientProbeDebug.h)
    const bool topDown = std::string_view(argv[4]) == "--top-down";
    assets::JsonValue layout;
    if (topDown)
    {
        if (argc < 6) throw std::invalid_argument("--top-down needs a .plutomap layout");
        std::ifstream layoutFile(std::filesystem::absolute(argv[5]), std::ios::binary);
        const std::string json{std::istreambuf_iterator<char>(layoutFile), {}};
        if (!assets::ParseJson(json, layout, &error) || layout.GetNumber("WorldSize") <= 0)
            throw std::runtime_error("Invalid map layout " + std::string(argv[5]) + (error.empty() ? "" : ": " + error));
        width = height = 1024;
    }
    for (int argument = topDown ? 6 : 5; argument < argc; ++argument)
    {
        const std::string_view option(argv[argument]);
        if (option == "--simulate" && argument + 1 < argc) simulateSeconds = std::stof(argv[++argument]);
        else if (option == "--frames" && argument + 1 < argc) settleFrames = std::max(1, std::stoi(argv[++argument]));
        else if (option == "--sequence" && argument + 1 < argc) sequenceFrames = std::max(0, std::stoi(argv[++argument]));
        else if (option == "--pan" && argument + 1 < argc) panDegrees = std::stof(argv[++argument]);
        else if (option == "--move" && argument + 1 < argc)
        {
            std::istringstream components(argv[++argument]);
            char comma = 0;
            if (!(components >> moveStep.x >> comma >> moveStep.y >> comma >> moveStep.z))
                throw std::invalid_argument("--move takes x,y,z");
        }
        else if (option == "--upscaler" && argument + 1 < argc)
        {
            const std::string_view technology(argv[++argument]);
            if (technology == "dlss") upscaler.technology = render::rhi::TemporalUpscaler::Dlss;
            else if (technology == "fsr2") upscaler.technology = render::rhi::TemporalUpscaler::Fsr2;
            else if (technology == "fsr3") upscaler.technology = render::rhi::TemporalUpscaler::Fsr3;
            else throw std::invalid_argument("--upscaler takes dlss, fsr2 or fsr3");
        }
        else if (option == "--probe-debug" && argument + 1 < argc) probeDebugRadius = std::stof(argv[++argument]);
        else if (option == "--time" && argument + 1 < argc) shaderTime = std::stof(argv[++argument]);
        else if (option == "--pose" && argument + 1 < argc) poseSeconds = std::max(0.0f, std::stof(argv[++argument]));
        else if (option == "--debug-view" && argument + 1 < argc)
        {
            // Baked lighting checks (docs/BAKED_LIGHTING.md): the viewport's Lightmap and Lightmap Coverage views.
            const std::string_view view(argv[++argument]);
            if (view == "lightmap") debugView = render::PostProcessDebugView::Lightmap;
            else if (view == "lightmap-coverage") debugView = render::PostProcessDebugView::LightmapCoverage;
            else throw std::invalid_argument("--debug-view takes lightmap or lightmap-coverage");
        }
        else if (option == "--size" && argument + 1 < argc)
        {
            const std::string size(argv[++argument]);
            const auto x = size.find('x');
            width = static_cast<unsigned>(std::stoul(size.substr(0, x)));
            height = x == std::string::npos ? width : static_cast<unsigned>(std::stoul(size.substr(x + 1)));
            if (topDown) height = width; // A map is square.
        }
        else throw std::invalid_argument("Unknown capture option");
    }

    if (poseSeconds >= 0)
    {
        // Outfits dress their bodies first (worn items are spawned children), then animators pose everything.
        const auto dress = [&](auto &&self, scene::Entity *entity) -> void {
            for (auto *outfit : entity->GetComponents<scene::OutfitComponent>()) outfit->Refresh();
            for (auto *child : std::vector<scene::Entity *>(entity->GetChildren())) self(self, child);
        };
        for (auto *root : world->GetRootEntities()) dress(dress, root);
        const auto play = [&](auto &&self, scene::Entity *entity) -> void {
            for (auto *animation : entity->GetComponents<scene::AnimationComponent>())
                for (float played = 0; played < poseSeconds + 1e-4f; played += 1.0f / 30.0f)
                    animation->Update(played == 0 ? 0.0f : 1.0f / 30.0f);
            for (auto *child : entity->GetChildren()) self(self, child);
        };
        for (auto *root : world->GetRootEntities()) play(play, root);
    }

    scene::CameraComponent *camera = nullptr;
    std::vector<render::RenderCommand> draws;
    // Lab scenes must be complete; game maps may contain prefab meshes this tool cannot load.
    int skipped = 0;
    const auto visit = [&](auto &&self, scene::Entity *entity) -> void {
        if (!entity->IsActiveInHierarchy()) return;
        for (auto *light : entity->GetComponents<scene::LightComponent>()) light->Update(0);
        // Lab scenes prefix their shot cameras; game scenes name cameras plainly (the prefixed one wins).
        if (auto *candidate = entity->GetComponent<scene::CameraComponent>();
            candidate && (entity->GetName() == std::string("CAMERA - ") + argv[4] || (!camera && entity->GetName() == argv[4])))
            camera = candidate;
        auto *component = entity->GetComponent<scene::MeshComponent>();
        // A map shows level geometry only: characters, weapons and other dynamic or unresolved
        // meshes are left out (they also need runtime systems this tool does not run).
        if (component && topDown && (!component->IsStatic() || !component->GetMesh()))
        {
            ++skipped;
            component = nullptr;
        }
        if (component && poseSeconds >= 0 && component->IsEnabled() && component->GetMesh() &&
            component->GetMesh()->HasSkeleton())
        {
            // Posed through the component's own submission (its palette outlives this loop with the world).
            auto &frontend = core::Engine::GetInstance().GetRenderScene();
            frontend.ClearRenderCommands();
            component->SubmitRenderCommands();
            for (const auto &draw : frontend.GetSceneRenderCommands()) draws.push_back(draw);
            frontend.ClearRenderCommands();
            component = nullptr;
        }
        if (component)
        {
            auto *mesh = component->GetLightmapMesh(); // as MeshComponent draws it (scale-fitted lightmap UVs)
            if (!mesh) throw std::runtime_error("Missing mesh: " + entity->GetName());
            // Entities split from a model draw only their own submesh range.
            const int first = component->GetSubmeshIndex();
            const std::size_t begin = first >= 0 ? static_cast<std::size_t>(first) : 0;
            const std::size_t end = first >= 0 ? std::min(mesh->GetSubmeshCount(), begin + static_cast<std::size_t>(component->GetSubmeshRangeCount()))
                                               : mesh->GetSubmeshCount();
            for (std::size_t index = begin; index < end; ++index)
            {
                auto *material = component->GetMaterialForSubmesh(index);
                if (!material && topDown) { ++skipped; continue; }
                if (!material) throw std::runtime_error("Missing material: " + entity->GetName());
                render::RenderCommand draw;
                draw.mesh = mesh; draw.material = material;
                draw.submeshIndex = static_cast<std::uint32_t>(index);
                // The component's shadow caster floor, as MeshComponent submits it at runtime.
                draw.minShadowLodIndex = static_cast<std::uint32_t>(component->GetMinShadowLod());
                draw.model = draw.previousModel = entity->GetWorldTransform();
                draw.worldBounds = mesh->GetSubmesh(index).bounds;
                draw.worldBounds.center = glm::vec3(draw.model * glm::vec4(draw.worldBounds.center, 1));
                draw.worldBounds.radius *= std::max({glm::length(glm::vec3(draw.model[0])),
                    glm::length(glm::vec3(draw.model[1])), glm::length(glm::vec3(draw.model[2]))});
                draw.previousWorldBounds = draw.worldBounds;
                // As MeshComponent submits it: shadowmask leaves static objects' sun shadows to the bake.
                draw.isStatic = component->IsStatic();
                // Lightmap rects as MeshComponent::SubmitRenderCommands looks them up.
                if (const auto *baked = world->GetBakedLighting(); baked && component->IsStatic())
                    draw.lightmap = baked->FindRect(entity->GetID(), static_cast<std::uint32_t>(index));
                draw.lightmap.staticReceiver = component->IsStatic() && component->GetLightmapScale() > 0.0f;
                draws.push_back(draw);
            }
        }
        // Terrain draws every chunk submesh, as TerrainComponent::SubmitRenderCommands does at runtime.
        if (auto *terrain = entity->GetComponent<scene::TerrainComponent>(); terrain && terrain->IsEnabled())
        {
            auto *mesh = terrain->GetMeshForBaking();
            auto *material = terrain->GetRenderMaterial();
            if (!mesh || !material) ++skipped;
            else
                for (std::size_t index = 0; index < mesh->GetSubmeshCount(); ++index)
                {
                    render::RenderCommand draw;
                    draw.mesh = mesh; draw.material = material;
                    draw.submeshIndex = static_cast<std::uint32_t>(index);
                    draw.model = draw.previousModel = entity->GetWorldTransform();
                    draw.worldBounds = mesh->GetSubmesh(index).bounds;
                    draw.worldBounds.center = glm::vec3(draw.model * glm::vec4(draw.worldBounds.center, 1));
                    draw.worldBounds.radius *= std::max({glm::length(glm::vec3(draw.model[0])),
                        glm::length(glm::vec3(draw.model[1])), glm::length(glm::vec3(draw.model[2]))});
                    draw.previousWorldBounds = draw.worldBounds;
                    draw.isStatic = terrain->IsStatic();
                    draw.terrainGeomorph = true;
                    draws.push_back(draw);
                }
        }
        // Views draw foliage as the runtime does: instanced clusters with per-chunk LOD. The top-down map bake expands
        // each instance into an ordinary draw.
        for (auto *foliage : entity->GetComponents<scene::FoliageComponent>())
        {
            if (!foliage->IsEnabled() || (topDown && !foliage->IsStatic())) continue;
            if (!topDown)
            {
                const auto &clusters = foliage->GetRenderCommands();
                draws.insert(draws.end(), clusters.begin(), clusters.end());
                continue;
            }
            for (std::size_t typeIndex = 0; typeIndex < foliage->GetTypeCount(); ++typeIndex)
            {
                const auto *type = foliage->GetType(typeIndex);
                if (!type->mesh) { ++skipped; continue; }
                for (std::size_t instance = 0; instance < type->instances.size(); ++instance)
                    for (const std::size_t index : foliage->GetBakeSubmeshes(typeIndex))
                    {
                        auto *material = foliage->GetBakeMaterial(typeIndex, index);
                        if (!material) { ++skipped; continue; }
                        render::RenderCommand draw;
                        draw.mesh = type->mesh; draw.material = material;
                        draw.submeshIndex = static_cast<std::uint32_t>(index);
                        draw.model = draw.previousModel = foliage->GetBakeInstanceTransform(typeIndex, instance);
                        draw.worldBounds = type->mesh->GetSubmesh(index).bounds;
                        draw.worldBounds.center = glm::vec3(draw.model * glm::vec4(draw.worldBounds.center, 1));
                        draw.worldBounds.radius *= std::max({glm::length(glm::vec3(draw.model[0])),
                            glm::length(glm::vec3(draw.model[1])), glm::length(glm::vec3(draw.model[2]))});
                        draw.previousWorldBounds = draw.worldBounds;
                        draw.isStatic = true;
                        draw.castsShadow = foliage->GetCastShadows();
                        draws.push_back(draw);
                    }
            }
        }
        for (auto *child : entity->GetChildren()) self(self, child);
    };
    for (auto *root : world->GetRootEntities()) visit(visit, root);
    if ((!camera && !topDown) || draws.empty()) throw std::runtime_error("Scene has no requested camera or renderable geometry");

    // Advance only particle systems; everything else stays frozen. Without a window the engine has
    // no render device, so systems would pick GPU simulation that this path never draws; one
    // EmitAt at the emitter selects the CPU simulation the runtime uses.
    constexpr float step = 1.0f / 30.0f;
    if (simulateSeconds > 0)
        for (auto *system : world->GetParticleSystemComponents())
            if (system->GetOwner()) system->EmitAt(system->GetOwner()->GetWorldPosition(), 1);
    for (float elapsed = 0; elapsed < simulateSeconds; elapsed += step)
        for (auto *system : world->GetParticleSystemComponents()) system->Update(step);
    std::cout << draws.size() << " submeshes; " << world->GetLights().size() << " lights";
    if (skipped) std::cout << "; skipped " << skipped << " dynamic or unresolved meshes";
    std::cout << '\n';

    render::rhi::vulkan::VulkanDevice device;
    render::ShaderArtifactLibrary library(PLUTO_LAB_SHADER_DIR);
    render::RhiSceneRenderer renderer;
    if (!renderer.Initialize(device, library.LoadBasicRendererPackage()))
        throw std::runtime_error("Cannot initialize scene renderer");
    renderer.SetTemporalUpscalerOptions(upscaler);
    render::CameraData view;
    if (topDown)
    {
        // Looking straight down with world -Z at the top of the image: right = +X, up = -Z, back = +Y.
        float top = -std::numeric_limits<float>::max(), bottom = std::numeric_limits<float>::max();
        for (const auto &draw : draws)
        {
            top = std::max(top, draw.worldBounds.center.y + draw.worldBounds.radius);
            bottom = std::min(bottom, draw.worldBounds.center.y - draw.worldBounds.radius);
        }
        glm::mat4 transform(1.0f);
        transform[0] = glm::vec4(1, 0, 0, 0);
        transform[1] = glm::vec4(0, 0, -1, 0);
        transform[2] = glm::vec4(0, 1, 0, 0);
        transform[3] = glm::vec4(static_cast<float>(layout.GetNumber("CentreX")), top + 10.0f, static_cast<float>(layout.GetNumber("CentreZ")), 1);
        render::CameraConfig config;
        config.projection = render::CameraProjection::Orthographic;
        config.orthographicHeight = static_cast<float>(layout.GetNumber("WorldSize"));
        config.nearPlane = 0.1f;
        config.farPlane = std::max(20.0f, top - bottom + 20.0f);
        view = render::Camera(config).GetCameraDataForTransform(transform, static_cast<int>(width), static_cast<int>(height));
    }
    else view = camera->GetCameraData(width, height);
    auto lighting = render::BuildSceneLighting(view, world.get());
    const auto atmosphere = render::BuildSceneAtmosphere(world.get(), lighting);
    std::vector<render::IPostProcessEffect *> effects;
    if (camera) // Top-down maps are unprocessed so tones match between bakes.
        for (const auto &effect : camera->GetPostProcessEffects()) effects.push_back(effect.get());
    const auto pixels = [](const render::Texture &texture) {
        const auto bytes = std::as_bytes(texture.GetRgba8Pixels());
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    // As the runtime's visibility pass does: draws beyond their draw distance are not seen, casters beyond their shadow
    // distance cast nothing (foliage layers set both; zero or unset means any distance).
    const glm::vec3 eye = glm::vec3(glm::inverse(view.view)[3]);
    const auto within = [&](const render::RenderCommand &draw, float distance)
    {
        if (distance <= 0.0f || distance == std::numeric_limits<float>::max()) return true;
        const float reach = distance + std::max(draw.worldBounds.radius, 0.0f);
        const glm::vec3 offset = draw.worldBounds.center - eye;
        return glm::dot(offset, offset) <= reach * reach;
    };
    std::vector<render::RenderCommand> visible, casters;
    for (const auto &draw : draws)
    {
        if (topDown || within(draw, draw.maxDrawDistance)) visible.push_back(draw);
        if (topDown || (draw.castsShadow && within(draw, draw.maxShadowDistance))) casters.push_back(draw);
    }
    render::AmbientProbeDebug probeDebug;
    if (probeDebugRadius > 0)
    {
        const auto before = visible.size();
        probeDebug.Append(*world, view.view, {.diffuse = true, .reflections = true, .rejected = true,
                          .diffuseRadius = probeDebugRadius, .maxDiffuseSpheres = 2048}, visible);
        std::cout << visible.size() - before << " probe debug spheres\n";
    }
    // A frozen clock: every frame shows the same pose, so temporal filters settle on it.
    render::SetShaderGraphTimeSeconds(shaderTime);
    for (int frame = 0; frame < settleFrames; ++frame)
    {
        if (simulateSeconds > 0)
            for (auto *system : world->GetParticleSystemComponents()) system->Update(step);
        if (!renderer.Render(width, height, view, lighting, visible, casters, effects,
                             atmosphere, pixels, debugView, true, world.get()))
            throw std::runtime_error("Scene render failed");
    }
    // Consecutive frames of a still view, to measure temporal noise (flicker) in screen-space and temporal effects.
    for (int frame = 0; frame < sequenceFrames; ++frame)
    {
        if (panDegrees != 0.0f)
            view.view = glm::rotate(glm::mat4(1.0f), glm::radians(panDegrees), glm::vec3(0.0f, 1.0f, 0.0f)) * view.view;
        if (moveStep != glm::vec3(0.0f))
        {
            // The view matrix maps world to view: moving the camera by d moves the world by -d.
            view.view = view.view * glm::translate(glm::mat4(1.0f), -moveStep);
            lighting.cameraPosition += moveStep;
        }
        if (!renderer.Render(width, height, view, lighting, visible, casters, effects,
                             atmosphere, pixels, debugView, true, world.get()))
            throw std::runtime_error("Scene render failed");
        const auto frameImage = device.ReadTextureRgba8(renderer.GetColorTexture());
        auto framePath = std::filesystem::path(argv[3]);
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "_%02d.ppm", frame);
        framePath.replace_filename(framePath.stem().string() + suffix);
        if (framePath.has_parent_path()) std::filesystem::create_directories(framePath.parent_path());
        std::ofstream frameFile(framePath, std::ios::binary);
        frameFile << "P6\n" << width << ' ' << height << "\n255\n";
        for (int y = static_cast<int>(height) - 1; y >= 0; --y)
            for (unsigned x = 0; x < width; ++x)
                frameFile.write(reinterpret_cast<const char *>(frameImage.data() + (y * width + x) * 4), 3);
    }
    const auto &stats = renderer.GetTimingStats();
    std::cout << "Directional shadows: " << stats.directionalShadowStatus << " (" << stats.shadowCandidateCount
              << " casters; " << stats.rigidShadowCastersOutOfReach << " rigid out of reach)\n";
    if (const auto &status = renderer.GetTemporalUpscalerStatus(); status.requested)
        std::cout << "Upscaler: " << (status.active ? "active" : "fallback (" + status.reason + ")") << ", "
                  << status.renderSize.width << 'x' << status.renderSize.height << '\n';
    std::cout << "Ray-traced reflections: " << stats.rayTracedReflectionStatus << " (" << stats.rayTracedInstances
              << " traced instances)\n";
    std::cout << "Light visibility: " << stats.lightVisibilitySlots << " slots, " << stats.tracedShadowLights
              << " traced (" << (stats.lightOcclusionSource.empty() ? "no world source" : stats.lightOcclusionSource)
              << "; " << stats.rayTracedMovingInstances << " moving instances)\n";
    // The counts behind the editor viewport's "over budget" warnings.
    std::cout << "Local lights: " << stats.shadedLocalLights << " shaded, " << stats.droppedLocalLights
              << " over budget; " << stats.localShadowMaps << " shadow maps, " << stats.droppedLocalShadows
              << " shadows over budget\n";
    std::cout << "Deferred probe resolve: " << stats.deferredProbePixels << " pixels\n";
    if (stats.giExcludedMeshes)
        std::cout << "GI scene: " << stats.giExcludedMeshes << " non-static meshes left out (" << stats.giExcludedLargeMeshes
                  << " large)\n";
    std::cout << "Shadowmask: " << (stats.shadowmask ? "on" : "off");
    if (stats.shadowmask)
        std::cout << ", realtime shadow over " << stats.realtimeShadowPixels << " pixels, static casters "
                  << (stats.shadowmaskStaticCastersKept ? stats.shadowmaskStaticCastersKept : "baked only");
    std::cout << '\n';
    if (stats.realtimeGiSkippedForBake)
        std::cout << "Realtime GI: off while baked (DDGI and SSGI skipped)\n";
    std::cout << "Deferred capture reflections: "
              << (stats.deferredCaptures ? std::to_string(stats.deferredCapturePixels) + " pixels" : std::string("off"))
              << "; shadow mask alone on static surfaces: " << (stats.directionalShadowMaskOnly ? "yes" : "no") << '\n';
    std::cout << "Draws: " << stats.visibleDrawCount << " visible packets, " << stats.visibleInstanceCount << " instances\n";
    const auto image = device.ReadTextureRgba8(renderer.GetColorTexture());
    const std::filesystem::path output(argv[3]);
    if (output.has_parent_path()) std::filesystem::create_directories(output.parent_path());
    if (output.extension() == ".tga")
    {
        // Renderer rows are bottom-up; the TGA is written top row (north) first.
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width * 4; ++x)
                rgba[static_cast<std::size_t>(y) * width * 4 + x] =
                    static_cast<std::uint8_t>(image[static_cast<std::size_t>(height - 1 - y) * width * 4 + x]);
        for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        if (!scene::WriteTga(output, static_cast<int>(width), static_cast<int>(height), rgba, &error)) throw std::runtime_error(error);
        renderer.Shutdown();
        std::cout << "Captured " << output << std::endl;
        return 0;
    }
    std::ofstream file(output, std::ios::binary);
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file << "P6\n" << width << ' ' << height << "\n255\n";
    for (int y = static_cast<int>(height) - 1; y >= 0; --y)
        for (unsigned x = 0; x < width; ++x)
            file.write(reinterpret_cast<const char *>(image.data() + (y * width + x) * 4), 3);
    file.close();
    renderer.Shutdown();
    std::cout << "Captured " << output << '\n';
    return 0;
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
