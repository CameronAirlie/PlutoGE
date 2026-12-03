#pragma once
// Per-view quality inputs that subsystems receive from GraphicsQuality (GraphicsQuality.h) without depending on it.

#include <cstdint>

namespace PlutoGE::render
{
    // What a view's quality allows its scene preparation (RenderSceneFrontend::PrepareVisibleRenderCommands), which
    // runs before the renderer sees the view's commands.
    struct ViewDetail
    {
        // Multiplies each mesh's projected size when its level of detail is chosen: below 1, coarser LODs from nearer.
        float lodScale = 1.0f;
        // Multiplies each draw's authored draw distance (RenderCommand::maxDrawDistance).
        float drawDistanceScale = 1.0f;
        bool operator==(const ViewDetail &) const = default;
    };

    // How the renderer samples material textures (BasicRenderer::SetMaterialSampling).
    struct MaterialSampling
    {
        // The finest mip level sampled: 1 skips the full-resolution level, 2 the next too.
        float minLod = 0.0f;
        float maxAnisotropy = 16.0f;
        bool operator==(const MaterialSampling &) const = default;
    };

    // Whether the particle in pool slot `slot` is drawn at particle density `density` (0-1]: a fixed share of slots
    // chosen by a hash, so the same particles stay drawn from frame to frame and none flickers.
    [[nodiscard]] constexpr bool KeepsParticle(std::uint32_t slot, float density) noexcept
    {
        if (!(density < 1.0f)) return true;
        std::uint32_t hash = slot * 0x9E3779B1u;
        hash ^= hash >> 16;
        hash *= 0x85EBCA6Bu;
        hash ^= hash >> 13;
        return static_cast<float>(hash >> 8) * (1.0f / 16777216.0f) < density;
    }
}
