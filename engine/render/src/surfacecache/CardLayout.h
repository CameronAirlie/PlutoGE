#pragma once

#include "PlutoGE/render/SurfaceCacheConfig.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace PlutoGE::render
{
    // How finely cards sample surfaces (docs/dev/surface-cache-plan.md, "Cards"). Defaults follow Flax's Global
    // Surface Atlas: 10 texels per unit, scaled down to a fifth between 20 and 50 units from the camera.
    struct CardSizing
    {
        float texelsPerUnit = 10.0f;
        float scaleDownStart = 20.0f;
        float scaleDownEnd = 50.0f;
        float farScale = 0.2f;
        // Quality multiplier on texels per unit (GraphicsQualitySettings).
        float qualityScale = 1.0f;
        // Faces narrower than this many texels get no card: too small to matter, and a card that thin aliases.
        std::uint32_t minimumTexels = 4;
        // A resident card is reallocated only when its ideal size moves by at least this many texels, so cards do not
        // churn as the camera moves.
        std::uint32_t refitStep = 32;
        bool operator==(const CardSizing &) const = default;
    };

    // A card's size in atlas texels, padding included (PLUTO_SURFACE_CACHE_CARD_PADDING of it is left unwritten);
    // zero for a face without a card.
    struct CardSize
    {
        std::uint16_t width = 0, height = 0;
        [[nodiscard]] bool Valid() const noexcept { return width != 0 && height != 0; }
        bool operator==(const CardSize &) const = default;
    };

    // The axes a face's card spans (u, v) and looks along.
    struct CardAxes
    {
        int normal = 0, u = 1, v = 2;
        float sign = 1.0f; // the face looks at surfaces facing +normal (1) or -normal (-1)
    };
    [[nodiscard]] CardAxes FaceAxes(int face) noexcept;

    // The world size of an object's local box: its local extents times the model's scale along each local axis.
    [[nodiscard]] glm::vec3 WorldBoxSize(const glm::vec3 &localMin, const glm::vec3 &localMax, const glm::mat4 &model) noexcept;

    // Texels-per-unit multiplier at `distance` from the camera to the object's bounds.
    [[nodiscard]] float CardDistanceScale(float distance, const CardSizing &sizing) noexcept;

    // The ideal card for a face `extent` world units wide (u, v) at `distance`: proportional to the extent, with the
    // larger side at most PLUTO_SURFACE_CACHE_CARD_MAX (keeping the aspect), each side at least
    // PLUTO_SURFACE_CACHE_CARD_MIN, snapped down to PLUTO_SURFACE_CACHE_TEXEL_BLOCK. None when a side falls below
    // `minimumTexels` before clamping.
    [[nodiscard]] CardSize IdealCardSize(glm::vec2 extent, float distance, const CardSizing &sizing) noexcept;

    // Every face's ideal card for a box of `worldSize`.
    [[nodiscard]] std::array<CardSize, PLUTO_SURFACE_CACHE_FACES> IdealCardSizes(const glm::vec3 &worldSize, float distance,
                                                                                 const CardSizing &sizing) noexcept;

    // Whether a resident card of `current` size still serves a face whose ideal is `ideal`.
    [[nodiscard]] bool KeepCard(CardSize current, CardSize ideal, const CardSizing &sizing) noexcept;
}
