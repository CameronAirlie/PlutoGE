#include "CardResidency.h"

#include <algorithm>

namespace PlutoGE::render
{
    void CardResidency::Reset(const Settings &settings)
    {
        m_settings = settings;
        m_atlas.Reset(settings.atlasSize);
        m_objects.clear();
        m_moves.clear();
        m_stats = {};
        m_admittedThisFrame = m_displacedThisFrame = 0;
        m_repackedThisFrame = m_repacked = false;
        m_lastRepackFrame = 0;
        m_noStaleObjects = false;
        m_candidatesCounted = false;
    }

    void CardResidency::BeginFrame()
    {
        ++m_frame;
        m_noStaleObjects = false;
        m_candidatesCounted = false;
        m_admittedThisFrame = m_displacedThisFrame = 0;
        m_repackedThisFrame = false;
        m_moves.clear();
        m_stats = {};
    }

    void CardResidency::CountCandidateCards()
    {
        for (auto &shelf : m_candidateCards)
        {
            std::ranges::fill(shelf.widths, 0u);
            shelf.widest = 0;
        }
        // Every object not yet requested this frame.
        for (const auto &[key, object] : m_objects)
            if (object.lastUsed < m_frame)
                for (const auto &card : object.cards)
                    if (card.Valid())
                    {
                        const auto index = AtlasAllocator::ShelfHeight(card.height) / 8;
                        if (m_candidateCards.size() <= index)
                            m_candidateCards.resize(index + 1);
                        auto &shelf = m_candidateCards[index];
                        if (shelf.widths.size() <= card.width)
                            shelf.widths.resize(std::size_t(card.width) + 1, 0u);
                        ++shelf.widths[card.width];
                        shelf.widest = std::max<std::size_t>(shelf.widest, std::size_t(card.width) + 1);
                    }
        m_candidatesCounted = true;
    }

    void CardResidency::UncountCandidateCards(const Object &object)
    {
        // Only a candidate's cards were counted (and a count is only kept within the frame that made it).
        if (!m_candidatesCounted || object.lastUsed >= m_frame)
            return;
        for (const auto &card : object.cards)
            if (card.Valid())
                --m_candidateCards[AtlasAllocator::ShelfHeight(card.height) / 8].widths[card.width];
    }

    bool CardResidency::AnyCandidateCard(std::uint32_t shelf, std::uint16_t width)
    {
        const auto index = shelf / 8;
        if (index >= m_candidateCards.size())
            return false;
        auto &candidates = m_candidateCards[index];
        while (candidates.widest > 0 && candidates.widths[candidates.widest - 1] == 0)
            --candidates.widest;
        return candidates.widest > width;
    }

    void CardResidency::Evict(std::uint64_t key)
    {
        const auto found = m_objects.find(key);
        if (found == m_objects.end())
            return;
        UncountCandidateCards(found->second);
        for (const auto &card : found->second.cards)
            m_atlas.Free(card);
        m_objects.erase(found);
        ++m_stats.evicted;
    }

    bool CardResidency::EvictUnused(std::uint64_t keep, bool displace, CardSize size)
    {
        // Candidates only drop out during a frame (requests make them current), so a search that found none is not
        // repeated: with more objects than the atlas holds, every failed placement would otherwise scan them all.
        // Stale objects first (not requested last frame or this one): the least recently used.
        auto victim = m_objects.end();
        if (!m_noStaleObjects)
        {
            for (auto object = m_objects.begin(); object != m_objects.end(); ++object)
            {
                const auto &candidate = object->second;
                if (object->first != keep && candidate.lastUsed + 1 < m_frame &&
                    (victim == m_objects.end() || candidate.lastUsed < victim->second.lastUsed))
                    victim = object;
            }
            if (victim != m_objects.end())
            {
                Evict(victim->first);
                return true;
            }
            m_noStaleObjects = true;
        }
        // Then objects requested last frame but not yet this one: still wanted, and farther than the requester
        // (requests come nearest first). Only displacing requests take them, within the frame's budget, and only one
        // whose freed card the card being placed will fit (a card of its shelf height and at least its width), so no
        // object is evicted for nothing.
        if (!displace || m_displacedThisFrame >= m_settings.maxDisplacedPerFrame)
            return false;
        // With more objects than the atlas holds, most placements find no such object: the counts tell them so
        // without scanning every object (the scan below finds a victim whenever they hold a card).
        const auto shelf = AtlasAllocator::ShelfHeight(size.height);
        if (!m_candidatesCounted)
            CountCandidateCards();
        if (!AnyCandidateCard(shelf, size.width))
            return false;
        for (auto object = m_objects.begin(); object != m_objects.end(); ++object)
        {
            const auto &candidate = object->second;
            if (object->first == keep || candidate.lastUsed >= m_frame ||
                (victim != m_objects.end() && candidate.distance <= victim->second.distance))
                continue;
            if (std::ranges::any_of(candidate.cards, [&](const AtlasRect &card) {
                    return card.Valid() && AtlasAllocator::ShelfHeight(card.height) == shelf && card.width >= size.width;
                }))
                victim = object;
        }
        if (victim == m_objects.end())
            return false;
        ++m_displacedThisFrame;
        Evict(victim->first);
        return true;
    }

    bool CardResidency::TryRepack()
    {
        // One repack a frame at most (its copies go through a second atlas), and after the first one a repack interval
        // apart: each recaptures the cards it moves.
        if (m_repackedThisFrame || m_atlas.Usage() >= m_settings.repackBelowUsage ||
            (m_repacked && m_frame - m_lastRepackFrame < m_settings.repackIntervalFrames))
            return false;
        std::vector<AtlasRect> live;
        std::vector<std::pair<Object *, std::size_t>> owners;
        for (auto &[key, object] : m_objects)
            for (std::size_t face = 0; face < Faces; ++face)
                if (object.cards[face].Valid())
                {
                    live.push_back(object.cards[face]);
                    owners.emplace_back(&object, face);
                }
        // A repack that cannot place the live cards counts as an attempt too: it would fail again for every placement
        // that follows (each one gathering and packing every card) until the live set changes.
        m_repackedThisFrame = m_repacked = true;
        m_lastRepackFrame = m_frame;
        ++m_stats.repackAttempts;
        auto placed = AtlasAllocator::Repack(m_atlas.Size(), live);
        if (!placed)
            return false;
        for (std::size_t index = 0; index < live.size(); ++index)
        {
            auto &[object, face] = owners[index];
            if (live[index] != (*placed)[index])
            {
                m_moves.push_back({live[index], (*placed)[index]});
                if (!m_settings.movesKeepContents)
                    object->captureDirty = static_cast<FaceMask>(object->captureDirty | (1u << face));
            }
            object->cards[face] = (*placed)[index];
        }
        m_atlas.Adopt(*placed);
        ++m_stats.repacks;
        return true;
    }

    AtlasRect CardResidency::Place(std::uint64_t key, CardSize size, bool displace)
    {
        for (;;)
        {
            if (const auto rect = m_atlas.Allocate(size.width, size.height))
                return *rect;
            if (EvictUnused(key, displace, size))
                continue;
            if (TryRepack())
                continue;
            return {};
        }
    }

    const CardResidency::Object *CardResidency::RequestCards(const Request &request)
    {
        auto found = m_objects.find(request.key);
        const auto ideal = IdealCardSizes(request.worldSize, request.distance, m_settings.sizing);
        if (found == m_objects.end())
        {
            if (std::ranges::none_of(ideal, [](const CardSize &size) { return size.Valid(); }))
                return nullptr;
            if (m_admittedThisFrame >= m_settings.maxNewObjectsPerFrame)
            {
                ++m_stats.deferred;
                return nullptr;
            }
            ++m_admittedThisFrame;
            ++m_stats.admitted;
            found = m_objects.emplace(request.key, Object{.revision = request.revision}).first;
        }
        auto &object = found->second;
        // A new object, or one whose cards were all lost, competes for space; an object completing the faces it lacks
        // takes only free space and stale objects (else a face that never fits would evict others every frame).
        const bool displace = std::ranges::none_of(object.cards, [](const AtlasRect &card) { return card.Valid(); });
        UncountCandidateCards(object);
        object.lastUsed = m_frame;
        object.distance = request.distance;
        if (object.revision != request.revision)
        {
            object.revision = request.revision;
            object.captureDirty = AllFaces;
        }
        for (std::size_t face = 0; face < Faces; ++face)
        {
            auto &card = object.cards[face];
            const CardSize current{card.width, card.height};
            if (KeepCard(current, ideal[face], m_settings.sizing))
                continue;
            // A refit (the card resized) competes as a new object does.
            const bool refit = card.Valid();
            if (refit)
            {
                m_atlas.Free(card);
                card = {}; // a repack while placing must not count it as live
                ++m_stats.refitted;
            }
            card = ideal[face].Valid() ? Place(request.key, ideal[face], displace || refit) : AtlasRect{};
            if (ideal[face].Valid() && !card.Valid())
                ++m_stats.unplaced;
            object.captureDirty = static_cast<FaceMask>(card.Valid() ? object.captureDirty | (1u << face)
                                                                     : object.captureDirty & ~(1u << face));
        }
        // Placing evicts only other objects, and erasing from an unordered_map leaves other references valid.
        if (std::ranges::none_of(object.cards, [](const AtlasRect &card) { return card.Valid(); }))
        {
            m_objects.erase(request.key);
            return nullptr;
        }
        return &object;
    }

    void CardResidency::EndFrame()
    {
        std::vector<std::uint64_t> stale;
        for (const auto &[key, object] : m_objects)
            if (object.lastUsed + m_settings.retainFrames < m_frame)
                stale.push_back(key);
        for (const auto key : stale)
            Evict(key);
    }

    void CardResidency::MarkCaptured(std::uint64_t key, FaceMask faces)
    {
        if (const auto found = m_objects.find(key); found != m_objects.end())
            found->second.captureDirty = static_cast<FaceMask>(found->second.captureDirty & ~faces);
    }

    const CardResidency::Object *CardResidency::Find(std::uint64_t key) const
    {
        const auto found = m_objects.find(key);
        return found != m_objects.end() ? &found->second : nullptr;
    }
}
