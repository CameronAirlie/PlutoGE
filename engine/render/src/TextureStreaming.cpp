#include "PlutoGE/render/TextureStreaming.h"

#include "PlutoGE/render/rhi/FormatInfo.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <queue>
#include <string_view>

namespace PlutoGE::render
{
    TextureStreamingSettings TextureStreamingSettings::FromEnvironment(TextureStreamingSettings settings)
    {
        if (const char *value = std::getenv("PLUTO_TEXTURE_STREAMING"); value && (*value == '0' || *value == '1'))
            settings.enabled = *value == '1';
        if (const char *value = std::getenv("PLUTO_TEXTURE_STREAMING_BUDGET_MB"))
        {
            const long long megabytes = std::atoll(value);
            if (megabytes > 0)
                settings.budgetBytes = static_cast<std::uint64_t>(megabytes) << 20;
        }
        return settings;
    }

    std::uint64_t MipChainByteSize(rhi::Format format, std::uint32_t width, std::uint32_t height, std::uint32_t levels,
                                   std::uint32_t firstLevel)
    {
        std::uint64_t total = 0;
        for (std::uint32_t level = 0; level < levels; ++level)
        {
            if (level >= firstLevel)
                total += rhi::TextureLevelByteSize(format, width, height);
            width = (std::max)(1u, width / 2);
            height = (std::max)(1u, height / 2);
        }
        return total;
    }

    std::uint64_t StreamedTextureBytes(const StreamedTexture &texture, std::uint32_t dropped)
    {
        return MipChainByteSize(texture.format, texture.width, texture.height, texture.levels, dropped);
    }

    std::uint32_t MaxDroppedLevels(const StreamedTexture &texture, std::uint32_t minimumSize)
    {
        std::uint32_t dropped = 0;
        std::uint32_t longest = (std::max)(texture.width, texture.height);
        while (dropped + 1 < texture.levels && longest / 2 >= minimumSize)
        {
            longest /= 2;
            ++dropped;
        }
        return (std::max)(dropped, (std::min)(texture.minimumDropped, texture.levels > 0 ? texture.levels - 1 : 0u));
    }

    std::uint32_t DroppedLevelsForDemand(const StreamedTexture &texture, float wantedTexels, std::uint32_t minimumSize)
    {
        const std::uint32_t maximum = MaxDroppedLevels(texture, minimumSize);
        std::uint32_t dropped = 0;
        float longest = static_cast<float>((std::max)(texture.width, texture.height));
        // Drop a level only while the next one still covers the demand.
        while (dropped < maximum && longest * 0.5f >= wantedTexels)
        {
            longest *= 0.5f;
            ++dropped;
        }
        return (std::clamp)(dropped, (std::min)(texture.minimumDropped, maximum), maximum);
    }

    std::vector<std::uint32_t> SelectStreamingLevels(std::span<const StreamedTexture> textures, std::uint64_t budgetBytes,
                                                     const TextureStreamingSettings &settings)
    {
        std::vector<std::uint32_t> targets(textures.size());
        std::uint64_t total = 0;
        for (std::size_t index = 0; index < textures.size(); ++index)
        {
            const auto &texture = textures[index];
            const std::uint32_t maximum = MaxDroppedLevels(texture, settings.minimumSize);
            std::uint32_t target = (std::min)(texture.droppedLevels, maximum);
            const bool wanted = texture.secondsUnseen >= 0.0f && texture.secondsUnseen <= settings.unseenSeconds;
            if (wanted)
            {
                const std::uint32_t demand = DroppedLevelsForDemand(texture, texture.wantedTexels, settings.minimumSize);
                if (demand < target)
                    target = demand; // A draw needs more detail: add it now.
                else if (demand >= target + 2)
                    target = demand - 1; // Clearly more than needed: give back all but one spare level.
            }
            targets[index] = (std::max)(target, (std::min)(texture.minimumDropped, maximum));
            total += StreamedTextureBytes(texture, targets[index]);
        }
        if (budgetBytes == 0 || total <= budgetBytes)
            return targets;

        // Over budget: repeatedly drop the largest level of the most expendable texture. Unseen textures go first
        // (longest unseen first), then the level that frees the most bytes.
        struct Candidate
        {
            float unseen;
            std::uint64_t saving;
            std::size_t index;
            bool operator<(const Candidate &other) const
            {
                if (unseen != other.unseen)
                    return unseen < other.unseen;
                return saving < other.saving;
            }
        };
        const auto unseenFor = [&](const StreamedTexture &texture) {
            if (texture.secondsUnseen < 0.0f)
                return 1.0e30f;
            return texture.secondsUnseen > settings.unseenSeconds ? texture.secondsUnseen : 0.0f;
        };
        const auto candidateFor = [&](std::size_t index) -> std::optional<Candidate> {
            const auto &texture = textures[index];
            if (targets[index] >= MaxDroppedLevels(texture, settings.minimumSize))
                return std::nullopt;
            const std::uint64_t saving =
                StreamedTextureBytes(texture, targets[index]) - StreamedTextureBytes(texture, targets[index] + 1);
            return Candidate{unseenFor(texture), saving, index};
        };
        std::priority_queue<Candidate> queue;
        for (std::size_t index = 0; index < textures.size(); ++index)
            if (const auto candidate = candidateFor(index))
                queue.push(*candidate);
        while (total > budgetBytes && !queue.empty())
        {
            const Candidate candidate = queue.top();
            queue.pop();
            total -= candidate.saving;
            ++targets[candidate.index];
            if (const auto next = candidateFor(candidate.index))
                queue.push(*next);
        }
        return targets;
    }

    float StreamingDemandTexels(float boundsRadius, float distanceToCenter, float pixelsPerRadian, float uvExtent,
                                float demandBias)
    {
        if (!(boundsRadius > 0.0f) || !(pixelsPerRadian > 0.0f))
            return 0.0f;
        // Inside (or nearly inside) the bounds the nearest surface can be arbitrarily close.
        if (distanceToCenter <= boundsRadius * 1.05f)
            return 1.0e9f;
        const float angularDiameter = 2.0f * std::asin((std::min)(boundsRadius / distanceToCenter, 1.0f));
        const float pixels = angularDiameter * pixelsPerRadian;
        return pixels / (std::max)(uvExtent, 1.0e-3f) * (std::max)(demandBias, 0.0f);
    }
}
