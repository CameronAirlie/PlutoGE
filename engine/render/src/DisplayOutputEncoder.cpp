#include "PlutoGE/render/DisplayOutputEncoder.h"

#include "PlutoGE/render/ShaderArtifacts.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstddef>
#include <span>

namespace PlutoGE::render
{
    bool DisplayOutputEncoder::Initialize(rhi::IRenderDevice &device)
    {
        const ShaderArtifactLibrary library;
        return Initialize(device, library.Load("DisplayEncode", "vertex"), library.Load("DisplayEncode", "fragment"));
    }

    bool DisplayOutputEncoder::Initialize(rhi::IRenderDevice &device, const ShaderCode &vertex, const ShaderCode &fragment)
    {
        Shutdown();
        if (vertex.spirv.empty() || fragment.spirv.empty())
            return false;
        rhi::GraphicsPipelineDescriptor descriptor;
        descriptor.vertexShader = vertex;
        descriptor.fragmentShader = fragment;
        descriptor.colorFormats = {rhi::Format::R16G16B16A16Float};
        descriptor.depthFormat = rhi::Format::Undefined;
        descriptor.depthTest = descriptor.depthWrite = false;
        descriptor.cullMode = rhi::CullMode::None;
        descriptor.resourceBindings = {
            {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
            {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
            {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
        descriptor.debugName = "Display output encode";
        m_pipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(descriptor));
        m_parameters = rhi::Buffer(device, device.CreateBuffer(
            {sizeof(glm::vec4), rhi::BufferUsage::Uniform, "Display output encode parameters"}));
        m_sampler = rhi::Sampler(device, device.CreateSampler({false, false, "Display output encode sampler"}));
        if (!m_pipeline || !m_parameters || !m_sampler)
        {
            Shutdown();
            return false;
        }
        m_device = &device;
        return true;
    }

    rhi::TextureHandle DisplayOutputEncoder::Encode(rhi::ICommandContext &commands, rhi::TextureHandle display,
                                                    rhi::TextureHandle hdr, std::uint32_t width, std::uint32_t height,
                                                    rhi::DisplayOutputMode mode, const rhi::DisplayOutputLuminance &luminance)
    {
        if (mode == rhi::DisplayOutputMode::Sdr || !m_device || !display || width == 0 || height == 0)
            return display;
        if (!m_target || m_width != width || m_height != height)
        {
            m_target = rhi::Texture(*m_device, m_device->CreateTexture(
                {width, height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment, "Display output encoded", true}));
            m_width = width;
            m_height = height;
            if (!m_target)
                return display;
        }
        const glm::vec4 settings{mode == rhi::DisplayOutputMode::Hdr10 ? 1.0f : 2.0f,
                                 std::max(luminance.paperWhiteNits, 1.0f),
                                 std::max(luminance.peakNits, luminance.paperWhiteNits), hdr ? 0.0f : 1.0f};
        m_device->UpdateBuffer(m_parameters.Get(), 0, std::as_bytes(std::span(&settings, 1)));
        rhi::RenderingInfo info;
        info.colorAttachments = {m_target.Get()};
        info.width = width;
        info.height = height;
        info.clearDepth = false;
        commands.BeginGpuScope("RHI Display Encode");
        commands.BeginRendering(info);
        commands.BindPipeline(m_pipeline.Get());
        commands.BindUniformBuffer(0, m_parameters.Get());
        commands.BindTexture(1, display, m_sampler.Get());
        commands.BindTexture(2, hdr ? hdr : display, m_sampler.Get());
        commands.Draw(3);
        commands.EndRendering();
        commands.EndGpuScope();
        return m_target.Get();
    }

    void DisplayOutputEncoder::Shutdown()
    {
        m_target.Reset();
        m_sampler.Reset();
        m_parameters.Reset();
        m_pipeline.Reset();
        m_device = nullptr;
        m_width = m_height = 0;
    }
}
