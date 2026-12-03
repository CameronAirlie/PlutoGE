#pragma once
// Material texture resolution (GraphicsQuality::textureDetail): textures uploaded without their largest mip levels,
// so they take less GPU memory and bandwidth. Pure policy and data transforms, no device: the renderer applies them where
// it uploads material textures (RhiSceneRenderer), whatever the source (RGBA8 pixels, a provided RGBA8 mip chain, or a
// block-compressed chain, encoded or cooked).

#include "PlutoGE/render/rhi/Types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    struct TextureResolutionPolicy
    {
        // Largest mip levels dropped from each texture: 0 is full resolution, 1 half, 2 a quarter.
        std::uint32_t droppedLevels = 0;
        // Never dropped below this many texels on the longer side, so small textures (decals, masks, UI-sized maps)
        // keep their detail.
        std::uint32_t minimumSize = 128;

        bool operator==(const TextureResolutionPolicy &) const = default;

        // The policy for a detail share: 1 drops nothing, 0.5 one level, 0.25 two.
        [[nodiscard]] static TextureResolutionPolicy FromDetail(float detail) noexcept
        {
            TextureResolutionPolicy policy;
            if (std::isfinite(detail) && detail > 0.0f && detail < 1.0f)
                policy.droppedLevels = static_cast<std::uint32_t>(std::lround(-std::log2(detail)));
            return policy;
        }
        // The levels to drop from a `width` x `height` texture with `availableLevels` levels: at most droppedLevels,
        // never below minimumSize, and always leaving one level.
        [[nodiscard]] std::uint32_t LevelsToDrop(std::uint32_t width, std::uint32_t height,
                                                 std::uint32_t availableLevels) const noexcept
        {
            std::uint32_t levels = 0;
            std::uint32_t longest = (std::max)(width, height);
            while (levels < droppedLevels && levels + 1 < availableLevels && longest / 2 >= minimumSize)
            {
                longest /= 2;
                ++levels;
            }
            return levels;
        }
    };

    // A packed 2D mip chain, largest level first (TextureLevelByteSize per level).
    struct MipChain
    {
        rhi::Format format = rhi::Format::Undefined;
        std::uint32_t width = 0, height = 0, levels = 0;
        std::vector<std::byte> data;
    };

    // `chain` without its first `levels` levels (clamped to leave one). Unchanged when the data does not hold the chain
    // its header describes.
    [[nodiscard]] MipChain DropMipLevels(MipChain chain, std::uint32_t levels);

    // RGBA8 level 0 halved `levels` times with the mip generator's 2x2 box (sRGB colour averaged in linear light);
    // `width` and `height` are updated to the result's. Returns the input when `levels` is 0 or the size is wrong.
    [[nodiscard]] std::vector<std::byte> DownsampleRgba8(std::vector<std::byte> pixels, std::uint32_t &width,
                                                         std::uint32_t &height, std::uint32_t levels, bool srgb);
}
