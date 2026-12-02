#include "FogScatteringVolume.h"

namespace PlutoGE::render
{
    std::optional<FogScatteringVolume::Frame> FogScatteringVolume::Begin(rhi::IRenderDevice &device,
                                                                         const FogFroxelGrid &grid, float range)
    {
        const FogScatteringLayout layout{grid, range};
        if (!layout.Present()) return std::nullopt;
        // Light in rgb, optical depth in alpha: half floats keep both (depths beyond ~10 are already opaque).
        (void)m_atlas.Ensure(device, {.width = grid.AtlasWidth(), .height = grid.AtlasHeight(),
                                      .format = rhi::Format::R16G16B16A16Float,
                                      .usage = rhi::TextureUsage::ColorAttachment,
                                      .debugName = "Fog scattering volume", .sampled = true});
        return Frame{m_atlas.Get(), layout};
    }

    void FogScatteringVolume::Reset() noexcept
    {
        m_atlas.Reset();
    }
}
