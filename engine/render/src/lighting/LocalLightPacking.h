#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/LightClusterConfig.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <glm/glm.hpp>

namespace PlutoGE::render
{
    // How many of each local light type a frame packs into the surface shaders' light records, in order: points, then
    // spots, then rectangles (LocalLightRecords.slang), PLUTO_MAX_LOCAL_LIGHTS together. A packed light's index is its
    // shader light id; lights beyond the counts are not shaded (DroppedLocalLights counts them).
    struct PackedLocalLightCounts
    {
        std::size_t points = 0, spots = 0, rects = 0;
        [[nodiscard]] std::size_t Total() const noexcept { return points + spots + rects; }
    };

    [[nodiscard]] inline PackedLocalLightCounts PackLocalLightCounts(const BasicLighting &lighting) noexcept
    {
        const auto &shaded = lighting.shadedLocalLights;
        const auto points = std::min({lighting.pointLights.size(), shaded[0], std::size_t(PLUTO_MAX_LOCAL_LIGHTS)});
        const auto spots = std::min({lighting.spotLights.size(), shaded[1], PLUTO_MAX_LOCAL_LIGHTS - points});
        return {points, spots, std::min({lighting.rectLights.size(), shaded[2], PLUTO_MAX_LOCAL_LIGHTS - points - spots})};
    }

    // Local lights a list-ordered frame leaves unshaded past PLUTO_MAX_LOCAL_LIGHTS. Under a LocalLightSelector the
    // lists keep lights that light nothing after the shaded ones; BasicLighting::droppedLocalLights counts its drops.
    [[nodiscard]] inline std::size_t DroppedLocalLights(const BasicLighting &lighting) noexcept
    {
        if (lighting.shadedLocalLights[0] != SIZE_MAX)
            return 0;
        const auto listed = lighting.pointLights.size() + lighting.spotLights.size() + lighting.rectLights.size();
        return listed - PackLocalLightCounts(lighting).Total();
    }

    // The type of a packed local light.
    enum class PackedLocalLightType : std::uint8_t { Point, Spot, Rect };

    // Calls `visit(light, id, type, index)` for every packed local light, in shader id order; `index` is the light's
    // position in its own list (pointLights, spotLights or rectLights).
    template <class Visit>
    void ForEachPackedLocalLight(const BasicLighting &lighting, Visit &&visit)
    {
        const auto counts = PackLocalLightCounts(lighting);
        std::uint32_t id = 0;
        for (std::size_t i = 0; i < counts.points; ++i)
            visit(lighting.pointLights[i], id++, PackedLocalLightType::Point, i);
        for (std::size_t i = 0; i < counts.spots; ++i)
            visit(lighting.spotLights[i].light, id++, PackedLocalLightType::Spot, i);
        for (std::size_t i = 0; i < counts.rects; ++i)
            visit(lighting.rectLights[i].light, id++, PackedLocalLightType::Rect, i);
    }
}

namespace PlutoGE::render
{
    // The frame subset (PLUTO_FRAME_LOCAL_LIGHTS): the packed light ids the frame parameters also carry, for fog, glass
    // fog and particles, which loop over lights without clusters. The brightest at the camera (intensity over squared
    // distance, those whose range holds the camera first), listed by ascending id. `ids[i]` is frame light i.
    struct FrameLocalLights
    {
        std::array<std::uint32_t, PLUTO_FRAME_LOCAL_LIGHTS> ids{};
        std::size_t count = 0;
    };

    [[nodiscard]] FrameLocalLights SelectFrameLocalLights(const BasicLighting &lighting);

    // Calls `visit(light, frameIndex, id, type, index)` for each light of the frame subset, in frame index order.
    template <class Visit>
    void ForEachFrameLocalLight(const BasicLighting &lighting, const FrameLocalLights &frame, Visit &&visit)
    {
        const auto counts = PackLocalLightCounts(lighting);
        for (std::size_t slot = 0; slot < frame.count; ++slot)
        {
            const auto id = frame.ids[slot];
            if (id < counts.points)
                visit(lighting.pointLights[id], std::uint32_t(slot), id, PackedLocalLightType::Point, std::size_t(id));
            else if (id < counts.points + counts.spots)
                visit(lighting.spotLights[id - counts.points].light, std::uint32_t(slot), id, PackedLocalLightType::Spot,
                      std::size_t(id - counts.points));
            else
                visit(lighting.rectLights[id - counts.points - counts.spots].light, std::uint32_t(slot), id,
                      PackedLocalLightType::Rect, std::size_t(id - counts.points - counts.spots));
        }
    }
}

namespace PlutoGE::render
{
    // One local light as surfaces shade it (LocalLightRecords.slang LocalLightRecord); the frame subset's rows of the
    // frame parameters hold the same values.
    struct alignas(16) LocalLightRecord
    {
        glm::vec4 positionRange{0.0f};
        glm::vec4 colorIntensity{0.0f};
        glm::vec4 settings{-1.0f, -1.0f, 0.0f, 0.0f};
        glm::vec4 directionSpot{0.0f};
        glm::vec4 shape{0.0f};
        glm::vec4 profileAxis{0.0f, -1.0f, 0.0f, -1.0f};
        glm::vec4 profileRight{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec4 extra{0.0f};
    };
    static_assert(sizeof(LocalLightRecord) == 128, "Matches LocalLightRecords.slang");
}
