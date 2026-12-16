#include "PlutoGE/core/Engine.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/ThreadPriority.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/audio/AudioSystem.h"
#include "PlutoGE/import/MeshImporter.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/render/TextureSourceIndex.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/scripting/ScriptLogging.h"
#include "PlutoGE/render/DebugDraw.h"

#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/render/rhi/RenderDeviceFactory.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <iostream>
#include <type_traits>

#include "PlutoGE/platform/Window.h"

namespace PlutoGE::core
{
    namespace
    {
        using ImportClock = std::chrono::steady_clock;

        std::string NormalizePath(const std::string &filePath)
        {
            return std::filesystem::absolute(std::filesystem::path(filePath)).lexically_normal().string();
        }

        bool IsMeshFinalizeProfilingEnabled()
        {
            static const bool enabled = []()
            {
                const char *value = std::getenv("PLUTOGE_PROFILE_MESH_FINALIZE");
                return value != nullptr && value[0] != '\0' && value[0] != '0';
            }();
            return enabled;
        }

        double ElapsedMilliseconds(ImportClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(ImportClock::now() - startTime).count();
        }

        render::TextureColorSpace ResolveTextureColorSpace(assetimport::ImportedTextureColorSpace colorSpace)
        {
            return colorSpace == assetimport::ImportedTextureColorSpace::SRGB
                       ? render::TextureColorSpace::SRGB
                       : render::TextureColorSpace::Linear;
        }

        struct MeshFinalizeProfile
        {
            bool enabled = false;
            std::string filePath;
            bool materialCacheHit = false;
            double textureCopyMs = 0.0;
            double textureResolveMs = 0.0;
            double materialCreateMs = 0.0;
            size_t textureRequests = 0;
            size_t textureResolveHits = 0;
            size_t memoryTextureUploads = 0;
            size_t fileTextureLoads = 0;

            ~MeshFinalizeProfile()
            {
                if (!enabled)
                {
                    return;
                }

                std::cerr
                    << "Mesh finalize profile for '" << filePath << "': "
                    << "materialCacheHit=" << (materialCacheHit ? "yes" : "no") << ", "
                    << "textureCopy=" << textureCopyMs << "ms, "
                    << "textureResolve=" << textureResolveMs << "ms, "
                    << "materialCreate=" << materialCreateMs << "ms, "
                    << "textureRequests=" << textureRequests << ", "
                    << "resolvedFromLocalCache=" << textureResolveHits << ", "
                    << "memoryUploads=" << memoryTextureUploads << ", "
                    << "fileLoads=" << fileTextureLoads
                    << std::endl;
            }
        };

        void HashCombine(uint64_t &seed, uint64_t value)
        {
            seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6ull) + (seed >> 2ull);
        }

        template <typename T>
        void HashValue(uint64_t &seed, const T &value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            uint64_t hash = 1469598103934665603ull;
            const auto *bytes = reinterpret_cast<const unsigned char *>(&value);
            for (size_t index = 0; index < sizeof(T); ++index)
            {
                hash ^= bytes[index];
                hash *= 1099511628211ull;
            }
            HashCombine(seed, hash);
        }

        void HashString(uint64_t &seed, const std::string &value)
        {
            uint64_t hash = 1469598103934665603ull;
            for (const char character : value)
            {
                hash ^= static_cast<unsigned char>(character);
                hash *= 1099511628211ull;
            }
            HashCombine(seed, hash);
        }

        uint64_t BuildImportedMaterialFingerprint(const assetimport::ImportedMeshAsset &importedMeshAsset)
        {
            uint64_t fingerprint = 1469598103934665603ull;
            const size_t materialCount = importedMeshAsset.materials ? importedMeshAsset.materials->size() : 0;
            HashValue(fingerprint, materialCount);
            if (importedMeshAsset.materials)
            {
                for (const auto &material : *importedMeshAsset.materials)
                {
                    HashValue(fingerprint, material.color.r);
                    HashValue(fingerprint, material.color.g);
                    HashValue(fingerprint, material.color.b);
                    HashValue(fingerprint, material.color.a);
                    HashValue(fingerprint, material.surfaceType);
                    HashValue(fingerprint, material.alphaMode);
                    HashValue(fingerprint, material.alphaCutoff);
                    HashValue(fingerprint, material.castsShadow);
                    HashValue(fingerprint, material.twoSided);
                    HashValue(fingerprint, material.metallic);
                    HashValue(fingerprint, material.roughness);
                    HashValue(fingerprint, material.emission.r);
                    HashValue(fingerprint, material.emission.g);
                    HashValue(fingerprint, material.emission.b);
                    HashValue(fingerprint, material.subsurface);
                    HashValue(fingerprint, material.subsurfaceColor.r);
                    HashValue(fingerprint, material.subsurfaceColor.g);
                    HashValue(fingerprint, material.subsurfaceColor.b);
                    HashValue(fingerprint, material.subsurfaceRadius);
                    HashValue(fingerprint, material.diffuseTransmission);
                    HashValue(fingerprint, material.diffuseTransmissionColor.r);
                    HashValue(fingerprint, material.diffuseTransmissionColor.g);
                    HashValue(fingerprint, material.diffuseTransmissionColor.b);
                    HashValue(fingerprint, material.diffuseTransmissionAlbedoTint);
                    HashValue(fingerprint, material.diffuseTransmissionTextureIndex);
                    HashValue(fingerprint, material.transmission);
                    HashValue(fingerprint, material.ior);
                    HashValue(fingerprint, material.thickness);
                    HashValue(fingerprint, material.attenuationColor.r);
                    HashValue(fingerprint, material.attenuationColor.g);
                    HashValue(fingerprint, material.attenuationColor.b);
                    HashValue(fingerprint, material.attenuationDistance);
                    HashValue(fingerprint, material.emissionTextureIndex);
                    HashValue(fingerprint, material.emissionTexCoord);
                    HashValue(fingerprint, material.albedoTextureIndex);
                    HashValue(fingerprint, material.normalTextureIndex);
                    HashValue(fingerprint, material.metallicRoughnessTextureIndex);
                    HashValue(fingerprint, material.metallicRoughnessTextureHasMetallicChannel);
                    HashValue(fingerprint, material.flipNormalY);
                    HashValue(fingerprint, material.occlusionTextureIndex);
                    HashValue(fingerprint, material.occlusionStrength);
                    HashValue(fingerprint, material.clearCoat);
                    HashValue(fingerprint, material.clearCoatRoughness);
                    HashValue(fingerprint, material.clearCoatTextureIndex);
                    HashValue(fingerprint, material.clearCoatRoughnessTextureIndex);
                    HashValue(fingerprint, material.sheenColor.r);
                    HashValue(fingerprint, material.sheenColor.g);
                    HashValue(fingerprint, material.sheenColor.b);
                    HashValue(fingerprint, material.sheenRoughness);
                    HashValue(fingerprint, material.sheenColorTextureIndex);
                    HashValue(fingerprint, material.sheenRoughnessTextureIndex);
                }
            }

            const size_t textureCount = importedMeshAsset.textures ? importedMeshAsset.textures->size() : 0;
            HashValue(fingerprint, textureCount);
            if (importedMeshAsset.textures)
            {
                for (const auto &texture : *importedMeshAsset.textures)
                {
                    HashString(fingerprint, texture.cacheKey);
                    HashString(fingerprint, texture.baseCacheKey);
                    HashString(fingerprint, texture.sourcePath);
                    HashValue(fingerprint, texture.colorSpace);
                    HashValue(fingerprint, texture.width);
                    HashValue(fingerprint, texture.height);
                    HashValue(fingerprint, texture.channels);
                    HashValue(fingerprint, texture.pixels.size());
                }
            }

            return fingerprint;
        }
    }

    Engine::Engine()
        : m_renderScene(std::make_unique<render::RenderSceneFrontend>()),
          m_rhiRenderService(std::make_unique<render::RhiRenderService>()),
          m_assetManager(std::make_unique<assets::AssetManager>()),
          m_meshImporter(std::make_unique<assetimport::MeshImporter>()),
          m_textureManager(std::make_unique<render::TextureManager>()),
          m_scriptEngine(std::make_unique<scripting::ScriptEngine>()),
          m_audioSystem(std::make_unique<audio::AudioSystem>())
    {
    }

    Engine::~Engine() = default;

    bool Engine::Initialize(const EngineConfig &config)
    {
        m_config = config;
        // The thread that initializes the engine runs its frames (the game thread).
        SetCurrentThreadPriority(ThreadPriority::Frame);
        m_framePacer.Configure(m_config.framePacing);
        m_config.framePacing = m_framePacer.Settings();
        if (m_config.headless)
        {
            m_scriptEngine->Initialize();
            m_isInitialized = true;
            return true;
        }
        std::optional<CpuScope> stage(std::in_place, "Window creation");
        if (!m_window.Create(m_config.windowConfig))
        {
            std::cerr << "Failed to create window." << std::endl;
            return false;
        }

        const auto extents = m_window.GetExtents();
        const render::rhi::SwapchainDescriptor presentation{
            .nativeWindow = m_window.GetWindow(),
            .width = static_cast<std::uint32_t>((std::max)(extents.width, 1)),
            .height = static_cast<std::uint32_t>((std::max)(extents.height, 1)),
            .vSync = m_config.vSync,
            // The editor draws its own interface into the swapchain in 8 bits.
            .outputMode = m_config.isEditorHost ? render::rhi::DisplayOutputMode::Sdr : m_config.displayOutput,
            .luminance = m_config.displayLuminance,
        };
        stage.emplace("Render device creation");
        auto deviceCreation = render::rhi::CreateRenderDevice(m_config.graphicsApi, presentation);
        if (!deviceCreation)
        {
            std::cerr << "Failed to create Vulkan render device: " << deviceCreation.error << std::endl;
            m_window.Close();
            return false;
        }
        m_renderDevice = std::move(deviceCreation.device);
        m_renderDevice->GetImmediateContext().SetGpuProfilingEnabled(m_config.isEditorHost);
        stage.emplace("Swapchain creation");
        try
        {
            m_swapchain = m_renderDevice->CreateSwapchain(presentation);
        }
        catch (const std::exception &error)
        {
            std::cerr << "Failed to create presentation swapchain: " << error.what() << std::endl;
            m_renderDevice.reset();
            m_window.Close();
            return false;
        }
        if (!m_swapchain)
        {
            std::cerr << "The selected render device did not create a presentation swapchain." << std::endl;
            m_renderDevice.reset();
            m_window.Close();
            return false;
        }
        stage.emplace("Render service initialization");
        try
        {
            if (!m_rhiRenderService->Initialize(*m_renderDevice, *m_swapchain))
            {
                std::cerr << "Failed to initialize the RHI render service." << std::endl;
                m_swapchain.reset();
                m_renderDevice.reset();
                m_window.Close();
                return false;
            }
            m_rhiRenderService->SetTemporalUpscalerOptions(GetTemporalUpscalerOptions());
            m_rhiRenderService->SetDynamicResolution(m_config.dynamicResolution);
        }
        catch (const std::exception &error)
        {
            std::cerr << "Failed to initialize the RHI render service: " << error.what() << std::endl;
            m_swapchain.reset();
            m_renderDevice.reset();
            m_window.Close();
            return false;
        }
        m_window.SetResizeCallback([this](int width, int height)
        {
            if (width > 0 && height > 0)
                static_cast<void>(m_rhiRenderService->Resize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)));
        });

        SetTextureCompression(render::TextureCompressionSettings::FromEnvironment());
        stage.emplace("Audio initialization");
        if (!m_audioSystem->Initialize())
        {
            std::cerr << "Failed to initialize audio system." << std::endl;
        }

        stage.emplace("Script engine initialization");
        m_scriptEngine->Initialize();
        stage.reset();
        UpdateFramePacingCadence();

        m_isInitialized = true;
        return true;
    }

    bool Engine::IsVSyncEnabled() const noexcept
    {
        return m_swapchain ? m_swapchain->IsVSyncEnabled() : m_config.vSync;
    }

    bool Engine::SetVSyncEnabled(bool enabled)
    {
        if (m_swapchain && !m_swapchain->SetVSyncEnabled(enabled))
            return false;
        m_config.vSync = enabled;
        UpdateFramePacingCadence();
        return true;
    }

    render::rhi::DisplayOutputMode Engine::GetDisplayOutput() const noexcept
    {
        return m_swapchain ? m_swapchain->GetOutputMode() : render::rhi::DisplayOutputMode::Sdr;
    }

    bool Engine::SupportsDisplayOutput(render::rhi::DisplayOutputMode mode) const
    {
        if (mode == render::rhi::DisplayOutputMode::Sdr)
            return true;
        return m_swapchain && !m_config.isEditorHost && m_swapchain->SupportsOutputMode(mode);
    }

    bool Engine::SetDisplayOutput(render::rhi::DisplayOutputMode mode)
    {
        m_config.displayOutput = mode;
        if (!m_swapchain)
            return mode == render::rhi::DisplayOutputMode::Sdr;
        if (m_config.isEditorHost)
            return mode == render::rhi::DisplayOutputMode::Sdr;
        if (m_rhiRenderService)
            (void)m_rhiRenderService->WaitForFrame();
        return m_swapchain->SetOutputMode(mode);
    }

    render::rhi::DisplayOutputLuminance Engine::GetDisplayLuminance() const noexcept
    {
        return m_swapchain ? m_swapchain->GetOutputLuminance() : m_config.displayLuminance;
    }

    void Engine::SetDisplayLuminance(const render::rhi::DisplayOutputLuminance &luminance)
    {
        render::rhi::DisplayOutputLuminance clamped{std::clamp(luminance.paperWhiteNits, 80.0f, 500.0f),
                                                    std::clamp(luminance.peakNits, 80.0f, 10000.0f)};
        clamped.peakNits = std::max(clamped.peakNits, clamped.paperWhiteNits);
        m_config.displayLuminance = clamped;
        if (m_swapchain)
            m_swapchain->SetOutputLuminance(clamped);
    }

    void Engine::SetMaxFrameRate(double framesPerSecond)
    {
        m_framePacer.SetMaxFrameRate(framesPerSecond);
        m_config.framePacing = m_framePacer.Settings();
    }

    render::rhi::TemporalUpscalerOptions Engine::GetTemporalUpscalerOptions() const noexcept
    {
        return m_runtimeTemporalUpscaler ? m_runtimeTemporalUpscaler->ApplyTo(m_config.temporalUpscaler)
                                         : m_config.temporalUpscaler;
    }

    bool Engine::SetRuntimeTemporalUpscaler(std::optional<render::rhi::TemporalUpscalerChoice> choice)
    {
        if (choice && !choice->IsValid())
            return false;
        m_runtimeTemporalUpscaler = choice;
        // Headless hosts have no renderer; the choice is still kept so scripts read back what they set.
        if (m_rhiRenderService)
            m_rhiRenderService->SetTemporalUpscalerOptions(GetTemporalUpscalerOptions());
        return true;
    }

    render::rhi::TemporalUpscalerSupport Engine::GetTemporalUpscalerSupport(render::rhi::TemporalUpscaler technology) const
    {
        if (technology == render::rhi::TemporalUpscaler::None)
            return {true, {}};
        if (!m_renderDevice)
            return {false, "There is no render device (headless host)"};
        return m_renderDevice->GetTemporalUpscalerSupport(technology);
    }

    FrameTiming Engine::BeginFrame()
    {
        // The window can move to a monitor with another refresh rate; checking now and then is enough.
        constexpr std::uint32_t CadenceRefreshFrames = 120;
        if (++m_framesSinceCadenceUpdate >= CadenceRefreshFrames)
            UpdateFramePacingCadence();
        // Between frames, on the owner thread: file textures the renderers have uploaded drop their CPU pixels when
        // the host chose to (TexturePixelRetention); a no-op otherwise.
        m_textureManager->ReleaseUploadedPixels();
        return m_framePacer.BeginFrame();
    }

    void Engine::UpdateFramePacingCadence()
    {
        m_framesSinceCadenceUpdate = 0;
        const double refreshRate = IsVSyncEnabled() && !m_config.headless ? m_window.GetDisplayRefreshRate() : 0.0;
        m_framePacer.SetDisplayInterval(refreshRate > 0.0 ? 1.0 / refreshRate : 0.0);
    }

    ImportedRenderMeshAsset Engine::BuildImportedRenderMeshAsset(const std::string &normalizedPath, const assetimport::ImportedMeshAsset &importedMeshAsset)
    {
        MeshFinalizeProfile profile;
        profile.enabled = IsMeshFinalizeProfilingEnabled();
        profile.filePath = normalizedPath;

        ImportedRenderMeshAsset importedRenderMeshAsset;
        importedRenderMeshAsset.mesh = importedMeshAsset.mesh;
        importedRenderMeshAsset.animations = importedMeshAsset.animations;
        if (m_config.headless || !importedMeshAsset.mesh)
        {
            return importedRenderMeshAsset;
        }

        // Scene components and prefab templates retain non-owning material pointers.
        // Keep each asset resident, and retain replaced generations, for the engine
        // lifetime. A count-based eviction cannot determine whether they are in use.
        const uint64_t materialFingerprint = BuildImportedMaterialFingerprint(importedMeshAsset);
        auto cachedMaterials = m_importedMaterialCache.find(normalizedPath);
        if (cachedMaterials != m_importedMaterialCache.end() && cachedMaterials->second.fingerprint != materialFingerprint)
        {
            auto retiredNode = m_importedMaterialCache.extract(cachedMaterials);
            m_retiredImportedMaterialCache.push_back(std::move(retiredNode.mapped()));
            cachedMaterials = m_importedMaterialCache.end();
        }

        if (cachedMaterials == m_importedMaterialCache.end())
        {
            std::vector<std::unique_ptr<render::Material>> importedMaterials;
            importedMaterials.reserve(importedMeshAsset.materials ? importedMeshAsset.materials->size() : 0);

            auto *importedTextures = importedMeshAsset.textures;
            std::vector<render::Texture *> resolvedTextures(importedTextures ? importedTextures->size() : 0, nullptr);

            const auto loadImportedTexture = [this, importedTextures, &resolvedTextures, &profile](int textureIndex) -> render::Texture *
            {
                profile.textureRequests += 1;
                if (!importedTextures || textureIndex < 0 || textureIndex >= static_cast<int>(importedTextures->size()))
                {
                    return nullptr;
                }

                if (resolvedTextures[textureIndex] != nullptr)
                {
                    profile.textureResolveHits += 1;
                    return resolvedTextures[textureIndex];
                }

                const auto textureResolveStart = ImportClock::now();
                auto &texture = (*importedTextures)[textureIndex];
                if (auto *cachedTexture = m_textureManager->FindTexture(texture.cacheKey))
                {
                    profile.textureResolveHits += 1;
                    profile.textureResolveMs += ElapsedMilliseconds(textureResolveStart);
                    resolvedTextures[textureIndex] = cachedTexture;
                    return cachedTexture;
                }

                if (!texture.pixels.empty() && texture.width > 0 && texture.height > 0 && texture.channels > 0)
                {
                    auto *tex = m_textureManager->LoadTextureFromMemory(
                        texture.cacheKey,
                        texture.pixels.data(),
                        texture.width,
                        texture.height,
                        texture.channels);
                    profile.textureResolveMs += ElapsedMilliseconds(textureResolveStart);
                    profile.memoryTextureUploads += 1;
                    resolvedTextures[textureIndex] = tex;
                    return tex;
                }
                if (!texture.sourcePath.empty())
                {
                    auto *tex = m_textureManager->LoadTextureFromFile(
                        texture.sourcePath.c_str(),
                        ResolveTextureColorSpace(texture.colorSpace));
                    profile.textureResolveMs += ElapsedMilliseconds(textureResolveStart);
                    profile.fileTextureLoads += 1;
                    resolvedTextures[textureIndex] = tex;
                    return tex;
                }
                profile.textureResolveMs += ElapsedMilliseconds(textureResolveStart);
                return nullptr;
            };

            if (importedMeshAsset.materials)
            {
                const auto materialCreateStart = ImportClock::now();
                for (const auto &material : *importedMeshAsset.materials)
                {
                    const auto definition = assetimport::DescribeImportedMaterial(material);
                    render::MaterialConfig config = definition.config;
                    for (const auto &slot : render::MaterialTextureSlots())
                        if (const int index = definition.TextureIndex(slot.slot); index >= 0)
                            config.*slot.texture = loadImportedTexture(index);
                    importedMaterials.push_back(std::make_unique<render::Material>(config));
                }
                profile.materialCreateMs = ElapsedMilliseconds(materialCreateStart);
            }
            ImportedMaterialCacheEntry cacheEntry;
            cacheEntry.fingerprint = materialFingerprint;
            cacheEntry.materials = std::move(importedMaterials);
            cachedMaterials = m_importedMaterialCache.emplace(normalizedPath, std::move(cacheEntry)).first;
        }
        else
        {
            profile.materialCacheHit = true;
        }

        importedRenderMeshAsset.materials.reserve(cachedMaterials->second.materials.size());
        for (const auto &material : cachedMaterials->second.materials)
        {
            importedRenderMeshAsset.materials.push_back(material.get());
        }
        return importedRenderMeshAsset;
    }

    ImportedRenderMeshAsset Engine::ImportMeshAsset(const std::string &filePath, const assetimport::MeshImportOptions &options)
    {
        const auto normalizedPath = NormalizePath(filePath);
        const auto importedMeshAsset = m_meshImporter->ImportMeshAsset(normalizedPath, options);
        return BuildImportedRenderMeshAsset(normalizedPath, importedMeshAsset);
    }

    ImportedRenderMeshAsset Engine::GenerateMeshAssetLods(const std::string &filePath, const assetimport::MeshImportOptions &options)
    {
        const auto normalizedPath = NormalizePath(filePath);
        const auto importedMeshAsset = m_meshImporter->GenerateMeshLods(normalizedPath, options);
        return BuildImportedRenderMeshAsset(normalizedPath, importedMeshAsset);
    }

    void Engine::SetScene(scene::Scene *scene)
    {
        if (m_scene == scene)
        {
            return;
        }

        if (m_isRuntimeRunning && m_scene)
        {
            m_scene->StopRuntime();
        }

        // Scene updates may already have submitted commands containing pointers
        // into the outgoing scene. Never carry those across a scene transition.
        m_renderScene->ClearRenderCommands();
        render::DebugDraw::Get().Clear();
        m_scene = scene;

        if (m_isRuntimeRunning && m_scene)
        {
            m_scene->StartRuntime();
        }
    }

    bool Engine::RequestSceneLoad(std::string sceneAssetReference, LoadingScreenRequest loadingScreen)
    {
        if (!m_isRuntimeRunning || sceneAssetReference.empty() || m_sceneLoading.IsLoading() || m_pendingSceneLoadRequest)
        {
            return false;
        }
        if (!loadingScreen.Normalize())
        {
            return false;
        }

        m_pendingSceneLoadRequest = SceneLoadRequest{std::move(sceneAssetReference), std::move(loadingScreen)};
        return true;
    }

    std::optional<SceneLoadRequest> Engine::ConsumeSceneLoadRequest()
    {
        auto request = std::move(m_pendingSceneLoadRequest);
        m_pendingSceneLoadRequest.reset();
        return request;
    }

    void Engine::RequestApplicationQuit()
    {
        if (m_config.isEditorHost || m_config.headless)
        {
            m_pendingApplicationQuitRequest = true;
        }
        else
        {
            m_window.RequestClose();
        }
    }

    bool Engine::ConsumeApplicationQuitRequest()
    {
        const bool requested = m_pendingApplicationQuitRequest;
        m_pendingApplicationQuitRequest = false;
        return requested;
    }

    void Engine::SetTextureCompression(const render::TextureCompressionSettings &settings)
    {
        m_rhiRenderService->SetTextureCompression(settings);
        m_textureManager->SetSourceIndex(render::TextureSourceIndex::ForSettings(settings));
    }

    void Engine::StartRuntime()
    {
        if (m_isRuntimeRunning)
        {
            return;
        }

        render::DebugDraw::Get().Clear();
        m_isRuntimeRunning = true;
        // Before any OnCreate, so [ResetOnPlay] statics and PlayStarted handlers run first.
        m_scriptEngine->NotifyPlayStateChanged(true);
        if (m_scene)
        {
            CpuScope scope("Scene runtime start");
            m_scene->StartRuntime();
        }
    }

    void Engine::StopRuntime()
    {
        if (!m_isRuntimeRunning)
        {
            return;
        }

        if (m_scene)
        {
            m_scene->StopRuntime();
        }
        // A script's default screen belongs to its play session.
        m_loadingScreens.ClearRuntimeDefault();
        // After every OnDestroy.
        m_scriptEngine->NotifyPlayStateChanged(false);

        render::DebugDraw::Get().Clear();
        // A game's upscaler choice ends with it (the editor's next play starts from the project's).
        if (m_runtimeTemporalUpscaler)
            SetRuntimeTemporalUpscaler(std::nullopt);
        m_isRuntimeRunning = false;
        m_pendingSceneLoadRequest.reset();
        m_pendingApplicationQuitRequest = false;
    }

    void Engine::Shutdown()
    {
        StopRuntime();
        scripting::DispatchScriptLog(scripting::ScriptLogSeverity::Info, "Shutdown: scripts");
        m_scriptEngine->Shutdown();
        scripting::DispatchScriptLog(scripting::ScriptLogSeverity::Info, "Shutdown: audio");
        m_audioSystem->Shutdown();
        scripting::DispatchScriptLog(scripting::ScriptLogSeverity::Info, "Shutdown: renderer");
        m_rhiRenderService->Shutdown();
        m_swapchain.reset();
        m_renderDevice.reset();
        m_window.Close();
        m_isInitialized = false;
    }
}
