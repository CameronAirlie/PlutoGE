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
        m_admittedThisFrame = 0;
        m_repackedThisFrame = false;
    }

    void CardResidency::BeginFrame()
    {
        ++m_frame;
        m_admittedThisFrame = 0;
        m_repackedThisFrame = false;
        m_moves.clear();
        m_stats = {};
    }

    void CardResidency::Evict(std::uint64_t key)
    {
        const auto found = m_objects.find(key);
        if (found == m_objects.end())
            return;
        for (const auto &card : found->second.cards)
            m_atlas.Free(card);
        m_objects.erase(found);
        ++m_stats.evicted;
    }

    bool CardResidency::EvictOldestUnused(std::uint64_t keep)
    {
        auto oldest = m_objects.end();
        for (auto object = m_objects.begin(); object != m_objects.end(); ++object)
            if (object->first != keep && object->second.lastUsed < m_frame &&
                (oldest == m_objects.end() || object->second.lastUsed < oldest->second.lastUsed))
                oldest = object;
        if (oldest == m_objects.end())
            return false;
        Evict(oldest->first);
        return true;
    }

    bool CardResidency::TryRepack()
    {
        // One repack a frame at most: its copies go through a second atlas.
        if (m_repackedThisFrame || m_atlas.Usage() >= m_settings.repackBelowUsage)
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
        m_repackedThisFrame = true;
        ++m_stats.repacks;
        return true;
    }

    AtlasRect CardResidency::Place(std::uint64_t key, CardSize size)
    {
        for (;;)
        {
            if (const auto rect = m_atlas.Allocate(size.width, size.height))
                return *rect;
            if (EvictOldestUnused(key))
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
        object.lastUsed = m_frame;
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
            if (card.Valid())
            {
                m_atlas.Free(card);
                card = {}; // a repack while placing must not count it as live
                ++m_stats.refitted;
            }
            card = ideal[face].Valid() ? Place(request.key, ideal[face]) : AtlasRect{};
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
