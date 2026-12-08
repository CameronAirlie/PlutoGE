#pragma once

#include "PlutoGE/render/LightProfile.h"
#include "PlutoGE/render/LightProfileConfig.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <array>
#include <cstdint>

// The frame's light profiles on the GPU (docs/LIGHT_PROFILES.md): up to PLUTO_LIGHT_PROFILE_CAPACITY tables stacked in
// one texture that lit surfaces sample (LightProfileSampling.slang).
namespace PlutoGE::render
{
    // Which profile holds which layer of the atlas. A profile keeps its layer for as long as a light uses it every
    // frame, so the atlas uploads only when the set of profiles changes. Pure bookkeeping, testable without a device.
    class LightProfileSlots
    {
    public:
        static constexpr std::uint32_t kCapacity = PLUTO_LIGHT_PROFILE_CAPACITY;

        // Starts a frame: profiles not acquired again before EndFrame give their layers up.
        void BeginFrame() noexcept;
        // The layer holding `profile` this frame, assigning a free one if it has none; -1 for no profile or when every
        // layer is taken (that light goes without its profile).
        [[nodiscard]] int Acquire(const LightProfileHandle &profile);
        void EndFrame() noexcept;

        // Whether a layer changed profile since ClearDirty: the atlas must upload.
        [[nodiscard]] bool Dirty() const noexcept { return m_dirty; }
        void ClearDirty() noexcept { m_dirty = false; }
        [[nodiscard]] const LightProfileHandle &At(std::uint32_t layer) const noexcept { return m_layers[layer].profile; }

    private:
        struct Layer
        {
            LightProfileHandle profile;
            bool used = false;
        };
        std::array<Layer, kCapacity> m_layers{};
        bool m_dirty = false;
    };

    class LightProfileAtlas
    {
    public:
        [[nodiscard]] LightProfileSlots &Slots() noexcept { return m_slots; }
        // Rebuilds the texture when the slots changed. Layers without a profile are dark.
        void Upload(rhi::IRenderDevice &device);
        // The atlas, or `fallback` before any profile was uploaded (surfaces then never sample it).
        [[nodiscard]] rhi::TextureHandle Texture(rhi::TextureHandle fallback) const noexcept
        {
            return m_texture ? m_texture.Get() : fallback;
        }

    private:
        LightProfileSlots m_slots;
        rhi::Texture m_texture;
    };
}
