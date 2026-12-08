#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Sun occlusion beyond the shadow maps' reach (docs/DISTANT_SHADOWS.md). Shadow maps cover the casters near the camera;
// past their distance a low sun behind a ridge or over a forest would light everything. Coarse world-space layers stand
// in for them there, each read with a handful of texel fetches:
//
//   - the terrain layer: per texel, the height below which something sunward (terrain, and forest canopies seen as
//     solid) hides the sun, and the ground height. Surfaces (SunOcclusion.slang), volumetric fog, water and scattering
//     particles (DirectionalVolumeShadow.slang) read it.
//   - the canopy layer: forests as a porous slab over the ground, dimming the sun and sky for what lies in and under
//     them by the path's length through the leaves (Beer-Lambert).
//
// Both are recomputed only when what they summarise changes (SunOcclusionBuilder.h). A new layer adds its own struct
// here, a builder beside the others, a texture binding and a term in SunOcclusion.slang.
namespace PlutoGE::render
{
    // A square world-space grid over XZ. Texel (x, z) covers origin + [x, x + 1) x [z, z + 1) texels; rows run along +Z.
    struct SunOcclusionGrid
    {
        glm::vec2 origin{0.0f}; // world XZ of texel (0, 0)'s corner
        float extent = 0.0f;    // world size of the square
        int resolution = 0;     // texels per side

        [[nodiscard]] bool Valid() const noexcept { return resolution > 0 && extent > 0.0f; }
        [[nodiscard]] float TexelSize() const noexcept { return resolution > 0 ? extent / static_cast<float>(resolution) : 0.0f; }
        [[nodiscard]] std::size_t TexelCount() const noexcept
        {
            return resolution > 0 ? static_cast<std::size_t>(resolution) * static_cast<std::size_t>(resolution) : 0u;
        }
        bool operator==(const SunOcclusionGrid &) const = default;
    };

    // A texel without anything under it. Finite, so filtering stays finite; far below any receiver.
    inline constexpr float kSunOcclusionNoHeight = -1.0e6f;

    // The terrain layer. Per texel: x the occluder height (ComputeSunOccluderHeights; receivers below it are in shadow),
    // y the ground height (kSunOcclusionNoHeight off the terrain), z and w the ground's slope along X and Z
    // (ComputeGroundSlopes), so a vertex stage reads the ground's normal in one fetch.
    //
    // `horizons`, when present, holds each texel's sky horizon (EncodeSkyHorizon) for terrain sky occlusion. It changes
    // only with the ground and the canopy, not with the sun. The renderer uploads it beside the texels, as the right
    // half of one texture twice as wide (SunOcclusion.slang terrainSkyHorizonTexel).
    struct TerrainSunOcclusion
    {
        SunOcclusionGrid grid;
        std::vector<glm::vec4> texels;
        std::shared_ptr<const std::vector<glm::vec4>> horizons;
        std::uint64_t revision = 0; // changes whenever the texels or the horizons do

        [[nodiscard]] bool Valid() const noexcept { return grid.Valid() && texels.size() == grid.TexelCount(); }
        [[nodiscard]] bool HasHorizons() const noexcept { return horizons && horizons->size() == texels.size(); }
    };

    // Terrain sky occlusion (docs/DISTANT_SHADOWS.md): how much of the sky the terrain around a point hides. Inside a
    // valley the opposite walls fill the lower sky, so the floor and the walls receive less sky light, and some light
    // reflected by the walls instead. GI probes capture this near the camera; past their reach this horizon does.
    //
    // Per texel: the elevation of the horizon in kSkyHorizonDirections directions (direction k at azimuth k * 45 degrees
    // from +X toward +Z), seen from the texel's base (its ground, raised to a wood's solid canopy as for the sun
    // sweep: the canopy layer already dims what lies inside the wood), and how high the horizon rises above that base
    // on average, so a receiver raised above the base sees over it.
    inline constexpr int kSkyHorizonDirections = 8;
    // How far the horizon search reaches, in texels.
    inline constexpr int kSkyHorizonReach = 256;

    struct SkyHorizon
    {
        // Sine of the horizon's elevation per direction (0 where nothing rises above the base).
        std::array<float, kSkyHorizonDirections> sine{};
        // Mean height of the horizon above the base over the directions where it rises, in metres.
        float rise = 0.0f;
        // The base's world height (kSunOcclusionNoHeight off the terrain).
        float base = kSunOcclusionNoHeight;
    };

    // The horizons of a height grid laid out as for ComputeSunOccluderHeights (the sun sweep's input: ground raised by
    // solid canopy), encoded with EncodeSkyHorizon. Marches each direction out to kSkyHorizonReach texels with steps
    // that grow with distance, reading the highest height over the span since the previous step from sliding-window
    // maxima, so that a ridge between two samples is not missed.
    [[nodiscard]] std::vector<glm::vec4> ComputeSkyHorizons(std::span<const float> heights, int resolution, float cellSize);

    // One texel of the layer's horizon half: x, y and z hold three bytes each (integers below 2^24, exact in a float):
    // the eight sines quantised to 1/255, then the rise as 4 sqrt(rise / cellSize) (up to about 4,000 texels high);
    // w the base height.
    [[nodiscard]] glm::vec4 EncodeSkyHorizon(const SkyHorizon &horizon, float cellSize) noexcept;
    [[nodiscard]] SkyHorizon DecodeSkyHorizon(const glm::vec4 &texel, float cellSize) noexcept;

    // The share (0..1) of the cosine-weighted light a surface facing `normal` receives from above the horizon that the
    // horizon hides, for a receiver `heightAboveBase` metres above the texel's base. Each direction stands for a
    // 45-degree sector whose sky is hidden from the horizon down; flat ground under an even horizon of elevation e loses
    // sin^2 e. The CPU mirror of SunOcclusion.slang terrainSkyBlockedShare, for tests.
    [[nodiscard]] float SkyHorizonBlockedShare(const SkyHorizon &horizon, const glm::vec3 &normal,
                                               float heightAboveBase) noexcept;

    // The canopy layer, on a window of the terrain layer's texels around the foliage. Per texel: x the canopy's top
    // world height, y its extinction per metre (0: no canopy). A receiver at height h under the top crosses
    // (top - h) / sin(elevation) metres of canopy toward the sun.
    struct CanopySunOcclusion
    {
        SunOcclusionGrid grid;
        std::vector<glm::vec2> texels;
        std::uint64_t revision = 0;

        [[nodiscard]] bool Valid() const noexcept { return grid.Valid() && texels.size() == grid.TexelCount(); }
    };

    // The layers a frame reads. Either may be null.
    struct SunOcclusionLayers
    {
        std::shared_ptr<const TerrainSunOcclusion> terrain;
        std::shared_ptr<const CanopySunOcclusion> canopy;
        // Within this distance of the camera the canopy's trees cast realtime shadows themselves (their foliage's
        // shadow distance, capped by the sun's), so the canopy layer fades in from there.
        float canopyShadowReach = 0.0f;
    };

    // Distant shadows on the directional light (scene DirectionalShadowSettings::distant; BasicLighting::distantShadows).
    struct DistantShadowSettings
    {
        // Terrain, and forests seen as solid, shadow surfaces past the shadow distance.
        bool terrain = true;
        // Forest canopies dim the sun and sky for what lies in and under them past their trees' shadow distance.
        bool canopy = true;
        // Scales the canopy's extinction: 0 is clear, 1 a typical conifer wood, up to MaxCanopyDensity.
        float canopyDensity = 1.0f;
        // Foliage shorter than this (metres) is undergrowth, not canopy.
        float canopyMinHeight = 3.0f;
        // 0..1: how far the canopy dims sky light within its trees' own shadow reach, where the layer otherwise leaves
        // surfaces alone (their shadows are in the shadow maps, but nothing there keeps sky light off a forest floor
        // unless GI does). Past the reach the canopy always dims the sky fully. It scales all ambient light, GI's too:
        // lower it where GI already darkens the woods.
        float canopySkyOcclusion = 0.5f;
        // 0..1: distant impostors' shading tilts with the ground's slope, so woods on a slope turned from the sun
        // darken with it (BasicLitImpostor.slang). 0 keeps the trees upright.
        float impostorGroundShading = 0.5f;
        // 0..1: how far the terrain around a surface hides its sky light (SkyHorizon), replacing the hidden sky with
        // light the terrain reflects. GI replaces this near the camera where it covers surfaces; past its reach valleys
        // and the feet of slopes keep the darker, bounced ambient light GI gave them. 0 leaves the sky unoccluded.
        float terrainSkyOcclusion = 1.0f;
        // Texels per side at most; the grid otherwise follows the terrains' finest cell size.
        int resolution = 1024;

        static constexpr float MaxCanopyDensity = 4.0f;
        static constexpr int MinResolution = 64, MaxResolution = 2048;

        // Clamped to the ranges above.
        [[nodiscard]] DistantShadowSettings Sanitized() const noexcept;
        bool operator==(const DistantShadowSettings &) const = default;
    };

    // The occluder heights of a `resolution` x `resolution` grid of heights (row-major, rows along +Z, texel size
    // `cellSize`; kSunOcclusionNoHeight where there is nothing) for a sun in `directionToSun` (world, toward the sun):
    // per texel, the highest height sunward of it, lowered by the sun's rise over the distance. A texel's own height is
    // not its occluder, so a surface at the height grid's level is lit unless something sunward rises above the sun's
    // line. One sweep from the sun's side. A sun at or below the horizon, or straight overhead, occludes nothing (every
    // texel kSunOcclusionNoHeight).
    [[nodiscard]] std::vector<float> ComputeSunOccluderHeights(std::span<const float> heights, int resolution,
                                                               float cellSize, const glm::vec3 &directionToSun);

    // The ground's slope (rise per metre along X, along Z) at each texel of a height grid laid out as for
    // ComputeSunOccluderHeights: central differences, one-sided beside a texel with nothing, and flat where neither
    // neighbour along an axis has a height or the texel itself has none.
    [[nodiscard]] std::vector<glm::vec2> ComputeGroundSlopes(std::span<const float> heights, int resolution, float cellSize);

    // One tree, summarised for the canopy layer: its trunk's world XZ, the world heights of its base and top, and its
    // crown's radius.
    struct CanopyTree
    {
        glm::vec2 position{0.0f};
        float base = 0.0f;
        float top = 0.0f;
        float radius = 0.0f;
    };

    // Trees summed over a rectangle of a grid's texels: crown area, and crown area times base and top height, per texel.
    // Sums add, so separately built coverages (one per foliage component) combine without revisiting their trees.
    class CanopyCoverage
    {
    public:
        struct Cell
        {
            float crownArea = 0.0f;
            float baseArea = 0.0f; // sum of base height x crown area
            float topArea = 0.0f;  // sum of top height x crown area
        };

        CanopyCoverage() = default;
        // The texels `trees` reach in `grid`, empty when they reach none.
        CanopyCoverage(const SunOcclusionGrid &grid, std::span<const CanopyTree> trees);

        [[nodiscard]] bool Empty() const noexcept { return m_cells.empty(); }
        // The texel rectangle: first texel and size.
        [[nodiscard]] glm::ivec2 First() const noexcept { return m_first; }
        [[nodiscard]] glm::ivec2 Size() const noexcept { return m_size; }
        [[nodiscard]] const Cell &At(int x, int z) const noexcept;
        // Adds `other`'s sums over the texels both cover (`other` must lie inside this rectangle).
        void Add(const CanopyCoverage &other);
        // An empty rectangle covering `first` .. `first + size - 1`.
        static CanopyCoverage Window(glm::ivec2 first, glm::ivec2 size);

    private:
        glm::ivec2 m_first{0}, m_size{0};
        std::vector<Cell> m_cells;
    };

    // The canopy texels (CanopySunOcclusion) of a square window `resolution` texels wide starting at coverage.First():
    // window texel (x, z) is the coverage's texel First() + (x, z). A texel's crowns cover `c` of it; light straight down
    // passes the gaps and a crown's own optical depth, so its slab transmits 1 - c (1 - e^-crownDepth) from top to base,
    // spread evenly over its height (extinction scaled by `density`).
    [[nodiscard]] std::vector<glm::vec2> ResolveCanopyTexels(const CanopyCoverage &coverage, int resolution, float texelSize,
                                                             float density);
    // The crowns' vertical optical depth in ResolveCanopyTexels.
    inline constexpr float kCanopyCrownOpticalDepth = 3.0f;

    // The height a texel's canopy adds to the terrain layer's occluders, as forests block grazing light like solid
    // ridges do: its base, raised toward its top by how opaque the canopy is across one texel (kSunOcclusionNoHeight
    // where there is none).
    [[nodiscard]] float CanopyOccluderHeight(const CanopyCoverage::Cell &cell, float texelSize, float density) noexcept;
}
