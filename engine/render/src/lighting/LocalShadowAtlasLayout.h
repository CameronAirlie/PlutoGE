#pragma once

#include "PlutoGE/render/LocalShadowConfig.h"

#include <cstdint>
#include <span>
#include <vector>

// Where each shadowed local light's faces go in the local light shadow atlas (LocalShadowConfig.h). Pure planning,
// testable without a device.
namespace PlutoGE::render
{
    struct LocalShadowTile
    {
        // The first cell, in cells; -1 without a tile.
        int cellX = -1, cellY = -1;
        bool full = false;
        [[nodiscard]] bool Valid() const noexcept { return cellX >= 0; }
        // settings.x of the light's record: -1 without a tile.
        [[nodiscard]] float Code() const noexcept
        {
            return Valid() ? float(cellY * PLUTO_LOCAL_SHADOW_GRID_X + cellX + (full ? PLUTO_LOCAL_SHADOW_FULL_TILE : 0)) : -1.0f;
        }
        // Face `face`'s first texel and size, for cells `cellSize` texels across (points lay their faces left to right).
        [[nodiscard]] std::uint32_t FaceSize(std::uint32_t cellSize) const noexcept { return full ? 2 * cellSize : cellSize; }
        [[nodiscard]] std::uint32_t FaceX(std::uint32_t face, std::uint32_t cellSize) const noexcept
        {
            return std::uint32_t(cellX) * cellSize + face * FaceSize(cellSize);
        }
        [[nodiscard]] std::uint32_t FaceY(std::uint32_t cellSize) const noexcept { return std::uint32_t(cellY) * cellSize; }
    };

    struct LocalShadowLayout
    {
        // One per request, in order; invalid for requests left without a shadow map.
        std::vector<LocalShadowTile> tiles;
        std::size_t full = 0, half = 0, dropped = 0;
    };

    // Places the requests (nonzero: a point light's six faces, zero: a spot light's one), most important first. Every
    // light gets full-size faces when they fit; otherwise the least important drop to half size, and when even half-size
    // faces do not fit, the least important go without a shadow map (counted in `dropped`).
    [[nodiscard]] LocalShadowLayout PlanLocalShadowTiles(std::span<const std::uint8_t> pointRequests);
}
