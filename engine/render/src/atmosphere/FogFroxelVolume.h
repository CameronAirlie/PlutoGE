#pragma once

#include "PlutoGE/render/FogFroxels.h"
#include "../screenspace/ScreenSpacePass.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <optional>

namespace PlutoGE::render
{
    // The froxel lighting volume's targets and frame-to-frame state (FogFroxels.h, FogFroxels.slang). Two pairs of
    // atlases alternate: one pair is written this frame while the other, last frame's, is reprojected into it. Each
    // pair is the height fog's lighting and the local medium (fog volumes and light glow). The renderer records the
    // injection draw itself, since it binds the fog's lighting resources.
    class FogFroxelVolume
    {
    public:
        struct Frame
        {
            // The atlases to render this frame's volume into, and last frame's (null when they cannot be reused). The
            // medium's are null without local media.
            rhi::TextureHandle target, history;
            rhi::TextureHandle mediumTarget, mediumHistory;
            FogFroxelGrid grid;
            // Post-process lanes 6 and 7 (FogFroxels.slang) and the matrix for worldToLocal.
            std::array<glm::vec4, 2> lanes{};
            glm::mat4 previousView{1.0f};
            // The local medium's history weight (FogMedia.slang fogMediaFroxels.x); 0 without usable history.
            float mediumHistoryWeight = 0.0f;
            // The DDGI probes' light at half the grid's resolution (grid.Coarse()), which the injection reads in place
            // of a probe lookup per froxel; null when the fog is not lit by probes this frame.
            rhi::TextureHandle probeLightTarget;
            // With it, the horizon haze's sky share on the same grid: per cell (written with the probes' light) and
            // averaged from the camera (FogFroxels.slang averageFogHazeShare).
            rhi::TextureHandle hazeShareCellsTarget, hazeShareTarget;
        };

        void SetSettings(const FogFroxelSettings &settings) noexcept;
        [[nodiscard]] const FogFroxelSettings &GetSettings() const noexcept { return m_settings; }

        // Plans this frame's volume for a view of the given size seen through `view`; nullopt when disabled, or when a
        // volume was already planned this frame (a second fog or camera in one frame marches without froxels rather
        // than disturbing the first's history). `medium`: the view has local media, so the medium atlases are written
        // (otherwise mediumTarget is null and the injection writes the lighting alone). `probeLight`: the fog is lit by
        // DDGI probes, so the probe light volume is written (probeLightTarget).
        [[nodiscard]] std::optional<Frame> Begin(rhi::IRenderDevice &device, std::uint32_t viewWidth,
                                                 std::uint32_t viewHeight, const glm::mat4 &view,
                                                 const FogFroxelHistory::Appearance &appearance,
                                                 const FogFroxelLighting &lighting, std::uint64_t frame, bool medium,
                                                 bool probeLight = false);
        void Reset() noexcept;
        // The next Begin starts without history (too many media moved to start over locally, FogMediaMotion).
        void DiscardHistory() noexcept;

    private:
        FogFroxelSettings m_settings;
        FogFroxelHistory m_history;
        std::array<ScreenSpaceTarget, 2> m_atlases;
        std::array<ScreenSpaceTarget, 2> m_mediumAtlases;
        // Rewritten whole each frame, so a single target without history.
        ScreenSpaceTarget m_probeLightAtlas;
        ScreenSpaceTarget m_hazeShareCells, m_hazeShare;
        std::uint32_t m_current = 0;
        // Whether the last planned volume wrote the medium atlases.
        bool m_mediumWritten = false;
        glm::mat4 m_previousView{1.0f};
        std::optional<std::uint64_t> m_lastFrame;
    };
}
