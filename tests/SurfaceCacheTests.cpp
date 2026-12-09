// Surface cache bookkeeping (docs/dev/surface-cache-plan.md, step 1): card sizing (surfacecache/CardLayout), atlas
// packing (AtlasAllocator) and residency (CardResidency). No device.
#include "surfacecache/AtlasAllocator.h"
#include "surfacecache/CardLayout.h"
#include "surfacecache/CardResidency.h"
#include "surfacecache/SurfaceCacheGrid.h"
#include "surfacecache/SurfaceCacheObjects.h"
#include "surfacecache/SurfaceCacheRelight.h"
#include "PlutoGE/render/VctRelighting.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    bool Overlap(const AtlasRect &a, const AtlasRect &b)
    {
        return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

    void RequireDisjoint(const std::vector<AtlasRect> &rects, std::uint32_t size, const std::string &what)
    {
        for (std::size_t i = 0; i < rects.size(); ++i)
        {
            Require(rects[i].x + rects[i].width <= size && rects[i].y + rects[i].height <= size, what + ": inside the atlas");
            for (std::size_t j = i + 1; j < rects.size(); ++j)
                Require(!Overlap(rects[i], rects[j]), what + ": rectangles overlap");
        }
    }

    void CheckCardSizing()
    {
        const CardSizing sizing;
        Require(CardDistanceScale(0.0f, sizing) == 1.0f && CardDistanceScale(20.0f, sizing) == 1.0f, "full detail near");
        Require(std::abs(CardDistanceScale(35.0f, sizing) - 0.6f) < 1e-5f && std::abs(CardDistanceScale(80.0f, sizing) - 0.2f) < 1e-5f,
                "scaled down between 20 and 50 units, to a fifth beyond");

        // 4 x 2 units at 10 texels per unit: 40 x 20, snapped down to 8.
        Require((IdealCardSize({4.0f, 2.0f}, 0.0f, sizing) == CardSize{40, 16}), "snapped down to the texel block");
        // Larger than the maximum keeps the aspect: 50 x 10 units -> 500 x 100 -> 192 x 38.4 -> 192 x 32.
        Require((IdealCardSize({50.0f, 10.0f}, 0.0f, sizing) == CardSize{192, 32}), "clamped to the maximum, aspect kept");
        // Very thin faces are skipped; thin-but-visible ones are raised to the minimum.
        Require(!IdealCardSize({4.0f, 0.3f}, 0.0f, sizing).Valid(), "a face under 4 texels gets no card");
        Require((IdealCardSize({4.0f, 0.5f}, 0.0f, sizing) == CardSize{40, 8}), "small sides rise to the minimum");
        // Far away the same face shrinks.
        Require((IdealCardSize({4.0f, 3.0f}, 100.0f, sizing) == CardSize{8, 8}), "a far card shrinks to the minimum");

        // Faces span the two other axes; the box is scaled by the model.
        const auto size = WorldBoxSize({-1, -1, -1}, {1, 1, 1}, glm::scale(glm::mat4(1.0f), {2.0f, 1.0f, 0.5f}));
        Require(size == glm::vec3(4.0f, 2.0f, 1.0f), "box size follows the model's scale");
        const auto cards = IdealCardSizes(size, 0.0f, sizing);
        Require((cards[0] == CardSize{16, 8}) && cards[0] == cards[1], "+-X faces span y and z");
        Require((cards[2] == CardSize{8, 40}) && (cards[4] == CardSize{40, 16}), "+-Y span z, x; +-Z span x, y");
        Require(FaceAxes(1).sign < 0.0f && FaceAxes(4).normal == 2, "face order +X, -X, +Y, -Y, +Z, -Z");

        Require(KeepCard({40, 16}, {64, 40}, sizing) && !KeepCard({40, 16}, {72, 16}, sizing),
                "refit only beyond 32 texels of change");
        Require(!KeepCard({40, 16}, {}, sizing) && !KeepCard({}, {8, 8}, sizing) && KeepCard({}, {}, sizing),
                "gaining or losing a card is a change");
        std::cout << "PASS card sizing\n";
    }

    void CheckAllocator()
    {
        Require(AtlasAllocator::ShelfHeight(8) == 8 && AtlasAllocator::ShelfHeight(40) == 48 && AtlasAllocator::ShelfHeight(192) == 192,
                "height classes");
        AtlasAllocator atlas(256);
        std::vector<AtlasRect> rects;
        // Random card sizes until full; none overlap.
        std::mt19937 random(7);
        std::uniform_int_distribution<int> blocks(1, 8);
        for (int attempt = 0; attempt < 400; ++attempt)
            if (const auto rect = atlas.Allocate(blocks(random) * 8, blocks(random) * 8))
                rects.push_back(*rect);
        RequireDisjoint(rects, 256, "random fill");
        std::uint64_t area = 0;
        for (const auto &rect : rects)
            area += rect.Area();
        Require(atlas.UsedTexels() == area, "used texels add up");
        Require(atlas.Usage() > 0.5f, "a random fill uses most of the atlas: " + std::to_string(atlas.Usage()));

        // Freeing everything returns the atlas whole: one full-size rectangle fits again.
        for (const auto &rect : rects)
            atlas.Free(rect);
        Require(atlas.UsedTexels() == 0 && atlas.ShelfCount() == 0, "freed shelves return their rows");
        Require(atlas.Allocate(256, 192).has_value(), "the freed atlas holds a full-width card");

        // Spans merge: free two neighbours and a card as wide as both fits where they were.
        atlas.Reset(64);
        const auto a = *atlas.Allocate(16, 8), b = *atlas.Allocate(16, 8), c = *atlas.Allocate(32, 8);
        Require(a.y == b.y && b.y == c.y, "one shelf for one class");
        atlas.Free(a);
        atlas.Free(b);
        const auto merged = atlas.Allocate(32, 8);
        Require(merged && merged->y == a.y && merged->x == 0, "neighbouring free spans merge");
        atlas.Free(*merged);
        atlas.Free(*merged); // double free is ignored
        Require(atlas.UsedTexels() == c.Area(), "a double free changes nothing");

        // Repack: a fragmented atlas packs again, and Adopt takes the placement.
        atlas.Reset(128);
        std::vector<AtlasRect> live;
        for (int index = 0; index < 64; ++index)
            if (const auto rect = atlas.Allocate(index % 3 == 0 ? 24 : 8, index % 2 ? 16 : 8))
                live.push_back(*rect);
        std::vector<AtlasRect> kept;
        for (std::size_t index = 0; index < live.size(); ++index)
            if (index % 3 != 1)
                kept.push_back(live[index]);
            else
                atlas.Free(live[index]);
        const auto placed = AtlasAllocator::Repack(128, kept);
        Require(placed.has_value() && placed->size() == kept.size(), "the survivors repack");
        RequireDisjoint(*placed, 128, "repack");
        for (std::size_t index = 0; index < kept.size(); ++index)
            Require((*placed)[index].width == kept[index].width && (*placed)[index].height == kept[index].height,
                    "repack keeps each size in order");
        atlas.Adopt(*placed);
        Require(atlas.UsedTexels() == [&] { std::uint64_t sum = 0; for (const auto &r : kept) sum += r.Area(); return sum; }(),
                "adopted usage matches");
        for (const auto &rect : *placed)
            atlas.Free(rect);
        Require(atlas.UsedTexels() == 0, "every adopted rectangle is the allocator's own");
        Require(!AtlasAllocator::Repack(16, std::vector<AtlasRect>{{0, 0, 16, 16}, {0, 0, 8, 8}}), "an overfull repack fails");
        std::cout << "PASS atlas allocator\n";
    }

    CardResidency::Request Box(std::uint64_t key, glm::vec3 size, float distance = 0.0f, std::uint64_t revision = 1)
    {
        return {key, size, distance, revision};
    }

    void CheckResidency()
    {
        CardResidency::Settings settings;
        settings.atlasSize = 256;
        settings.maxNewObjectsPerFrame = 2;
        settings.retainFrames = 3;
        CardResidency residency(settings);

        residency.BeginFrame();
        const auto *first = residency.RequestCards(Box(1, {2, 2, 2}));
        Require(first && first->captureDirty == CardResidency::AllFaces, "a new object needs every face captured");
        Require(residency.RequestCards(Box(2, {2, 2, 2})) != nullptr, "second admission");
        Require(residency.RequestCards(Box(3, {2, 2, 2})) == nullptr && residency.FrameStats().deferred == 1,
                "the third new object waits for a later frame");
        Require(residency.RequestCards(Box(4, {0.1f, 0.1f, 0.1f})) == nullptr, "an object too small for any card has none");
        residency.MarkCaptured(1, CardResidency::AllFaces);
        residency.EndFrame();

        residency.BeginFrame();
        Require(residency.RequestCards(Box(3, {2, 2, 2})) != nullptr, "admitted next frame");
        const auto *again = residency.RequestCards(Box(1, {2, 2, 2}));
        Require(again && again->captureDirty == 0, "an unchanged captured object stays clean");
        // A slight move keeps the cards; a change of revision recaptures them in place.
        const auto cards = again->cards;
        again = residency.RequestCards(Box(1, {2.5f, 2, 2}));
        Require(again->cards == cards && again->captureDirty == 0, "small size changes keep the cards");
        again = residency.RequestCards(Box(1, {2, 2, 2}, 0.0f, 2));
        Require(again->cards == cards && again->captureDirty == CardResidency::AllFaces, "a new revision recaptures in place");
        residency.MarkCaptured(1, CardResidency::AllFaces);
        // A big change refits.
        again = residency.RequestCards(Box(1, {8, 8, 8}, 0.0f, 2));
        Require(residency.FrameStats().refitted == 6 && again->captureDirty == CardResidency::AllFaces, "growing refits every face");
        residency.EndFrame();

        // Objects unused for retainFrames frames are evicted.
        for (int frame = 0; frame < 4; ++frame)
        {
            residency.BeginFrame();
            (void)residency.RequestCards(Box(1, {8, 8, 8}, 0.0f, 2));
            residency.EndFrame();
        }
        Require(residency.Find(2) == nullptr && residency.Find(3) == nullptr && residency.Find(1) != nullptr,
                "unused objects are evicted after retainFrames");

        // A full atlas evicts objects not used this frame, oldest first, before refusing.
        settings.maxNewObjectsPerFrame = 1000;
        settings.retainFrames = 1000;
        residency.Reset(settings);
        std::uint64_t key = 100;
        residency.BeginFrame();
        while (residency.RequestCards(Box(key, {19.2f, 19.2f, 19.2f})))
            ++key; // 192-texel cards: a 256 atlas holds one such card
        const auto filled = key - 100;
        Require(filled >= 1, "at least one large object fits");
        residency.EndFrame();
        residency.BeginFrame();
        Require(residency.RequestCards(Box(9999, {19.2f, 19.2f, 19.2f})) != nullptr && residency.FrameStats().evicted >= 1,
                "a new object evicts an unused one when the atlas is full");
        Require(residency.Find(100) == nullptr, "the oldest went first");
        residency.EndFrame();

        // Every resident card is disjoint from the others.
        std::vector<AtlasRect> all;
        for (const auto &[objectKey, object] : residency.Objects())
            for (const auto &card : object.cards)
                if (card.Valid())
                    all.push_back(card);
        RequireDisjoint(all, settings.atlasSize, "resident cards");
        std::cout << "PASS card residency\n";
    }

    void CheckRepackMoves()
    {
        // 40 small objects (six 8 x 8 cards each) fill 15 of a 128 atlas' 16 shelves of 8 rows. Keeping every other one
        // leaves the shelves half used but none empty, so a larger object fits only after evicting the unused ones and
        // repacking. The survivors move without needing a recapture. (Objects unused for a whole frame are stale: one
        // requested last frame is still wanted, and goes only to make room a card fits in.)
        CardResidency::Settings settings;
        settings.atlasSize = 128;
        settings.retainFrames = 1000;
        settings.maxNewObjectsPerFrame = 1000;
        settings.movesKeepContents = true;
        CardResidency residency(settings);
        residency.BeginFrame();
        for (std::uint64_t key = 0; key < 40; ++key)
            Require(residency.RequestCards(Box(key, {0.8f, 0.8f, 0.8f})) != nullptr, "small objects fit");
        for (const auto &[key, object] : residency.Objects())
            residency.MarkCaptured(key, CardResidency::AllFaces);
        residency.EndFrame();

        const auto keepHalf = [&] {
            residency.BeginFrame();
            for (std::uint64_t key = 0; key < 40; key += 2)
                (void)residency.RequestCards(Box(key, {0.8f, 0.8f, 0.8f}));
            residency.EndFrame();
        };
        keepHalf();
        residency.BeginFrame();
        for (std::uint64_t key = 0; key < 40; key += 2)
            (void)residency.RequestCards(Box(key, {0.8f, 0.8f, 0.8f}));
        const auto *large = residency.RequestCards(Box(1000, {2.4f, 2.4f, 2.4f}));
        Require(large != nullptr && std::ranges::all_of(large->cards, [](const AtlasRect &card) { return card.Valid(); }),
                "the larger object fits after eviction and a repack");
        Require(residency.FrameStats().evicted == 20 && residency.FrameStats().repacks == 1, "unused objects went, then one repack");
        Require(!residency.Moves().empty(), "the repack reports its moves");
        for (const auto &move : residency.Moves())
            Require(move.from.width == move.to.width && move.from.height == move.to.height, "moves keep sizes");
        for (std::uint64_t key = 0; key < 40; key += 2)
            Require(residency.Find(key) && residency.Find(key)->captureDirty == 0, "moved cards keep their contents");
        std::vector<AtlasRect> all;
        for (const auto &[key, object] : residency.Objects())
            for (const auto &card : object.cards)
                if (card.Valid())
                    all.push_back(card);
        RequireDisjoint(all, settings.atlasSize, "cards after the repack");
        residency.EndFrame();

        // Without copies (the default), moved cards are captured again instead.
        settings.movesKeepContents = false;
        residency.Reset(settings);
        residency.BeginFrame();
        for (std::uint64_t key = 0; key < 40; ++key)
            (void)residency.RequestCards(Box(key, {0.8f, 0.8f, 0.8f}));
        for (const auto &[key, object] : residency.Objects())
            residency.MarkCaptured(key, CardResidency::AllFaces);
        residency.EndFrame();
        keepHalf();
        residency.BeginFrame();
        for (std::uint64_t key = 0; key < 40; key += 2)
            (void)residency.RequestCards(Box(key, {0.8f, 0.8f, 0.8f}));
        (void)residency.RequestCards(Box(1000, {2.4f, 2.4f, 2.4f}));
        std::size_t recapture = 0;
        for (std::uint64_t key = 0; key < 40; key += 2)
            recapture += residency.Find(key)->captureDirty != 0 ? 1 : 0;
        Require(residency.FrameStats().repacks == 1 && recapture > 0, "moved cards are recaptured when not copied");
        residency.EndFrame();
        std::cout << "PASS card repack\n";
    }

    void CheckFailedRepackBackoff()
    {
        // A repack can fail to place cards the atlas holds: it packs tallest first and opens a shelf for each height
        // class before using room left in taller shelves, so a set packed as it came and went may not pack again.
        const std::vector<AtlasRect> held{{0, 0, 30, 14}, {0, 24, 11, 27}, {11, 24, 31, 19}, {30, 0, 29, 15}, {42, 24, 18, 23}};
        Require(!AtlasAllocator::Repack(64, held), "a held set can fail to repack");

        // Objects of mixed sizes come and go in a full atlas. A failed repack is an attempt like any other: at most one
        // a frame and an interval apart, not one for every card that does not fit (Basin had 662 a frame, 200 ms).
        CardResidency::Settings settings;
        settings.atlasSize = 128;
        settings.maxNewObjectsPerFrame = 1000;
        settings.retainFrames = 2;
        settings.repackIntervalFrames = 8;
        CardResidency residency(settings);
        std::mt19937 random(7);
        std::uniform_real_distribution<float> side(0.3f, 4.0f), distance(0.0f, 50.0f);
        std::vector<CardResidency::Request> objects;
        for (std::uint64_t key = 0; key < 400; ++key)
            objects.push_back(Box(key, {side(random), side(random), side(random)}, distance(random)));
        std::size_t attempts = 0, failed = 0;
        std::uint64_t lastAttempt = 0;
        for (std::uint64_t frame = 1; frame <= 400; ++frame)
        {
            std::vector<CardResidency::Request> requests;
            for (const auto &object : objects)
                if (std::uniform_int_distribution<int>(0, 2)(random) != 0)
                    requests.push_back(object);
            std::ranges::stable_sort(requests, {}, &CardResidency::Request::distance);
            residency.BeginFrame();
            for (const auto &request : requests)
                if (residency.RequestCards(request))
                    residency.MarkCaptured(request.key, CardResidency::AllFaces);
            const auto &stats = residency.FrameStats();
            Require(stats.repackAttempts <= 1, "at most one repack attempt a frame, made " + std::to_string(stats.repackAttempts));
            if (stats.repackAttempts)
            {
                Require(attempts == 0 || frame - lastAttempt >= settings.repackIntervalFrames, "repack attempts an interval apart");
                lastAttempt = frame;
                ++attempts;
                failed += stats.repacks == 0 ? 1 : 0;
            }
            residency.EndFrame();
        }
        Require(failed > 0, "the workload makes repacks fail, failed " + std::to_string(failed) + " of " + std::to_string(attempts));
        std::cout << "PASS failed repack backoff (" << failed << " of " << attempts << " attempts failed)\n";
    }

    void CheckDisplacement()
    {
        // 60 small objects near the camera want cards in an atlas that holds 40, requested nearest first every frame. The
        // nearest settle in and the rest go without, with no object evicted or captured again once settled.
        CardResidency::Settings settings;
        settings.atlasSize = 128;
        settings.maxNewObjectsPerFrame = 1000;
        CardResidency residency(settings);
        const auto frame = [&](std::vector<CardResidency::Request> requests)
        {
            std::ranges::stable_sort(requests, {}, &CardResidency::Request::distance);
            residency.BeginFrame();
            std::size_t dirty = 0;
            for (const auto &request : requests)
                if (const auto *object = residency.RequestCards(request); object && object->captureDirty)
                {
                    ++dirty;
                    residency.MarkCaptured(request.key, CardResidency::AllFaces);
                }
            residency.EndFrame();
            return dirty;
        };
        std::vector<CardResidency::Request> requests;
        for (std::uint64_t key = 0; key < 60; ++key)
            requests.push_back(Box(key, {0.8f, 0.8f, 0.8f}, 1.0f + 0.01f * float(key)));
        frame(requests);
        const auto resident = residency.Objects().size();
        Require(resident >= 30 && resident < 60, "the atlas holds some of the objects, held " + std::to_string(resident));
        for (int settle = 0; settle < 5; ++settle)
        {
            const auto dirty = frame(requests);
            Require(dirty == 0 && residency.FrameStats().evicted == 0, "a full atlas settles: no evictions, no recaptures");
        }
        std::uint64_t farthest = 0;
        for (const auto &[key, object] : residency.Objects())
            farthest = std::max(farthest, key);
        Require(farthest + 1 == resident, "the nearest objects hold the atlas");
        // A new object nearer than all of them displaces the farthest resident ones (as many as its cards need; the
        // last of them may hold only some of its cards), so the nearest still hold the atlas.
        requests.push_back(Box(100, {0.8f, 0.8f, 0.8f}, 0.9f));
        frame(requests);
        const auto *added = residency.Find(100);
        Require(added && std::ranges::all_of(added->cards, [](const AtlasRect &card) { return card.Valid(); }) &&
                    !residency.Find(farthest) && residency.FrameStats().evicted >= 1 && residency.FrameStats().evicted <= 2,
                "a nearer object displaces the farthest, evicted " + std::to_string(residency.FrameStats().evicted));
        std::uint64_t kept = 0;
        for (const auto &[key, object] : residency.Objects())
            if (key != 100)
                kept = std::max(kept, key);
        Require(kept + 2 == residency.Objects().size(), "the nearest objects still hold the atlas");
        Require(frame(requests) == 0 && residency.FrameStats().evicted == 0, "and the atlas settles again");
        std::cout << "PASS card displacement\n";
    }
}

namespace
{
    void CheckObjectBoxes()
    {
        PlutoGE::render::BasicDraw draw;
        Require(!SurfaceCacheBox(draw), "no bounds, no box");
        draw.localBoundingSphere = {1.0f, 0.0f, 0.0f, 2.0f};
        auto box = SurfaceCacheBox(draw);
        Require(box && box->first == glm::vec3(-1.0f, -2.0f, -2.0f) && box->second == glm::vec3(4.0f), "the sphere's cube");
        draw.localBoundsMin = {0.0f, 0.0f, 0.0f};
        draw.localBoundsMax = {2.0f, 0.0f, 1.0f};
        box = SurfaceCacheBox(draw);
        Require(box && box->second.x == 2.0f && box->second.z == 1.0f && std::abs(box->second.y - 0.02f) < 1e-6f &&
                    std::abs(box->first.y + 0.01f) < 1e-6f,
                "local bounds win, and a flat box gets a hundredth of its largest side, centred");
        std::cout << "PASS object boxes\n";
    }
}

namespace
{
    void CheckCardToWorld()
    {
        SurfaceCacheObject object;
        object.model = glm::scale(glm::translate(glm::mat4(1.0f), {1.0f, 2.0f, 3.0f}), glm::vec3(2.0f));
        object.boxMin = glm::vec3(-0.5f);
        object.boxSize = glm::vec3(1.0f);
        const auto at = [&](int face, glm::vec3 uvDepth) { return glm::vec3(SurfaceCacheCardToWorld(object, face) * glm::vec4(uvDepth, 1.0f)); };
        const auto near = [](glm::vec3 a, glm::vec3 b) { return glm::length(a - b) < 1e-5f; };
        // +X: u along y, v along z, depth inwards from x = +0.5.
        Require(near(at(0, {0, 0, 0}), {2, 1, 2}) && near(at(0, {1, 1, 1}), {0, 3, 4}), "the +X card's corners");
        // -X: depth inwards from x = -0.5.
        Require(near(at(1, {0, 0, 0}), {0, 1, 2}) && near(at(1, {0, 0, 1}), {2, 1, 2}), "the -X card's corners");
        // +Y: u along z, v along x.
        Require(near(at(2, {1, 0, 0}), {0, 3, 4}) && near(at(2, {0, 1, 0.5f}), {2, 2, 2}), "the +Y card's corners");
        std::cout << "PASS card to world\n";
    }

    void CheckRelightSchedule()
    {
        using Schedule = SurfaceCacheRelightSchedule;
        std::vector<Schedule::Card> cards;
        for (std::uint64_t key = 0; key < 10; ++key)
            cards.push_back({{key, 0}, 100});
        Schedule schedule;
        schedule.SetSettings({.texelsPerFrame = 1000000, .sweepFrames = 5});
        std::vector<std::uint32_t> lit;
        // A lighting change relights everything as fast as the budget allows: here, at once.
        schedule.Plan(cards, {}, true, lit);
        Require(lit.size() == 10 && schedule.FrameStats().catchUp == 0, "a lighting change relights every card");
        // Then a sweep of a fifth of the texels each frame, continuing where it stopped.
        schedule.Plan(cards, {}, false, lit);
        Require(lit == std::vector<std::uint32_t>{0, 1}, "the sweep relights a fifth");
        schedule.Plan(cards, {}, false, lit);
        Require(lit == std::vector<std::uint32_t>{2, 3}, "the sweep continues");
        // Captured cards come first, whatever the budget, and take their texels from the sweep's share.
        const std::array<SurfaceCacheCardRef, 1> captured{{{7, 0}}};
        schedule.Plan(cards, captured, false, lit);
        Require(lit == std::vector<std::uint32_t>{7, 4} && schedule.FrameStats().captured == 1, "captured cards first");
        // A sweep skips cards already lit as captured.
        schedule.Plan(cards, {}, false, lit);
        schedule.Plan(cards, captured, false, lit);
        Require(std::find(lit.begin(), lit.end(), 7u) == lit.begin() && std::count(lit.begin(), lit.end(), 7u) == 1,
                "a captured card is lit once");

        // A small budget spreads the catch-up over frames.
        schedule.Reset();
        schedule.SetSettings({.texelsPerFrame = 150, .sweepFrames = 5});
        schedule.Plan(cards, {}, true, lit);
        Require(lit.size() == 2 && schedule.FrameStats().catchUp == 8, "the catch-up spends the budget");
        std::size_t frames = 1;
        while (schedule.FrameStats().catchUp > 0 && frames < 20)
        {
            schedule.Plan(cards, {}, false, lit);
            ++frames;
        }
        Require(frames == 5, "the catch-up takes five frames, took " + std::to_string(frames));
        schedule.Plan({}, {}, false, lit);
        Require(lit.empty(), "no cards, nothing lit");
        std::cout << "PASS relight schedule\n";
    }
}

namespace
{
    void CheckObjectRecord()
    {
        SurfaceCacheObject object;
        object.model = glm::scale(glm::translate(glm::mat4(1.0f), {1.0f, 2.0f, 3.0f}), glm::vec3(2.0f));
        object.boxMin = glm::vec3(-0.5f);
        object.boxSize = glm::vec3(1.0f);
        CardResidency::Object cards;
        cards.cards[0] = {16, 32, 8, 4};
        cards.cards[3] = {300, 2, 5, 6};
        const auto record = MakeSurfaceCacheObjectRecord(object, cards);
        // World (3, 2, 3) is local (1, 0, 0): the rows are the inverse transform.
        const glm::vec4 world(3.0f, 2.0f, 3.0f, 1.0f);
        const glm::vec3 local(glm::dot(record.worldToLocal[0], world), glm::dot(record.worldToLocal[1], world),
                              glm::dot(record.worldToLocal[2], world));
        Require(glm::length(local - glm::vec3(1.0f, 0.0f, 0.0f)) < 1e-5f, "the record maps world to local");
        Require(std::abs(record.boxMin.w - 0.5f) < 1e-6f, "w holds local units per world unit");
        Require(record.cards[0].x == (16u | (32u << 16)) && record.cards[0].y == (8u | (4u << 16)), "face 0 in xy");
        Require(record.cards[1].z == (300u | (2u << 16)) && record.cards[1].w == (5u | (6u << 16)), "face 3 in zw");
        Require(record.cards[0].z == 0 && record.cards[2] == glm::uvec4(0u), "faces without cards are zero");
        std::cout << "PASS object record\n";
    }

    void CheckGrid()
    {
        CardResidency::Settings settings;
        settings.atlasSize = 512;
        settings.maxNewObjectsPerFrame = 8;
        CardResidency residency(settings);
        residency.BeginFrame();
        Require(residency.RequestCards(Box(1, {2, 2, 2})) && residency.RequestCards(Box(2, {2, 2, 2})) &&
                    residency.RequestCards(Box(3, {2, 2, 2})),
                "three resident objects");
        residency.EndFrame();
        const auto at = [](std::uint64_t key, glm::vec3 position)
        {
            SurfaceCacheObject object;
            object.key = key;
            object.model = glm::translate(glm::mat4(1.0f), position);
            object.boxMin = glm::vec3(-1.0f);
            object.boxSize = glm::vec3(2.0f);
            return object;
        };
        // An object in one chunk, one straddling a chunk boundary, one outside the grid, one not resident.
        const std::vector<SurfaceCacheObject> objects{at(1, {-3.0f, 0.5f, 0.5f}), at(2, {4.0f, 1.0f, 1.0f}),
                                                      at(3, {100.0f, 0.0f, 0.0f}), at(9, {0.0f, 0.0f, 0.0f})};
        SurfaceCacheGridContents contents;
        BuildSurfaceCacheGrid(objects, residency, glm::vec3(0.0f), 16.0f, 4, 0.0f, contents);
        Require(contents.layout.chunksPerAxis == 4 && contents.layout.chunkSize == 4.0f &&
                    contents.layout.origin == glm::vec3(-8.0f),
                "a 4^3 grid of 4 m chunks centred on the camera");
        Require(contents.objects.size() == 2, "only resident objects inside the grid are recorded");
        const auto list = [&](glm::ivec3 chunk)
        {
            const std::size_t cell = (std::size_t(chunk.z) * 4 + chunk.y) * 4 + chunk.x;
            const auto offset = contents.data[cell * 2], count = contents.data[cell * 2 + 1];
            return std::vector<std::uint32_t>(contents.data.begin() + offset, contents.data.begin() + offset + count);
        };
        // Object 1 spans x -4..-2, y and z -0.5..1.5: chunk x 1, y and z 1..2.
        Require(list({1, 1, 1}) == std::vector<std::uint32_t>{0} && list({1, 2, 2}) == std::vector<std::uint32_t>{0},
                "an object lists in every chunk it overlaps");
        Require(list({0, 1, 1}).empty(), "and in no other");
        // Object 2 spans x 3..5: chunks x 2 and 3.
        Require(list({2, 2, 2}) == std::vector<std::uint32_t>{1} && list({3, 2, 2}) == std::vector<std::uint32_t>{1},
                "a box across a chunk boundary lists in both");
        Require(contents.busiestChunk == 1, "no chunk holds two objects");
        // A margin widens boxes: object 1 then reaches chunk x 0.
        BuildSurfaceCacheGrid(objects, residency, glm::vec3(0.0f), 16.0f, 4, 0.5f, contents);
        Require(list({0, 1, 1}) == std::vector<std::uint32_t>{0}, "the margin widens the box");
        std::cout << "PASS lookup grid\n";
    }

    void CheckSlabRegion()
    {
        std::uint64_t voxels = 0;
        for (std::uint32_t slab = 0; slab < 3; ++slab)
        {
            const auto region = VctSlabRegion(slab, 3, 64);
            Require(region.origin.z == 64u * slab / 3 && region.extent.x == 64 && region.extent.y == 64, "slabs tile z");
            voxels += region.VoxelCount();
        }
        Require(voxels == 64ull * 64 * 64, "the slabs cover the cascade once");
        Require(VctSlabRegion(4, 3, 64).origin.z == VctSlabRegion(1, 3, 64).origin.z, "slabs wrap");
        Require(VctSlabRegion(0, 100, 8).extent.z == 1 && VctSlabRegion(0, 1, 0).VoxelCount() == 0, "slab limits");
        std::cout << "PASS slab region\n";
    }
}

int main()
{
    try
    {
        CheckCardSizing();
        CheckAllocator();
        CheckResidency();
        CheckRepackMoves();
        CheckFailedRepackBackoff();
        CheckDisplacement();
        CheckObjectBoxes();
        CheckCardToWorld();
        CheckRelightSchedule();
        CheckObjectRecord();
        CheckGrid();
        CheckSlabRegion();
        std::cout << "PASS surface cache\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
