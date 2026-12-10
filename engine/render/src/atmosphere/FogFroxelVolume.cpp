#include "FogFroxelVolume.h"

namespace PlutoGE::render
{
    void FogFroxelVolume::SetSettings(const FogFroxelSettings &settings) noexcept
    {
        if (settings.tilePixels != m_settings.tilePixels || settings.slices != m_settings.slices ||
            settings.enabled != m_settings.enabled)
            m_history.Invalidate();
        m_settings = settings;
    }

    std::optional<FogFroxelVolume::Frame> FogFroxelVolume::Begin(rhi::IRenderDevice &device, std::uint32_t viewWidth,
                                                                 std::uint32_t viewHeight, const glm::mat4 &view,
                                                                 const FogFroxelHistory::Appearance &appearance,
                                                                 const FogFroxelLighting &lighting, std::uint64_t frame,
                                                                 bool medium, bool probeLight)
    {
        if (!m_settings.enabled || viewWidth == 0 || viewHeight == 0) return std::nullopt;
        if (m_lastFrame && *m_lastFrame == frame) return std::nullopt;
        // A skipped frame leaves last frame's volume stale.
        if (m_lastFrame && *m_lastFrame + 1 != frame) m_history.Invalidate();
        m_lastFrame = frame;

        Frame result;
        result.grid = FogFroxelGrid::For(viewWidth, viewHeight, m_settings);
        const rhi::TextureDescriptor atlas{.width = result.grid.AtlasWidth(), .height = result.grid.AtlasHeight(),
                                           .format = rhi::Format::R16G16B16A16Float,
                                           .usage = rhi::TextureUsage::ColorAttachment,
                                           .debugName = "Fog froxel volume", .sampled = true};
        auto mediumAtlas = atlas;
        mediumAtlas.debugName = "Fog froxel medium";
        m_current = 1u - m_current;
        bool recreated = false;
        for (auto &target : m_atlases)
            recreated |= target.Ensure(device, atlas);
        // The medium atlases are made the first time a view has local media and kept after, so media coming and going
        // (a torch lit and put out) never discards the lighting's history. Their own history is usable only when last
        // frame wrote them.
        bool mediumRecreated = false;
        if (medium)
            for (auto &target : m_mediumAtlases)
                mediumRecreated |= target.Ensure(device, mediumAtlas);
        if (probeLight)
        {
            const auto coarse = result.grid.Coarse();
            m_probeLightAtlas.Ensure(device, {.width = coarse.AtlasWidth(), .height = coarse.AtlasHeight(),
                                              .format = rhi::Format::R16G16B16A16Float,
                                              .usage = rhi::TextureUsage::ColorAttachment,
                                              .debugName = "Fog probe light volume", .sampled = true});
            result.probeLightTarget = m_probeLightAtlas.Get();
            rhi::TextureDescriptor share{.width = coarse.AtlasWidth(), .height = coarse.AtlasHeight(),
                                         .format = rhi::Format::R8G8B8A8Unorm,
                                         .usage = rhi::TextureUsage::ColorAttachment,
                                         .debugName = "Fog haze share cells", .sampled = true};
            m_hazeShareCells.Ensure(device, share);
            share.debugName = "Fog haze share";
            m_hazeShare.Ensure(device, share);
            result.hazeShareCellsTarget = m_hazeShareCells.Get();
            result.hazeShareTarget = m_hazeShare.Get();
        }
        if (recreated) m_history.Invalidate();
        const bool observed = m_history.Observe(result.grid, appearance, lighting);
        const bool historyValid = observed && m_settings.historyWeight > 0.0f;
        const bool mediumHistoryValid = medium && m_mediumWritten && !mediumRecreated && observed &&
                                        m_settings.mediumHistoryWeight > 0.0f;
        m_mediumWritten = medium;

        result.target = m_atlases[m_current].Get();
        result.history = historyValid ? m_atlases[1u - m_current].Get() : rhi::TextureHandle{};
        result.mediumTarget = medium ? m_mediumAtlases[m_current].Get() : rhi::TextureHandle{};
        result.mediumHistory = mediumHistoryValid ? m_mediumAtlases[1u - m_current].Get() : rhi::TextureHandle{};
        result.mediumHistoryWeight = mediumHistoryValid ? std::clamp(m_settings.mediumHistoryWeight, 0.0f, 0.98f) : 0.0f;
        const auto jitter = FogFroxelJitter(frame);
        result.lanes[0] = {static_cast<float>(result.grid.width), static_cast<float>(result.grid.height),
                           static_cast<float>(result.grid.slices),
                           historyValid ? std::clamp(m_settings.historyWeight, 0.0f, 0.98f) : 0.0f};
        // Without history to converge through, light the froxel centres.
        result.lanes[1] = {historyValid ? jitter : glm::vec3(0.5f), 0.0f};
        result.previousView = historyValid || mediumHistoryValid ? m_previousView : view;
        m_previousView = view;
        return result;
    }

    void FogFroxelVolume::Reset() noexcept
    {
        for (auto &target : m_atlases)
            target.Reset();
        for (auto &target : m_mediumAtlases)
            target.Reset();
        m_probeLightAtlas.Reset();
        m_hazeShareCells.Reset();
        m_hazeShare.Reset();
        m_history.Invalidate();
        m_mediumWritten = false;
        m_lastFrame.reset();
    }

    void FogFroxelVolume::DiscardHistory() noexcept
    {
        m_history.Invalidate();
    }
}
