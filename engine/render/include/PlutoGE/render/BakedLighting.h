#pragma once

#include <algorithm>
#include <cstdint>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <memory>
#include <vector>

// Baked lighting vocabulary shared by the scene (authoring, baking) and the renderer (sampling): how a light takes
// part in baked lighting, where a draw's texels live in the lightmap atlas, and the atlas itself. See
// docs/BAKED_LIGHTING.md.
namespace PlutoGE::render
{
    // How a light takes part in baked lighting. Only consulted while the scene's lighting is Baked and a bake is
    // loaded; otherwise every light renders in realtime. Serialized by value: append new modes only.
    enum class LightBakeMode : std::uint8_t
    {
        // Realtime direct light and shadows; contributes nothing to the bake.
        Realtime,
        // Realtime direct light and shadows; its bounce (and, for the first directional light, its static shadow
        // mask) is baked. Dynamic objects keep casting realtime shadows.
        Mixed,
        // Direct and indirect light are baked: lightmaps on static surfaces, the ambient volume on dynamic ones. No
        // realtime cost and no realtime shadows.
        Baked,
    };

    [[nodiscard]] constexpr bool ContributesToBake(LightBakeMode mode) noexcept { return mode != LightBakeMode::Realtime; }

    // A baked sun shadow (the lightmap's mask, the probes' sun visibility) matches the sun while the cosine between
    // the sun's direction now and at bake time stays above this: about one degree.
    inline constexpr float kBakedSunDirectionTolerance = 0.99985f;
    [[nodiscard]] inline bool SameBakedSunDirection(const glm::vec3 &current, const glm::vec3 &baked) noexcept
    {
        const float lengths = glm::length(current) * glm::length(baked);
        return lengths > 0.0f && glm::dot(current, baked) / lengths > kBakedSunDirectionTolerance;
    }

    // The texels a draw's secondary UVs map to: page UV = uv2 * scale + offset, on atlas page `page`. A zero scale
    // means the draw is not lightmapped.
    struct LightmapRect
    {
        glm::vec2 scale{0.0f};
        glm::vec2 offset{0.0f};
        std::uint32_t page = 0;
        // The draw is a static mesh, which a bake lightmaps when it has lightmap UVs (MeshComponent sets it whether or
        // not the draw has texels yet). Not stored with the bake: the Lightmap Coverage debug view uses it to mark
        // static meshes missing from the bake.
        bool staticReceiver = false;
        [[nodiscard]] bool IsValid() const noexcept { return scale.x > 0.0f && scale.y > 0.0f; }
        // The draw's object constant (LightmapSampling.slang lightmapCoordinate): scale and offset when lightmapped,
        // the page added to the U offset; otherwise zero, with z -1 for a static receiver. A draw's texels lie inside
        // its page's padding, so the integer part of the coordinate is the page and the fraction the page UV, and the
        // draw records keep their size.
        [[nodiscard]] glm::vec4 Packed() const noexcept
        {
            return IsValid() ? glm::vec4(scale, offset.x + float(page), offset.y)
                             : glm::vec4(0.0f, 0.0f, staticReceiver ? -1.0f : 0.0f, 0.0f);
        }
        bool operator==(const LightmapRect &) const = default;
    };

    // What an atlas texel holds. Serialized by value: append new encodings only.
    enum class LightmapEncoding : std::uint32_t
    {
        // RGB: cosine-weighted mean incident radiance (irradiance / pi) from baked sources: every Mixed and Baked
        // light's bounce, the Baked lights' direct light, sky and emission. A: the static shadow mask of the first
        // Mixed directional light (1 lit, 0 shadowed); 1 where there is none.
        IrradianceShadowMask = 1,
        // How much of the sky the texel sees, by direction, for occluding sky reflections and relighting reflection
        // captures without the ambient volumes: visibility(d) = a + dot(rgb, d), the cosine-convolved L1 form
        // SkyVisibilityAccumulator (SkyIrradiance.h) gives the probes. Below the surface counts as blocked.
        SkyVisibility = 2,
        // Where the baked light comes from, so normal maps and detail normals pick it up (LightmapDirectionality::
        // DominantDirection). rgb: the luminance-weighted mean direction of the light the IrradianceShadowMask layer
        // holds (|v| <= 1: short where light arrives from many sides). a: the response f(n_bake) = 0.5 + 0.5 dot(n_bake,
        // v) at the normal the texel was baked with. A surface's radiance is the stored radiance times f(n) / a, so an
        // unperturbed normal renders exactly as without the layer.
        Directionality = 3,
    };

    // How much of the incoming light's direction a bake keeps (LightmapBakeSettings::directionality). Serialized by
    // value: append new modes only. Per-channel L1 spherical harmonics would be a further mode with its own encoding.
    enum class LightmapDirectionality : std::uint8_t
    {
        // One value per texel: normal maps see flat baked light.
        None,
        // Adds the Directionality layer: one dominant direction for all colours.
        DominantDirection,
    };

    // The Directionality layer's response at `normal` relative to the baked normal (stored, the layer's texel): the
    // factor LightmapSampling.slang applies to the baked radiance. The guard keeps filtered texels at chart seams sane.
    [[nodiscard]] inline float LightmapDirectionalResponse(const glm::vec4 &stored, const glm::vec3 &normal) noexcept
    {
        return (0.5f + 0.5f * glm::dot(normal, glm::vec3(stored))) / std::max(stored.w, 0.25f);
    }

    // One quantity over the whole atlas: RGBA texels, half floats, row-major from the top-left texel (UV (0,0)), page
    // after page.
    struct LightmapLayer
    {
        LightmapEncoding encoding = LightmapEncoding::IrradianceShadowMask;
        std::vector<std::uint16_t> texels; // width * height * pages * 4 half floats
    };

    // The most pages one atlas may have (BakedLightingComponent's Max Atlas Pages, the file's limit).
    inline constexpr std::uint32_t kMaxLightmapPages = 64;

    // The lightmap: `pages` pages of width x height texels. Every layer covers every page and shares the charts (each
    // draw's LightmapRect names its page and addresses all layers there). The first layer is always
    // IrradianceShadowMask; others are optional, at most one per encoding. The renderer uploads one texture array
    // slice per page and layer (StackLightmapLayers, LightmapSampling.slang lightmapLayerCoordinate).
    struct LightmapAtlas
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t pages = 1;
        std::vector<LightmapLayer> layers;

        // Half floats in one page of one layer.
        [[nodiscard]] std::size_t PageValues() const noexcept { return std::size_t(width) * height * 4u; }

        [[nodiscard]] const LightmapLayer *Find(LightmapEncoding encoding) const noexcept
        {
            for (const auto &layer : layers)
                if (layer.encoding == encoding)
                    return &layer;
            return nullptr;
        }
        [[nodiscard]] bool IsValid() const noexcept
        {
            if (width == 0 || height == 0 || pages == 0 || pages > kMaxLightmapPages || layers.empty() ||
                layers.front().encoding != LightmapEncoding::IrradianceShadowMask)
                return false;
            for (std::size_t index = 0; index < layers.size(); ++index)
            {
                if (layers[index].texels.size() != PageValues() * pages)
                    return false;
                for (std::size_t other = 0; other < index; ++other)
                    if (layers[other].encoding == layers[index].encoding)
                        return false;
            }
            return true;
        }
    };

    // Where each encoding sits among a page's slices of the renderer's atlas texture array, so shaders address layers
    // by constant. Append new encodings; an atlas without one leaves its slot out and the frame says so.
    inline constexpr LightmapEncoding LightmapLayerOrder[] = {LightmapEncoding::IrradianceShadowMask,
                                                             LightmapEncoding::SkyVisibility,
                                                             LightmapEncoding::Directionality};

    // An atlas as the renderer uploads it: one texture array slice per page and layer, page after page, each page's
    // layers in LightmapLayerOrder (slice = page * layerCount + layer), and where each optional layer landed (-1 when
    // the atlas has none).
    struct StackedLightmapAtlas
    {
        std::vector<std::uint16_t> texels;
        std::uint32_t layerCount = 0; // per page
        std::uint32_t pages = 0;
        int skyVisibilityLayer = -1;
        int directionalityLayer = -1;
        [[nodiscard]] std::uint32_t SliceCount() const noexcept { return layerCount * pages; }
    };
    [[nodiscard]] inline StackedLightmapAtlas StackLightmapLayers(const LightmapAtlas &atlas)
    {
        StackedLightmapAtlas stacked;
        if (!atlas.IsValid())
            return stacked;
        std::vector<const LightmapLayer *> ordered;
        for (const auto encoding : LightmapLayerOrder)
            if (const auto *layer = atlas.Find(encoding))
            {
                if (encoding == LightmapEncoding::SkyVisibility)
                    stacked.skyVisibilityLayer = static_cast<int>(ordered.size());
                else if (encoding == LightmapEncoding::Directionality)
                    stacked.directionalityLayer = static_cast<int>(ordered.size());
                ordered.push_back(layer);
            }
        stacked.layerCount = static_cast<std::uint32_t>(ordered.size());
        stacked.pages = atlas.pages;
        const std::size_t pageValues = atlas.PageValues();
        stacked.texels.reserve(pageValues * stacked.SliceCount());
        for (std::uint32_t page = 0; page < atlas.pages; ++page)
            for (const auto *layer : ordered)
            {
                const auto first = layer->texels.begin() + static_cast<std::ptrdiff_t>(pageValues * page);
                stacked.texels.insert(stacked.texels.end(), first, first + static_cast<std::ptrdiff_t>(pageValues));
            }
        return stacked;
    }

    // The texel an atlas without a layer reads as: no baked light; the whole sky visible; directionality whose
    // response is 1 at every normal (LightmapDirectionalResponse with a zero direction and a 0.5 baked response).
    [[nodiscard]] inline glm::vec4 NeutralLightmapTexel(LightmapEncoding encoding) noexcept
    {
        switch (encoding)
        {
        case LightmapEncoding::SkyVisibility: return {0.0f, 0.0f, 0.0f, 1.0f};
        case LightmapEncoding::Directionality: return {0.0f, 0.0f, 0.0f, 0.5f};
        default: return {0.0f, 0.0f, 0.0f, 1.0f};
        }
    }

    // One slot of the renderer's lightmap texture array and the atlas page that fills it.
    struct LightmapResidentPage
    {
        std::shared_ptr<const LightmapAtlas> atlas; // null: a free slot
        std::uint32_t page = 0;
        // Unique to this assignment of the slot, so the renderer uploads a slot only when what it holds changed.
        std::uint64_t serial = 0;
    };

    // Every lightmap page resident now: the scene's own bake and those of the streamed sections loaded with it
    // (BakedLightingComponent, docs/BAKED_LIGHTING.md "Streamed sections"). Slots are width x height texels; a smaller
    // page sits at a slot's top-left corner and its draws' rects are scaled to the slot (LightmapRectInSlot). The
    // renderer uploads one texture array slice per slot and layer: slice = slot * layers.size() + layer.
    struct LightmapResidency
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<LightmapEncoding> layers; // every slot's layers, in LightmapLayerOrder; IrradianceShadowMask first
        std::vector<LightmapResidentPage> slots;

        [[nodiscard]] int LayerIndex(LightmapEncoding encoding) const noexcept
        {
            for (std::size_t index = 0; index < layers.size(); ++index)
                if (layers[index] == encoding)
                    return static_cast<int>(index);
            return -1;
        }
        [[nodiscard]] bool IsValid() const noexcept
        {
            return width > 0 && height > 0 && !layers.empty() && layers.front() == LightmapEncoding::IrradianceShadowMask &&
                   !slots.empty();
        }
        // Half floats in one slice.
        [[nodiscard]] std::size_t SliceValues() const noexcept { return std::size_t(width) * height * 4u; }
    };

    // A rect baked against a page of pageWidth x pageHeight texels, moved to a slot of the residency's size starting
    // at `firstSlot`. The page's top-left texels stay where they were, so texel centres keep their positions.
    [[nodiscard]] inline LightmapRect LightmapRectInSlot(LightmapRect rect, std::uint32_t pageWidth, std::uint32_t pageHeight,
                                                         std::uint32_t slotWidth, std::uint32_t slotHeight,
                                                         std::uint32_t firstSlot) noexcept
    {
        if (!rect.IsValid() || slotWidth == 0 || slotHeight == 0)
            return rect;
        const glm::vec2 ratio(float(pageWidth) / float(slotWidth), float(pageHeight) / float(slotHeight));
        if (ratio != glm::vec2(1.0f))
        {
            rect.scale *= ratio;
            rect.offset *= ratio;
        }
        rect.page += firstSlot;
        return rect;
    }

    // One slot's slices, one per residency layer: the page's texels at the top-left, layers its atlas lacks neutral
    // (NeutralLightmapTexel), and zero outside the page. A free slot is all zero.
    [[nodiscard]] inline std::vector<std::uint16_t> StackLightmapSlot(const LightmapResidency &residency, std::uint32_t slot)
    {
        std::vector<std::uint16_t> texels(residency.SliceValues() * residency.layers.size(), 0);
        if (slot >= residency.slots.size() || !residency.slots[slot].atlas)
            return texels;
        const auto &resident = residency.slots[slot];
        const auto &atlas = *resident.atlas;
        if (!atlas.IsValid() || resident.page >= atlas.pages || atlas.width > residency.width || atlas.height > residency.height)
            return texels;
        const std::size_t rowValues = std::size_t(atlas.width) * 4u;
        for (std::size_t index = 0; index < residency.layers.size(); ++index)
        {
            auto *slice = texels.data() + residency.SliceValues() * index;
            if (const auto *layer = atlas.Find(residency.layers[index]))
            {
                const auto *page = layer->texels.data() + atlas.PageValues() * resident.page;
                for (std::uint32_t row = 0; row < atlas.height; ++row)
                    std::copy_n(page + rowValues * row, rowValues, slice + std::size_t(residency.width) * 4u * row);
                continue;
            }
            const glm::vec4 neutral = NeutralLightmapTexel(residency.layers[index]);
            const std::uint16_t halves[4] = {glm::packHalf1x16(neutral.x), glm::packHalf1x16(neutral.y), glm::packHalf1x16(neutral.z),
                                             glm::packHalf1x16(neutral.w)};
            for (std::uint32_t row = 0; row < atlas.height; ++row)
                for (std::uint32_t column = 0; column < atlas.width; ++column)
                    std::copy_n(halves, 4, slice + (std::size_t(residency.width) * row + column) * 4u);
        }
        return texels;
    }
}
