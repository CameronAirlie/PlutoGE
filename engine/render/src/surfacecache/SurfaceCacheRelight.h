#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_set>
#include <vector>

namespace PlutoGE::render
{
    // One card of one cached object (CardResidency's key and face).
    struct SurfaceCacheCardRef
    {
        std::uint64_t key = 0;
        std::uint8_t face = 0;
        bool operator==(const SurfaceCacheCardRef &) const = default;
    };

    struct SurfaceCacheCardRefHash
    {
        std::size_t operator()(const SurfaceCacheCardRef &card) const noexcept
        {
            return static_cast<std::size_t>(card.key * 0x9E3779B97F4A7C15ull ^ card.face);
        }
    };

    // Which cards SurfaceCacheLighting relights each frame (docs/dev/surface-cache-plan.md, step 3), within a texel
    // budget:
    //   1. every card captured this frame, as its old radiance belongs to other contents;
    //   2. a sweep through the resident cards from where the last frame's stopped, so every card is relit about every
    //      `sweepFrames` frames (moving suns, DDGI's bounce converging);
    //   3. after a lighting change, the sweep runs at the full budget until it has covered every card once.
    // Depends on nothing but the cards it is given: the scheduling is CPU-tested.
    class SurfaceCacheRelightSchedule
    {
    public:
        struct Settings
        {
            // Texels relit per frame at most (captured cards are always relit, even past it).
            std::uint32_t texelsPerFrame = 256 * 256;
            // Frames a full sweep takes when nothing changes (it is never slower than the budget allows).
            std::uint32_t sweepFrames = 30;
            bool operator==(const Settings &) const = default;
        };

        struct Card
        {
            SurfaceCacheCardRef ref;
            std::uint32_t texels = 0;
        };

        struct Stats
        {
            std::size_t captured = 0, swept = 0, texels = 0;
            // Cards the catch-up after a lighting change still has to relight.
            std::size_t catchUp = 0;
        };

        void SetSettings(const Settings &settings) noexcept { m_settings = settings; }
        [[nodiscard]] const Settings &GetSettings() const noexcept { return m_settings; }
        // Forgets the sweep's position and any catch-up.
        void Reset() noexcept;

        // Fills `lit` with the indices into `resident` to relight this frame. `resident` is every card that holds
        // captured contents, in an order that changes little between frames; `captured` the cards captured this frame;
        // `lightingChanged` whether the light the cards see changed since the last frame.
        void Plan(std::span<const Card> resident, std::span<const SurfaceCacheCardRef> captured, bool lightingChanged,
                  std::vector<std::uint32_t> &lit);

        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }

    private:
        Settings m_settings;
        std::size_t m_cursor = 0;
        std::size_t m_catchUp = 0;
        std::unordered_set<SurfaceCacheCardRef, SurfaceCacheCardRefHash> m_captured;
        Stats m_stats;
    };
}
