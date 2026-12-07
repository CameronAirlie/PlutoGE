// TerrainWorldComponent::ReadWorldHeights: the ground anywhere in the world from the tiles' files, without loading tiles.
#include "PlutoGE/scene/components/TerrainWorldComponent.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/TerrainHeightData.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace PlutoGE::scene
{
    namespace
    {
        bool ReadFileBytes(const std::string &reference, std::string &bytes)
        {
            auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(reference);
            if (path.empty())
                path = reference;
            if (content::IsMounted(path))
                return content::ReadFile(path, bytes);
            std::ifstream input(path, std::ios::binary);
            if (!input)
                return false;
            bytes.assign(std::istreambuf_iterator<char>(input), {});
            return true;
        }
    }

    std::optional<float> TerrainWorldComponent::WorldHeights::Sample(glm::vec2 world) const
    {
        if (width < 2 || depth < 2)
            return std::nullopt;
        const glm::vec2 f = (world - origin) / cellSize;
        if (f.x < 0.0f || f.y < 0.0f || f.x > static_cast<float>(width - 1) || f.y > static_cast<float>(depth - 1))
            return std::nullopt;
        const int x = std::min(static_cast<int>(f.x), width - 2), z = std::min(static_cast<int>(f.y), depth - 2);
        const float tx = f.x - static_cast<float>(x), tz = f.y - static_cast<float>(z);
        const auto at = [&](int ix, int iz) { return heights[static_cast<std::size_t>(iz) * width + ix]; };
        const float a = at(x, z), b = at(x + 1, z), c = at(x, z + 1), d = at(x + 1, z + 1);
        if (std::isnan(a) || std::isnan(b) || std::isnan(c) || std::isnan(d))
            return std::nullopt;
        return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
    }

    std::optional<TerrainWorldComponent::WorldHeights> TerrainWorldComponent::ReadWorldHeights(glm::vec2 worldMin, glm::vec2 worldMax,
                                                                                                std::string *error) const
    {
        const auto fail = [&](std::string message) -> std::optional<WorldHeights> {
            if (error)
                *error = std::move(message);
            return std::nullopt;
        };
        const auto *owner = GetOwner();
        if (!owner || !m_grid.Valid())
            return fail("The terrain world has no valid grid.");
        // Tiles are axis-aligned and unscaled relative to the world entity (docs/TERRAIN_WORLDS.md).
        const glm::mat4 transform = owner->GetWorldTransform();
        const glm::vec2 offset(transform[3].x, transform[3].z);
        const float cell = m_grid.cellSize;
        const int perTile = m_grid.tileSamples - 1;
        const int worldX = m_grid.WorldSamplesX(), worldZ = m_grid.WorldSamplesZ();
        const glm::vec2 low = glm::max(glm::floor((glm::min(worldMin, worldMax) - offset) / cell), glm::vec2(0.0f));
        const glm::vec2 high = glm::min(glm::ceil((glm::max(worldMin, worldMax) - offset) / cell),
                                        glm::vec2(static_cast<float>(worldX - 1), static_cast<float>(worldZ - 1)));
        if (high.x <= low.x || high.y <= low.y)
            return fail("The rectangle is outside the terrain world.");

        WorldHeights result;
        const int x0 = static_cast<int>(low.x), z0 = static_cast<int>(low.y);
        result.width = static_cast<int>(high.x) - x0 + 1;
        result.depth = static_cast<int>(high.y) - z0 + 1;
        result.cellSize = cell;
        result.origin = offset + glm::vec2(static_cast<float>(x0), static_cast<float>(z0)) * cell;
        result.heights.assign(static_cast<std::size_t>(result.width) * result.depth, std::numeric_limits<float>::quiet_NaN());

        // Each sample belongs to one tile (shared edges to the tile before them), so tiles write disjoint samples.
        const auto owning = [&](int sample, int tiles) { return std::min(sample / perTile, tiles - 1); };
        std::vector<TerrainTileCoord> tiles;
        for (int tz = owning(z0, m_grid.tilesZ); tz <= owning(z0 + result.depth - 1, m_grid.tilesZ); ++tz)
            for (int tx = owning(x0, m_grid.tilesX); tx <= owning(x0 + result.width - 1, m_grid.tilesX); ++tx)
                tiles.push_back({tx, tz});
        const float lift = transform[3].y;
        procedural::ParallelFor(static_cast<int>(tiles.size()), [&](int index) {
            const auto tile = tiles[static_cast<std::size_t>(index)];
            std::string bytes;
            if (!ReadFileBytes(TerrainTileFile(m_tileFiles, tile), bytes))
                return;
            const auto data = TerrainHeightFile::Decode(std::span(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size()));
            if (!data || data->field.width != m_grid.tileSamples || data->field.depth != m_grid.tileSamples)
                return;
            for (int z = 0; z < result.depth; ++z)
            {
                const int gz = z0 + z;
                if (owning(gz, m_grid.tilesZ) != tile.z)
                    continue;
                for (int x = 0; x < result.width; ++x)
                {
                    const int gx = x0 + x;
                    if (owning(gx, m_grid.tilesX) != tile.x)
                        continue;
                    result.heights[static_cast<std::size_t>(z) * result.width + x] =
                        data->field.At(gx - tile.x * perTile, gz - tile.z * perTile) + lift;
                }
            }
        });
        return result;
    }
}
