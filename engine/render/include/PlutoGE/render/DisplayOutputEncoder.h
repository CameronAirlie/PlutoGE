#pragma once

#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <cstdint>

namespace PlutoGE::render
{
    // Encodes a finished frame for an HDR swapchain (docs/HDR_OUTPUT.md, shaders/DisplayEncode.slang): PQ Rec. 2020
    // for HDR10, linear scRGB for scRGB. Every caller that presents to a swapchain in an HDR mode runs it first.
    class DisplayOutputEncoder
    {
    public:
        using ShaderCode = rhi::GraphicsPipelineDescriptor::ShaderCode;
        bool Initialize(rhi::IRenderDevice &device, const ShaderCode &vertex, const ShaderCode &fragment);
        // Loads DisplayEncode from the shader artifact library.
        bool Initialize(rhi::IRenderDevice &device);
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }

        // `display` is the 8-bit display target, with the UI drawn over it; `hdr` the same frame with its highlights
        // before the UI (BasicRenderer::GetDisplayHdrTexture), or empty to show `display` at paper white throughout.
        // Returns the encoded frame (16-bit float, width x height), or `display` for Sdr.
        [[nodiscard]] rhi::TextureHandle Encode(rhi::ICommandContext &commands, rhi::TextureHandle display,
                                                rhi::TextureHandle hdr, std::uint32_t width, std::uint32_t height,
                                                rhi::DisplayOutputMode mode, const rhi::DisplayOutputLuminance &luminance);
        void Shutdown();

    private:
        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipeline m_pipeline;
        rhi::Buffer m_parameters;
        rhi::Sampler m_sampler;
        rhi::Texture m_target;
        std::uint32_t m_width = 0, m_height = 0;
    };
}
