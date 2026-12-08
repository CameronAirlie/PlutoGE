#include "SurfaceCacheRelight.h"

#include <algorithm>

namespace PlutoGE::render
{
    void SurfaceCacheRelightSchedule::Reset() noexcept
    {
        m_cursor = 0;
        m_catchUp = 0;
        m_stats = {};
    }

    void SurfaceCacheRelightSchedule::Plan(std::span<const Card> resident, std::span<const SurfaceCacheCardRef> captured,
                                           bool lightingChanged, std::vector<std::uint32_t> &lit)
    {
        lit.clear();
        m_stats = {};
        if (resident.empty())
        {
            m_cursor = 0;
            m_catchUp = 0;
            return;
        }
        if (lightingChanged)
            m_catchUp = resident.size();

        // Captured cards first, whatever the budget.
        m_captured.clear();
        m_captured.insert(captured.begin(), captured.end());
        std::size_t texels = 0;
        if (!m_captured.empty())
            for (std::uint32_t index = 0; index < resident.size(); ++index)
                if (m_captured.contains(resident[index].ref))
                {
                    lit.push_back(index);
                    texels += resident[index].texels;
                }
        m_stats.captured = lit.size();

        // Then the sweep: its share of the budget is a full sweep spread over sweepFrames, or the whole budget while a
        // lighting change is caught up.
        std::size_t total = 0;
        for (const auto &card : resident)
            total += card.texels;
        const std::size_t frames = std::max<std::size_t>(m_settings.sweepFrames, 1);
        const std::size_t share = m_catchUp > 0 ? m_settings.texelsPerFrame
                                                : std::min<std::size_t>(m_settings.texelsPerFrame, (total + frames - 1) / frames);
        std::size_t budget = share > texels ? share - texels : 0;
        if (m_cursor >= resident.size())
            m_cursor = 0;
        for (std::size_t visited = 0; visited < resident.size() && budget > 0; ++visited)
        {
            const auto index = static_cast<std::uint32_t>(m_cursor);
            m_cursor = (m_cursor + 1) % resident.size();
            // Each card visited counts towards the catch-up, captured ones included: they are lit this frame.
            if (m_catchUp > 0)
                --m_catchUp;
            if (m_captured.contains(resident[index].ref))
                continue;
            lit.push_back(index);
            ++m_stats.swept;
            const auto cost = resident[index].texels;
            texels += cost;
            budget = budget > cost ? budget - cost : 0;
        }
        m_stats.texels = texels;
        m_stats.catchUp = m_catchUp;
    }
}
