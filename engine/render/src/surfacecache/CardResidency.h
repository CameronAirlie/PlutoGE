#pragma once

#include "AtlasAllocator.h"
#include "CardLayout.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace PlutoGE::render
{
    // Which objects hold cards in the surface cache atlas, and where (docs/dev/surface-cache-plan.md, step 1). Pure CPU
    // bookkeeping: the scene names the objects it wants each frame; residency sizes their cards (CardLayout), allocates,
    // refits and evicts them (AtlasAllocator), and reports which cards need capturing and which moved.
    //
    // A frame is BeginFrame, Request per object, EndFrame. Objects not requested for `retainFrames` frames are evicted.
    // When the atlas is full, objects not requested this frame are evicted oldest first to make room; if it is still
    // full while less than `repackBelowUsage` of it is used, the atlas is repacked (Moves() lists the copies).
    class CardResidency
    {
    public:
        static constexpr std::size_t Faces = PLUTO_SURFACE_CACHE_FACES;
        using FaceMask = std::uint8_t;
        static constexpr FaceMask AllFaces = (1u << Faces) - 1u;

        struct Settings
        {
            CardSizing sizing;
            std::uint32_t atlasSize = 2048;
            // Objects that may enter the atlas per frame, so a camera cut or a load spreads its card captures out.
            std::uint32_t maxNewObjectsPerFrame = 500;
            std::uint64_t retainFrames = 60;
            // Objects still in use (requested last frame) that requests may displace per frame, farthest first. When
            // more objects want cards than the atlas holds, the nearest take over in steps rather than the objects at
            // the boundary trading places, and recapturing, every frame.
            std::uint32_t maxDisplacedPerFrame = 64;
            float repackBelowUsage = 0.9f;
            // Frames between repack attempts after the first, whether or not they succeed: a repack moves cards, which
            // their owners must then recapture, and a failed one costs as much as a successful one.
            std::uint64_t repackIntervalFrames = 300;
            // Whether the atlas' owner copies moved cards (Moves()). When it does not, moved cards are marked for
            // capture instead.
            bool movesKeepContents = false;
            bool operator==(const Settings &) const = default;
        };

        // An object's wish for this frame.
        struct Request
        {
            std::uint64_t key = 0;        // stable identity (a retained draw packet and instance)
            glm::vec3 worldSize{0.0f};    // its box in world units, along its local axes (WorldBoxSize)
            float distance = 0.0f;        // from the camera to its bounds
            std::uint64_t revision = 0;   // changes when what a capture sees changes (geometry, material)
        };

        struct Object
        {
            std::array<AtlasRect, Faces> cards{};
            std::uint64_t revision = 0;
            std::uint64_t lastUsed = 0;
            float distance = 0.0f;     // from the camera when last requested: displacement takes the farthest first
            FaceMask captureDirty = 0; // faces whose atlas contents are stale
        };

        // A card that moved during a repack: copy `from` (of the previous atlas) to `to`.
        struct Move
        {
            AtlasRect from, to;
        };

        CardResidency() : CardResidency(Settings{}) {}
        explicit CardResidency(const Settings &settings) { Reset(settings); }
        // Evicts everything; the atlas becomes `settings.atlasSize` square.
        void Reset(const Settings &settings);
        [[nodiscard]] const Settings &GetSettings() const noexcept { return m_settings; }

        void BeginFrame();
        // The object's cards after this request, or null when it has none: no face is large enough, or it is new and
        // this frame's admission budget is spent (it is admitted on a later frame). Faces whose card was allocated,
        // refitted or whose revision changed are marked captureDirty.
        const Object *RequestCards(const Request &request);
        // Evicts objects not requested for `retainFrames` frames.
        void EndFrame();

        // Clears faces' captureDirty once their capture is recorded.
        void MarkCaptured(std::uint64_t key, FaceMask faces);
        [[nodiscard]] const Object *Find(std::uint64_t key) const;
        [[nodiscard]] const std::unordered_map<std::uint64_t, Object> &Objects() const noexcept { return m_objects; }
        // Copies a repack this frame requires, in the order made; cleared by BeginFrame.
        [[nodiscard]] const std::vector<Move> &Moves() const noexcept { return m_moves; }
        [[nodiscard]] const AtlasAllocator &Atlas() const noexcept { return m_atlas; }

        struct Stats
        {
            // repackAttempts counts repacks tried, including those that could not place the live cards.
            std::size_t admitted = 0, deferred = 0, refitted = 0, evicted = 0, unplaced = 0, repacks = 0, repackAttempts = 0;
        };
        // This frame's counts so far.
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }

    private:
        // Allocates a card, evicting objects not requested last frame or this one, then (when `displace`, within the
        // frame's budget) the farthest object not yet requested this frame whose card makes room for it, and then
        // repacking if that is not enough.
        [[nodiscard]] AtlasRect Place(std::uint64_t key, CardSize size, bool displace);
        void Evict(std::uint64_t key);
        [[nodiscard]] bool EvictUnused(std::uint64_t keep, bool displace, CardSize size);
        [[nodiscard]] bool TryRepack();
        // Displacement candidates' cards (objects not yet requested this frame), counted by shelf height and width, so
        // a placement learns without scanning every object whether any candidate's card would make room for it.
        // Built by the frame's first displacing placement that needs it, then kept as candidates drop out.
        void CountCandidateCards();
        void UncountCandidateCards(const Object &object);
        [[nodiscard]] bool AnyCandidateCard(std::uint32_t shelf, std::uint16_t width);

        Settings m_settings;
        AtlasAllocator m_atlas;
        std::unordered_map<std::uint64_t, Object> m_objects;
        std::vector<Move> m_moves;
        std::uint64_t m_frame = 0;
        std::uint32_t m_admittedThisFrame = 0, m_displacedThisFrame = 0;
        bool m_repackedThisFrame = false;
        std::uint64_t m_lastRepackFrame = 0;
        bool m_repacked = false;
        // This frame's fruitless search for a stale object: none was left.
        bool m_noStaleObjects = false;
        // CountCandidateCards, while m_candidatesCounted: per shelf height / 8, the cards of each width, and one past the
        // widest with any (counts only fall within a frame, so it only moves down).
        struct CandidateShelf
        {
            std::vector<std::uint32_t> widths;
            std::size_t widest = 0;
        };
        std::vector<CandidateShelf> m_candidateCards;
        bool m_candidatesCounted = false;
        Stats m_stats;
    };
}
