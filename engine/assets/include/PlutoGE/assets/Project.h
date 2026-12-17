#pragma once
#include <functional>

#include "PlutoGE/assets/PackagingSettings.h"
#include "PlutoGE/assets/AssetType.h"
#include "PlutoGE/assets/ParticleSystemAsset.h"
#include "PlutoGE/render/GraphicsQualityPresets.h"
#include "PlutoGE/render/RenderingSettings.h"
#include "PlutoGE/render/DynamicResolution.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "PlutoGE/render/rhi/Types.h"

namespace PlutoGE::assets
{
    struct ProjectAssetEntry
    {
        std::string reference;
        std::uintmax_t size = 0;
        ProjectAssetType type = ProjectAssetType::Unknown;
    };

    struct ProjectEditorCameraSettings
    {
        float positionX = 0.0f;
        float positionY = 2.0f;
        float positionZ = 6.0f;
        float moveSpeed = 6.0f;
        float yawDegrees = 0.0f;
        float pitchDegrees = 0.0f;
        float fovY = 45.0f;
        float nearPlane = 0.1f;
        float farPlane = 100.0f;
        bool renderRuntimeUI = false;
    };

    // Editor-only: where the viewport camera was in one scene (EDITOR_SCENE_CAMERA in the editor state file).
    struct ProjectEditorSceneCamera
    {
        std::string scene;
        float positionX = 0.0f;
        float positionY = 0.0f;
        float positionZ = 0.0f;
        float yawDegrees = 0.0f;
        float pitchDegrees = 0.0f;
    };

    struct ProjectPostProcessParameter
    {
        std::string name;
        int type = 0;
        std::string value;
    };

    struct ProjectPostProcessEffect
    {
        std::string typeName;
        bool enabled = true;
        std::vector<ProjectPostProcessParameter> parameters;
    };

    enum class RuntimeUpscalerMode
    {
        None = 0,
        Spatial,
        Dlss,
        Fsr2,
        Fsr3,
    };

    struct ServerEnvironmentVariable
    {
        std::string name;
        std::string value;
    };

    struct ProjectServerSettings
    {
        std::string startupScene;
        std::string outputExecutable = "Build/Server/GameServer.exe";
        int tickRate = 60;
        std::vector<std::string> scripts;
        std::vector<ServerEnvironmentVariable> environment;
    };

    // Shared validation for authoring, export and command-line overrides.
    bool IsServerEnvironmentName(std::string_view name);

    struct ProjectManifest
    {
        std::string name = "UntitledProject";
        std::string assetDirectory = "Assets";
        // Version 2 gates persistent settings/correspondence; version 3 stores
        // imported products in Library. Existing projects retain their persisted
        // version until explicitly migrated; Project::Create selects version 3.
        std::uint32_t assetPipelineVersion = 1;
        std::string startupScene;
        bool buildUsedAssetsOnly = false;
        // Shipping compiles scripts optimised (Release) and leaves out the script SDK; Development keeps debug
        // scripts for attaching a debugger to the built game.
        bool buildShipping = false;
        // Last game build location, relative to the project root when inside it.
        std::string buildOutput;
        std::vector<std::string> buildAlwaysInclude;
        ProjectPackagingSettings packaging;
        ProjectServerSettings server;
        // Project-wide .plutoloading asset for transitions that do not choose one.
        // Empty shows no loading screen.
        std::string loadingScreen;
        render::GraphicsQualityPresets graphicsQualityPresets;
        // Applied to the editor viewports and the runtime alike.
        render::RenderingSettings rendering;
        std::string scriptAssembly;
        std::string windowTitle = "PlutoGE Runtime";
        int windowWidth = 1280;
        int windowHeight = 720;
        bool vSyncEnabled = true;
        // HDR_OUTPUT <Off|HDR10|scRGB> <paper white nits> <peak nits>: the runtime's display output
        // (docs/HDR_OUTPUT.md). Written only when it differs from SDR at the default brightness.
        render::rhi::DisplayOutputMode displayOutput = render::rhi::DisplayOutputMode::Sdr;
        render::rhi::DisplayOutputLuminance displayLuminance;
        // MAX_FRAME_RATE <fps>: the runtime's frame limit; 0 is unlimited (see core::FramePacingSettings).
        float maxFrameRate = 0.0f;
        render::rhi::GraphicsApi graphicsApi = render::rhi::GraphicsApi::Vulkan;
        RuntimeUpscalerMode runtimeUpscaler = RuntimeUpscalerMode::None;
        float runtimeRenderScale = 1.0f;
        // RUNTIME_DYNAMIC_RESOLUTION <0|1> <target FPS> <minimum scale>: automatic render resolution.
        bool runtimeDynamicResolution = false;
        float runtimeDynamicResolutionTargetFps = 60.0f;
        float runtimeDynamicResolutionMinimumScale = 0.5f;
        float runtimeUpscaleSharpness = 0.25f;
        render::rhi::UpscalerQuality runtimeUpscalerQuality = render::rhi::UpscalerQuality::Quality;
        float editorFontSize = 15.0f;
        std::string editorFont = "Roboto";
        ProjectEditorCameraSettings editorCamera;
        std::string editorCameraPostProcessPreset;
        std::vector<ProjectPostProcessEffect> editorCameraPostProcessEffects;
        // Editor-only (per-user state file): the scene the editor reopens, and the camera per scene.
        // Exported games always start in startupScene.
        std::string editorLastScene;
        std::vector<ProjectEditorSceneCamera> editorSceneCameras;
        std::vector<ProjectAssetEntry> assetEntries;

        [[nodiscard]] render::rhi::TemporalUpscalerOptions GetTemporalUpscalerOptions() const noexcept;
        [[nodiscard]] render::DynamicResolutionSettings GetDynamicResolutionSettings() const noexcept;
    };

    class Project
    {
    public:
        static constexpr std::string_view kProjectAssetScheme = "project://";
        static constexpr std::string_view kEngineAssetScheme = "engine://";
        static constexpr std::string_view kBuiltinCubeMeshReference = "engine://builtin/mesh/cube";
        static constexpr std::string_view kBuiltinSphereMeshReference = "engine://builtin/mesh/sphere";
        static constexpr std::string_view kBuiltinPlaneMeshReference = "engine://builtin/mesh/plane";
        static constexpr std::string_view kBuiltinCylinderMeshReference = "engine://builtin/mesh/cylinder";
        static constexpr std::string_view kBuiltinQuadMeshReference = "engine://builtin/mesh/quad";
        static constexpr std::string_view kBuiltinDefaultMaterialReference = "engine://builtin/material/default";
        static constexpr std::string_view kBuiltinDefaultShadedMaterialReference = "engine://builtin/material/default-shaded";
        static constexpr std::string_view kBuiltinDefaultShaderGraphReference = "engine://builtin/shadergraph/default-lit";
        static constexpr std::string_view kBuiltinDefaultUnlitShaderGraphReference = "engine://builtin/shadergraph/default-unlit";
        static constexpr std::string_view kBuiltinWaterSplashParticlesReference = assets::kBuiltinWaterSplashParticlesReference;

        Project(std::filesystem::path manifestPath, ProjectManifest manifest);

        static std::unique_ptr<Project> Create(const std::filesystem::path &manifestPath,
                                               std::string projectName,
                                               std::string *errorMessage = nullptr);
        static std::unique_ptr<Project> Load(const std::filesystem::path &manifestPath,
                                             std::string *errorMessage = nullptr);

        static bool IsProjectAssetReference(std::string_view reference);
        static bool IsEngineAssetReference(std::string_view reference);
        static ProjectAssetType GetAssetTypeForReference(std::string_view reference);
        static std::string_view GetAssetTypeName(ProjectAssetType type);
        static ProjectAssetType ParseAssetTypeName(std::string_view typeName);
        static std::vector<std::string> GetBuiltinAssetReferences();

        bool Save(std::string *errorMessage = nullptr) const;
        // Writes only the per-user editor state file; the shared manifest is untouched.
        bool SaveEditorState() const;
        void RefreshAssetRegistry();
        // Per-user editor state (camera, font) beside the manifest: <root>/.plutoge-editor/<name>.editor-state.
        [[nodiscard]] static std::filesystem::path GetEditorStatePath(const std::filesystem::path &manifestPath);
        // Exported runtime manifests carry no editor state.
        void SetPersistEditorState(bool persist) { m_persistEditorState = persist; }
        // Update one known changed file without enumerating unrelated assets.
        // Missing files are removed; I/O failures leave the registry unchanged.
        bool RefreshAssetEntry(const std::filesystem::path &filePath, std::string *errorMessage = nullptr);

        std::string MakeAssetReference(const std::filesystem::path &filePath) const;
        std::filesystem::path ResolveAssetReference(std::string_view reference) const;
        std::string FindSceneAssetReference(std::string_view nameOrReference) const;
        bool IsInAssetDirectory(const std::filesystem::path &filePath) const;

        const ProjectManifest &GetManifest() const { return m_manifest; }
        ProjectManifest &GetManifest() { return m_manifest; }
        const std::filesystem::path &GetManifestPath() const { return m_manifestPath; }
        const std::filesystem::path &GetRootDirectory() const { return m_rootDirectory; }
        std::filesystem::path GetAssetDirectoryPath() const;

    private:
        std::filesystem::path m_manifestPath;
        bool m_persistEditorState = true;
        std::filesystem::path m_rootDirectory;
        ProjectManifest m_manifest;
    };

    std::filesystem::path GetRuntimeManifestPathForExecutable(const std::filesystem::path &executablePath);
    std::filesystem::path GetRuntimeContentPackPathForExecutable(const std::filesystem::path &executablePath);
    std::filesystem::path FindRuntimeExecutable(const std::filesystem::path &searchRoot);
    std::filesystem::path FindServerExecutable(const std::filesystem::path &searchRoot);
    inline constexpr std::string_view kHeadlessServerMarker = "PLUTOGE_HEADLESS_SERVER_VERSION=1";
    bool ValidateServerSettings(const Project &project, std::string *errorMessage = nullptr);
    // Embedded capability metadata: require a matching reader before exporting.
    inline constexpr std::string_view kRuntimeContentPackMarker = "PLUTOGE_RUNTIME_CONTENT_PACK_VERSION=3";
    bool IsRuntimeContentPackCompatible(const std::filesystem::path &runtimeExecutablePath);
    inline constexpr std::string_view kRuntimeAssetPipelineMarker = "PLUTOGE_RUNTIME_ASSET_PIPELINE_VERSION=4";
    bool IsRuntimeAssetPipelineCompatible(const std::filesystem::path &runtimeExecutablePath, std::uint32_t version);
    class ExportCookStep;

    struct ExportOptions
    {
        bool compress = true;
        bool pruneUnused = false;
        // Block compress material textures into the pack (TextureCook.h), so players never encode them.
        bool cookTextures = true;
        // Leave out the source images of cooked textures only materials use: the game loads their cooked forms
        // (RemoveCookedTextureSources). Needs cookTextures.
        bool cookedOnlyTextures = true;
        // Cook source models (.glb, .gltf, .fbx) into the game's packaged imports (import/PackagedMeshes.h), and with
        // cookedOnlyModels leave out the ones whose variants are known (CreateSourceModelCookStep).
        bool cookModels = true;
        bool cookedOnlyModels = true;
        // Run after the engine's cook steps, in order (ExportCookSteps.h).
        std::vector<std::shared_ptr<ExportCookStep>> additionalCookSteps;
        std::vector<std::string> alwaysInclude;
        // Copy the runtime's debug symbols (PlutoGERuntime.pdb) to "<export folder>-Symbols" beside the export folder,
        // outside what ships, so players' crash dumps (core/CrashReporter.h) can be read. Best effort: a runtime
        // without symbols still exports.
        bool keepSymbols = true;
        std::function<void(float)> progress; // Stage completion, 0..1; called on the export thread.
    };
    // Where ExportStandaloneProject keeps symbols for a game exported to this executable path.
    [[nodiscard]] std::filesystem::path ExportSymbolsDirectory(const std::filesystem::path &destinationExecutablePath);
    bool ExportStandaloneProject(const Project &project,
                                 const std::filesystem::path &destinationExecutablePath,
                                 const std::filesystem::path &runtimeExecutablePath,
                                 std::string *errorMessage = nullptr,
                                 const ExportOptions &options = {});
    bool ExportHeadlessProject(const Project &project,
                               const std::filesystem::path &destinationExecutablePath,
                               const std::filesystem::path &serverExecutablePath,
                               std::string *errorMessage = nullptr,
                               const ExportOptions &options = {});
}
