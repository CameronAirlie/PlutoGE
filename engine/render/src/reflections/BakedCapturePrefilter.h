#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "../screenspace/ScreenSpacePass.h"

#include <cstdint>
#include <span>

namespace PlutoGE::render
{
    // Baked reflection captures' GGX atlases on the GPU (ReflectionCapturePrefilter.slang prefilterMain), the layout
    // and result of the CPU's BuildIblPrefilterAtlas (IblPrefilter.h) in RGBA16F, as realtime captures build theirs.
    // The CPU takes about 0.6 s for a 256-texel capture; the GPU a fraction of a millisecond, so a scene's captures
    // can come and go from the resident set (RhiSceneRenderer::SelectResidentCaptures) without a hitch.
    class BakedCapturePrefilter
    {
    public:
        BakedCapturePrefilter(rhi::IRenderDevice &device, const rhi::ComputePipelineDescriptor::ShaderCode &prefilter);
        [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(m_prefilter); }
        // Call once per recorded frame before Prefilter.
        void BeginFrame() noexcept { m_uniforms.BeginFrame(); }
        // Records the atlas (2 * resolution x 6 * resolution) of `faces`, a strip of six resolution-square RGBA32F faces
        // in the baked order (IblPrefilter.h). `resolution` is a power of two. The returned texture is complete once the
        // recording executes.
        [[nodiscard]] rhi::Texture Prefilter(rhi::ICommandContext &commands, std::span<const float> faces,
                                             std::uint32_t resolution);

    private:
        rhi::IRenderDevice &m_device;
        rhi::GraphicsPipeline m_prefilter;
        rhi::Sampler m_sampler;
        ScreenSpaceUniforms m_uniforms;
    };
}
