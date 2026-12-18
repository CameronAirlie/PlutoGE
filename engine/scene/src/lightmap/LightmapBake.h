#pragma once

// The lightmap stage of a scene bake: which static draws get texels, where they go in the atlas, and what each
// texel holds (render::LightmapEncoding: irradiance and shadow mask, and the optional sky visibility and
// directionality layers). Runs on the bake's background thread over the
// prepared snapshot (bake/BakeKernel.h); never touches the scene. See docs/BAKED_LIGHTING.md.

#include "../bake/BakeKernel.h"
#include "PlutoGE/render/SkylinePacker.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace PlutoGE::scene::lightmap
{
    // One lightmapped draw: its triangles in the bake snapshot and its UV2 footprint.
    struct LightmapTarget
    {
        LightmapKey key;
        std::uint32_t group = 0; // bake::BakeTriangle::lightmapGroup: the atlas it goes into
        std::string name;
        std::vector<std::uint32_t> triangles;
        double worldArea = 0.0;
        double uvArea = 0.0;
        glm::vec2 uvMin{0.0f};
        glm::vec2 uvMax{0.0f};
        float texelScale = 1.0f; // MeshComponent Lightmap Scale
    };

    struct LightmapTargetReport
    {
        // Static mesh draws skipped: no lightmap UVs, or UVs a bake cannot use (outside [0,1], no area).
        std::vector<std::string> withoutUvs;
        std::vector<std::string> unusableUvs;
        // Their entities, for the scene's own draws (a streamed section's are not in the scene being baked).
        std::vector<EntityID> withoutUvEntities;
        std::vector<EntityID> unusableUvEntities;
    };

    // Groups static mesh triangles by draw (lightmap group, entity, submesh). Terrain and foliage triangles, and meshes whose Lightmap
    // Scale is 0, occlude and bounce light but are not lightmapped.
    std::vector<LightmapTarget> CollectTargets(const std::vector<bake::BakeTriangle> &triangles, LightmapTargetReport &report);

    struct LightmapPlacement
    {
        render::PackPosition origin; // first texel inside the padding, on page rect.page
        render::PackSize size;       // texels, padding excluded
        render::LightmapRect rect;
        // Texels per metre this draw got: the layout's density times its Lightmap Scale, lower when it was capped.
        float texelsPerUnit = 0.0f;
        // The draw would have been wider than kMaxTargetAtlasFraction of the atlas, so its own density was lowered.
        bool capped = false;
    };

    struct LightmapLayout
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;   // per page: every page has the same size (one texture array)
        std::uint32_t pages = 1;
        float texelsPerUnit = 0.0f; // after fitting the atlas budget
        std::vector<LightmapPlacement> placements; // parallel to the targets
    };

    // Largest share of the atlas's width or height one draw may take. A larger draw (a ground plane kilometres wide)
    // is capped and loses density alone, instead of lowering every other draw's density until it fits.
    inline constexpr float kMaxTargetAtlasFraction = 0.25f;

    // Sizes every target from its world area at the requested density and packs them; caps draws wider than
    // kMaxTargetAtlasFraction of maxAtlasSize. What fits one page gets a page shrunk to it, as before pages existed;
    // otherwise draws fill pages of maxAtlasSize, up to maxPages, and only then is the density lowered.
    std::optional<LightmapLayout> LayoutTargets(const std::vector<LightmapTarget> &targets, const LightmapBakeSettings &settings);

    struct LightmapBakeInput
    {
        const std::vector<bake::BakeTriangle> *triangles = nullptr;
        const bake::BakeAccelerationStructure *acceleration = nullptr;
        const bake::TextureCache *textures = nullptr;
        const bake::BakeEnvironment *environment = nullptr;
        // Mixed and Baked lights: every one lights bounces; Baked ones also light texels directly.
        const std::vector<bake::BakeLight> *lights = nullptr;
        // The light whose static shadows the atlas' alpha holds (an index into lights), or -1.
        int shadowMaskLight = -1;
        LightmapBakeSettings settings;
    };

    struct LightmapProgress
    {
        std::atomic<std::size_t> completedTexels{0};
        std::atomic<std::size_t> totalTexels{0};
    };

    // Rasterises every target's triangles into its texels, integrates them and filters the result.
    render::LightmapAtlas BakeAtlas(const std::vector<LightmapTarget> &targets, const LightmapLayout &layout,
                                    const LightmapBakeInput &input, const std::shared_ptr<std::atomic<bool>> &cancel,
                                    LightmapProgress *progress = nullptr);
}
