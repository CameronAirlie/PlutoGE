#pragma once

// Translucency paths a transparent pipeline compiles out (shaders/TranslucencyFeatures.slang). The transparent pass
// shares one fragment shader between plain lit translucency and refractive glass, and the driver allocates registers
// for the heavier of the two. A transparent pipeline therefore receives its draw's translucency features as
// specialisation constants, alongside the surface features (SurfaceFeatures.h), and the driver removes absent paths.
// A feature is absent only when the draw's own data would skip its path anyway, so the image is unchanged.
//
// Adding a path: append a bit below with the next free constant id (12, then 14 upwards; SurfaceFeatures.h holds 0 to
// 11 and 13), declare its constant in TranslucencyFeatures.slang with that id, and decide it in DrawTranslucencyFeatures.

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Types.h"

#include <array>
#include <cstdint>

namespace PlutoGE::render
{
    // One bit per path. A bit's [vk::constant_id] is TranslucencyFeatureConstantIds[bit].
    enum TranslucencyFeature : std::uint32_t
    {
        // Refractive glass: background refraction and blur, screen-space reflections, absorption (kTranslucencyRefraction).
        TranslucencyRefraction = 1u << 0,
        // The frame's DDGI volume lights transparent surfaces (kTranslucencyGlobalIllumination, DDGIForward.slang).
        TranslucencyGlobalIllumination = 1u << 1,
    };
    inline constexpr std::uint32_t TranslucencyFeatureCount = 2;
    inline constexpr std::uint32_t AllTranslucencyFeatures = (1u << TranslucencyFeatureCount) - 1u;
    inline constexpr std::array<std::uint32_t, TranslucencyFeatureCount> TranslucencyFeatureConstantIds{12, 14};

    // What the frame offers every transparent draw.
    struct TranslucencyFrameContext
    {
        // A DDGI volume ran this frame with Transparent Surfaces on (DdgiVolume::ForwardResources).
        bool globalIllumination = false;
    };

    // MaterialConfig's surface types as BasicDraw::surfaceType carries them (BasicLit.slang glassParameters.x).
    inline constexpr std::uint32_t GlassSurfaceType = 1;

    // The paths a transparent draw's shading can take this frame.
    [[nodiscard]] inline std::uint32_t DrawTranslucencyFeatures(const BasicDraw &draw,
                                                                const TranslucencyFrameContext &frame = {}) noexcept
    {
        std::uint32_t features = 0;
        if (draw.surfaceType == GlassSurfaceType)
            features |= TranslucencyRefraction;
        if (frame.globalIllumination)
            features |= TranslucencyGlobalIllumination;
        return features;
    }

    // Specialises the pipeline's shaders to `features`. All features is the general shader, so it adds nothing.
    inline void ApplyTranslucencyFeatures(rhi::GraphicsPipelineDescriptor &descriptor, std::uint32_t features)
    {
        features &= AllTranslucencyFeatures;
        if (features == AllTranslucencyFeatures) return;
        for (std::uint32_t bit = 0; bit < TranslucencyFeatureCount; ++bit)
            descriptor.specializationConstants.push_back({TranslucencyFeatureConstantIds[bit], (features >> bit) & 1u});
    }
}
