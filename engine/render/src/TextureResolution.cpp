#include "PlutoGE/render/TextureResolution.h"

#include "PlutoGE/render/TextureCompression.h"
#include "PlutoGE/render/rhi/FormatInfo.h"

#include <algorithm>
#include <cmath>

namespace PlutoGE::render
{
    MipChain DropMipLevels(MipChain chain, std::uint32_t levels)
    {
        levels = (std::min)(levels, chain.levels > 0 ? chain.levels - 1 : 0u);
        if (levels == 0 ||
            chain.data.size() != rhi::TextureChainByteSize(chain.format, chain.width, chain.height, chain.levels))
            return chain;
        const auto skipped = rhi::TextureChainByteSize(chain.format, chain.width, chain.height, levels);
        chain.data.erase(chain.data.begin(), chain.data.begin() + static_cast<std::ptrdiff_t>(skipped));
        for (std::uint32_t level = 0; level < levels; ++level)
        {
            chain.width = (std::max)(1u, chain.width / 2);
            chain.height = (std::max)(1u, chain.height / 2);
        }
        chain.levels -= levels;
        return chain;
    }

    std::vector<std::byte> DownsampleRgba8(std::vector<std::byte> pixels, std::uint32_t &width, std::uint32_t &height,
                                           std::uint32_t levels, bool srgb)
    {
        for (std::uint32_t level = 0; level < levels && (width > 1 || height > 1); ++level)
        {
            if (pixels.size() != std::size_t(width) * height * 4)
                return pixels;
            pixels = HalveRgba8Level(pixels, width, height, srgb);
            width = (std::max)(1u, width / 2);
            height = (std::max)(1u, height / 2);
        }
        return pixels;
    }
}
