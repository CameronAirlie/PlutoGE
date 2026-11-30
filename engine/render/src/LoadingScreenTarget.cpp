#include "PlutoGE/render/LoadingScreenTarget.h"
#include "PlutoGE/render/rhi/RenderDevice.h"

namespace PlutoGE::render
{
    bool LoadingScreenTarget::Initialize(rhi::IRenderDevice &device)
    {
        Shutdown();
        m_device = &device;
        return true;
    }

    void LoadingScreenTarget::Shutdown()
    {
        m_color.Reset();
        m_device = nullptr;
        m_width = m_height = 0;
    }

    bool LoadingScreenTarget::Clear(std::uint32_t width, std::uint32_t height, const ClearColor &color)
    {
        if (!m_device || width == 0 || height == 0) return false;
        if (width != m_width || height != m_height)
        {
            auto texture = rhi::Texture(*m_device, m_device->CreateTexture({
                .width = width, .height = height, .format = rhi::Format::R8G8B8A8Unorm,
                .usage = rhi::TextureUsage::ColorAttachment, .debugName = "Loading screen output",
                .sampled = true, .mipLevels = 1}));
            if (!texture) return false;
            m_color = std::move(texture);
            m_width = width;
            m_height = height;
        }
        auto &commands = m_device->GetImmediateContext();
        commands.BeginFrame("Loading screen clear");
        try
        {
            rhi::RenderingInfo target;
            target.colorAttachments = {m_color.Get()};
            target.width = width;
            target.height = height;
            target.clearDepth = false;
            for (std::size_t channel = 0; channel < color.size(); ++channel)
                target.clearColorValue[channel] = color[channel];
            commands.BeginRendering(target);
            commands.EndRendering();
            commands.Submit();
        }
        catch (...)
        {
            commands.RecoverInterruptedFrame();
            throw;
        }
        return true;
    }
}
