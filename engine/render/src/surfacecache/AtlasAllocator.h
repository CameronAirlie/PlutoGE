#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    // A rectangle of a square atlas, in texels.
    struct AtlasRect
    {
        std::uint16_t x = 0, y = 0, width = 0, height = 0;
        [[nodiscard]] bool Valid() const noexcept { return width != 0 && height != 0; }
        [[nodiscard]] std::uint32_t Area() const noexcept { return std::uint32_t(width) * height; }
        auto operator<=>(const AtlasRect &) const = default;
    };

    // Packs rectangles into a square atlas and takes them back (the surface cache's cards). A shelf allocator: the
    // atlas is cut into horizontal shelves, each as tall as one height class, and a shelf holds rectangles of its class
    // side by side. Freed spans merge with their neighbours, and an empty shelf returns its rows to the atlas, so cards
    // that come and go as the camera moves do not fragment it for good. Heights are rounded up to classes (8, 16, 24,
    // 32, 48, 64, 96, 128, 192, then multiples of 64), wasting at most a third of a shelf's height; Repack plans a
    // compaction when that waste or scattered free spans keep a rectangle from fitting.
    class AtlasAllocator
    {
    public:
        explicit AtlasAllocator(std::uint32_t size = 0) { Reset(size); }
        // Empties the atlas and sets its side, in texels.
        void Reset(std::uint32_t size);
        // A free rectangle of exactly this size, or none when the atlas has no room for it.
        [[nodiscard]] std::optional<AtlasRect> Allocate(std::uint32_t width, std::uint32_t height);
        // Returns a rectangle Allocate gave. Freeing one twice, or one it did not give, is ignored.
        void Free(const AtlasRect &rect);

        [[nodiscard]] std::uint32_t Size() const noexcept { return m_size; }
        [[nodiscard]] std::uint64_t UsedTexels() const noexcept { return m_used; }
        [[nodiscard]] std::uint64_t TotalTexels() const noexcept { return std::uint64_t(m_size) * m_size; }
        [[nodiscard]] float Usage() const noexcept { return m_size ? float(double(m_used) / double(TotalTexels())) : 0.0f; }
        [[nodiscard]] std::size_t ShelfCount() const noexcept { return m_shelves.size(); }
        // The shelf height a rectangle of `height` occupies.
        [[nodiscard]] static std::uint32_t ShelfHeight(std::uint32_t height) noexcept;

        // Where each of `live` would go if the atlas were packed again from empty (tallest first), in the same order;
        // none when they do not all fit. The caller copies each rectangle's contents to its new place, then Adopt()s.
        [[nodiscard]] static std::optional<std::vector<AtlasRect>> Repack(std::uint32_t size, std::span<const AtlasRect> live);
        // Replaces the allocations with `rects`, which Repack produced for this atlas size.
        void Adopt(std::span<const AtlasRect> rects);

    private:
        struct Span
        {
            std::uint32_t start = 0, length = 0;
        };
        struct Shelf
        {
            std::uint32_t height = 0;
            std::vector<Span> free; // by start, merged
            std::uint32_t usedWidth = 0;
        };

        [[nodiscard]] std::optional<AtlasRect> AllocateIn(std::uint32_t y, Shelf &shelf, std::uint32_t width, std::uint32_t height);
        [[nodiscard]] std::optional<std::uint32_t> OpenShelf(std::uint32_t height);
        static void Release(std::vector<Span> &spans, Span span);

        std::uint32_t m_size = 0;
        std::uint64_t m_used = 0;
        std::map<std::uint32_t, Shelf> m_shelves; // by top row
        std::vector<Span> m_freeRows;              // rows no shelf holds, by start, merged
        // Shelf heights and widths Allocate found no room for since space was last freed (Free, Reset). Allocations
        // only take space (a shelf they open is of a class below every failed one, which had no free rows), so a
        // request at least that wide and of that class or taller fails too: with a full atlas, each such request would
        // otherwise search every shelf. Pairs no other pair implies.
        struct Failure
        {
            std::uint32_t shelfHeight = 0, width = 0;
        };
        std::vector<Failure> m_failures;
    };
}
