#pragma once

#include "DdgiRaySource.h"
#include "../raytracing/RayTracingScene.h"
#include "../screenspace/ScreenSpacePass.h"
#include "../surfacecache/SurfaceCacheGrid.h"

#include <functional>

namespace PlutoGE::render
{
    struct BasicLighting;

    // Traces probe rays against the scene's triangles with hardware ray queries (DDGIRayQueryTrace.slang): exact
    // geometry and visibility, at the cost of a ray tracing GPU. Hits are lit by the directional light (shadowed by
    // a ray and the cloud shadow map), local lights (unshadowed) and, with multiple bounces, the volume itself. Where the device supports it
    // and the textured trace is given, hits sample their materials' base colour and emission textures; otherwise they
    // use the materials' means (RayTracedInstance). Where DDGI's surface cache holds a solid hit's surface, its lit
    // radiance (local lights shadowed per texel) replaces the hit's direct light and emission (SetSurfaceCache).
    class RayQueryDdgiRaySource final : public IDdgiRaySource
    {
    public:
        // False without the trace and visibility shaders (they exist only as SPIR-V) or hardware ray tracing.
        // `texturedTrace` (the PLUTO_RT_TEXTURED_HITS build of the trace) is optional.
        bool Initialize(rhi::IRenderDevice &device, const ScreenSpaceShaderCode &trace,
                        const ScreenSpaceShaderCode &visibility, const ScreenSpaceShaderCode &texturedTrace = {});
        // Whether hits sample textures: the scene's records must then name them (RayTracingScene::Settings::texturedHits).
        [[nodiscard]] bool TexturedHits() const noexcept { return m_textured; }
        [[nodiscard]] bool Available() const noexcept { return m_device && m_pipeline && m_visibilityPipeline; }
        // This frame's scene, already updated, and the lights its hits are lit by. Starts the frame's passes. The sun's
        // intensity must be without clouds: hits take the clouds over them from the volume's cloud state, sampling its
        // shadow map in `cloudShadowAtlas` (the sky lighting atlas; any texture when the state has no map).
        void SetScene(const RayTracingScene &scene, const BasicLighting &lighting, rhi::TextureHandle cloudShadowAtlas,
                      rhi::SamplerHandle cloudShadowSampler);
        // Binds this frame's surface cache lookup into the trace (SurfaceCacheBinding); empty traces without a cache.
        void SetSurfaceCache(std::function<void(rhi::ICommandContext &)> bindLookup) { m_bindSurfaceCache = std::move(bindLookup); }

        [[nodiscard]] bool Ready() const noexcept override
        {
            return Available() && m_scene && m_scene->TopLevel() && m_scene->InstanceCount() > 0;
        }
        // Triangles place surfaces exactly; a centimetre keeps probes clear of their floating-point noise.
        [[nodiscard]] float SurfaceTolerance() const noexcept override { return 0.01f; }
        void Trace(rhi::ICommandContext &commands, const DdgiTraceInputs &inputs) override;
        void TraceVisibility(rhi::ICommandContext &commands, const DdgiVisibilityInputs &inputs) override;

    private:
        void BindScene(rhi::ICommandContext &commands);

        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipeline m_pipeline, m_visibilityPipeline;
        ScreenSpaceUniforms m_uniforms;
        const RayTracingScene *m_scene = nullptr;
        rhi::BufferHandle m_lighting;
        rhi::TextureHandle m_cloudShadowAtlas;
        rhi::SamplerHandle m_cloudShadowSampler;
        bool m_textured = false;
        std::function<void(rhi::ICommandContext &)> m_bindSurfaceCache;
        SurfaceCacheEmptyLookup m_emptyCache;
    };
}
