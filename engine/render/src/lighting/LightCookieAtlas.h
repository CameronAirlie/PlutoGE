#pragma once

#include "PlutoGE/render/LightCookieConfig.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <array>
#include <cstdint>

// Spot light cookies on the GPU (docs/LIGHT_COOKIES.md): up to PLUTO_LIGHT_COOKIE_CAPACITY images, each drawn into a
// square layer of one atlas that lit surfaces sample (BasicLit.slang localLightCookie).
namespace PlutoGE::render
{
    // Which cookie texture holds which layer. A cookie keeps its layer while a light uses it every frame, so the atlas
    // redraws a layer only when a new texture takes it. Pure bookkeeping, testable without a device.
    class LightCookieSlots
    {
    public:
        static constexpr std::uint32_t kCapacity = PLUTO_LIGHT_COOKIE_CAPACITY;

        // Starts a frame: cookies not acquired again before EndFrame give their layers up.
        void BeginFrame() noexcept;
        // The layer holding `cookie`, assigning a free one if it has none; -1 for no cookie or when every layer is
        // taken (that light then shines without its cookie, and Overflowed reports it).
        [[nodiscard]] int Acquire(rhi::TextureHandle cookie) noexcept;
        void EndFrame() noexcept;

        [[nodiscard]] rhi::TextureHandle At(std::uint32_t layer) const noexcept { return m_layers[layer].cookie; }
        // Whether `layer` took a new texture and must be drawn.
        [[nodiscard]] bool Dirty(std::uint32_t layer) const noexcept { return m_layers[layer].dirty; }
        void ClearDirty(std::uint32_t layer) noexcept { m_layers[layer].dirty = false; }
        // Lights this frame whose cookie found no layer.
        [[nodiscard]] std::uint32_t Overflowed() const noexcept { return m_overflowed; }

    private:
        struct Layer
        {
            rhi::TextureHandle cookie;
            bool used = false;
            bool dirty = false;
        };
        std::array<Layer, kCapacity> m_layers{};
        std::uint32_t m_overflowed = 0;
    };

    class LightCookieAtlas
    {
    public:
        // Creates the atlas and its copy pipeline; without the shaders cookies are ignored (Available is false).
        void Initialize(rhi::IRenderDevice &device, const rhi::GraphicsPipelineDescriptor::ShaderCode &vertex,
                        const rhi::GraphicsPipelineDescriptor::ShaderCode &fragment);
        [[nodiscard]] bool Available() const noexcept { return m_texture && m_pipeline; }
        [[nodiscard]] LightCookieSlots &Slots() noexcept { return m_slots; }
        // Draws the layers that took a new cookie, outside any render pass. `sampler` filters the cookie textures.
        void Record(rhi::ICommandContext &commands, rhi::SamplerHandle sampler);
        [[nodiscard]] rhi::TextureHandle Texture(rhi::TextureHandle fallback) const noexcept
        {
            return m_texture ? m_texture.Get() : fallback;
        }

    private:
        LightCookieSlots m_slots;
        rhi::Texture m_texture;
        rhi::GraphicsPipeline m_pipeline;
        std::array<rhi::Buffer, PLUTO_LIGHT_COOKIE_CAPACITY> m_layerParameters;
    };
}
