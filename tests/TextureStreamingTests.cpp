// Texture streaming policy (TextureStreaming.h): chain sizes, demand, level selection with hysteresis, and the budget.
#include "PlutoGE/render/TextureStreaming.h"

#include <cmath>
#include <iostream>
#include <string_view>
#include <vector>

using namespace PlutoGE::render;

namespace
{
    bool g_failed = false;

    void Require(bool condition, std::string_view message)
    {
        if (!condition)
        {
            std::cerr << "FAIL: " << message << "\n";
            g_failed = true;
        }
    }

    StreamedTexture Bc1(std::uint32_t size, std::uint32_t dropped = 0)
    {
        StreamedTexture texture;
        texture.format = PlutoGE::render::rhi::Format::BC1RgbaUnorm;
        texture.width = texture.height = size;
        texture.levels = static_cast<std::uint32_t>(std::log2(size)) + 1;
        texture.droppedLevels = dropped;
        return texture;
    }
}

int main()
{
    // BC1: 8 bytes per 4x4 block; levels under 4x4 still take a block.
    Require(MipChainByteSize(rhi::Format::BC1RgbaUnorm, 256, 256, 1) == 64 * 64 * 8, "BC1 level size");
    {
        const auto texture = Bc1(2048);
        const auto full = StreamedTextureBytes(texture, 0);
        const auto half = StreamedTextureBytes(texture, 1);
        Require(full - half == 512ull * 512 * 8, "dropping level 0 frees exactly its bytes");
        Require(half * 4 > full - 64 && half * 4 < full + 64 * 1024, "a chain without its top level is about a quarter");
    }

    // Demand: keep the smallest top level that still covers the wanted texels.
    {
        const auto texture = Bc1(2048);
        Require(DroppedLevelsForDemand(texture, 300.0f, 128) == 2, "300 texels keep a 512 top level");
        Require(DroppedLevelsForDemand(texture, 512.0f, 128) == 2, "exactly 512 texels keep 512");
        Require(DroppedLevelsForDemand(texture, 513.0f, 128) == 1, "513 texels keep 1024");
        Require(DroppedLevelsForDemand(texture, 1.0f, 128) == 4, "never below the minimum size (128)");
        Require(DroppedLevelsForDemand(texture, 1.0e9f, 128) == 0, "huge demand keeps everything");
        auto capped = texture;
        capped.minimumDropped = 1;
        Require(DroppedLevelsForDemand(capped, 1.0e9f, 128) == 1, "the quality cap still applies");
        Require(MaxDroppedLevels(Bc1(64), 128) == 0, "textures under the minimum keep every level");
    }

    TextureStreamingSettings settings;
    settings.minimumSize = 128;
    settings.unseenSeconds = 5.0f;

    // Hysteresis: add detail at once, give it back only when two levels are spare.
    {
        std::vector<StreamedTexture> textures{Bc1(2048, 0), Bc1(2048, 3), Bc1(2048, 1), Bc1(2048, 2)};
        textures[0].wantedTexels = 300.0f; // demand drop 2, current 0: give back 1
        textures[0].secondsUnseen = 0.0f;
        textures[1].wantedTexels = 1500.0f; // demand drop 0, current 3: add all at once
        textures[1].secondsUnseen = 0.0f;
        textures[2].wantedTexels = 600.0f; // demand drop 1, current 1: unchanged
        textures[2].secondsUnseen = 0.0f;
        textures[3].wantedTexels = 1500.0f; // wanted long ago: keeps what it has
        textures[3].secondsUnseen = 60.0f;
        const auto targets = SelectStreamingLevels(textures, 0, settings);
        Require(targets[0] == 1, "over-resolved texture gives back all but one spare level");
        Require(targets[1] == 0, "under-resolved texture gains its levels at once");
        Require(targets[2] == 1, "a texture at its demand stays");
        Require(targets[3] == 2, "an unseen texture keeps its levels without budget pressure");
    }

    // Budget: unseen textures lose levels first, then the largest savings.
    {
        std::vector<StreamedTexture> textures{Bc1(2048), Bc1(2048), Bc1(1024)};
        for (auto &texture : textures)
        {
            texture.wantedTexels = 1.0e9f;
            texture.secondsUnseen = 0.0f;
        }
        textures[1].secondsUnseen = 30.0f; // unseen
        const std::uint64_t full = StreamedTextureBytes(textures[0], 0) + StreamedTextureBytes(textures[1], 0) +
                                   StreamedTextureBytes(textures[2], 0);
        const std::uint64_t budget = full - StreamedTextureBytes(textures[1], 0) / 2;
        const auto targets = SelectStreamingLevels(textures, budget, settings);
        Require(targets[1] >= 1 && targets[0] == 0 && targets[2] == 0, "the unseen texture pays for the budget first");
        std::uint64_t total = 0;
        for (std::size_t index = 0; index < textures.size(); ++index)
            total += StreamedTextureBytes(textures[index], targets[index]);
        Require(total <= budget, "the selection fits the budget");

        const auto tight = SelectStreamingLevels(textures, 1, settings);
        for (std::size_t index = 0; index < textures.size(); ++index)
            Require(tight[index] == MaxDroppedLevels(textures[index], settings.minimumSize),
                    "an impossible budget leaves every texture at its minimum, not below");
    }

    // Demand from geometry: a 1 m radius sphere 10 m away at 1000 px per radian spans about 200 px.
    {
        const float texels = StreamingDemandTexels(1.0f, 10.0f, 1000.0f, 1.0f, 1.0f);
        Require(std::abs(texels - 200.3f) < 1.0f, "projected diameter");
        Require(std::abs(StreamingDemandTexels(1.0f, 10.0f, 1000.0f, 4.0f, 1.0f) - texels / 4.0f) < 1.0f,
                "a texture tiled four times needs a quarter of the texels");
        Require(std::abs(StreamingDemandTexels(1.0f, 10.0f, 1000.0f, 0.125f, 1.0f) - texels * 8.0f) < 4.0f,
                "a mesh using an eighth of an atlas needs eight times the texels");
        Require(StreamingDemandTexels(1.0f, 0.5f, 1000.0f, 1.0f, 1.0f) > 1.0e8f, "inside the bounds wants everything");
        Require(StreamingDemandTexels(0.0f, 10.0f, 1000.0f, 1.0f, 1.0f) == 0.0f, "no bounds, no demand");
    }

    std::cout << (g_failed ? "Texture streaming tests failed\n" : "Texture streaming tests passed\n");
    return g_failed ? 1 : 0;
}
