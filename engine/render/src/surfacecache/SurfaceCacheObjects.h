#pragma once

#include "PlutoGE/render/BasicRenderer.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    // One object the surface cache can hold cards for: a traceable draw, or one instance of an instanced draw.
    struct SurfaceCacheObject
    {
        // Identity across frames: the geometry, its range and its transform. Draws carry no entity identity, so an object
        // that moves becomes another object (moving draws are left out; see CollectSurfaceCacheObjects).
        std::uint64_t key = 0;
        // Changes when what a capture sees changes: the mesh revision and the surface (RayTracedSurface's record).
        std::uint64_t revision = 0;
        std::size_t draw = 0;        // index into the draws given
        std::uint32_t instance = 0;  // into BasicDraw::instanceModels, 0 without
        glm::mat4 model{1.0f};
        // The local box cards cover, never flat: thin axes are widened a little so the capture's depth is defined.
        glm::vec3 boxMin{0.0f}, boxSize{0.0f};
        float distance = 0.0f;       // from the camera to the object's bounds
    };

    struct SurfaceCacheSelection
    {
        glm::vec3 camera{0.0f};
        // Objects whose box's half diagonal is under this (world units) get no cards.
        float minimumRadius = 0.2f;
        // Objects farther than this from the camera get no cards; 0 keeps every distance.
        float range = 0.0f;
    };

    // The local box a draw's cards cover: its local bounds (BasicDraw::localBoundsMin/Max) where known, else the cube
    // around its local bounding sphere, widened where flat. None without either.
    [[nodiscard]] std::optional<std::pair<glm::vec3, glm::vec3>> SurfaceCacheBox(const BasicDraw &draw) noexcept;

    // Where a card's texels lie: maps (u, v, depth) of `object`'s card for `face` to world space, as
    // SurfaceCacheCapture.slang lays the card out. u and v run 0-1 across the card's usable texels, u along the face's u
    // axis and v along its v axis (v = 1 is the card's first row, as the capture viewport is flipped); depth is the
    // capture's, 0 at the face and 1 at the far side of the box.
    [[nodiscard]] glm::mat4 SurfaceCacheCardToWorld(const SurfaceCacheObject &object, int face) noexcept;

    // The objects of `draws` the surface cache holds, nearest first: static traceable geometry (RayTracingScene::
    // Traceable) that did not move this frame (previousModel), large enough and in range. Replaces `objects`.
    void CollectSurfaceCacheObjects(std::span<const BasicDraw> draws, const SurfaceCacheSelection &selection,
                                    std::vector<SurfaceCacheObject> &objects);
}
