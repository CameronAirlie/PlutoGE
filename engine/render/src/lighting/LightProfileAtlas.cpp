#include "LightProfileAtlas.h"

#include <glm/gtc/packing.hpp>

#include <span>
#include <vector>

namespace PlutoGE::render
{
    void LightProfileSlots::BeginFrame() noexcept
    {
        for (auto &layer : m_layers)
            layer.used = false;
    }

    int LightProfileSlots::Acquire(const LightProfileHandle &profile)
    {
        if (!profile)
            return -1;
        int free = -1;
        for (std::uint32_t index = 0; index < kCapacity; ++index)
        {
            if (m_layers[index].profile == profile)
            {
                m_layers[index].used = true;
                return int(index);
            }
            if (free < 0 && !m_layers[index].profile)
                free = int(index);
        }
        if (free < 0)
            return -1;
        m_layers[std::size_t(free)] = {profile, true};
        m_dirty = true;
        return free;
    }

    void LightProfileSlots::EndFrame() noexcept
    {
        // A freed layer's texels stay until another profile takes it; nothing samples them meanwhile.
        for (auto &layer : m_layers)
            if (!layer.used)
                layer.profile.reset();
    }

    void LightProfileAtlas::Upload(rhi::IRenderDevice &device)
    {
        if (!m_slots.Dirty())
            return;
        m_slots.ClearDirty();
        constexpr std::uint32_t Width = LightProfileTable::kVertical;
        constexpr std::uint32_t LayerRows = LightProfileTable::kHorizontal;
        // RGBA16F, the value in red: the RHI's filterable float format (a few hundred KB at full capacity).
        std::vector<std::uint16_t> texels(std::size_t(Width) * LayerRows * LightProfileSlots::kCapacity * 4, 0);
        const std::uint16_t one = glm::packHalf1x16(1.0f);
        for (std::uint32_t layer = 0; layer < LightProfileSlots::kCapacity; ++layer)
        {
            const auto &profile = m_slots.At(layer);
            for (std::uint32_t row = 0; row < LayerRows; ++row)
                for (std::uint32_t column = 0; column < Width; ++column)
                {
                    const std::size_t texel = (std::size_t(layer * LayerRows + row) * Width + column) * 4;
                    texels[texel] = profile ? glm::packHalf1x16(profile->table.At(column, row)) : 0;
                    texels[texel + 3] = one;
                }
        }
        rhi::TextureDescriptor descriptor;
        descriptor.width = Width;
        descriptor.height = LayerRows * LightProfileSlots::kCapacity;
        descriptor.format = rhi::Format::R16G16B16A16Float;
        descriptor.usage = rhi::TextureUsage::Sampled;
        descriptor.mipLevels = 1;
        descriptor.debugName = "Light profile atlas";
        m_texture = rhi::Texture(device, device.CreateTexture(descriptor, std::as_bytes(std::span(texels))));
    }
}
