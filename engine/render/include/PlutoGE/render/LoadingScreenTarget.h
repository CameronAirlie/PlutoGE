#pragma once
#include "PlutoGE/render/rhi/Resource.h"
#include <array>
#include <cstdint>

namespace PlutoGE::render
{
    // Scene-independent offscreen colour target for one loading presentation.
    // The engine draws no content of its own: Clear prepares the target and the
    // selected loading screen (an RML document today) draws over it. Hosts
    // decide where and when to composite the result; this class never pumps
    // events or presents a window. Destroy it before its device.
    class LoadingScreenTarget
    {
    public:
        using ClearColor = std::array<float, 4>;

        bool Initialize(rhi::IRenderDevice &device);
        void Shutdown();
        [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
        // (Re)allocates at the requested size and clears it. Opaque black unless
        // the caller asks otherwise.
        [[nodiscard]] bool Clear(std::uint32_t width, std::uint32_t height, const ClearColor &color = {0, 0, 0, 1});
        [[nodiscard]] rhi::TextureHandle GetColorTexture() const noexcept { return m_color.Get(); }
        [[nodiscard]] std::uint32_t GetWidth() const noexcept { return m_width; }
        [[nodiscard]] std::uint32_t GetHeight() const noexcept { return m_height; }
        // Matches scene render targets on both backends (including Vulkan negative viewports).
        [[nodiscard]] static constexpr bool IsTextureBottomUp() noexcept { return true; }
    private:
        rhi::IRenderDevice *m_device = nullptr;
        rhi::Texture m_color;
        std::uint32_t m_width = 0;
        std::uint32_t m_height = 0;
    };
}
