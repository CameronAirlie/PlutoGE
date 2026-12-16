#pragma once
#include "PlutoGE/render/GraphicsQualityPresets.h"
#include "PlutoGE/render/DisplayOutputEncoder.h"
#include "PlutoGE/render/RenderCommandView.h"

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/RhiCameraStack.h"
#include "PlutoGE/render/RhiRenderTextureRenderer.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/SceneOutline.h"

#include <memory>
#include <optional>
#include "PlutoGE/core/FrameWorker.h"
#include "PlutoGE/render/NativeUIRenderer.h"
#include "PlutoGE/render/rhi/DeferredCommandList.h"

namespace PlutoGE::scene
{
    class Scene;
}

namespace PlutoGE::render
{
    class RhiRenderService
    {
    public:
        bool SetGraphicsQualityPresets(const GraphicsQualityPresets &presets) noexcept
        {
            if (!presets.IsValid()) return false;
            m_graphicsPresets = presets;
            return true;
        }
        [[nodiscard]] const GraphicsQuality &GetGraphicsPreset(GraphicsPreset preset) const
        { return m_graphicsPresets.Get(preset); }
        bool SetGraphicsQuality(const GraphicsQuality &quality) noexcept;
        [[nodiscard]] const GraphicsQuality &GetGraphicsQuality() const noexcept { return m_graphicsQuality; }
        void SetRenderingSettings(const RenderingSettings &settings);
        [[nodiscard]] const RenderingSettings &GetRenderingSettings() const noexcept { return m_renderingSettings; }
        // Block compression of material textures (a host adds its game's cooked store here); kept for renderers made
        // later. Waits for the frame in flight.
        void SetTextureCompression(const TextureCompressionSettings &settings);
        bool Initialize(rhi::IRenderDevice &device, rhi::ISwapchain &swapchain);
        // Presents a finished 8-bit frame drawn outside the scene renderer (the loading screen), encoded first when
        // the swapchain is in an HDR mode so it shows at paper white.
        bool PresentTexture(rhi::TextureHandle display, bool flipY);
        void Shutdown();
        void SetTemporalUpscalerOptions(rhi::TemporalUpscalerOptions options) noexcept;
        [[nodiscard]] rhi::TemporalUpscalerSupport GetTemporalUpscalerSupport() const;
        [[nodiscard]] const TemporalUpscalerStatus &GetTemporalUpscalerStatus() const noexcept
        {
            static const TemporalUpscalerStatus empty;
            if (m_renderThread) return m_completedUpscalerStatus;
            return m_sceneRenderer ? m_sceneRenderer->GetTemporalUpscalerStatus() : empty;
        }

        // Render thread. When enabled and the device supports one, RenderSceneAndPresent prepares the frame on the
        // calling thread (everything that reads the scene: translation, visibility, render textures' sources, runtime
        // UI layout and drawing, which is captured as a command list) and returns while a render thread records,
        // submits and presents it, so the caller's next simulation step overlaps that work. A frame whose recording
        // reads the scene (overlay cameras) or the first runtime-UI frame renders on the calling thread instead.
        // While a frame is in flight the caller must not use the device's command context or this service's renderers
        // directly; every call into this service other than the stats getters waits for that frame first.
        void SetRenderThreadEnabled(bool enabled);
        // Bins instanced draws on the GPU with two-phase occlusion (BasicRenderer::SetGpuInstanceCulling); on by default,
        // where the device supports it. Off bins them on the CPU, without occlusion.
        void SetGpuInstanceCulling(bool enabled);
        // GPU-binned draws binding the same state share multi-draw batches (BasicRenderer::SetGpuInstanceBatching); on
        // by default. The image is identical, so switching it off is for comparisons.
        void SetGpuInstanceBatching(bool enabled);
        // Automatic render resolution for the scene view (RhiSceneRenderer::SetDynamicResolution); off by default.
        void SetDynamicResolution(const DynamicResolutionSettings &settings);
        [[nodiscard]] bool IsRenderThreadEnabled() const noexcept { return m_renderThread != nullptr; }
        // Blocks until the frame in flight, if any, has been presented. Returns false when recording or presenting it
        // failed (the error is logged and the device recovered).
        [[nodiscard]] bool WaitForFrame();

        [[nodiscard]] bool Resize(std::uint32_t width, std::uint32_t height);
        [[nodiscard]] bool RenderAndPresent(const glm::mat4 &viewProjection,
                                            const BasicLighting &lighting,
                                            std::span<const BasicDraw> draws);
        // Presents the persistent host target without recording another scene.
        // The target is initialized lazily and refreshed only after a resize.
        [[nodiscard]] bool Present();
        [[nodiscard]] rhi::TextureHandle GetHostColorTexture() const noexcept
        { return m_renderer ? m_renderer->GetColorTexture() : rhi::TextureHandle{}; }
        // The scene colour RenderSceneAndPresent last presented (bottom-up rows,
        // including runtime UI), or null before the first presented frame.
        [[nodiscard]] rhi::TextureHandle GetPresentedSceneTexture() const noexcept;
        // Renders cameras into their render textures. Call before the frame's
        // RenderSceneAndPresent so materials sample this frame's images.
        [[nodiscard]] bool RenderTextures(std::span<const RenderTextureView> views,
                                          const RhiSceneRenderer::TexturePixelReader &texturePixelReader = {},
                                          const PlutoGE::scene::Scene *scene = nullptr);
        [[nodiscard]] bool RenderSceneAndPresent(const CameraData &cameraData,
                                                 const BasicLighting &lighting,
                                                 RenderCommandView commands,
                                                 const RhiSceneRenderer::TexturePixelReader &texturePixelReader = {},
                                                 const PlutoGE::scene::Scene *scene = nullptr,
                                                 std::span<IPostProcessEffect *const> postProcessEffects = {},
                                                 // Composited in order over the base camera, beneath runtime UI.
                                                 std::span<const CameraView> overlays = {},
                                                 std::optional<std::span<scene::Light *const>> lights = std::nullopt,
                                                 // The camera's unculled scene, for shadows and GI, when `commands` is its
                                                 // visible list (RenderSceneFrontend::PrepareVisibleRenderCommands); else `commands`.
                                                 std::optional<RenderCommandView> sceneCommands = std::nullopt);
        [[nodiscard]] bool IsInitialized() const noexcept { return m_renderer != nullptr; }
        [[nodiscard]] rhi::GraphicsApi GetGraphicsApi() const noexcept { return m_graphicsApi; }

        // With the render thread, the stats of the last completed frame (published by WaitForFrame).
        [[nodiscard]] const RhiSceneTimingStats &GetTimingStats() const noexcept
        {
            static const RhiSceneTimingStats empty;
            if (m_renderThread) return m_completedTimingStats;
            return m_sceneRenderer ? m_sceneRenderer->GetTimingStats() : empty;
        }

        BasicMesh CreateMesh(const BasicMeshData &data);

    private:
        GraphicsQualityPresets m_graphicsPresets;
        GraphicsQuality m_graphicsQuality;
        RenderingSettings m_renderingSettings;
        std::optional<TextureCompressionSettings> m_textureCompression;
        rhi::IRenderDevice *m_device = nullptr;
        rhi::ISwapchain *m_swapchain = nullptr;
        std::unique_ptr<BasicRenderer> m_renderer;
        std::unique_ptr<RhiSceneRenderer> m_sceneRenderer;
        RhiCameraStackCompositor m_cameraStack;
        RhiRenderTextureRenderer m_renderTextures;
        rhi::GraphicsApi m_graphicsApi = rhi::GraphicsApi::Vulkan;
        std::uint64_t m_frameSequence = 0;
        rhi::TemporalUpscalerOptions m_upscalerOptions;
        bool m_hostFrameReady = false;
        // Render thread state: the worker, the frame's runtime UI captured for it, and stats published on completion.
        std::unique_ptr<core::FrameWorker> m_renderThread;
        bool m_gpuInstanceCulling = true;
        bool m_gpuInstanceBatching = true;
        DynamicResolutionSettings m_dynamicResolution;
        rhi::DeferredCommandList m_runtimeUiCommands;
        NativeUIRenderer m_nativeUi;
        // HDR output (docs/HDR_OUTPUT.md): encodes scene frames for a swapchain in an HDR mode.
        DisplayOutputEncoder m_displayEncoder;
        bool m_displayEncoderFailed = false;
        rhi::TextureHandle m_presentSource; // the render thread's frame to present
        // The headroom the scene renders with for the swapchain's mode, before each frame.
        void ApplyDisplayHeadroom();
        // Encodes for an HDR swapchain on the immediate context; returns what to present. With `ownSubmission` it
        // records and submits a submission of its own, otherwise it appends to the open one for the caller to submit.
        rhi::TextureHandle EncodeForPresent(rhi::TextureHandle display, rhi::TextureHandle hdr, bool ownSubmission);
        // The scene's OutlineComponents, gathered each frame (storage reused).
        SceneOutline m_sceneOutline;
        RhiSceneTimingStats m_completedTimingStats;
        TemporalUpscalerStatus m_completedUpscalerStatus;
        // Records a prepared frame, its runtime UI and presentation on the render thread.
        void SubmitFrame(RhiSceneRenderer::PreparedFrame frame);
    };
}
