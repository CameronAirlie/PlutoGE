#include "LocalShadowAtlasLayout.h"

#include <array>

namespace PlutoGE::render
{
    namespace
    {
        constexpr int GridX = PLUTO_LOCAL_SHADOW_GRID_X, GridY = PLUTO_LOCAL_SHADOW_GRID_Y;

        struct Occupancy
        {
            std::array<bool, GridX * GridY> used{};

            bool Free(int x, int y, int width, int height) const
            {
                if (x + width > GridX || y + height > GridY)
                    return false;
                for (int row = y; row < y + height; ++row)
                    for (int column = x; column < x + width; ++column)
                        if (used[std::size_t(row * GridX + column)])
                            return false;
                return true;
            }

            void Take(int x, int y, int width, int height)
            {
                for (int row = y; row < y + height; ++row)
                    for (int column = x; column < x + width; ++column)
                        used[std::size_t(row * GridX + column)] = true;
            }

            // First fit in reading order, at multiples of the item's own size so items of one size pack without gaps.
            bool Place(int width, int height, int stepX, int stepY, LocalShadowTile &tile)
            {
                for (int y = 0; y + height <= GridY; y += stepY)
                    for (int x = 0; x + width <= GridX; x += stepX)
                        if (Free(x, y, width, height))
                        {
                            Take(x, y, width, height);
                            tile.cellX = x;
                            tile.cellY = y;
                            return true;
                        }
                return false;
            }
        };

        // Packs the first `count` requests, the first `fullCount` of them at full size. Larger items go first.
        bool Pack(std::span<const std::uint8_t> points, std::size_t count, std::size_t fullCount, std::vector<LocalShadowTile> &tiles)
        {
            Occupancy grid;
            tiles.assign(points.size(), {});
            const auto placeAll = [&](bool full, bool point)
            {
                for (std::size_t index = 0; index < count; ++index)
                {
                    if ((index < fullCount) != full || (points[index] != 0) != point)
                        continue;
                    auto &tile = tiles[index];
                    tile.full = full;
                    const int face = full ? 2 : 1;
                    const int width = point ? 6 * face : face;
                    if (!grid.Place(width, face, width, face, tile))
                        return false;
                }
                return true;
            };
            return placeAll(true, true) && placeAll(true, false) && placeAll(false, true) && placeAll(false, false);
        }
    }

    LocalShadowLayout PlanLocalShadowTiles(std::span<const std::uint8_t> pointRequests)
    {
        LocalShadowLayout layout;
        std::size_t count = pointRequests.size();
        // Caps keep the face slots (PLUTO_LOCAL_SHADOW_FACES) enough: requests past them go without.
        std::size_t points = 0, spots = 0;
        for (std::size_t index = 0; index < pointRequests.size(); ++index)
        {
            const bool fits = pointRequests[index] ? points < PLUTO_LOCAL_SHADOW_POINTS : spots < PLUTO_LOCAL_SHADOW_SPOTS;
            if (!fits)
            {
                count = index;
                break;
            }
            (pointRequests[index] ? points : spots) += 1;
        }
        // Drop the least important until half-size faces fit; then make as many full-size as fit. Fitting only gets
        // harder with more full-size faces, so a binary search finds that count.
        for (; count > 0; --count)
        {
            if (!Pack(pointRequests, count, 0, layout.tiles))
                continue;
            std::size_t fits = 0, fails = count + 1;
            while (fails - fits > 1)
            {
                const std::size_t middle = (fits + fails) / 2;
                (Pack(pointRequests, count, middle, layout.tiles) ? fits : fails) = middle;
            }
            const bool packed = Pack(pointRequests, count, fits, layout.tiles);
            (void)packed;
            layout.full = fits;
            layout.half = count - fits;
            layout.dropped = pointRequests.size() - count;
            return layout;
        }
        layout.tiles.assign(pointRequests.size(), {});
        layout.dropped = pointRequests.size();
        return layout;
    }
}
