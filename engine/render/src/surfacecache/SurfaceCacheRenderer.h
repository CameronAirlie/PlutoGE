#pragma once

#include "SurfaceCacheGrid.h"
#include "SurfaceCacheLighting.h"
#include "SurfaceCacheScene.h"

#include "PlutoGE/render/rhi/Resource.h"
#include "../screenspace/ScreenSpacePass.h"

#include <span>

namespace PlutoGE::render
{
    // The surface cache as a frame runs it (docs/dev/surface-cache-plan.md): the scene captures cards, the lighting
    // relights the scheduled ones, and the grid indexes the objects around the camera so consumers can look surfaces up
    // (SurfaceCacheSampling.slang). The renderer feeds it draws and light each frame and binds Lookup() into consumers
    // (VCT's relight, step 4). The debug views (DDGI's Surface Cache views) draw from the same lookup.
    class SurfaceCacheRenderer
    {
    public:
        struct Shaders
        {
            SurfaceCacheScene::Shaders scene;
            SurfaceCacheLighting::Shaders lighting;
            ScreenSpaceFullscreenShader debug;
        };

        struct Settings
        {
            SurfaceCacheScene::Settings scene;
            SurfaceCacheLighting::Settings lighting;
            SurfaceCacheGrid::Settings grid;
        };

        // Fails (leaving the cache unavailable) without the capture and lighting shaders; the debug view is optional.
        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders);
        void Shutdown();
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }

        // Captures, relights and indexes the cache for this frame. Records outside rendering. The lookup is valid
        // afterwards until Disable or the next Update.
        void Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws, glm::vec3 camera,
                    const Settings &settings, const SurfaceCacheLightingInputs &inputs);
        // This frame runs without the cache (instead of Update): consumers see no lookup. Keeps the cards for when it
        // returns.
        void Disable() noexcept;

        [[nodiscard]] const SurfaceCacheLookup &Lookup() const noexcept { return m_lookup; }
        // Binds the lookup (SurfaceCacheBinding) into the bound pipeline. Records a buffer update: outside rendering.
        void BindLookup(rhi::ICommandContext &commands);

        enum class DebugView : std::uint32_t
        {
            Atlas,    // the radiance atlas across the screen
            Coverage, // the scene in grey where the cache holds it, pink where it does not
            Radiance, // the cache's radiance at each pixel's surface
        };
        // Draws `debugView` of the cache over the view into a target of the view's size and returns it, or `scene`
        // without the debug shader. `threshold` is the lookup's depth tolerance in world units.
        [[nodiscard]] rhi::TextureHandle DrawDebug(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                                   rhi::TextureHandle scene, DebugView debugView, float threshold,
                                                   float exposure = 1.0f);

        struct Stats
        {
            SurfaceCacheScene::Stats scene;
            SurfaceCacheLighting::Stats lighting;
            std::size_t gridObjects = 0, busiestChunk = 0;
        };
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }
        [[nodiscard]] const SurfaceCacheScene &Scene() const noexcept { return m_scene; }

    private:
        rhi::IRenderDevice *m_device = nullptr;
        SurfaceCacheScene m_scene;
        SurfaceCacheLighting m_lighting;
        SurfaceCacheGrid m_grid;
        SurfaceCacheLookup m_lookup;
        // Lookup parameters, and the debug view's: separate rings, as a ring's buffers are sized by their first push.
        ScreenSpaceUniforms m_uniforms;
        ScreenSpaceUniforms m_debugUniforms;
        rhi::GraphicsPipeline m_debugPipeline;
        ScreenSpaceTarget m_debugTarget;
        rhi::Sampler m_pointSampler;
        rhi::Texture m_placeholderTexture;
        rhi::Buffer m_placeholderBuffer;
        Stats m_stats;
    };
}
