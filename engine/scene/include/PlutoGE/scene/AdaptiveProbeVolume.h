#pragma once
// A sparse adaptive probe volume (docs/ADAPTIVE_PROBE_VOLUMES.md): ambient probes in bricks, dense near static
// geometry and sparse in open air, covering a whole level.
//
// Layout. Probes sit on one lattice of spacing `spacing` (the finest) from `origin`. A brick is 4 x 4 x 4 probes spanning
// 3 x 3 x 3 cells; a brick of level l has cells 3^l lattice units wide, so it spans 3^(l+1) units. The volume is a grid
// of top cells, each one brick of the coarsest level (levels - 1) or refined into 27 bricks of the next level down,
// recursively, wherever static geometry is near. Every probe lies on the finest lattice, so neighbouring bricks share
// their border probes and each is baked once.
//
// Each probe keeps what a grid probe keeps (BakedProbeVolume), compactly: nine RGB SH coefficients, sky and sun
// visibility, its offset from the lattice point after relocation, validity, and its 8 x 8 octahedral ray distances,
// all as half floats. Visibility uses distances only (the grids' path for bakes without hit normals).
//
// Streamed sections. Bricks refined only for a streamed section's geometry belong to that section's group and are
// resident only while it is loaded. The node they refine stays in the volume as a fallback brick, drawn while none of
// the group's sections is (AdaptiveProbePaging; the renderer swaps the index entries and pages the probes).
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace PlutoGE::assets
{
    class Project;
}

namespace PlutoGE::scene
{
    inline constexpr int kAdaptiveProbeBrickProbes = 4; // probes per brick axis
    inline constexpr int kAdaptiveProbeBrickCells = 3;  // cells per brick axis
    inline constexpr int kAdaptiveProbeMaxLevels = 4;
    inline constexpr std::size_t kAdaptiveProbeMaxCount = std::size_t(1) << 21;
    // RGBA16F texels per probe, in the GPU's order (AdaptiveProbeSampling.slang):
    //   0-8   SH coefficient 0-8 RGB; .w: 0-3 sky visibility (share, x, y, z gradient), 4 sun visibility,
    //         5-7 offset from the lattice point (world units), 8 validity (1 or 0)
    //   9-24  the 64 ray distances, four a texel, in the grids' octahedral order (u + v * 8)
    inline constexpr std::uint32_t kAdaptiveProbeTexels = 25;
    // Words per brick in the index stream: lattice x, y, z, level, then its 64 probe indices (i + 4 * (j + 4 * k)).
    inline constexpr std::uint32_t kAdaptiveProbeBrickRecord = 4 + 64;
    inline constexpr std::uint32_t kAdaptiveProbeBrickMask = (1u << 30) - 1u;
    inline constexpr std::uint32_t kAdaptiveProbeNoBrick = 0xFFFFFFFFu;

    struct AdaptiveProbeBrick
    {
        glm::ivec3 lattice{0}; // its first probe, in finest-lattice units
        int level = 0;
        // -1: always resident. Otherwise an index into AdaptiveProbeVolume::groups: with `fallback` the brick is drawn
        // while none of the group's sections is loaded, without it while one is.
        std::int32_t group = -1;
        bool fallback = false;
    };

    // Streamed sections whose geometry alone refined some bricks (indices into AdaptiveProbeVolume::sections).
    struct AdaptiveProbeGroup
    {
        std::vector<std::uint32_t> sections;
    };

    // One probe's data, unpacked.
    struct AdaptiveProbe
    {
        glm::vec3 offset{0.0f}; // relocation from the lattice point
        bool valid = false;
        std::array<glm::vec3, 9> sh{};
        glm::vec4 skyVisibility{0.0f, 0.0f, 0.0f, 0.0f}; // xyz gradient, w share (render/SkyIrradiance.h)
        float sunVisibility = 1.0f;
        std::array<float, 64> distances{};
    };

    struct AdaptiveProbeVolume
    {
        glm::vec3 origin{0.0f};
        glm::vec3 size{1.0f}; // the box it covers, from origin; the top cells may reach past it
        float spacing = 1.0f; // the finest lattice spacing
        int levels = 1;
        glm::ivec3 topResolution{0};
        // As BakedProbeVolume: non-zero when the sky was left out of the SH for the renderer to add live.
        float skyIrradianceScale = 0.0f;
        bool hasSkyVisibility = false;
        bool hasSunVisibility = false;
        glm::vec3 sunVisibilityDirection{0.0f};
        // Authoring settings mirrored from the component, not bake output.
        float blendDistance = 1.0f;
        float reflectionOcclusion = 1.0f;

        // The streamed sections (Baked Lighting's Streamed Sections references) the groups name.
        std::vector<std::string> sections;
        std::vector<AdaptiveProbeGroup> groups;

        std::vector<AdaptiveProbeBrick> bricks;
        std::vector<std::uint32_t> brickProbes;  // 64 per brick
        std::vector<glm::ivec3> probeLattice;    // per probe, finest-lattice units
        std::vector<std::uint16_t> probeTexels;  // kAdaptiveProbeTexels * 4 half floats per probe

        [[nodiscard]] std::size_t ProbeCount() const noexcept { return probeLattice.size(); }
        // Finest lattice units a top cell spans: 3^levels.
        [[nodiscard]] int TopLattice() const noexcept;
        [[nodiscard]] glm::vec3 GridSize() const noexcept { return glm::vec3(topResolution * TopLattice()) * spacing; }
        [[nodiscard]] glm::vec3 LatticePosition(glm::ivec3 lattice) const noexcept { return origin + glm::vec3(lattice) * spacing; }
        [[nodiscard]] bool IsValid() const noexcept;
        [[nodiscard]] AdaptiveProbe GetProbe(std::size_t index) const;
        void SetProbe(std::size_t index, const AdaptiveProbe &probe);
        // The probe's world position (lattice point plus offset).
        [[nodiscard]] glm::vec3 ProbePosition(std::size_t index) const;
        [[nodiscard]] std::size_t MemoryBytes() const noexcept;
    };

    struct AdaptiveProbeLayoutSettings
    {
        glm::vec3 origin{0.0f};
        glm::vec3 size{1.0f};
        float spacing = 1.0f;       // finest spacing wanted
        int levels = 3;             // 1 to kAdaptiveProbeMaxLevels
        std::size_t probeBudget = 262144;
    };

    // Bricks and probe lattice points (no probe data) for the box, refining toward the triangles (three corners each).
    // A brick is refined when a triangle passes within one of its cells' width of it. Over the budget, every level's
    // spacing widens (the levels are kept) until the probes fit. `message` reports such coarsening or the failure.
    // `triangleSections`, when given, has one entry per triangle: -1 for the scene's own geometry, otherwise the
    // streamed section it belongs to; groups then name those numbers and `sections` is left for the caller to fill.
    std::optional<AdaptiveProbeVolume> PlanAdaptiveProbeVolume(const AdaptiveProbeLayoutSettings &settings,
                                                               std::span<const glm::vec3> triangleCorners,
                                                               std::string *message = nullptr,
                                                               std::span<const std::int32_t> triangleSections = {});

    // The box automatic probes cover (docs/ADAPTIVE_PROBE_VOLUMES.md, Automatic probes): where the static geometry is,
    // fitted without outliers, as Unity's global probe volume and Unreal's volumetric lightmap fit theirs. Bounds are
    // percentiles of the triangles' centroids (0.1% cut from each end of each axis from 1000 triangles up) grown to
    // the whole of every triangle centred within a quarter of that core's size of it, except triangles wider than twice its diagonal and
    // 500 m (a ground plane kilometres wide), then a margin for moving objects beside and above the geometry (5% of the
    // widest side, at least 2 m). Nothing without triangles.
    struct ProbeBounds
    {
        glm::vec3 origin{0.0f};
        glm::vec3 size{0.0f};
    };
    std::optional<ProbeBounds> FitAutomaticProbeBounds(std::span<const glm::vec3> triangleCorners);

    // The lookup stream the shaders read (R32Uint, AdaptiveProbeSampling.slang):
    //   top cells (x + rx * (y + ry * z)): (block offset << 2) | depth, the cell refined `depth` times below the
    //   coarsest level; a block holds 3^depth per axis entries, each 3^(levels - depth) lattice units wide: the brick
    //   index | its level << 30 (kAdaptiveProbeNoBrick: none). A brick of level l is aligned to its size, 3^(l+1) units,
    //   so the level places it. From `bricksBase`, kAdaptiveProbeBrickRecord words per brick.
    // Entries hold the volume as it is with every streamed section loaded: fallback bricks have records but no entries.
    struct AdaptiveProbeIndex
    {
        std::vector<std::uint32_t> words;
        std::uint32_t bricksBase = 0;
    };
    AdaptiveProbeIndex BuildAdaptiveProbeIndex(const AdaptiveProbeVolume &volume);
    // The entry words (indices into index.words) the brick covers, and the word it puts there.
    std::vector<std::uint32_t> AdaptiveProbeBrickEntries(const AdaptiveProbeVolume &volume, const AdaptiveProbeIndex &index,
                                                         std::size_t brick);
    inline std::uint32_t AdaptiveProbeEntryWord(const AdaptiveProbeVolume &volume, std::size_t brick)
    {
        return static_cast<std::uint32_t>(brick) | (static_cast<std::uint32_t>(volume.bricks[brick].level) << 30);
    }

    // Which bricks and probes come and go with each group. A probe used by an always-resident or a fallback brick, or
    // by more than one group, is always resident; the rest belong to the one group whose bricks use them.
    struct AdaptiveProbePaging
    {
        struct Group
        {
            std::vector<std::uint32_t> bricks;    // drawn while the group is loaded
            std::vector<std::uint32_t> fallbacks; // drawn while it is not
            std::vector<std::uint32_t> probes;    // resident only while it is loaded
        };
        std::vector<std::uint32_t> residentProbes;
        std::vector<Group> groups;
    };
    AdaptiveProbePaging BuildAdaptiveProbePaging(const AdaptiveProbeVolume &volume);

    // The brick containing `position`, with the cell of it and the position within that cell, as the shaders find it.
    struct AdaptiveProbeCell
    {
        int brick = -1;
        glm::ivec3 cell{0};
        glm::vec3 fraction{0.0f};
    };
    AdaptiveProbeCell FindAdaptiveProbeCell(const AdaptiveProbeVolume &volume, const AdaptiveProbeIndex &index,
                                            glm::vec3 position);

    // Gives the border probes of each brick next to a coarser brick the coarser brick's interpolated lighting (SH, sky
    // and sun visibility), so light is continuous across a change of level. Distances are kept.
    void StitchAdaptiveProbeVolume(AdaptiveProbeVolume &volume);

    // A .plutoprobes file:
    //   "PLPRB\0\0\0", uint32 version (2; 1 has no sections, groups or brick groups), float origin[3], size[3], spacing, int32 levels, int32 topResolution[3],
    //   float skyIrradianceScale, uint32 flags (1 sky visibility, 2 sun visibility), float sunDirection[3],
    //   uint32 brick count, uint32 probe count, per brick int32 lattice[3] and level, brick count * 64 uint32 probe
    //   indices, then probe count * kAdaptiveProbeTexels * 4 half floats; then uint32 section count, each uint32 length
    //   and UTF-8 bytes, uint32 group count, each uint32 count and section indices, and per brick int32 group and
    //   uint32 flags (1 fallback). Probe lattice points follow from the bricks.
    inline constexpr const char *kAdaptiveProbeFileExtension = ".plutoprobes";
    bool WriteAdaptiveProbeFile(const std::filesystem::path &path, const AdaptiveProbeVolume &volume,
                                std::string *error = nullptr);
    std::optional<AdaptiveProbeVolume> ReadAdaptiveProbeFile(const std::filesystem::path &path, std::string *error = nullptr);
    // Writes <asset directory>/<folder>/<name>.plutoprobes into the project as SaveLightmapAsset does; its reference.
    std::optional<std::string> SaveAdaptiveProbeAsset(assets::Project &project, const AdaptiveProbeVolume &volume,
                                                      const std::string &name, const std::string &folder = "Lightmaps",
                                                      std::string *error = nullptr);
}
