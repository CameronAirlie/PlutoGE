#pragma once

#include "PlutoGE/render/FogFroxels.h"
#include "../screenspace/ScreenSpacePass.h"

#include <optional>

namespace PlutoGE::render
{
    // The fog's integrated scattering volume (FogScattering.slang, docs/dev/fog-froxels.md): the froxel lighting volume
    // summed front to back along each froxel column, so a transparent surface reads the fog between the camera and
    // itself with one lookup instead of marching it per pixel. Built only on frames that draw transparent surfaces,
    // from the froxel volume the fog pass has just lit. The renderer records the integration draw itself, since the
    // pass shares the fog's bindings; this owns the atlas and describes it to readers.
    class FogScatteringVolume
    {
    public:
        struct Frame
        {
            // The atlas to integrate this frame's volume into (FogFroxelGrid::AtlasWidth x AtlasHeight).
            rhi::TextureHandle target;
            // What readers need to address it (fogScatteringLanes).
            FogScatteringLayout layout;
        };

        // Plans this frame's volume on `grid`, its slices spread over `range` (the fog's Volumetric Distance).
        // nullopt for an empty grid or range.
        [[nodiscard]] std::optional<Frame> Begin(rhi::IRenderDevice &device, const FogFroxelGrid &grid, float range);
        void Reset() noexcept;

    private:
        ScreenSpaceTarget m_atlas;
    };
}
