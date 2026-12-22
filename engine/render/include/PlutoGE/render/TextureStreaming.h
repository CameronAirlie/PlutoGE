#pragma once
// Material texture mip streaming: which mip levels of each block-compressed material texture are resident. Pure policy,
// no device: RhiSceneRenderer measures demand while it prepares draws, asks SelectStreamingLevels which levels each
// texture should keep, and swaps uploads (docs/TEXTURE_STREAMING.md).

#include "PlutoGE/render/rhi/Types.h"

#include <cstdint>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    struct TextureStreamingSettings
    {
        // Off by default while the feature is new; PLUTO_TEXTURE_STREAMING=1 turns it on.
        bool enabled = false;
        // Bytes the streamed textures may occupy. 0 derives it from the device's memory budget: what the device can
        // still allocate, plus what streamed textures already hold, less `headroomBytes`.
        std::uint64_t budgetBytes = 0;
        std::uint64_t headroomBytes = 256ull << 20;
        // Never below this budget, however full the device is.
        std::uint64_t minimumBudgetBytes = 128ull << 20;
        // Texels wanted per screen pixel a surface covers. Above 1 keeps sharper textures at a memory cost.
        float demandBias = 1.0f;
        // Textures are never reduced below this many texels on the longer side.
        std::uint32_t minimumSize = 128;
        // A texture no draw has wanted for this long keeps its levels until the budget needs them.
        float unseenSeconds = 5.0f;
        // Seconds between selections, and level changes started per selection.
        float updateSeconds = 0.25f;
        std::uint32_t maxChangesPerUpdate = 16;

        bool operator==(const TextureStreamingSettings &) const = default;

        // PLUTO_TEXTURE_STREAMING=1 enables, =0 disables; PLUTO_TEXTURE_STREAMING_BUDGET_MB sets budgetBytes.
        // `base` with PLUTO_TEXTURE_STREAMING (0 or 1) and PLUTO_TEXTURE_STREAMING_BUDGET_MB applied where they are set.
        [[nodiscard]] static TextureStreamingSettings FromEnvironment(TextureStreamingSettings base);
        [[nodiscard]] static TextureStreamingSettings FromEnvironment()
        { return FromEnvironment(TextureStreamingSettings{}); }
    };

    struct StreamedTexture
    {
        rhi::Format format = rhi::Format::Undefined;
        // The full texture: level 0's size and the number of levels its stored chain has.
        std::uint32_t width = 0, height = 0, levels = 1;
        // Largest levels currently left out of the upload.
        std::uint32_t droppedLevels = 0;
        // Fewest levels it may drop (the quality setting's resolution cap, TextureResolutionPolicy).
        std::uint32_t minimumDropped = 0;
        // The texels on the longer side that the most demanding recent draw wants, and seconds since a draw wanted it
        // (negative: never).
        float wantedTexels = 0.0f;
        float secondsUnseen = -1.0f;
    };

    // Bytes of `levels` levels of a chain whose largest level is `width` x `height`, from level `firstLevel`.
    [[nodiscard]] std::uint64_t MipChainByteSize(rhi::Format format, std::uint32_t width, std::uint32_t height,
                                                 std::uint32_t levels, std::uint32_t firstLevel = 0);
    // Resident bytes of `texture` with `dropped` levels left out.
    [[nodiscard]] std::uint64_t StreamedTextureBytes(const StreamedTexture &texture, std::uint32_t dropped);
    // The most levels `texture` can drop: it keeps one level, and keeps minimumSize texels where it has them.
    [[nodiscard]] std::uint32_t MaxDroppedLevels(const StreamedTexture &texture, std::uint32_t minimumSize);
    // The levels to drop so the largest resident level still covers `wantedTexels` on the longer side.
    [[nodiscard]] std::uint32_t DroppedLevelsForDemand(const StreamedTexture &texture, float wantedTexels,
                                                       std::uint32_t minimumSize);

    // Each texture's target droppedLevels, in input order.
    //  - A texture wanted recently follows its demand: it gains levels as soon as a draw needs them, and gives levels
    //    back once it needs two fewer (so a camera moving to and fro does not swap it back and forth).
    //  - One unseen for unseenSeconds keeps what it has.
    //  - Over `budgetBytes` (0: unlimited), levels go first from the longest-unseen textures, then from those whose
    //    largest level saves the most bytes, until the total fits or nothing more can drop.
    [[nodiscard]] std::vector<std::uint32_t> SelectStreamingLevels(std::span<const StreamedTexture> textures,
                                                                   std::uint64_t budgetBytes,
                                                                   const TextureStreamingSettings &settings);

    // Texels wanted on the longer side by a surface: its projected diameter in pixels, divided by how much of its
    // texture spans it (uvExtent: the mesh's UV extent times the material's UV scale), times the bias. A texture
    // tiled four times shows each copy at a quarter of the surface's size and needs a quarter of the texels; a mesh
    // using an eighth of an atlas needs eight times as many. Draws whose bounds hold the camera want the full texture.
    [[nodiscard]] float StreamingDemandTexels(float boundsRadius, float distanceToCenter, float pixelsPerRadian,
                                             float uvExtent, float demandBias);
}
