#include "PlutoGE/core/CrashReporter.h"
#include "PlutoGE/core/LoadProfile.h"
#include "PlutoGE/core/LoadingScreenSession.h"
#include "RuntimeProfiler.h"
#include "RuntimeContent.h"
#include "ProjectBenchmark.h"
#include "LaunchOptions.h"
#include "PlutoGE/scene/components/TerrainWorldComponent.h"
#include "FrameCapture.h"
#include "RuntimeViewportInput.h"
#include <optional>
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/render/ShaderGraphVariants.h"
#include "PlutoGE/platform/ContentPackReport.h"
#include "PlutoGE/platform/ContentPatching.h"
#include "PlutoGE/platform/ContentCipher.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/import/MeshImporter.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/scripting/ScriptLogging.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/scene/CameraStack.h"
#include "PlutoGE/scene/ComponentRegistry.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/render/TextureCompression.h"
#include "PlutoGE/render/TextureManager.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <glm/gtc/matrix_inverse.hpp>

#ifdef _WIN32
#include <windows.h>
#endif
#include <GLFW/glfw3.h>

namespace PlutoGE
{
    namespace
    {
#ifdef _WIN32
        struct RuntimeDiagnostics
        {
            std::ofstream logFile;
            std::mutex logMutex;

            void Initialize(const std::filesystem::path &executablePath)
            {
                logFile.open(executablePath.parent_path() / "PlutoGERuntime.log", std::ios::out | std::ios::trunc);
            }

            void Log(const std::string &message)
            {
                core::AddCrashLogLine(message);
                std::lock_guard lock(logMutex);
                if (!logFile.is_open())
                {
                    return;
                }

                logFile << message << std::endl;
                logFile.flush();
            }
        };

        RuntimeDiagnostics g_runtimeDiagnostics;
#endif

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

        scene::CameraComponent *FindBaseCamera(scene::Scene *scene)
        {
            return scene ? scene::ResolveCameraStack(*scene).base : nullptr;
        }

        std::filesystem::path ResolveExecutablePath(char **argv)
        {
            if (argv && argv[0] && argv[0][0] != '\0')
            {
                std::error_code errorCode;
                return std::filesystem::absolute(argv[0], errorCode).lexically_normal();
            }

            return std::filesystem::current_path() / "PlutoGERuntime";
        }

#ifdef _WIN32
        std::string FormatVec3(const glm::vec3 &value)
        {
            return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
        }

        void LogSceneDiagnostics(scene::Scene *scene, scene::CameraComponent *cameraComponent, render::RenderSceneFrontend &renderScene)
        {
            if (!scene)
            {
                return;
            }

            std::vector<scene::Entity *> entities;
            for (auto *rootEntity : scene->GetRootEntities())
            {
                CollectEntitiesRecursive(rootEntity, entities);
            }

            std::size_t activeEntityCount = 0;
            std::size_t meshComponentCount = 0;
            std::size_t activeMeshComponentCount = 0;
            std::size_t loadedMeshCount = 0;

            g_runtimeDiagnostics.Log("Scene light count: " + std::to_string(scene->GetLights().size()));
            g_runtimeDiagnostics.Log(std::string("Scene environment map: ") + (scene->GetEnvironmentMapPath().empty() ? "<none>" : scene->GetEnvironmentMapPath()));
            g_runtimeDiagnostics.Log(std::string("Scene environment path exists: ") + (scene->GetEnvironmentMapPath().empty() ? "no" : (PlutoGE::content::Exists(scene->GetEnvironmentMapPath()) ? "yes" : "no")));
            g_runtimeDiagnostics.Log(std::string("Scene environment texture loaded: ") + (scene->GetEnvironmentMapTexture() ? "yes" : "no"));
            g_runtimeDiagnostics.Log("Scene environment intensity: " + std::to_string(scene->GetEnvironmentIntensity()));

            if (cameraComponent && cameraComponent->GetOwner() && cameraComponent->GetCamera())
            {
                auto *cameraOwner = cameraComponent->GetOwner();
                g_runtimeDiagnostics.Log("Main camera entity: " + cameraOwner->GetName());
                g_runtimeDiagnostics.Log("Main camera position: " + FormatVec3(cameraOwner->GetWorldPosition()));
                g_runtimeDiagnostics.Log("Main camera rotation: " + FormatVec3(cameraOwner->GetWorldRotation()));
                g_runtimeDiagnostics.Log("Main camera scale: " + FormatVec3(cameraOwner->GetWorldScale()));
                g_runtimeDiagnostics.Log("Main camera FOV: " + std::to_string(cameraComponent->GetCamera()->GetFOV()));
            }

            for (auto *entity : entities)
            {
                if (!entity)
                {
                    continue;
                }

                if (entity->IsActive())
                {
                    ++activeEntityCount;
                }

                if (auto *meshComponent = entity->GetComponent<scene::MeshComponent>())
                {
                    ++meshComponentCount;
                    if (entity->IsActive() && meshComponent->IsEnabled())
                    {
                        ++activeMeshComponentCount;
                    }
                    if (meshComponent->GetMesh())
                    {
                        ++loadedMeshCount;
                    }

                    g_runtimeDiagnostics.Log(
                        "Mesh entity: " + entity->GetName() + " active=" + std::string(entity->IsActive() ? "yes" : "no") + " componentEnabled=" + std::string(meshComponent->IsEnabled() ? "yes" : "no") + " meshLoaded=" + std::string(meshComponent->GetMesh() ? "yes" : "no") + " source=" + (meshComponent->GetSourceMeshPath().empty() ? std::string("<none>") : meshComponent->GetSourceMeshPath()) + " position=" + FormatVec3(entity->GetWorldPosition()));
                }
            }

            g_runtimeDiagnostics.Log("Scene active entities: " + std::to_string(activeEntityCount));
            g_runtimeDiagnostics.Log("Scene mesh components: " + std::to_string(meshComponentCount));
            g_runtimeDiagnostics.Log("Scene active mesh components: " + std::to_string(activeMeshComponentCount));
            g_runtimeDiagnostics.Log("Scene loaded meshes: " + std::to_string(loadedMeshCount));
            g_runtimeDiagnostics.Log("Queued render commands: " + std::to_string(renderScene.GetQueuedRenderCommandCount()));
        }
#endif
    }
}

int RunRuntime(int argc, char **argv)
{
    // Crashes write a report folder (minidump, call stack, log tail, build ID) beside the executable, or under the
    // user's local app data when that folder is read-only (core/CrashReporter.h).
    // Exported games are renamed copies of the runtime, so reports take the executable's name.
    const auto crashExecutable = PlutoGE::ResolveExecutablePath(argv);
    PlutoGE::core::InstallCrashReporter({crashExecutable.stem().string(), crashExecutable.parent_path()});
    // --scene, --arg, --record-audio and --bake-terrain-overview work with every way of running a project: taken out
    // here, so the modes below see only their own arguments.
    PlutoGE::RuntimeLaunchOptions launch;
    std::vector<char *> remainingArguments;
    {
        std::string error;
        if (!PlutoGE::RuntimeLaunchOptions::Extract({argv, static_cast<std::size_t>(argc)}, launch, remainingArguments, error) ||
            !launch.Apply(error))
        {
            std::cerr << error << '\n';
            return 2;
        }
        remainingArguments.push_back(nullptr);
        argc = static_cast<int>(remainingArguments.size()) - 1;
        argv = remainingArguments.data();
    }
    if (argc == 2 && std::string_view(argv[1]) == "--pack-version")
    {
        std::cout << PlutoGE::assets::kRuntimeContentPackMarker << '\n'
                  << PlutoGE::assets::kRuntimeAssetPipelineMarker << '\n';
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--pack")
    {
        if (argc != 4) { std::cerr << "Usage: --pack <content directory> <output.plutopack>\n"; return 2; }
        std::string error;
        if (!PlutoGE::content::WritePack(argv[2], argv[3], {}, &error)) { std::cerr << error << '\n'; return 1; }
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--verify-pack")
    {
        PlutoGE::content::RegisterAvailablePackKeys();
        if (argc != 3) { std::cerr << "Usage: --verify-pack <file.plutopack>\n"; return 2; }
        std::string error;
        auto pack = PlutoGE::content::Pack::Open(argv[2], &error);
        if (!pack || !pack->Verify(&error)) { std::cerr << error << '\n'; return 1; }
        std::cout << "Verified " << pack->Files().size() << " packed files.\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--pack-info")
    {
        PlutoGE::content::RegisterAvailablePackKeys();
        if (argc != 3) { std::cerr << "Usage: --pack-info <file.plutopack>\n"; return 2; }
        std::string error;
        auto pack = PlutoGE::content::Pack::Open(argv[2], &error);
        if (!pack) { std::cerr << error << '\n'; return 1; }
        std::cout << PlutoGE::content::DescribePack(*pack);
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--make-patch")
    {
        PlutoGE::content::RegisterAvailablePackKeys();
        if (argc != 5) { std::cerr << "Usage: --make-patch <base.plutopack> <updated.plutopack> <Game_P<n>.plutopack>\n"; return 2; }
        std::string error;
        PlutoGE::content::PatchStatistics statistics;
        PlutoGE::content::PackOptions options;
        options.level = 19;
        if (!PlutoGE::content::WritePatchPack(argv[2], argv[3], argv[4], options, &error, &statistics))
        {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << "Patch: " << statistics.added << " added, " << statistics.changed << " changed, " << statistics.removed
                  << " removed (" << statistics.unchanged << " unchanged)\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--pack-diff")
    {
        PlutoGE::content::RegisterAvailablePackKeys();
        if (argc != 4) { std::cerr << "Usage: --pack-diff <before.plutopack> <after.plutopack>\n"; return 2; }
        std::string error;
        auto before = PlutoGE::content::Pack::Open(argv[2], &error);
        auto after = before ? PlutoGE::content::Pack::Open(argv[3], &error) : nullptr;
        if (!after) { std::cerr << error << '\n'; return 1; }
        std::cout << PlutoGE::content::DescribeDifference(PlutoGE::content::ComparePacks(*before, *after));
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--export")
    {
        if (argc < 4)
        {
            std::cerr << "Usage: PlutoGERuntime --export <project.plutoproject> <output executable> [--prune] [--include project://asset] [--no-compression] [--no-texture-cook]" << std::endl;
            return 2;
        }

        PlutoGE::assets::ExportOptions exportOptions;
        for (int i = 4; i < argc; ++i)
        {
            const std::string_view option(argv[i]);
            if (option == "--prune") exportOptions.pruneUnused = true;
            else if (option == "--no-compression") exportOptions.compress = false;
            else if (option == "--no-texture-cook") exportOptions.cookTextures = false;
            else if (option == "--include" && i + 1 < argc) exportOptions.alwaysInclude.emplace_back(argv[++i]);
            else { std::cerr << "Unknown or incomplete export option: " << option << '\n'; return 2; }
        }
        std::string exportError;
        const auto sourceProject = PlutoGE::assets::Project::Load(std::filesystem::path(argv[2]), &exportError);
        if (!sourceProject)
        {
            std::cerr << (exportError.empty() ? "Failed to load the project for export." : exportError) << std::endl;
            return 1;
        }

        const auto exporterExecutable = PlutoGE::ResolveExecutablePath(argv);
        if (!PlutoGE::assets::ExportStandaloneProject(*sourceProject,
                                                       std::filesystem::path(argv[3]),
                                                       exporterExecutable,
                                                       &exportError, exportOptions))
        {
            std::cerr << (exportError.empty() ? "Failed to export the game." : exportError) << std::endl;
            return 1;
        }

        std::cout << "Exported game to " << std::filesystem::absolute(argv[3]).lexically_normal().string() << std::endl;
        return 0;
    }

    if (argc > 2 && std::string_view(argv[1]) == "--import-bench")
    {
        const std::filesystem::path meshPath = std::filesystem::absolute(argv[2]).lexically_normal();
        auto &engine = PlutoGE::core::Engine::GetInstance();
        const auto importStart = std::chrono::high_resolution_clock::now();
        const auto importedMeshSourceAsset = engine.GetMeshImporter().ImportMeshSourceAsset(meshPath.string());
        const auto elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - importStart).count();

        std::cout
            << "Import bench for '" << meshPath.string() << "': "
            << elapsedMs << "ms, "
            << importedMeshSourceAsset.meshData.vertices.size() << " vertices, "
            << importedMeshSourceAsset.meshData.indices.size() << " indices, "
            << importedMeshSourceAsset.materials.size() << " materials, "
            << importedMeshSourceAsset.textures.size() << " textures"
            << std::endl;
        return 0;
    }

    if (argc > 2 && std::string_view(argv[1]) == "--import-bench-full")
    {
        const std::filesystem::path meshPath = std::filesystem::absolute(argv[2]).lexically_normal();
        auto &engine = PlutoGE::core::Engine::GetInstance();
        PlutoGE::core::EngineConfig config{
            PlutoGE::platform::WindowConfig{
                .title = "PlutoGE Import Bench",
                .width = 64,
                .height = 64,
                .resizable = false,
                .visible = false,
                .fullscreen = false,
            }};

        if (!engine.Initialize(config))
        {
            std::cerr << "Failed to initialize engine for full import benchmark." << std::endl;
            return 1;
        }

        const auto importStart = std::chrono::high_resolution_clock::now();
        const auto importedMeshAsset = engine.ImportMeshAsset(meshPath.string());
        const auto elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - importStart).count();

        std::cout
            << "Full import bench for '" << meshPath.string() << "': "
            << elapsedMs << "ms, "
            << importedMeshAsset.materials.size() << " materials"
            << std::endl;

        engine.Shutdown();
        return importedMeshAsset.mesh ? 0 : 1;
    }

    const bool projectBenchmarkEnabled = argc > 1 && std::string_view(argv[1]) == "--benchmark-project";
    std::optional<PlutoGE::ProjectBenchmarkOptions> projectBenchmark;
    if (projectBenchmarkEnabled)
    {
        try { projectBenchmark = PlutoGE::ProjectBenchmarkOptions::Parse({argv + 2, static_cast<std::size_t>(argc - 2)}); }
        catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 2; }
    }
    const std::size_t benchmarkWarmupFrames = projectBenchmark ? projectBenchmark->warmup : 120;
    constexpr std::size_t defaultBenchmarkFrames = 600;
    const bool profilerEnabled = argc > 1 && std::string_view(argv[1]) == "--profiler";
    const bool benchmarkEnabled = projectBenchmarkEnabled || (argc > 1 && std::string_view(argv[1]) == "--benchmark");
    std::size_t benchmarkFrameCount = projectBenchmark ? projectBenchmark->frames : defaultBenchmarkFrames;
    if (benchmarkEnabled && !projectBenchmark && argc > 2)
    {
        try
        {
            benchmarkFrameCount = std::max<std::size_t>(1, std::stoull(argv[2]));
        }
        catch (const std::exception &)
        {
            std::cerr << "Invalid benchmark frame count: " << argv[2] << std::endl;
            return 2;
        }
    }

    const auto executablePath = PlutoGE::ResolveExecutablePath(argv);
    PlutoGE::RuntimeContent temporaryContent;
    auto manifestPath = projectBenchmark ? projectBenchmark->project : argc > 1 && !benchmarkEnabled && !profilerEnabled
                            ? std::filesystem::path(argv[1])
                            : PlutoGE::assets::GetRuntimeManifestPathForExecutable(executablePath);

    if (!projectBenchmark && (argc <= 1 || benchmarkEnabled || profilerEnabled))
    {
        const auto contentPackPath = PlutoGE::assets::GetRuntimeContentPackPathForExecutable(executablePath);
        if (std::filesystem::exists(contentPackPath))
        {
            try { manifestPath = temporaryContent.MountProject(contentPackPath); }
            catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
            // Shader-graph variants the export compiled: the game ships no shader compiler (ExportCookSteps.h).
            PlutoGE::render::ShaderGraphVariantCache::AddPrecompiledRoot(manifestPath.parent_path() / "Cooked" / "ShaderGraphVariants");
        }
    }

#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Initialize(executablePath);
    PlutoGE::scripting::SetScriptLogSink([](PlutoGE::scripting::ScriptLogSeverity severity, std::string_view message)
    {
        const char *prefix = severity == PlutoGE::scripting::ScriptLogSeverity::Error ? "[Script][Error] " :
            severity == PlutoGE::scripting::ScriptLogSeverity::Warning ? "[Script][Warning] " : "[Script] ";
        PlutoGE::g_runtimeDiagnostics.Log(std::string(prefix) + std::string(message));
    });
    PlutoGE::g_runtimeDiagnostics.Log("Runtime start");
    PlutoGE::g_runtimeDiagnostics.Log("Executable: " + executablePath.string());
    PlutoGE::g_runtimeDiagnostics.Log("Manifest: " + manifestPath.string());
    PlutoGE::core::SetCrashContext("Project", manifestPath.string());
    PlutoGE::g_runtimeDiagnostics.Log(std::string("Build: ") + PlutoGE::core::GetBuildId());
#endif

    // PLUTO_LOAD_PROFILE=<file> reports where startup time goes (LoadProfile.h).
    auto &loadProfile = PlutoGE::core::LoadProfile::Get();
    loadProfile.EnableFromEnvironment();
    loadProfile.Mark("Runtime main");
    std::optional<PlutoGE::core::LoadProfile::Phase> startupPhase(std::in_place, "Runtime startup");
    std::optional<PlutoGE::core::CpuScope> startupStage(std::in_place, "Project manifest");

    std::string errorMessage;
    PlutoGE::core::SetCrashPhase("load project manifest");
    auto project = PlutoGE::assets::Project::Load(manifestPath, &errorMessage);
    if (!project)
    {
#ifdef _WIN32
        PlutoGE::g_runtimeDiagnostics.Log("Failed to load project manifest: " + errorMessage);
#endif
        std::cerr << (errorMessage.empty() ? "Failed to load runtime project manifest." : errorMessage) << std::endl;
        return 1;
    }

    auto &engine = PlutoGE::core::Engine::GetInstance();
    engine.GetRhiRenderService().SetGraphicsQualityPresets(project->GetManifest().graphicsQualityPresets);
    engine.GetRhiRenderService().SetRenderingSettings(project->GetManifest().rendering);
    engine.GetAssetManager().SetProjectContext(project->GetRootDirectory().string(), project->GetManifest().assetDirectory, project->GetManifest().assetPipelineVersion);
    startupStage.emplace("Asset catalog");
    const auto catalogPath = project->GetRootDirectory() / "PlutoAssetCatalog.manifest";
    std::error_code catalogError;
    const bool hasCatalog = PlutoGE::content::IsRegularFile(catalogPath, catalogError);
    if (hasCatalog && !engine.GetAssetManager().LoadAssetCatalog(catalogPath.string(), &errorMessage))
    {
        std::cerr << "Failed to load runtime asset catalog: " << errorMessage << std::endl;
        return 1;
    }
    if (!hasCatalog)
    {
        // Source projects need the same identity and Library routes as the
        // editor. Startup is read-only; importing remains an explicit action.
        PlutoGE::assets::AssetDatabase database;
        PlutoGE::assets::AssetScanOptions options;
        options.createMissingMetadata = false;
        options.hashContent = false;
        options.collectDependencies = false;
        // Trusts Library files an editor session already verified (unchanged since); verifies the rest side by side.
        options.importedFileChecks = PlutoGE::assets::SharedImportedFileChecks();
        options.importedFileCheckPersistence = PlutoGE::assets::ImportedFileCheckPersistence::Read;
        if (!database.Scan(*project, options, &errorMessage))
        {
            std::cerr << "Failed to load source project asset catalog: " << errorMessage << std::endl;
            return 1;
        }
        engine.GetAssetManager().SetAssetSnapshot(database.GetCatalog(), database.GetStorageMap());
    }


#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Project root: " + project->GetRootDirectory().string());
    PlutoGE::core::SetCrashPhase("engine initialize");
#endif

    startupStage.reset();
    PlutoGE::core::EngineConfig config{
        PlutoGE::platform::WindowConfig{
            .title = project->GetManifest().windowTitle.empty() ? project->GetManifest().name : project->GetManifest().windowTitle,
            .width = projectBenchmark && projectBenchmark->windowSize ? int(projectBenchmark->windowSize->first)
                                                                      : project->GetManifest().windowWidth,
            .height = projectBenchmark && projectBenchmark->windowSize ? int(projectBenchmark->windowSize->second)
                                                                       : project->GetManifest().windowHeight,
            .resizable = true,
            .visible = !projectBenchmarkEnabled,
            .fullscreen = false,
        }};
    config.vSync = projectBenchmark ? false : project->GetManifest().vSyncEnabled;
    // HDR output (docs/HDR_OUTPUT.md); PLUTO_HDR=off|hdr10|scrgb overrides the project for testing displays.
    config.displayOutput = project->GetManifest().displayOutput;
    config.displayLuminance = project->GetManifest().displayLuminance;
    if (const char *hdr = std::getenv("PLUTO_HDR"))
    {
        const std::string value = hdr;
        config.displayOutput = value == "hdr10"   ? PlutoGE::render::rhi::DisplayOutputMode::Hdr10
                               : value == "scrgb" ? PlutoGE::render::rhi::DisplayOutputMode::ScRgb
                                                  : PlutoGE::render::rhi::DisplayOutputMode::Sdr;
    }
    // The project's frame limit; PLUTO_MAX_FPS=<fps> overrides it (0 for unlimited). Benchmarks are never limited.
    config.framePacing.maxFrameRate = project->GetManifest().maxFrameRate;
    if (const char *maxFps = std::getenv("PLUTO_MAX_FPS"))
    {
        try { config.framePacing.maxFrameRate = std::stod(maxFps); }
        catch (const std::exception &) { std::cerr << "Ignoring invalid PLUTO_MAX_FPS: " << maxFps << std::endl; }
    }
    if (projectBenchmark)
        config.framePacing.maxFrameRate = 0.0;
    config.enableProfiling = profilerEnabled;
    config.graphicsApi = project->GetManifest().graphicsApi;
    config.temporalUpscaler = project->GetManifest().GetTemporalUpscalerOptions();
    if (projectBenchmark && projectBenchmark->upscaler)
    {
        config.temporalUpscaler.technology = projectBenchmark->upscaler->first;
        config.temporalUpscaler.quality = projectBenchmark->upscaler->second;
    }
    config.dynamicResolution = project->GetManifest().GetDynamicResolutionSettings();
    if (projectBenchmark && projectBenchmark->dynamicResolutionFps)
    {
        config.dynamicResolution.enabled = true;
        config.dynamicResolution.targetGpuMs = 1000.0f / *projectBenchmark->dynamicResolutionFps;
    }

    if (!engine.Initialize(config))
    {
#ifdef _WIN32
        PlutoGE::g_runtimeDiagnostics.Log("Engine initialization failed");
#endif
        std::cerr << "Failed to initialize runtime engine." << std::endl;
        return 1;
    }
    // The .NET host and graphics drivers can replace the process's unhandled-exception filter; take it back.
    // A plain launch (no arguments: how players start an exported game) shows a message box after a crash;
    // tools, benchmarks and tests pass arguments and never wait for a click.
    {
        PlutoGE::core::CrashReporterConfig crashConfig{executablePath.stem().string(), executablePath.parent_path()};
        crashConfig.showDialog = argc <= 1;
        PlutoGE::core::InstallCrashReporter(crashConfig);
    }

    loadProfile.Mark("Engine initialized");
    if (projectBenchmark && engine.GetRenderDevice())
        engine.GetRenderDevice()->GetImmediateContext().SetGpuProfilingEnabled(true);
    // A game's uploaded file textures need no CPU copy; anything that reads one later decodes its file again.
    // PLUTO_TEXTURE_PIXELS=keep keeps them (for comparisons).
    if (const char *pixels = std::getenv("PLUTO_TEXTURE_PIXELS"); !(pixels && std::string_view(pixels) == "keep"))
        engine.GetTextureManager().SetPixelRetention(PlutoGE::render::TexturePixelRetention::ReleaseAfterUpload);
    // An exported game's material textures were block compressed when it was cooked (TextureCooking.h): textures load
    // from its content pack without decoding, and nothing is encoded at run time. Source projects have no cooked store.
    {
        auto compression = PlutoGE::render::TextureCompressionSettings::FromEnvironment();
        compression.cookedRoots.push_back(project->GetRootDirectory());
        engine.SetTextureCompression(compression);
    }
    if (projectBenchmark && projectBenchmark->quality)
    {
        auto quality = engine.GetRhiRenderService().GetGraphicsPreset(*projectBenchmark->quality);
        // Each entry was checked on its own when parsed; together they must still make a valid quality.
        if (!PlutoGE::render::ParseGraphicsQuality(projectBenchmark->qualityOverrides, quality,
                                                   PlutoGE::render::UnknownGraphicsQualityKeys::Reject) ||
            !engine.GetRhiRenderService().SetGraphicsQuality(quality))
            throw std::runtime_error("Benchmark quality settings were rejected");
    }

    if (!(projectBenchmark && projectBenchmark->frozenRender) && !project->GetManifest().scriptAssembly.empty())
    {
        const PlutoGE::core::CpuScope scriptScope("Script assembly load");
        const std::string scriptAssemblyPath = engine.GetAssetManager().ResolveAssetPath(project->GetManifest().scriptAssembly);
        // Through the content layer: an exported game's scripts stay inside its content pack.
        if (scriptAssemblyPath.empty() || !PlutoGE::content::Exists(scriptAssemblyPath) || !engine.GetScriptEngine().LoadAssembly(scriptAssemblyPath))
        {
            std::string scriptError;
            if (scriptAssemblyPath.empty())
            {
                scriptError = "The configured assembly path could not be resolved: " + project->GetManifest().scriptAssembly;
            }
            else if (!PlutoGE::content::Exists(scriptAssemblyPath))
            {
                scriptError = "The script assembly does not exist: " + scriptAssemblyPath;
            }
            else
            {
                scriptError = engine.GetScriptEngine().GetLastError();
                if (scriptError.empty())
                {
                    scriptError = "The managed runtime rejected the script assembly: " + scriptAssemblyPath;
                }
            }
#ifdef _WIN32
            PlutoGE::g_runtimeDiagnostics.Log("Failed to load script assembly: " + scriptError);
#endif
            std::cerr << "Failed to load project script assembly: " << scriptError << std::endl;
            engine.Shutdown();
            return 1;
        }
    }

    PlutoGE::core::SetCrashPhase("resolve startup scene");
    const std::string startupScenePath = engine.GetAssetManager().ResolveAssetPath(launch.scene.empty() ? project->GetManifest().startupScene : launch.scene);
    if (startupScenePath.empty())
    {
#ifdef _WIN32
        PlutoGE::g_runtimeDiagnostics.Log("Startup scene path was empty");
#endif
        std::cerr << "Project manifest does not define a valid startup scene." << std::endl;
        engine.Shutdown();
        return 1;
    }

#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Startup scene: " + startupScenePath);
    PlutoGE::core::SetCrashPhase("load startup scene");
#endif
    loadProfile.Mark("Scripts loaded");

    std::unique_ptr<PlutoGE::scene::Scene> scene;
    const auto loadWithScreen = [&](const std::string &path, const PlutoGE::core::SceneLoading::Activation &activate,
                                    const PlutoGE::core::LoadingScreenRequest &screen)
    {
        PlutoGE::core::LoadingScreenSession loading(engine,
            engine.GetLoadingScreens().Resolve(screen, project->GetManifest().loadingScreen));
        return engine.GetSceneLoading().Load(path, activate,
            [&](const PlutoGE::core::SceneLoadStatus &status) { loading.Present(status); },
            [&](const PlutoGE::core::SceneLoadStatus &status) { return loading.IsReadyToFinish(status); });
    };
    if (!loadWithScreen(startupScenePath, [&](auto loaded)
        {
            scene = std::move(loaded);
            engine.SetScene(scene.get());
            if (!(projectBenchmark && projectBenchmark->frozenRender) && !launch.bakeTerrainOverview) engine.StartRuntime();
        }, {}))
    {
        std::cerr << engine.GetSceneLoading().Status().error << std::endl;
        engine.StopRuntime();
        engine.SetScene(nullptr);
        scene.reset();
        engine.Shutdown();
        return 1;
    }
    loadProfile.Mark("Startup scene loaded");
    startupPhase.reset();

    if (launch.bakeTerrainOverview)
    {
        // Every terrain world in the scene: the overview's heights and colours from its tiles (the Terrain Editor's
        // World > Bake Overview), for builds and machines without the editor open.
        int worlds = 0, failures = 0;
        const auto bake = [&](auto &&self, PlutoGE::scene::Entity *entity) -> void {
            for (auto *world : entity->GetComponents<PlutoGE::scene::TerrainWorldComponent>())
            {
                ++worlds;
                if (world->GetOverviewFile().empty() || world->GetOverviewAlbedoFiles().empty())
                {
                    std::cout << entity->GetName() << ": name its Overview File and Overview Albedo Files first (the Terrain "
                                 "Editor's Bake Overview does this).\n";
                    ++failures;
                    continue;
                }
                const auto started = std::chrono::steady_clock::now();
                const auto result = world->BakeOverview();
                const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
                for (const auto &warning : result.warnings)
                    std::cout << entity->GetName() << ": warning: " << warning << '\n';
                if (!result.Ok())
                {
                    std::cout << entity->GetName() << ": " << result.error << '\n';
                    ++failures;
                    continue;
                }
                std::cout << entity->GetName() << ": baked " << result.tiles << " tiles (" << (result.heights ? "heights, " : "")
                          << result.albedos << " tiles coloured) in " << std::fixed << std::setprecision(1) << seconds << " s\n";
            }
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : scene->GetRootEntities())
            bake(bake, root);
        if (worlds == 0)
            std::cout << "The scene has no terrain worlds.\n";
        engine.SetScene(nullptr);
        scene.reset();
        engine.Shutdown();
        return worlds > 0 && failures == 0 ? 0 : 1;
    }

#ifdef _WIN32
    std::vector<PlutoGE::scene::Entity *> loadedEntities;
    for (auto *rootEntity : scene->GetRootEntities())
    {
        PlutoGE::CollectEntitiesRecursive(rootEntity, loadedEntities);
    }
    PlutoGE::g_runtimeDiagnostics.Log("Loaded entity count: " + std::to_string(loadedEntities.size()));
    PlutoGE::g_runtimeDiagnostics.Log(std::string("Startup camera present: ") + (PlutoGE::FindBaseCamera(scene.get()) ? "yes" : "no"));
#endif

    auto &renderScene = engine.GetRenderScene();
    auto &window = engine.GetWindow();
    const auto &runtimeManifest = project->GetManifest();
    if (runtimeManifest.runtimeUpscaler == PlutoGE::assets::RuntimeUpscalerMode::Spatial &&
        runtimeManifest.runtimeRenderScale < 0.999f)
        std::cerr << "Spatial runtime upscaling is not supported by the RHI renderer; rendering at native resolution."
                  << std::endl;
    // Persist filtered command storage across frames to avoid reallocations.
    PlutoGE::scene::CameraCommandFilter baseCameraCommandFilter, baseCameraVisibleFilter;
    PlutoGE::scene::CameraOverlayLayerBuilder overlayCameraLayers;
    PlutoGE::scene::RenderTextureViewBuilder renderTextureViews;
    bool hasLoggedFirstFrame = false;
    int profiledLoadFrames = 0;
    // Scene transitions are profiled too: the load and the two frames after it, named by transition ("Transition 1").
    int sceneTransitions = 0;
    bool hasLoggedFirstFrameDiagnostics = false;
    std::size_t benchmarkFrameIndex = 0;
    // The orientation --camera-pan swings about: the base camera's on the first frame.
    std::optional<glm::vec3> benchmarkCameraBaseRotation;
    // The position --camera-travel moves from: the base camera's on the first frame.
    std::optional<glm::vec3> benchmarkCameraBasePosition;
    std::vector<double> benchmarkFrameTimes;
    std::vector<PlutoGE::ProjectBenchmarkSample> projectBenchmarkSamples;
    PlutoGE::ProjectBenchmarkGpuScopes projectBenchmarkGpuScopes, projectBenchmarkCpuScopes;
    std::uint64_t lastBenchmarkGpuObservation = 0;
    glm::mat4 benchmarkView{1.0f};
    float benchmarkFocalY = 0.0f;
    if (projectBenchmark) projectBenchmarkSamples.reserve(benchmarkFrameCount);
    if (benchmarkEnabled)
        benchmarkFrameTimes.reserve(benchmarkFrameCount);

    std::unique_ptr<PlutoGE::RuntimeProfiler> runtimeProfiler;
    if (profilerEnabled)
    {
        runtimeProfiler = std::make_unique<PlutoGE::RuntimeProfiler>(renderScene);
        if (!engine.GetRenderDevice() || !runtimeProfiler->Initialize(*engine.GetRenderDevice()))
        {
            std::cerr << "Failed to initialize runtime profiler window." << std::endl;
            runtimeProfiler.reset();
            engine.StopRuntime();
            engine.Shutdown();
            return 1;
        }
    }

    // Record, submit and present each frame on the render thread while the next frame simulates. The profiler window
    // draws its overlay into presentation from this thread, so it keeps rendering serial; PLUTO_RENDER_THREAD=0 (or
    // --serial-render for a project benchmark) does too, for comparisons.
    const char *renderThreadSetting = std::getenv("PLUTO_RENDER_THREAD");
    const bool renderThreadDisabled = renderThreadSetting && std::string_view(renderThreadSetting) == "0";
    engine.GetRhiRenderService().SetRenderThreadEnabled(
        !runtimeProfiler && !renderThreadDisabled && !(projectBenchmark && projectBenchmark->serialRender));
    // GPU instance culling (two-phase occlusion) by default; PLUTO_GPU_INSTANCE_CULLING=0 or --cpu-instance-binning bins
    // instanced draws on the CPU instead, for comparisons.
    const char *gpuCullingSetting = std::getenv("PLUTO_GPU_INSTANCE_CULLING");
    engine.GetRhiRenderService().SetGpuInstanceCulling(
        !(gpuCullingSetting && std::string_view(gpuCullingSetting) == "0") && !(projectBenchmark && projectBenchmark->cpuInstanceBinning));
    // Its draws share multi-draw batches by default; PLUTO_GPU_INSTANCE_BATCHING=0 or --no-instance-batching records one
    // call per draw, for comparisons.
    const char *gpuBatchingSetting = std::getenv("PLUTO_GPU_INSTANCE_BATCHING");
    engine.GetRhiRenderService().SetGpuInstanceBatching(
        !(gpuBatchingSetting && std::string_view(gpuBatchingSetting) == "0") && !(projectBenchmark && projectBenchmark->noInstanceBatching));

    while (!window.ShouldClose())
    {
        // The profiler window and project benchmarks (whose ".cpu.csv" lists each main-thread scope) record CPU scopes.
        PlutoGE::core::CpuTrace cpuTrace((runtimeProfiler && runtimeProfiler->profiler.IsRecording()) || projectBenchmark.has_value());
        // The first frames create most GPU resources: a load profile records their main-thread scopes. The render
        // thread presents a frame while the next is prepared, so the second frame's end waits for the first's.
        std::optional<PlutoGE::core::LoadProfile::Phase> loadFramePhase;
        if (profiledLoadFrames < 2)
        {
            const char *frame = ++profiledLoadFrames == 1 ? "First frame" : "Second frame";
            loadFramePhase.emplace(sceneTransitions == 0 ? std::string(frame)
                : "Transition " + std::to_string(sceneTransitions) + ": " + frame, true);
        }
        else if (profiledLoadFrames == 2)
        {
            ++profiledLoadFrames;
            (void)loadProfile.Write();
        }
        PlutoGE::ui::EditorFrameTimingStats frameTiming;
        // Waits out the frame limit before input is read, and measures the delta from frame start to frame start
        // (so input polling and other work inside the frame never shift it). Captured frame times exclude the wait.
        const auto pacing = engine.BeginFrame();
        const auto frameStart = std::chrono::high_resolution_clock::now();
        window.PollEvents();
        const auto currentFrameTime = std::chrono::high_resolution_clock::now();
        const float deltaTime = projectBenchmark ? PlutoGE::ProjectBenchmarkOptions::FixedDelta
                                                 : static_cast<float>(pacing.deltaSeconds);

        PlutoGE::core::SetCrashPhase("scene update");
        if (runtimeProfiler) renderScene.BeginStatsFrame();
        if (scene)
        {
            PlutoGE::core::CpuScope scope("Runtime.SceneUpdate", PlutoGE::core::CpuCategory::Other);
            auto *nativeWindow = static_cast<GLFWwindow *>(window.GetWindow());
            int logicalWidth = 0, logicalHeight = 0;
            glfwGetWindowSize(nativeWindow, &logicalWidth, &logicalHeight);
            const auto framebuffer = window.GetExtents();
            const auto &mouse = window.GetInputState().mouseState;
            const auto viewportInput = PlutoGE::MapRuntimeViewportInput(
                {framebuffer.width, framebuffer.height}, {logicalWidth, logicalHeight},
                {mouse.x, mouse.y}, glfwGetWindowAttrib(nativeWindow, GLFW_FOCUSED) != 0);
            scene->SetRuntimeUIInputOverride(viewportInput.canvasSize, viewportInput.canvasPointer,
                                             viewportInput.pointerInside, viewportInput.logicalViewport);
            // Only the profiler overlay and the benchmark read the per-component and per-script breakdowns.
            scene->SetDetailedTimingEnabled(projectBenchmark.has_value() || runtimeProfiler != nullptr);
            if (projectBenchmark && !projectBenchmark->toggledComponents.empty() && benchmarkFrameIndex > 0 &&
                benchmarkFrameIndex % projectBenchmark->togglePeriodFrames == 0)
            {
                // --toggle-components: flip every matching component, as the inspector's Enabled checkbox does.
                const auto &registry = PlutoGE::scene::ComponentRegistry::Get();
                std::size_t flipped = 0;
                const auto visit = [&](auto &self, PlutoGE::scene::Entity *entity) -> void
                {
                    for (const auto &bucket : entity->GetComponentBuckets())
                        for (auto *component : bucket)
                        {
                            const auto *info = registry.Find(*component);
                            if (!info || std::find(projectBenchmark->toggledComponents.begin(), projectBenchmark->toggledComponents.end(),
                                                   info->typeName) == projectBenchmark->toggledComponents.end())
                                continue;
                            component->SetEnabled(!component->IsEnabled());
                            ++flipped;
                        }
                    for (auto *child : entity->GetChildren()) self(self, child);
                };
                for (auto *root : scene->GetRootEntities()) visit(visit, root);
                std::cerr << "Benchmark frame " << benchmarkFrameIndex << ": toggled " << flipped << " component(s)\n";
            }
            scene->SetSimulationDetail(engine.GetRhiRenderService().GetGraphicsQuality().GetSimulationDetail());
            scene->Update(projectBenchmark && projectBenchmark->frozenRender ? 0.0f : deltaTime);
        }
        const auto updateEnd = std::chrono::high_resolution_clock::now();
        PlutoGE::core::CpuScope renderScope("Runtime.Render", PlutoGE::core::CpuCategory::Rendering);
        frameTiming.sceneUpdateMs = std::chrono::duration<float, std::milli>(updateEnd - currentFrameTime).count();

        if (const auto requestedScene = engine.ConsumeSceneLoadRequest())
        {
            const std::string reference = project->FindSceneAssetReference(requestedScene->scene);
            const std::string requestedPath = reference.empty() ? std::string{} : engine.GetAssetManager().ResolveAssetPath(reference);
            // The loading screen records on this thread.
            (void)engine.GetRhiRenderService().WaitForFrame();
            ++sceneTransitions;
            std::optional<PlutoGE::core::LoadProfile::Phase> transitionPhase;
            if (loadProfile.IsEnabled())
            {
                loadProfile.Mark("Transition " + std::to_string(sceneTransitions) + " requested");
                transitionPhase.emplace("Transition " + std::to_string(sceneTransitions) + ": scene loaded", true);
            }
            if (!loadWithScreen(requestedPath, [&](auto nextScene)
                {
                    auto previousScene = std::move(scene);
                    scene = std::move(nextScene);
                    engine.SetScene(scene.get());
                }, requestedScene->loadingScreen))
                std::cerr << "Scene transition failed: " << engine.GetSceneLoading().Status().error << std::endl;
            transitionPhase.reset();
            if (loadProfile.IsEnabled()) profiledLoadFrames = 0;
            // Loading uses wall time; do not feed that time into the next physics step.
            engine.GetFramePacer().Rebase();
            renderScene.ClearRenderCommands();
            // Keep the loading frame visible until the new scene has submitted
            // its first frame's commands; never present an empty transition frame.
            continue;
        }

#ifdef _WIN32
        if (!hasLoggedFirstFrameDiagnostics)
        {
            PlutoGE::LogSceneDiagnostics(scene.get(), PlutoGE::FindBaseCamera(scene.get()), renderScene);
            hasLoggedFirstFrameDiagnostics = true;
        }
#endif

        const auto windowExtents = window.GetExtents();
        const auto cameraStack = scene ? PlutoGE::scene::ResolveCameraStack(*scene) : PlutoGE::scene::CameraStack{};
        if (auto *cameraComponent = cameraStack.base;
            cameraComponent && windowExtents.width > 0 && windowExtents.height > 0)
        {
            PlutoGE::core::SetCrashPhase("render frame");
            if (projectBenchmark && projectBenchmark->cameraPanDegrees > 0.0f)
                if (auto *cameraEntity = cameraComponent->GetOwner())
                {
                    if (!benchmarkCameraBaseRotation) benchmarkCameraBaseRotation = cameraEntity->GetRotation();
                    cameraEntity->SetRotation(*benchmarkCameraBaseRotation +
                                              glm::vec3(0.0f, projectBenchmark->CameraPanOffset(benchmarkFrameIndex), 0.0f));
                }
            if (projectBenchmark && projectBenchmark->cameraTravelMetres > 0.0f)
                if (auto *cameraEntity = cameraComponent->GetOwner())
                {
                    if (!benchmarkCameraBasePosition) benchmarkCameraBasePosition = cameraEntity->GetPosition();
                    const glm::vec3 forward = glm::vec3(cameraEntity->GetWorldTransform() * glm::vec4(0, 0, -1, 0));
                    const glm::vec2 horizontal(forward.x, forward.z);
                    const glm::vec2 direction = glm::dot(horizontal, horizontal) > 1.e-8f ? glm::normalize(horizontal) : glm::vec2(0, -1);
                    cameraEntity->SetPosition(*benchmarkCameraBasePosition + glm::vec3(direction.x, 0.0f, direction.y) *
                                              projectBenchmark->CameraTravelOffset(benchmarkFrameIndex));
                }
            const auto cameraData = cameraComponent->GetCameraData(windowExtents.width, windowExtents.height);
            benchmarkView = cameraData.view;
            benchmarkFocalY = cameraData.projection[1][1];
            const auto cameraLights = PlutoGE::scene::CollectCameraLights(*scene, *cameraComponent);
            auto lighting = PlutoGE::render::BuildSceneLighting(cameraData, scene.get(), cameraLights);
            if (projectBenchmark)
                lighting.geometryDiagnosticMode = projectBenchmark->geometryDiagnostic;
            if (projectBenchmark && benchmarkFrameIndex == 0)
                std::cerr << "Benchmark base camera: " << lighting.cameraPosition.x << ',' << lighting.cameraPosition.y << ','
                          << lighting.cameraPosition.z << "; lights " << cameraLights.size()
                          << "; directional intensity " << lighting.directionalIntensity
                          << "; shadows " << lighting.shadowsEnabled
                          << "; shadow method " << static_cast<unsigned>(lighting.shadowMethod)
                          << "; diagnostic mode " << static_cast<unsigned>(lighting.geometryDiagnosticMode) << '\n';
            std::vector<PlutoGE::render::IPostProcessEffect *> postProcessEffects;
            postProcessEffects.reserve(cameraComponent->GetPostProcessEffects().size());
            for (const auto &effect : cameraComponent->GetPostProcessEffects())
            {
                // Every frame, so scripts re-enabling an effect cannot reinstate it.
                if (projectBenchmark && effect && projectBenchmark->DisablesEffect(effect->GetTypeName()))
                    effect->SetEnabled(false);
                postProcessEffects.push_back(effect.get());
            }
            // Runs on the render thread: a copy taken under the texture's own lock (its pixels may be released).
            const auto readTexturePixels = [](const PlutoGE::render::Texture &texture) { return texture.CopyRgba8Bytes(); };
            // The base camera draws its frustum- and distance-culled commands at their view LODs; shadows and GI
            // read the camera's whole scene, as the editor's game view does.
            renderScene.PrepareVisibleRenderCommands(cameraData, static_cast<int>(windowExtents.height),
                                                     engine.GetRhiRenderService().GetGraphicsQuality().GetViewDetail());
            const auto sceneCommands = renderScene.GetSceneRenderCommandView();
            const auto cameraCommands = baseCameraCommandFilter.Apply(*scene, cameraComponent->GetTagFilter(), sceneCommands);
            const auto visibleCommands = baseCameraVisibleFilter.Apply(*scene, cameraComponent->GetTagFilter(),
                                                                       renderScene.GetVisibleRenderCommandView());
            const auto overlays = overlayCameraLayers.Build(*scene, cameraStack.overlays, sceneCommands,
                                                            windowExtents.width, windowExtents.height);
            const auto textureViews = renderTextureViews.Build(*scene, cameraStack.textureCameras, sceneCommands);
            if (!engine.GetRhiRenderService().RenderTextures(textureViews, readTexturePixels, scene.get()))
                std::cerr << "Failed to render the frame's render textures." << std::endl;
            if (!engine.GetRhiRenderService().RenderSceneAndPresent(
                    cameraData, lighting, visibleCommands, readTexturePixels, scene.get(), postProcessEffects, overlays,
                    std::span<PlutoGE::scene::Light *const>(cameraLights), cameraCommands))
            {
                std::cerr << "Failed to render the runtime frame." << std::endl;
                window.RequestClose();
            }
        }
        renderScene.ClearRenderCommands();

        renderScope.End();
        if (runtimeProfiler)
        {
            const auto frameEnd = std::chrono::high_resolution_clock::now();
            frameTiming.viewportRenderMs = std::chrono::duration<float, std::milli>(frameEnd - updateEnd).count();
            frameTiming.eventPollingMs = std::chrono::duration<float, std::milli>(currentFrameTime - frameStart).count();
            frameTiming.mouseReports = window.GetLastPollMouseReports();
            frameTiming.framePacingWaitMs = static_cast<float>(pacing.waitedSeconds * 1000.0);
            frameTiming.frameDeltaMs = static_cast<float>(pacing.deltaSeconds * 1000.0);
            frameTiming.measuredFrameIntervalMs = static_cast<float>(pacing.measuredSeconds * 1000.0);
            frameTiming.maxFrameRate = static_cast<float>(engine.GetMaxFrameRate());
            frameTiming.gameViewportWidth = windowExtents.width;
            frameTiming.gameViewportHeight = windowExtents.height;
            frameTiming.renderedViewportCount = 1;
            frameTiming.renderedViewportPixels = std::uint64_t((std::max)(0, windowExtents.width)) * (std::max)(0, windowExtents.height);
            frameTiming.vSyncEnabled = config.vSync;
            frameTiming.rhiTimingStats = engine.GetRenderDevice()->GetTimingStats("Scene");
            frameTiming.rhiSceneTimingStats = engine.GetRhiRenderService().GetTimingStats();
            if (scene)
            {
                const auto &update = scene->GetUpdateTimingStats();
                frameTiming.scenePreparationMs = update.preparationMs;
                frameTiming.sceneRuntimeUiMs = update.runtimeUiMs;
                frameTiming.sceneComponentsMs = update.componentsMs;
                frameTiming.sceneLateScriptsMs = update.lateScriptsMs;
                frameTiming.sceneAudioMs = update.audioMs;
                frameTiming.sceneRenderSubmissionMs = update.renderSubmissionMs;
                frameTiming.sceneMeshSubmissionMs = update.meshSubmissionMs;
                frameTiming.sceneTerrainSubmissionMs = update.terrainSubmissionMs;
                frameTiming.sceneFoliageSubmissionMs = update.foliageSubmissionMs;
                frameTiming.scenePhysicsMs = update.physicsMs;
                frameTiming.componentTimings = update.componentTimings;
                frameTiming.animationTimings = update.animationTimings;
                frameTiming.scriptUpdateTimings = update.scriptUpdateTimings;
                frameTiming.scriptLateUpdateTimings = update.scriptLateUpdateTimings;
            }
            runtimeProfiler->profiler.CompleteFrame(
                std::chrono::duration<float, std::milli>(frameEnd - frameStart).count(),
                frameTiming, {}, renderScene.GetStats(), PlutoGE::render::RmlUiRuntime::Get().GetCpuTiming(),
                cpuTrace.TakeSamples(), cpuTrace.GetDroppedCount());
            runtimeProfiler->Draw();
        }

        if (benchmarkEnabled)
        {
            if (benchmarkFrameIndex >= benchmarkWarmupFrames)
            {
                if (projectBenchmark)
                {
                    const auto end = std::chrono::high_resolution_clock::now();
                    PlutoGE::ProjectBenchmarkSample sample;
                    sample.frameMs = std::chrono::duration<double, std::milli>(end - frameStart).count();
                    sample.updateMs = frameTiming.sceneUpdateMs;
                    sample.renderPresentMs = std::chrono::duration<double, std::milli>(end - updateEnd).count();
                    sample.uiMs = PlutoGE::render::RmlUiRuntime::Get().GetCpuTiming().TotalMs();
                    const auto &update = scene->GetUpdateTimingStats();
                    const auto &render = engine.GetRhiRenderService().GetTimingStats();
                    const auto &ui = PlutoGE::render::RmlUiRuntime::Get().GetCpuTiming();
                    const auto rhiDevice = engine.GetRenderDevice()->GetTimingStats("Scene");
                    const glm::vec3 benchmarkEye = glm::inverse(benchmarkView)[3];
                    double scriptsMs = 0, animationMs = 0;
                    for (const auto &timing : update.scriptUpdateTimings) scriptsMs += timing.totalMs;
                    for (const auto &timing : update.componentTimings)
                        if (timing.name.find("AnimationComponent") != std::string::npos) animationMs += timing.totalMs;
                    sample.details = {update.preparationMs, update.runtimeUiMs, update.componentsMs, update.physicsMs,
                        update.lateScriptsMs, update.audioMs, update.renderSubmissionMs, render.commandTranslationMs,
                        render.skinningUploadMs, render.sceneSetupMs, render.renderRecordingMs, render.beginFrameMs,
                        render.shadowRecordingMs, render.geometryRecordingMs, render.postProcessRecordingMs, render.submitMs,
                        scriptsMs, animationMs, render.skinningWaitMs, render.skinningCallerMs,
                        ui.synchronizeMs, ui.inputUpdateMs, ui.renderMs,
                        static_cast<double>(render.skinningVertexCount), static_cast<double>(render.recordedGeometryDrawCount),
                        static_cast<double>(render.recordedShadowDrawCount),
                        static_cast<double>(render.renderSize.width), static_cast<double>(render.renderSize.height),
                        static_cast<double>(render.outputSize.width), static_cast<double>(render.outputSize.height),
                        static_cast<double>(render.geometryTriangles[0]), static_cast<double>(render.recordedGeometryInstanceCount),
                        render.parallelRecording ? 1.0 : 0.0, rhiDevice.descriptorCpuMs, static_cast<double>(rhiDevice.descriptorBindCalls),
                        static_cast<double>(rhiDevice.uniformBytesUploaded), static_cast<double>(rhiDevice.persistentUniformBytesUploaded),
                        static_cast<double>(render.virtualShadows.pageDrawBatches),
                        static_cast<double>(render.pointShadowFaceUpdates), static_cast<double>(render.pointShadowDraws),
                        static_cast<double>(render.pointShadowObjectUploads),
                        static_cast<double>(render.pointShadowInvalidations[1]), static_cast<double>(render.pointShadowInvalidations[2]),
                        static_cast<double>(render.pointShadowInvalidations[3]), static_cast<double>(render.pointShadowStaticFaceUpdates),
                        render.instanceBinningMs, render.instancePreparationMs,
                        render.visiblePreparationMs, render.shadowPreparationMs, render.giPreparationMs, render.batchingMs,
                        static_cast<double>(render.rebuiltDrawPackets),
                        render.virtualShadowsActive ? 1.0 : 0.0, static_cast<double>(render.virtualShadows.rebuiltPackets),
                        static_cast<double>(render.virtualShadows.dirty), static_cast<double>(render.virtualShadows.deferred),
                        static_cast<double>(render.virtualShadows.submittedTriangles),
                        static_cast<double>(render.virtualShadows.updated),
                        static_cast<double>(render.virtualShadows.submittedIndirectCommands),
                        render.virtualShadows.clusteredChunks ? 1.0 : 0.0,
                        static_cast<double>(render.virtualShadows.maxDirtyPageTriangles),
                        static_cast<double>(render.virtualShadows.requested),
                        static_cast<double>(render.virtualShadows.DirtyFineTriangles()),
                        static_cast<double>(render.virtualShadows.dirtyTrianglesByLevel[render.virtualShadows.rootLevel]),
                        static_cast<double>(render.virtualShadows.rootLevel),
                        static_cast<double>(render.virtualShadows.resolutionScale),
                        static_cast<double>(render.virtualShadows.newDirty), static_cast<double>(render.virtualShadows.changedDirty),
                        static_cast<double>(render.virtualShadows.evicted), static_cast<double>(render.virtualShadows.cacheHits),
                        static_cast<double>(render.virtualShadows.staticDirty),
                        static_cast<double>(render.virtualShadows.dynamicCasterChunks),
                        render.virtualShadows.staticLayer ? 1.0 : 0.0,
                        static_cast<double>(render.virtualShadows.chunking),
                        static_cast<double>(render.virtualShadows.lodVariantChunks),
                        static_cast<double>(render.virtualShadows.motionUpdated),
                        static_cast<double>(render.instanceCulling.instances), static_cast<double>(render.instanceCulling.outside),
                        static_cast<double>(render.instanceCulling.occluded), static_cast<double>(render.instanceCulling.recovered),
                        static_cast<double>(render.instanceCulling.drawn), static_cast<double>(render.instanceCulling.triangles),
                        render.rayTracedSceneRebuilt ? 1.0 : 0.0, static_cast<double>(render.rebuiltOpaqueBatchGroups),
                        static_cast<double>(render.rebuiltOpaqueBatchDraws), static_cast<double>(render.visibleDrawCount),
                        static_cast<double>(render.gpuBinnedDraws), static_cast<double>(render.gpuBinnedBatches),
                        static_cast<double>(render.deferredCapturePixels),
                        benchmarkEye.x, benchmarkEye.y, benchmarkEye.z,
                        -benchmarkView[0][2], -benchmarkView[1][2], -benchmarkView[2][2], benchmarkFocalY, 0};
                    const auto addCpuScopes = [&](std::string_view group, const auto &timings)
                    {
                        for (const auto &timing : timings)
                            projectBenchmarkCpuScopes[std::string(group) + " / " + timing.name].push_back(timing.totalMs);
                    };
                    addCpuScopes("Component", update.componentTimings);
                    addCpuScopes("Animation", update.animationTimings);
                    addCpuScopes("Script", update.scriptUpdateTimings);
                    addCpuScopes("Late script", update.scriptLateUpdateTimings);
                    // Main-thread CPU scopes, summed per frame by name: their max and p95 show which work makes a spike.
                    {
                        std::map<std::string, float> traced;
                        for (const auto &traceSample : cpuTrace.TakeSamples())
                            traced[traceSample.name] += traceSample.durationMs;
                        for (const auto &[name, ms] : traced)
                            projectBenchmarkCpuScopes["Trace / " + name].push_back(ms);
                    }
                    const auto gpu = engine.GetRenderDevice()->GetTimingStats("Scene");
                    sample.gpuAvailable = gpu.hasGpuResult && gpu.gpuObservationId != 0 &&
                        gpu.gpuObservationId != lastBenchmarkGpuObservation;
                    sample.details.back() = static_cast<double>(gpu.gpuObservationId);
                    lastBenchmarkGpuObservation = gpu.gpuObservationId;
                    sample.gpuMs = gpu.frameGpuMs;
                    sample.skinningMs = engine.GetRhiRenderService().GetTimingStats().skinningDeformationMs;
                    std::map<std::string, float> gpuScopeTotals;
                    std::map<std::string, unsigned> scopeOccurrences;
                    for (const auto &scope : gpu.gpuScopes)
                    {
                        if (scope.name == "RHI VSM Planning / Receiver requests") sample.shadowRequestMs = scope.milliseconds;
                        if (sample.gpuAvailable)
                            gpuScopeTotals[scope.name + " #" + std::to_string(++scopeOccurrences[scope.name])] = scope.milliseconds;
                    }
                    for (const auto &[name, milliseconds] : gpuScopeTotals)
                        projectBenchmarkGpuScopes[name].push_back(milliseconds);
                    projectBenchmarkSamples.push_back(sample);
                }
                benchmarkFrameTimes.push_back(
                    std::chrono::duration<double, std::milli>(
                        std::chrono::high_resolution_clock::now() - currentFrameTime).count());
            }
            if (projectBenchmark && projectBenchmark->captureSequence > 0 && !benchmarkFrameTimes.empty() &&
                benchmarkFrameTimes.size() + projectBenchmark->captureSequence > benchmarkFrameCount &&
                engine.GetRhiRenderService().WaitForFrame())
            {
                const auto size = engine.GetRhiRenderService().GetTimingStats().outputSize;
                std::ostringstream name;
                name << projectBenchmark->capture.stem().string() << '_' << std::setw(4) << std::setfill('0')
                     << benchmarkFrameTimes.size() + projectBenchmark->captureSequence - benchmarkFrameCount << ".png";
                std::string error;
                if (!PlutoGE::WriteFrameCapture(engine.GetRenderDevice(), engine.GetRhiRenderService().GetPresentedSceneTexture(),
                                                size.width, size.height, projectBenchmark->capture.parent_path() / name.str(), error))
                    std::cerr << error << std::endl;
            }
            ++benchmarkFrameIndex;
            if (benchmarkFrameTimes.size() >= benchmarkFrameCount)
                window.RequestClose();
        }

#ifdef _WIN32
        if (!hasLoggedFirstFrame)
        {
            PlutoGE::g_runtimeDiagnostics.Log("First frame completed successfully");
            if (config.temporalUpscaler.technology != PlutoGE::render::rhi::TemporalUpscaler::None)
            {
                const auto &status = engine.GetRhiRenderService().GetTemporalUpscalerStatus();
                PlutoGE::g_runtimeDiagnostics.Log(
                    std::string("Temporal upscaler: ") + (status.active ? "active" : "fallback") +
                    (status.reason.empty() ? std::string{} : " (" + status.reason + ")"));
            }
            hasLoggedFirstFrame = true;
        }
#endif
    }

    // Finish the frame in flight before reading its output or releasing what it renders.
    if (!engine.GetRhiRenderService().WaitForFrame())
        std::cerr << "The last runtime frame failed to render." << std::endl;
    (void)loadProfile.Write();
    runtimeProfiler.reset();

    if (benchmarkEnabled && !projectBenchmark && !benchmarkFrameTimes.empty())
    {
        std::sort(benchmarkFrameTimes.begin(), benchmarkFrameTimes.end());
        double totalMilliseconds = 0.0;
        for (const double frameTime : benchmarkFrameTimes)
            totalMilliseconds += frameTime;

        const auto percentile = [&](double fraction)
        {
            const auto index = (std::min)(
                benchmarkFrameTimes.size() - 1,
                static_cast<std::size_t>(fraction * static_cast<double>(benchmarkFrameTimes.size() - 1)));
            return benchmarkFrameTimes[index];
        };
        const double averageMilliseconds = totalMilliseconds / static_cast<double>(benchmarkFrameTimes.size());
        const auto reportPath = executablePath.parent_path() / (executablePath.stem().string() + ".benchmark.txt");
        std::ofstream report(reportPath, std::ios::out | std::ios::trunc);
        if (report.is_open())
        {
            report << "Resolution: " << window.GetExtents().width << " x " << window.GetExtents().height << '\n'
                   << "Frames: " << benchmarkFrameTimes.size() << '\n'
                   << "Average: " << averageMilliseconds << " ms (" << 1000.0 / averageMilliseconds << " FPS)\n"
                   << "Min: " << benchmarkFrameTimes.front() << " ms\n"
                   << "Median: " << percentile(0.50) << " ms\n"
                   << "P95: " << percentile(0.95) << " ms\n"
                   << "P99: " << percentile(0.99) << " ms\n"
                   << "Max: " << benchmarkFrameTimes.back() << " ms\n";
        }
    }

#ifdef _WIN32
    PlutoGE::core::SetCrashPhase("shutdown");
    PlutoGE::g_runtimeDiagnostics.Log("Window requested close");
#endif
    bool benchmarkSucceeded = true;
    if (projectBenchmark)
    {
        benchmarkSucceeded = projectBenchmarkSamples.size() == projectBenchmark->frames;
        std::cerr << "Benchmark directional shadows: " << engine.GetRhiRenderService().GetTimingStats().directionalShadowStatus << '\n';
        try
        {
            if (benchmarkSucceeded)
            {
                std::cout << PlutoGE::SummarizeProjectBenchmark(projectBenchmarkSamples, projectBenchmarkGpuScopes);
                PlutoGE::WriteProjectBenchmark(projectBenchmark->output, projectBenchmarkSamples);
                PlutoGE::WriteProjectBenchmarkGpuScopes(projectBenchmark->output, std::move(projectBenchmarkGpuScopes));
                PlutoGE::WriteProjectBenchmarkGpuScopes(projectBenchmark->output, std::move(projectBenchmarkCpuScopes), ".cpu.csv");
            }
            else std::cerr << "Benchmark ended before collecting the requested samples.\n";
            if (benchmarkSucceeded && !projectBenchmark->capture.empty())
            {
                // Output size is recorded with every sample; the last frame is still resident.
                const auto &details = projectBenchmarkSamples.back().details;
                const auto detail = [&](std::string_view name)
                {
                    const auto &names = PlutoGE::ProjectBenchmarkSample::DetailNames;
                    return static_cast<std::uint32_t>(details[std::find(names.begin(), names.end(), name) - names.begin()]);
                };
                std::string error;
                if (!PlutoGE::WriteFrameCapture(engine.GetRenderDevice(), engine.GetRhiRenderService().GetPresentedSceneTexture(),
                                                detail("output_width"), detail("output_height"), projectBenchmark->capture, error))
                {
                    std::cerr << error << std::endl;
                    benchmarkSucceeded = false;
                }
            }
        }
        catch (const std::exception &error) { std::cerr << error.what() << '\n'; benchmarkSucceeded = false; }
    }
    if (projectBenchmark) std::cerr << "Benchmark: stopping gameplay\n";
#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Stopping gameplay");
#endif
    engine.StopRuntime();
    if (projectBenchmark) std::cerr << "Benchmark: releasing scene\n";
#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Releasing scene");
#endif
    engine.SetScene(nullptr);
    scene.reset();
    if (projectBenchmark) std::cerr << "Benchmark: shutting down engine\n";
#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Shutting down engine");
#endif
    engine.Shutdown();
    if (projectBenchmark) std::cerr << "Benchmark: shutdown complete\n";

#ifdef _WIN32
    PlutoGE::g_runtimeDiagnostics.Log("Runtime shutdown complete");
#endif
    return benchmarkSucceeded ? 0 : 1;
}

#if defined(_WIN32)
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    // GUI executables do not allocate a console. Join the caller's console when
    // launched from a terminal, preserving any inherited file/pipe redirection.
    const auto isRedirected = [](DWORD stream)
    {
        const HANDLE handle = GetStdHandle(stream);
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE) return false;
        const DWORD type = GetFileType(handle);
        return type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE;
    };
    const bool inputRedirected = isRedirected(STD_INPUT_HANDLE);
    const bool outputRedirected = isRedirected(STD_OUTPUT_HANDLE);
    const bool errorRedirected = isRedirected(STD_ERROR_HANDLE);
    if (AttachConsole(ATTACH_PARENT_PROCESS))
    {
        if (!inputRedirected) static_cast<void>(std::freopen("CONIN$", "r", stdin));
        if (!outputRedirected) static_cast<void>(std::freopen("CONOUT$", "w", stdout));
        if (!errorRedirected) static_cast<void>(std::freopen("CONOUT$", "w", stderr));
        std::cin.clear();
        std::cout.clear();
        std::cerr.clear();
        std::clog.clear();
    }
    return RunRuntime(__argc, __argv);
}
#else
int main(int argc, char **argv)
{
    return RunRuntime(argc, argv);
}
#endif
