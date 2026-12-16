#include "LightCookieAtlas.h"

#include <glm/vec4.hpp>

#include <span>

namespace PlutoGE::render
{
    void LightCookieSlots::BeginFrame() noexcept
    {
        for (auto &layer : m_layers)
            layer.used = false;
        m_overflowed = 0;
    }

    int LightCookieSlots::Acquire(rhi::TextureHandle cookie) noexcept
    {
        if (!cookie)
            return -1;
        int free = -1;
        for (std::uint32_t index = 0; index < kCapacity; ++index)
        {
            if (m_layers[index].cookie == cookie)
            {
                m_layers[index].used = true;
                return int(index);
            }
            if (free < 0 && !m_layers[index].cookie)
                free = int(index);
        }
        if (free < 0)
        {
            ++m_overflowed;
            return -1;
        }
        m_layers[std::size_t(free)] = {cookie, true, true};
        return free;
    }

    void LightCookieSlots::EndFrame() noexcept
    {
        // A freed layer keeps its texels until another cookie takes it; nothing samples them meanwhile.
        for (auto &layer : m_layers)
            if (!layer.used)
                layer = {};
    }

    void LightCookieAtlas::Initialize(rhi::IRenderDevice &device, const rhi::GraphicsPipelineDescriptor::ShaderCode &vertex,
                                      const rhi::GraphicsPipelineDescriptor::ShaderCode &fragment)
    {
        if (vertex.spirv.empty() || fragment.spirv.empty())
            return;
        constexpr auto Size = std::uint32_t(PLUTO_LIGHT_COOKIE_SIZE);
        // sRGB storage keeps the dark end of a cookie's gradient as precise as the source texture held it.
        m_texture = rhi::Texture(device, device.CreateTexture({Size, Size * LightCookieSlots::kCapacity,
            rhi::Format::R8G8B8A8Srgb, rhi::TextureUsage::ColorAttachment, "Light cookie atlas", true}));
        rhi::GraphicsPipelineDescriptor copy;
        copy.vertexShader = vertex;
        copy.fragmentShader = fragment;
        copy.colorFormats = {rhi::Format::R8G8B8A8Srgb};
        copy.depthFormat = rhi::Format::Undefined;
        copy.depthTest = copy.depthWrite = false;
        copy.cullMode = rhi::CullMode::None;
        copy.resourceBindings = {
            {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
            {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
        copy.debugName = "Light cookie copy";
        m_pipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(copy));
        for (std::uint32_t layer = 0; layer < LightCookieSlots::kCapacity; ++layer)
        {
            const glm::vec4 parameters{float(layer * Size), float(Size), 0.0f, 0.0f};
            m_layerParameters[layer] = rhi::Buffer(device, device.CreateBuffer(
                {sizeof(parameters), rhi::BufferUsage::Uniform, "Light cookie layer"}));
            device.UpdateBuffer(m_layerParameters[layer].Get(), 0, std::as_bytes(std::span(&parameters, 1)));
        }
        if (!m_texture || !m_pipeline)
        {
            m_texture.Reset();
            m_pipeline.Reset();
        }
    }

    void LightCookieAtlas::Record(rhi::ICommandContext &commands, rhi::SamplerHandle sampler)
    {
        if (!Available())
            return;
        bool rendering = false;
        constexpr auto Size = std::uint32_t(PLUTO_LIGHT_COOKIE_SIZE);
        for (std::uint32_t layer = 0; layer < LightCookieSlots::kCapacity; ++layer)
        {
            if (!m_slots.Dirty(layer))
                continue;
            m_slots.ClearDirty(layer);
            if (!rendering)
            {
                rhi::RenderingInfo info;
                info.colorAttachments = {m_texture.Get()};
                info.width = Size;
                info.height = Size * LightCookieSlots::kCapacity;
                info.clearColor = false;
                commands.BeginRendering(info);
                commands.BindPipeline(m_pipeline.Get());
                rendering = true;
            }
            commands.SetViewport({0.0f, float(layer * Size), float(Size), float(Size), 0.0f, 1.0f});
            commands.SetScissor({0, std::int32_t(layer * Size), Size, Size});
            commands.BindUniformBuffer(0, m_layerParameters[layer].Get());
            commands.BindTexture(1, m_slots.At(layer), sampler);
            commands.Draw(3);
        }
        if (rendering)
            commands.EndRendering();
    }
}
