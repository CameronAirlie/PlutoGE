#pragma once

#include "CardResidency.h"
#include "SurfaceCacheRelight.h"
#include "SurfaceCacheObjects.h"

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "../screenspace/ScreenSpacePass.h"

#include <span>
#include <vector>

namespace PlutoGE::render
{
    // The surface cache's atlas and its cards' material layers (docs/dev/surface-cache-plan.md, step 2). Each frame,
    // Update picks the objects worth caching (CollectSurfaceCacheObjects), lets CardResidency place their cards, and
    // captures the cards that are new, refitted, moved or whose object changed, nearest first, up to a budget
    // (SurfaceCacheCapture.slang). SurfaceCacheLighting lights the cards (step 3); lookups (steps 4-5) read its radiance.
    //
    // Layers, all `atlasSize` square (SurfaceCacheLayers.slang decodes them):
    //   Albedo    RGBA8 sRGB   diffuse reflectance, a 1 where a surface was captured
    //   Normal    RGBA8        world normal * 0.5 + 0.5, a 1 where a surface was captured
    //   Emission  RGBA8        RGBM emission
    //   Depth     D32          0 at the card's face to 1 at the far side of the object's box
    class SurfaceCacheScene
    {
    public:
        struct Shaders
        {
            rhi::GraphicsPipelineDescriptor::ShaderCode captureVertex, captureFragment;
        };

        struct Settings
        {
            CardResidency::Settings residency;
            float minimumRadius = 0.2f;
            float range = 0.0f;
            // Cards captured per frame at most.
            std::uint32_t capturesPerFrame = 64;
            bool operator==(const Settings &) const = default;
        };

        // False without the capture shaders.
        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders, const Settings &settings);
        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
        { return Initialize(device, shaders, Settings{}); }
        void Shutdown();
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }
        // A different atlas size starts over with a new atlas.
        void SetSettings(const Settings &settings);
        [[nodiscard]] const Settings &GetSettings() const noexcept { return m_settings; }

        // Places and captures cards for `draws` seen from `camera`. Records outside rendering.
        void Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws, glm::vec3 camera);

        [[nodiscard]] rhi::TextureHandle Albedo() const noexcept { return m_albedo.Get(); }
        [[nodiscard]] rhi::TextureHandle Normal() const noexcept { return m_normal.Get(); }
        [[nodiscard]] rhi::TextureHandle Emission() const noexcept { return m_emission.Get(); }
        [[nodiscard]] rhi::TextureHandle Depth() const noexcept { return m_depth.Get(); }
        [[nodiscard]] const CardResidency &Residency() const noexcept { return m_residency; }
        // This frame's objects, nearest first (the order Update captured in).
        [[nodiscard]] std::span<const SurfaceCacheObject> Objects() const noexcept { return m_objects; }
        // The cards this frame's Update captured: their lighting is out of date.
        [[nodiscard]] std::span<const SurfaceCacheCardRef> Captured() const noexcept { return m_captured; }
        // Changes whenever the atlas starts over (a new size), when every card's contents are gone.
        [[nodiscard]] std::uint32_t AtlasGeneration() const noexcept { return m_atlasGeneration; }

        struct Stats
        {
            std::size_t objects = 0, resident = 0, capturedCards = 0, pendingCards = 0;
            CardResidency::Stats residency;
        };
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }

    private:
        bool CreateAtlas();
        void Capture(rhi::ICommandContext &commands, std::span<const BasicDraw> draws);

        rhi::IRenderDevice *m_device = nullptr;
        Shaders m_shaders;
        Settings m_settings;
        CardResidency m_residency;
        rhi::GraphicsPipeline m_capturePipeline;
        rhi::Texture m_albedo, m_normal, m_emission, m_depth;
        rhi::Texture m_white, m_black;
        rhi::Sampler m_sampler;
        ScreenSpaceUniforms m_uniforms;
        std::vector<SurfaceCacheObject> m_objects;
        std::vector<SurfaceCacheCardRef> m_captured;
        std::uint32_t m_atlasGeneration = 0;
        Stats m_stats;
    };
}
