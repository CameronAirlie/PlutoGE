#pragma once

#include "PlutoGE/core/FramePacer.h"
#include "PlutoGE/core/LoadingScreenRequest.h"
#include "PlutoGE/core/SceneLoading.h"
#include "PlutoGE/import/MeshImportOptions.h"
#include "PlutoGE/platform/Window.h"
#include "PlutoGE/render/rhi/Types.h"
#include "PlutoGE/render/DynamicResolution.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Almost every engine source includes this header. Subsystems are owned through
// pointers so that it does not also pull in every subsystem's interface; include
// the subsystem header where its members are used.
namespace PlutoGE::assets
{
    class AssetManager;
}

namespace PlutoGE::assetimport
{
    class MeshImporter;
    struct ImportedMeshAsset;
}

namespace PlutoGE::audio
{
    class AudioSystem;
}

namespace PlutoGE::render
{
    class Material;
    class Mesh;
    class RenderSceneFrontend;
    class RhiRenderService;
    class TextureManager;
    struct AnimationClip;
    struct TextureCompressionSettings;

    namespace rhi
    {
        class IRenderDevice;
        class ISwapchain;
    }
}

namespace PlutoGE::scripting
{
    class ScriptEngine;
}

namespace PlutoGE::scene
{
    using EntityID = uint32_t;
    class Scene;
}

namespace PlutoGE::core
{
    // A full scene transition requested by gameplay code.
    struct SceneLoadRequest
    {
        std::string scene;
        LoadingScreenRequest loadingScreen;
    };

    struct ImportedRenderMeshAsset
    {
        render::Mesh *mesh = nullptr;
        std::vector<render::Material *> materials;
        const std::vector<render::AnimationClip> *animations = nullptr;
    };

    struct EngineConfig
    {
        platform::WindowConfig windowConfig; // Configuration for the window, set during initialization
        render::rhi::GraphicsApi graphicsApi = render::rhi::GraphicsApi::Vulkan;
        bool vSync = true;
        // HDR output (docs/HDR_OUTPUT.md). Falls back to SDR, with one log line, where the display does not offer the
        // mode; the editor host always presents in SDR.
        render::rhi::DisplayOutputMode displayOutput = render::rhi::DisplayOutputMode::Sdr;
        render::rhi::DisplayOutputLuminance displayLuminance;
        bool isEditorHost = false;
        render::rhi::TemporalUpscalerOptions temporalUpscaler;
        render::DynamicResolutionSettings dynamicResolution;
        bool enableProfiling = false;
        // Frame limit and delta smoothing for hosts that start frames with Engine::BeginFrame.
        FramePacingSettings framePacing;
        // Headless hosts retain CPU scene/physics/navigation/script services only.
        bool headless = false;
        std::vector<std::string> headlessScriptClasses;
    };

    class Engine
    {
    public:
        ~Engine();

        bool Initialize(const EngineConfig &config = EngineConfig());
        void Shutdown();

        static Engine &GetInstance()
        {
            static Engine instance;
            return instance;
        }

        [[nodiscard]] const EngineConfig &GetConfig() const { return m_config; }

        [[nodiscard]] platform::Window &GetWindow() { return m_window; }
        [[nodiscard]] render::RenderSceneFrontend &GetRenderScene() { return *m_renderScene; }
        [[nodiscard]] render::rhi::IRenderDevice *GetRenderDevice() { return m_renderDevice.get(); }
        [[nodiscard]] render::rhi::ISwapchain *GetSwapchain() { return m_swapchain.get(); }
        [[nodiscard]] bool IsVSyncEnabled() const noexcept;
        bool SetVSyncEnabled(bool enabled);
        // HDR output: the mode frames present in (Sdr when the display does not offer the requested one), whether the
        // display offers a mode, and changing them. SetDisplayOutput returns false when the mode is not offered.
        [[nodiscard]] render::rhi::DisplayOutputMode GetDisplayOutput() const noexcept;
        [[nodiscard]] bool SupportsDisplayOutput(render::rhi::DisplayOutputMode mode) const;
        bool SetDisplayOutput(render::rhi::DisplayOutputMode mode);
        [[nodiscard]] render::rhi::DisplayOutputLuminance GetDisplayLuminance() const noexcept;
        void SetDisplayLuminance(const render::rhi::DisplayOutputLuminance &luminance);
        // Frames per second the host's frames are limited to; 0 is unlimited. See FramePacingSettings.
        [[nodiscard]] double GetMaxFrameRate() const noexcept { return m_framePacer.MaxFrameRate(); }
        void SetMaxFrameRate(double framesPerSecond);
        // Starts a host frame: waits for the frame limit and returns the delta the frame should simulate. Call it
        // before polling input. Hosts that pace frames another way (the editor, fixed-step benchmarks) skip it.
        FrameTiming BeginFrame();
        [[nodiscard]] FramePacer &GetFramePacer() noexcept { return m_framePacer; }
        [[nodiscard]] render::RhiRenderService &GetRhiRenderService() { return *m_rhiRenderService; }
        // Material texture compression for every renderer, and the source index the texture manager loads through
        // (TextureSourceIndex.h), together so both see the same stores. Initialize applies
        // TextureCompressionSettings::FromEnvironment(); hosts call this to add an exported game's cooked textures.
        void SetTextureCompression(const render::TextureCompressionSettings &settings);
        // The temporal upscaler frames render with: the host's (EngineConfig::temporalUpscaler) unless the running game
        // chose another (SetRuntimeTemporalUpscaler, from the player's settings). A game's choice lasts until the
        // runtime stops. Hosts that render the game with their own renderer (the editor's game view) apply
        // GetRuntimeTemporalUpscaler to it themselves.
        [[nodiscard]] render::rhi::TemporalUpscalerOptions GetTemporalUpscalerOptions() const noexcept;
        [[nodiscard]] const std::optional<render::rhi::TemporalUpscalerChoice> &GetRuntimeTemporalUpscaler() const noexcept
        { return m_runtimeTemporalUpscaler; }
        // Sets (or, with nullopt, clears) the running game's choice; false, changing nothing, when it is invalid. A
        // technology the device cannot run is accepted: the renderer falls back to native TAA and reports why.
        bool SetRuntimeTemporalUpscaler(std::optional<render::rhi::TemporalUpscalerChoice> choice);
        // Whether this host's render device can run `technology` (None always can), with the reason when not.
        [[nodiscard]] render::rhi::TemporalUpscalerSupport GetTemporalUpscalerSupport(render::rhi::TemporalUpscaler technology) const;
        [[nodiscard]] assets::AssetManager &GetAssetManager() { return *m_assetManager; }
        [[nodiscard]] assetimport::MeshImporter &GetMeshImporter() { return *m_meshImporter; }
        [[nodiscard]] render::TextureManager &GetTextureManager() { return *m_textureManager; }
        [[nodiscard]] scripting::ScriptEngine &GetScriptEngine() { return *m_scriptEngine; }
        [[nodiscard]] audio::AudioSystem &GetAudioSystem() { return *m_audioSystem; }
        [[nodiscard]] scene::Scene *GetScene() { return m_scene; }
        void StartRuntime();
        void StopRuntime();
        [[nodiscard]] bool IsRuntimeRunning() const { return m_isRuntimeRunning; }
        ImportedRenderMeshAsset ImportMeshAsset(const std::string &filePath, const assetimport::MeshImportOptions &options = {});
        ImportedRenderMeshAsset GenerateMeshAssetLods(const std::string &filePath, const assetimport::MeshImportOptions &options = {});
        void SetScene(scene::Scene *scene);
        // Queues a full transition for the host to run at the end of the frame.
        // The loading screen request is resolved by the host through
        // GetLoadingScreens() when the transition starts.
        bool RequestSceneLoad(std::string sceneAssetReference, LoadingScreenRequest loadingScreen = {});
        SceneLoading &GetSceneLoading() noexcept { return m_sceneLoading; }
        // Chooses loading screens; its runtime default is cleared by StopRuntime.
        LoadingScreenSelector &GetLoadingScreens() noexcept { return m_loadingScreens; }
        std::optional<SceneLoadRequest> ConsumeSceneLoadRequest();
        void RequestApplicationQuit();
        [[nodiscard]] bool ConsumeApplicationQuitRequest();

    private:
        ImportedRenderMeshAsset BuildImportedRenderMeshAsset(const std::string &normalizedPath, const assetimport::ImportedMeshAsset &importedMeshAsset);
        // Tells the pacer the display interval presentation waits for (with VSync), from the window's monitor.
        void UpdateFramePacingCadence();

        Engine();
        EngineConfig m_config;
        platform::Window m_window;
        // Declaration order is construction order; destruction runs in reverse.
        std::unique_ptr<render::RenderSceneFrontend> m_renderScene;
        std::unique_ptr<render::rhi::IRenderDevice> m_renderDevice;
        std::unique_ptr<render::rhi::ISwapchain> m_swapchain;
        std::unique_ptr<render::RhiRenderService> m_rhiRenderService;
        std::unique_ptr<assets::AssetManager> m_assetManager;
        std::unique_ptr<assetimport::MeshImporter> m_meshImporter;
        std::unique_ptr<render::TextureManager> m_textureManager;
        std::unique_ptr<scripting::ScriptEngine> m_scriptEngine;
        std::unique_ptr<audio::AudioSystem> m_audioSystem;
        scene::Scene *m_scene = nullptr;
        struct ImportedMaterialCacheEntry
        {
            uint64_t fingerprint = 0;
            std::vector<std::unique_ptr<render::Material>> materials;
        };
        std::unordered_map<std::string, ImportedMaterialCacheEntry> m_importedMaterialCache;
        std::vector<ImportedMaterialCacheEntry> m_retiredImportedMaterialCache;

        bool m_isInitialized = false;
        bool m_isRuntimeRunning = false;
        std::optional<render::rhi::TemporalUpscalerChoice> m_runtimeTemporalUpscaler;
        FramePacer m_framePacer;
        std::uint32_t m_framesSinceCadenceUpdate = 0;
        SceneLoading m_sceneLoading;
        LoadingScreenSelector m_loadingScreens;
        std::optional<SceneLoadRequest> m_pendingSceneLoadRequest;
        bool m_pendingApplicationQuitRequest = false;
    };
}
