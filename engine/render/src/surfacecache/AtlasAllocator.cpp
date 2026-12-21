#include "AtlasAllocator.h"

#include <algorithm>
#include <array>
#include <numeric>

namespace PlutoGE::render
{
    std::uint32_t AtlasAllocator::ShelfHeight(std::uint32_t height) noexcept
    {
        constexpr std::array<std::uint32_t, 9> Classes{8, 16, 24, 32, 48, 64, 96, 128, 192};
        for (const auto value : Classes)
            if (height <= value)
                return value;
        return (height + 63) / 64 * 64;
    }

    void AtlasAllocator::Reset(std::uint32_t size)
    {
        m_size = std::min<std::uint32_t>(size, 0xFFFFu);
        m_used = 0;
        m_shelves.clear();
        m_freeRows.clear();
        m_failures.clear();
        if (m_size)
            m_freeRows.push_back({0, m_size});
    }

    void AtlasAllocator::Release(std::vector<Span> &spans, Span span)
    {
        auto at = std::lower_bound(spans.begin(), spans.end(), span.start,
                                   [](const Span &existing, std::uint32_t start) { return existing.start < start; });
        at = spans.insert(at, span);
        // Merge with the next, then the previous.
        if (const auto next = at + 1; next != spans.end() && at->start + at->length == next->start)
        {
            at->length += next->length;
            spans.erase(next);
        }
        if (at != spans.begin())
            if (const auto previous = at - 1; previous->start + previous->length == at->start)
            {
                previous->length += at->length;
                spans.erase(at);
            }
    }

    std::optional<AtlasRect> AtlasAllocator::AllocateIn(std::uint32_t y, Shelf &shelf, std::uint32_t width, std::uint32_t height)
    {
        // Best fit: the span leaving least behind, so wide spans stay whole for wide rectangles.
        auto best = shelf.free.end();
        for (auto span = shelf.free.begin(); span != shelf.free.end(); ++span)
            if (span->length >= width && (best == shelf.free.end() || span->length < best->length))
                best = span;
        if (best == shelf.free.end())
            return std::nullopt;
        const AtlasRect rect{static_cast<std::uint16_t>(best->start), static_cast<std::uint16_t>(y),
                             static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(height)};
        best->start += width;
        best->length -= width;
        if (best->length == 0)
            shelf.free.erase(best);
        shelf.usedWidth += width;
        m_used += rect.Area();
        return rect;
    }

    std::optional<std::uint32_t> AtlasAllocator::OpenShelf(std::uint32_t height)
    {
        for (auto row = m_freeRows.begin(); row != m_freeRows.end(); ++row)
            if (row->length >= height)
            {
                const auto y = row->start;
                row->start += height;
                row->length -= height;
                if (row->length == 0)
                    m_freeRows.erase(row);
                m_shelves.emplace(y, Shelf{height, {{0, m_size}}, 0});
                return y;
            }
        return std::nullopt;
    }

    std::optional<AtlasRect> AtlasAllocator::Allocate(std::uint32_t width, std::uint32_t height)
    {
        if (width == 0 || height == 0 || width > m_size || height > m_size)
            return std::nullopt;
        const auto shelfHeight = std::min(ShelfHeight(height), m_size);
        if (std::ranges::any_of(m_failures, [&](const Failure &failure)
                                { return failure.shelfHeight <= shelfHeight && failure.width <= width; }))
            return std::nullopt;
        // A shelf of the rectangle's class, then a new one, then the shortest taller shelf with room.
        for (auto &[y, shelf] : m_shelves)
            if (shelf.height == shelfHeight)
                if (auto rect = AllocateIn(y, shelf, width, height))
                    return rect;
        if (const auto y = OpenShelf(shelfHeight))
            return AllocateIn(*y, m_shelves.at(*y), width, height);
        std::optional<std::uint32_t> taller;
        for (auto &[y, shelf] : m_shelves)
            if (shelf.height > shelfHeight && (!taller || shelf.height < m_shelves.at(*taller).height) &&
                std::ranges::any_of(shelf.free, [&](const Span &span) { return span.length >= width; }))
                taller = y;
        if (taller)
            return AllocateIn(*taller, m_shelves.at(*taller), width, height);
        // No shelf of this class or taller has a span this wide, and no free rows are this tall.
        std::erase_if(m_failures, [&](const Failure &failure)
                      { return failure.shelfHeight >= shelfHeight && failure.width >= width; });
        m_failures.push_back({shelfHeight, width});
        return std::nullopt;
    }

    void AtlasAllocator::Free(const AtlasRect &rect)
    {
        const auto found = m_shelves.find(rect.y);
        if (!rect.Valid() || found == m_shelves.end())
            return;
        auto &shelf = found->second;
        // Ignore a span that is already free (a double free) or outside the shelf.
        if (rect.x + rect.width > m_size || shelf.usedWidth < rect.width ||
            std::ranges::any_of(shelf.free, [&](const Span &span)
                                { return rect.x < span.start + span.length && span.start < rect.x + rect.width; }))
            return;
        Release(shelf.free, {rect.x, rect.width});
        m_failures.clear();
        shelf.usedWidth -= rect.width;
        m_used -= rect.Area();
        if (shelf.usedWidth == 0)
        {
            Release(m_freeRows, {found->first, shelf.height});
            m_shelves.erase(found);
        }
    }

    std::optional<std::vector<AtlasRect>> AtlasAllocator::Repack(std::uint32_t size, std::span<const AtlasRect> live)
    {
        std::vector<std::size_t> order(live.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b)
        {
            return live[a].height != live[b].height ? live[a].height > live[b].height : live[a].width > live[b].width;
        });
        AtlasAllocator packed(size);
        std::vector<AtlasRect> placed(live.size());
        for (const auto index : order)
        {
            const auto rect = packed.Allocate(live[index].width, live[index].height);
            if (!rect)
                return std::nullopt;
            placed[index] = *rect;
        }
        return placed;
    }

    void AtlasAllocator::Adopt(std::span<const AtlasRect> rects)
    {
        // Allocate the same sizes in the order Repack placed them: the result is the same placement.
        std::vector<AtlasRect> ordered(rects.begin(), rects.end());
        std::ranges::stable_sort(ordered, [](const AtlasRect &a, const AtlasRect &b)
        {
            return a.height != b.height ? a.height > b.height : a.width > b.width;
        });
        Reset(m_size);
        for (const auto &rect : ordered)
            (void)Allocate(rect.width, rect.height);
    }
}
