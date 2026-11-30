#include "PlutoGE/render/TextureBlockDecoding.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace PlutoGE::render
{
    namespace
    {
        using Texel = std::array<std::uint8_t, 4>;
        using Block = std::array<Texel, 16>; // row-major 4x4

        std::uint16_t Read16(const std::byte *bytes)
        {
            return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes[0]) | (std::to_integer<unsigned>(bytes[1]) << 8));
        }

        Texel Expand565(std::uint16_t color)
        {
            const auto r = static_cast<std::uint8_t>((color >> 11) & 31), g = static_cast<std::uint8_t>((color >> 5) & 63),
                       b = static_cast<std::uint8_t>(color & 31);
            return {static_cast<std::uint8_t>((r << 3) | (r >> 2)), static_cast<std::uint8_t>((g << 2) | (g >> 4)),
                    static_cast<std::uint8_t>((b << 3) | (b >> 2)), 255};
        }

        std::uint8_t Mix(std::uint8_t a, std::uint8_t b, int weightA, int weightB, int total)
        {
            return static_cast<std::uint8_t>((a * weightA + b * weightB + total / 2) / total);
        }

        // BC1's colour block (8 bytes). `fourColour` forces the four-colour mode, as BC2 and BC3 always use.
        void DecodeColour(const std::byte *bytes, bool fourColour, Block &block)
        {
            const auto c0 = Read16(bytes), c1 = Read16(bytes + 2);
            std::array<Texel, 4> palette{Expand565(c0), Expand565(c1), Texel{}, Texel{}};
            if (fourColour || c0 > c1)
                for (int channel = 0; channel < 3; ++channel)
                {
                    palette[2][channel] = Mix(palette[0][channel], palette[1][channel], 2, 1, 3);
                    palette[3][channel] = Mix(palette[0][channel], palette[1][channel], 1, 2, 3);
                    palette[2][3] = palette[3][3] = 255;
                }
            else
            {
                for (int channel = 0; channel < 3; ++channel)
                    palette[2][channel] = Mix(palette[0][channel], palette[1][channel], 1, 1, 2);
                palette[2][3] = 255;
                palette[3] = {0, 0, 0, 0}; // punch-through transparent black
            }
            for (int texel = 0; texel < 16; ++texel)
            {
                const auto row = std::to_integer<unsigned>(bytes[4 + texel / 4]);
                block[texel] = palette[(row >> ((texel % 4) * 2)) & 3];
            }
        }

        // A BC4 channel block (8 bytes) into `channel` of each texel.
        void DecodeChannel(const std::byte *bytes, int channel, Block &block)
        {
            const auto a0 = std::to_integer<std::uint8_t>(bytes[0]), a1 = std::to_integer<std::uint8_t>(bytes[1]);
            std::array<std::uint8_t, 8> palette{a0, a1};
            if (a0 > a1)
                for (int i = 1; i < 7; ++i) palette[1 + i] = Mix(a0, a1, 7 - i, i, 7);
            else
            {
                for (int i = 1; i < 5; ++i) palette[1 + i] = Mix(a0, a1, 5 - i, i, 5);
                palette[6] = 0;
                palette[7] = 255;
            }
            std::uint64_t indices = 0;
            for (int i = 0; i < 6; ++i) indices |= std::uint64_t(std::to_integer<unsigned>(bytes[2 + i])) << (8 * i);
            for (int texel = 0; texel < 16; ++texel)
                block[texel][channel] = palette[(indices >> (3 * texel)) & 7];
        }

        std::size_t BlockBytes(rhi::Format format)
        {
            switch (format)
            {
            case rhi::Format::BC1RgbaUnorm:
            case rhi::Format::BC1RgbaSrgb:
            case rhi::Format::BC4RUnorm:
                return 8;
            case rhi::Format::BC3RgbaUnorm:
            case rhi::Format::BC3RgbaSrgb:
            case rhi::Format::BC5RgUnorm:
                return 16;
            default:
                return 0;
            }
        }

        void DecodeBlock(rhi::Format format, const std::byte *bytes, Block &block)
        {
            switch (format)
            {
            case rhi::Format::BC1RgbaUnorm:
            case rhi::Format::BC1RgbaSrgb:
                DecodeColour(bytes, false, block);
                break;
            case rhi::Format::BC3RgbaUnorm:
            case rhi::Format::BC3RgbaSrgb:
                DecodeColour(bytes + 8, true, block);
                DecodeChannel(bytes, 3, block);
                break;
            case rhi::Format::BC4RUnorm:
                DecodeChannel(bytes, 0, block);
                for (auto &texel : block) texel = {texel[0], texel[0], texel[0], 255};
                break;
            case rhi::Format::BC5RgUnorm:
                DecodeChannel(bytes, 0, block);
                DecodeChannel(bytes + 8, 1, block);
                for (auto &texel : block)
                {
                    const float x = texel[0] / 127.5f - 1.0f, y = texel[1] / 127.5f - 1.0f;
                    const float z = std::sqrt(std::max(0.0f, 1.0f - x * x - y * y));
                    texel[2] = static_cast<std::uint8_t>(std::lround((z * 0.5f + 0.5f) * 255.0f));
                    texel[3] = 255;
                }
                break;
            default:
                break;
            }
        }
    }

    bool CanDecodeBlockCompressed(rhi::Format format) noexcept { return BlockBytes(format) != 0; }

    std::optional<std::vector<std::byte>> DecodeBlockCompressedTopLevel(const EncodedTexture &texture)
    {
        const auto blockBytes = BlockBytes(texture.format);
        if (!blockBytes || texture.width == 0 || texture.height == 0)
            return std::nullopt;
        const std::size_t blocksWide = (texture.width + 3) / 4, blocksHigh = (texture.height + 3) / 4;
        if (texture.data.size() < blocksWide * blocksHigh * blockBytes)
            return std::nullopt;
        std::vector<std::byte> rgba(std::size_t(texture.width) * texture.height * 4);
        Block block{};
        for (std::size_t by = 0; by < blocksHigh; ++by)
            for (std::size_t bx = 0; bx < blocksWide; ++bx)
            {
                DecodeBlock(texture.format, texture.data.data() + (by * blocksWide + bx) * blockBytes, block);
                // Edge blocks of sizes that are not multiples of four hold texels outside the image: skip them.
                for (std::size_t y = 0; y < 4 && by * 4 + y < texture.height; ++y)
                    for (std::size_t x = 0; x < 4 && bx * 4 + x < texture.width; ++x)
                    {
                        const auto &texel = block[y * 4 + x];
                        auto *out = rgba.data() + ((by * 4 + y) * texture.width + bx * 4 + x) * 4;
                        for (int channel = 0; channel < 4; ++channel) out[channel] = std::byte{texel[channel]};
                    }
            }
        return rgba;
    }
}
