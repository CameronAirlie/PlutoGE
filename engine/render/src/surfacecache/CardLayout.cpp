#include "CardLayout.h"

#include <algorithm>
#include <cmath>

namespace PlutoGE::render
{
    static_assert(PLUTO_SURFACE_CACHE_CARD_MIN % PLUTO_SURFACE_CACHE_TEXEL_BLOCK == 0 &&
                  PLUTO_SURFACE_CACHE_CARD_MAX % PLUTO_SURFACE_CACHE_TEXEL_BLOCK == 0);
    static_assert(PLUTO_SURFACE_CACHE_CARD_PADDING < PLUTO_SURFACE_CACHE_CARD_MIN);

    CardAxes FaceAxes(int face) noexcept
    {
        const int normal = std::clamp(face, 0, PLUTO_SURFACE_CACHE_FACES - 1) / 2;
        return {normal, (normal + 1) % 3, (normal + 2) % 3, face % 2 == 0 ? 1.0f : -1.0f};
    }

    glm::vec3 WorldBoxSize(const glm::vec3 &localMin, const glm::vec3 &localMax, const glm::mat4 &model) noexcept
    {
        const glm::vec3 scale{glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])), glm::length(glm::vec3(model[2]))};
        return glm::max(localMax - localMin, glm::vec3(0.0f)) * scale;
    }

    float CardDistanceScale(float distance, const CardSizing &sizing) noexcept
    {
        const float span = sizing.scaleDownEnd - sizing.scaleDownStart;
        const float t = span > 0.0f ? std::clamp((distance - sizing.scaleDownStart) / span, 0.0f, 1.0f)
                                    : (distance >= sizing.scaleDownEnd ? 1.0f : 0.0f);
        return 1.0f + (sizing.farScale - 1.0f) * t;
    }

    CardSize IdealCardSize(glm::vec2 extent, float distance, const CardSizing &sizing) noexcept
    {
        const float scale = sizing.texelsPerUnit * sizing.qualityScale * CardDistanceScale(distance, sizing);
        float width = std::max(extent.x, 0.0f) * scale, height = std::max(extent.y, 0.0f) * scale;
        if (!(width >= float(sizing.minimumTexels) && height >= float(sizing.minimumTexels)))
            return {};
        const float largest = std::max(width, height);
        if (largest > float(PLUTO_SURFACE_CACHE_CARD_MAX))
        {
            width *= float(PLUTO_SURFACE_CACHE_CARD_MAX) / largest;
            height *= float(PLUTO_SURFACE_CACHE_CARD_MAX) / largest;
        }
        const auto snap = [](float texels)
        {
            auto value = static_cast<std::uint32_t>(std::min(texels, float(PLUTO_SURFACE_CACHE_CARD_MAX)));
            value -= value % PLUTO_SURFACE_CACHE_TEXEL_BLOCK;
            return static_cast<std::uint16_t>(std::clamp<std::uint32_t>(value, PLUTO_SURFACE_CACHE_CARD_MIN, PLUTO_SURFACE_CACHE_CARD_MAX));
        };
        return {snap(width), snap(height)};
    }

    std::array<CardSize, PLUTO_SURFACE_CACHE_FACES> IdealCardSizes(const glm::vec3 &worldSize, float distance,
                                                                  const CardSizing &sizing) noexcept
    {
        static_assert(PLUTO_SURFACE_CACHE_FACES % 2 == 0);
        std::array<CardSize, PLUTO_SURFACE_CACHE_FACES> sizes{};
        // Opposite faces (2n and 2n + 1) span the same axes, so they share a size.
        for (int face = 0; face < PLUTO_SURFACE_CACHE_FACES; face += 2)
        {
            const auto axes = FaceAxes(face);
            sizes[face] = sizes[face + 1] = IdealCardSize({worldSize[axes.u], worldSize[axes.v]}, distance, sizing);
        }
        return sizes;
    }

    bool KeepCard(CardSize current, CardSize ideal, const CardSizing &sizing) noexcept
    {
        if (current.Valid() != ideal.Valid())
            return false;
        if (!current.Valid())
            return true;
        const auto near = [&](std::uint16_t a, std::uint16_t b) { return std::abs(int(a) - int(b)) < int(sizing.refitStep); };
        return near(current.width, ideal.width) && near(current.height, ideal.height);
    }
}
