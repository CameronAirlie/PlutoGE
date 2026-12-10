#pragma once

// Pipelines a draw binds while its own specialised variant compiles, so switching a light, a sky or a fog on or off
// never stops the frame for a driver compile (docs/dev/rendering-performance.md "Surface specialisation").
//
// Surface and translucency features (SurfaceFeatures.h, TranslucencyFeatures.h) only compile out paths the frame's data
// would skip, so a pipeline with more features draws the same image, a little slower. The deferred and shadow-mask
// constants (kSurfaceDeferredLocalLights, kSurfaceShadowMask...) move work to other passes; a pipeline without one
// does that work itself and leaves its pixels unmarked, which those passes skip. So a compiled pipeline of the same
// pipeline state whose features include the wanted ones and whose optimisations are a subset of the wanted ones can
// stand in for it. When the frame's features change, every draw's variant changes at once: without stand-ins the frame
// waited for all of them, seconds on a cold driver cache.
//
// Not thread-safe: one per pipeline cache, used where that cache is (pipeline selection is single-threaded).

#include "PlutoGE/render/rhi/RenderDevice.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <optional>
#include <unordered_map>
#include <vector>

namespace PlutoGE::render
{
    // Stand-ins are on by default; PLUTO_PIPELINE_STAND_INS=0 waits for every variant's own compile, as before, for
    // comparisons.
    [[nodiscard]] inline bool PipelineStandInsEnabled()
    {
        static const bool enabled = []
        {
            const char *setting = std::getenv("PLUTO_PIPELINE_STAND_INS");
            return !(setting && std::string_view(setting) == "0");
        }();
        return enabled;
    }

    // What a pipeline was specialised to, as stand-in selection compares it.
    struct PipelineVariantTraits
    {
        // Pipeline state that must match exactly: layout, culling, vertex input, shader set...
        std::uint64_t state = 0;
        // The shader graph structure a fragment was specialised to (0 for none): must match too.
        std::uint64_t structure = 0;
        // Feature bits (surface and translucency): a stand-in has at least the wanted ones.
        std::uint64_t features = 0;
        // Optimisation constants: a stand-in has at most the wanted ones.
        std::uint32_t optimisations = 0;

        // Whether a pipeline with these traits draws what one with `wanted` would.
        [[nodiscard]] bool CanStandInFor(const PipelineVariantTraits &wanted) const noexcept
        {
            return state == wanted.state && structure == wanted.structure && (features & wanted.features) == wanted.features &&
                   (optimisations & ~wanted.optimisations) == 0;
        }
        // Extra work over `wanted`: fewer is faster.
        [[nodiscard]] int Cost(const PipelineVariantTraits &wanted) const noexcept
        {
            return std::popcount(features & ~wanted.features) + std::popcount(wanted.optimisations & ~optimisations);
        }
    };

    // Tracks which of a cache's pipelines are still compiling, and which compiled pipeline stands in for each.
    template <typename Key, typename KeyHash = std::hash<Key>>
    class PipelineStandIns
    {
    public:
        // A pipeline just created: it may compile in the background.
        void Created(rhi::PipelineHandle pipeline) { m_pending.push_back(pipeline); }

        // Whether binding `pipeline` now would not wait for its compile.
        [[nodiscard]] bool Ready(const rhi::IRenderDevice &device, rhi::PipelineHandle pipeline)
        {
            if (m_pending.empty()) return true;
            const auto found = std::find(m_pending.begin(), m_pending.end(), pipeline);
            if (found == m_pending.end()) return true;
            if (!device.IsPipelineReady(pipeline)) return false;
            m_pending.erase(found);
            return true;
        }

        // The pipeline to bind for `key`, whose own pipeline is `wanted`: itself once compiled, otherwise the cheapest
        // compiled pipeline of `pipelines` whose traits can stand in for it, otherwise itself (binding then waits).
        // `traits(key)` gives a key's PipelineVariantTraits.
        template <typename Map, typename Traits>
        [[nodiscard]] rhi::PipelineHandle Select(const rhi::IRenderDevice &device, const Map &pipelines, const Key &key,
                                                 rhi::PipelineHandle wanted, Traits &&traits)
        {
            if (Ready(device, wanted))
            {
                if (!m_standIns.empty()) m_standIns.erase(key);
                return wanted;
            }
            if (const auto found = m_standIns.find(key); found != m_standIns.end())
                return found->second;
            const PipelineVariantTraits wantedTraits = traits(key);
            std::optional<rhi::PipelineHandle> best;
            int bestCost = 0;
            for (const auto &[candidateKey, candidate] : pipelines)
            {
                const auto handle = rhi::PipelineHandle(candidate.Get());
                if (handle == wanted) continue;
                const PipelineVariantTraits candidateTraits = traits(candidateKey);
                if (!candidateTraits.CanStandInFor(wantedTraits)) continue;
                const int cost = candidateTraits.Cost(wantedTraits);
                if ((best && cost >= bestCost) || !Ready(device, handle)) continue;
                best = handle;
                bestCost = cost;
            }
            if (!best) return wanted;
            m_standIns.emplace(key, *best);
            return *best;
        }

        // Draw keys currently drawn with a stand-in.
        [[nodiscard]] std::size_t StandInCount() const noexcept { return m_standIns.size(); }

        void Clear()
        {
            m_pending.clear();
            m_standIns.clear();
        }

    private:
        std::vector<rhi::PipelineHandle> m_pending;
        std::unordered_map<Key, rhi::PipelineHandle, KeyHash> m_standIns;
    };
}
