#include "PlutoGE/render/TerrainLayers.h"

#include "PlutoGE/render/Texture.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace PlutoGE::render
{
    namespace
    {
        using Rgba = std::array<std::uint8_t, 4>;

        // Bilinear, wrapping (the maps tile), from an RGBA8 image to a size x size layer.
        void Resample(std::span<const std::byte> source, std::uint32_t width, std::uint32_t height, std::uint32_t size,
                      std::byte *destination)
        {
            const auto texel = [&](std::uint32_t x, std::uint32_t y, std::uint32_t channel) {
                return static_cast<float>(std::to_integer<std::uint8_t>(source[(std::size_t(y % height) * width + x % width) * 4 + channel]));
            };
            for (std::uint32_t y = 0; y < size; ++y)
                for (std::uint32_t x = 0; x < size; ++x)
                {
                    const float u = (x + 0.5f) * width / size - 0.5f;
                    const float v = (y + 0.5f) * height / size - 0.5f;
                    const float fu = std::floor(u), fv = std::floor(v);
                    const float tu = u - fu, tv = v - fv;
                    const auto x0 = static_cast<std::uint32_t>(static_cast<std::int64_t>(fu) + width) % width;
                    const auto y0 = static_cast<std::uint32_t>(static_cast<std::int64_t>(fv) + height) % height;
                    for (std::uint32_t c = 0; c < 4; ++c)
                    {
                        const float top = texel(x0, y0, c) * (1 - tu) + texel(x0 + 1, y0, c) * tu;
                        const float bottom = texel(x0, y0 + 1, c) * (1 - tu) + texel(x0 + 1, y0 + 1, c) * tu;
                        destination[(std::size_t(y) * size + x) * 4 + c] =
                            static_cast<std::byte>(std::clamp(top * (1 - tv) + bottom * tv + 0.5f, 0.0f, 255.0f));
                    }
                }
        }

        void Fill(std::byte *destination, std::uint32_t size, Rgba value)
        {
            for (std::size_t i = 0; i < std::size_t(size) * size; ++i)
                for (std::size_t c = 0; c < 4; ++c)
                    destination[i * 4 + c] = static_cast<std::byte>(value[c]);
        }

        // Writes `texture` into the layer at `destination`, or `fallback` when it has no pixels.
        void WriteLayer(const Texture *texture, const TerrainTexturePixels &pixels, std::uint32_t size, Rgba fallback,
                        std::byte *destination)
        {
            if (texture && texture->GetWidth() > 0 && texture->GetHeight() > 0)
            {
                const auto source = pixels(*texture);
                const auto width = static_cast<std::uint32_t>(texture->GetWidth());
                const auto height = static_cast<std::uint32_t>(texture->GetHeight());
                if (source.size() == std::size_t(width) * height * 4)
                {
                    if (width == size && height == size)
                        std::copy(source.begin(), source.end(), destination);
                    else
                        Resample(source, width, height, size, destination);
                    return;
                }
            }
            Fill(destination, size, fallback);
        }
    }

    std::uint32_t TerrainLayerArraySize(const TerrainLayerSet &set, std::uint32_t maxSize)
    {
        std::uint32_t largest = 4;
        for (const auto &layer : set.layers)
            for (const auto *texture : {layer.albedoMap, layer.normalMap, layer.roughnessMap, layer.heightMap})
                if (texture)
                    largest = std::max({largest, static_cast<std::uint32_t>(std::max(texture->GetWidth(), texture->GetHeight()))});
        return std::min(std::bit_ceil(largest), std::max(4u, std::bit_floor(maxSize)));
    }

    TerrainLayerArrayPixels BuildTerrainLayerArrays(const TerrainLayerSet &set, const TerrainTexturePixels &pixels,
                                                    std::uint32_t maxSize)
    {
        TerrainLayerArrayPixels result;
        result.layers = static_cast<std::uint32_t>(std::min(set.layers.size(), kMaxTerrainLayers));
        if (result.layers == 0)
            return result;
        result.size = TerrainLayerArraySize(set, maxSize);
        const std::size_t layerBytes = std::size_t(result.size) * result.size * 4;
        result.albedo.resize(layerBytes * result.layers);
        result.normal.resize(layerBytes * result.layers);
        std::vector<std::byte> scratch(layerBytes);
        // Copies the red channel of `scratch` into channel 3 (alpha) of `destination`.
        const auto packIntoAlpha = [&](std::byte *destination) {
            for (std::size_t texel = 0; texel < std::size_t(result.size) * result.size; ++texel)
                destination[texel * 4 + 3] = scratch[texel * 4];
        };
        for (std::uint32_t index = 0; index < result.layers; ++index)
        {
            const auto &layer = set.layers[index];
            const std::size_t offset = layerBytes * index;
            WriteLayer(layer.albedoMap, pixels, result.size, {255, 255, 255, 255}, result.albedo.data() + offset);
            WriteLayer(layer.heightMap, pixels, result.size, {128, 128, 128, 255}, scratch.data());
            packIntoAlpha(result.albedo.data() + offset);
            WriteLayer(layer.normalMap, pixels, result.size, {128, 128, 255, 255}, result.normal.data() + offset);
            WriteLayer(layer.roughnessMap, pixels, result.size, {255, 255, 255, 255}, scratch.data());
            packIntoAlpha(result.normal.data() + offset);
        }
        return result;
    }

    // Mirrors applyTerrainGroundCover (TerrainLayers.slang) with its patches filtered away, as the shader does far off.
    float TerrainGroundCoverOpacity(const TerrainGroundCover &cover, float elevationSine)
    {
        const float s = std::clamp(elevationSine, 0.0f, 1.0f);
        const float depth = std::max(cover.sideDepth, 0.0f) * std::sqrt(1.0f - s * s) / std::max(s, kTerrainGroundCoverMinSine) +
                            std::max(cover.topDepth, 0.0f);
        return 1.0f - std::exp(-depth);
    }

    float TerrainGroundCoverShare(const TerrainGroundCover &cover, std::span<const float> layerWeights, float normalY, float height,
                                  float elevationDegrees)
    {
        float mask = 1.0f;
        if (cover.terrainLayer >= 0)
        {
            const auto layer = static_cast<std::size_t>(cover.terrainLayer);
            const float weight = layer < layerWeights.size() ? layerWeights[layer] : 0.0f;
            mask = std::clamp((weight - cover.weightThreshold) / std::max(1.0f - cover.weightThreshold, 1.0e-4f), 0.0f, 1.0f);
        }
        float away = 0.0f;
        for (std::size_t layer = 0; layer < layerWeights.size() && layer < 32; ++layer)
            if ((cover.excludedLayers >> layer) & 1u)
                away += layerWeights[layer];
        mask *= std::clamp(1.0f - away, 0.0f, 1.0f);
        const float cosMax = std::cos(glm::radians(cover.maxSlopeDegrees));
        const float cosFade = std::cos(glm::radians(std::max(cover.maxSlopeDegrees - 10.0f, 0.0f)));
        mask *= std::clamp((normalY - cosMax) / std::max(cosFade - cosMax, 1.0e-4f), 0.0f, 1.0f);
        const float fade = std::max(cover.altitudeFade, 1.0e-3f);
        mask *= std::clamp((height - cover.minAltitude) / fade + 1.0f, 0.0f, 1.0f) *
                std::clamp((cover.maxAltitude - height) / fade + 1.0f, 0.0f, 1.0f);
        // Bare patches leave about their share of the ground uncovered.
        mask *= 1.0f - std::clamp(cover.clustering, 0.0f, 1.0f);
        return mask * TerrainGroundCoverOpacity(cover, std::sin(glm::radians(std::clamp(elevationDegrees, 0.0f, 90.0f))));
    }

    glm::vec3 ApplyTerrainGroundCover(glm::vec3 ground, std::span<const TerrainGroundCover> covers, std::span<const float> layerWeights,
                                      float normalY, float height, float elevationDegrees)
    {
        for (const auto &cover : covers.first(std::min<std::size_t>(covers.size(), kMaxTerrainGroundCover)))
        {
            const float share = TerrainGroundCoverShare(cover, layerWeights, normalY, height, elevationDegrees);
            if (share <= 0.0f)
                continue;
            // The blades' average colour: dry patches by their share, the roots toward the ground beneath.
            const glm::vec3 blades = glm::mix(cover.color, cover.dryColor, std::clamp(cover.dryAmount, 0.0f, 1.0f));
            ground = glm::mix(ground, glm::mix(blades, ground, cover.groundTint * 0.25f), share);
        }
        return ground;
    }
}
