#pragma once

#include "PlutoGE/scene/TerrainWeightMap.h"
#include "PlutoGE/scene/procedural/ProceduralInputs.h"
#include "PlutoGE/scene/procedural/ProceduralTerrainDefinition.h"
#include "PlutoGE/scene/water/WaterHabitat.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace PlutoGE::scene::procedural
{
    // Runs body(0..count-1) on worker threads. Deterministic as long as each call writes only its own outputs.
    void ParallelFor(int count, const std::function<void(int)> &body);

    // Each biome's share of every texel over a terrain (0..1, summing to 1 wherever any biome is present), blurred at
    // the borders by the definition's blend distance.
    class BiomeWeights
    {
    public:
        BiomeWeights() = default;
        BiomeWeights(int resolution, std::size_t biomes) : m_resolution(resolution), m_biomes(biomes),
              m_weights(static_cast<std::size_t>(resolution) * resolution * biomes, 0.0f) {}

        [[nodiscard]] int Resolution() const { return m_resolution; }
        [[nodiscard]] std::size_t Count() const { return m_biomes; }
        [[nodiscard]] float At(std::size_t biome, int x, int z) const
        {
            return m_weights[(static_cast<std::size_t>(z) * m_resolution + x) * m_biomes + biome];
        }
        float &At(std::size_t biome, int x, int z) { return m_weights[(static_cast<std::size_t>(z) * m_resolution + x) * m_biomes + biome]; }
        // Bilinear at a terrain UV (texel centres at (i + 0.5) / resolution, like the layer weight maps).
        [[nodiscard]] float Sample(std::size_t biome, glm::vec2 uv) const;

    private:
        int m_resolution = 0;
        std::size_t m_biomes = 0;
        std::vector<float> m_weights;
    };

    // One generated foliage instance, in the terrain's local space (where a FoliageComponent on the terrain's entity
    // keeps its instances). IDs have ProceduralFoliageInstanceIdBit set.
    struct ScatterInstance
    {
        std::uint64_t id = 0;
        glm::vec3 position{0.0f};
        glm::vec3 rotationDegrees{0.0f}; // the foliage convention: applied as Y * X * Z
        glm::vec3 scale{1.0f};
        bool operator==(const ScatterInstance &) const = default;
    };

    // Where plants stand, for the Cover rule input (IRuleInputs::Cover). Two sources: the plants a scatter has placed
    // (PlantCover) and, where there are no instances to look at (the overview bake), what the rules are expected to
    // grow (ExpectedPlantCover). A new source (hand-painted foliage, prefab trees) implements this.
    class ICoverSource
    {
    public:
        virtual ~ICoverSource() = default;
        // As IRuleInputs::Cover: 0..1 under crowns of `type` (any type when empty), easing to 0 `reach` metres past them.
        [[nodiscard]] virtual float Cover(std::string_view type, glm::vec2 world, float reach) const = 0;
    };

    // Placed plants in a world-space hash of cells: a plant covers its crown fully and eases out linearly over the
    // reach beyond it, and a point takes its most covering plant.
    class PlantCover final : public ICoverSource
    {
    public:
        // `typeNames` names the type indices given to Add, for Cover's type filter.
        explicit PlantCover(std::vector<std::string> typeNames = {}, float cellSize = 8.0f);
        void Add(glm::vec2 world, float crownRadius, std::size_t type);
        [[nodiscard]] std::size_t Count() const { return m_count; }
        [[nodiscard]] float Cover(std::string_view type, glm::vec2 world, float reach) const override;

    private:
        struct Plant
        {
            glm::vec2 world;
            float crown;
            std::uint32_t type;
        };
        [[nodiscard]] std::uint64_t Key(int x, int z) const;
        std::vector<std::string> m_typeNames;
        float m_cellSize;
        float m_largestCrown = 0.0f;
        std::size_t m_count = 0;
        std::unordered_map<std::uint64_t, std::vector<Plant>> m_cells;
    };

    // The cover the scatter rules are expected to grow, without placing anything: each rule's chance of a plant per
    // candidate cell times its crown's share of the cell, summed in the order Scatter places them (larger spacing
    // first). A rule that reads Cover itself sees what the rules before it are expected to cover. For the overview
    // bake, whose texels are far coarser than a tree. `crownScale` multiplies each rule's crown (footprint x mean scale).
    class ExpectedPlantCover final : public ICoverSource
    {
    public:
        ExpectedPlantCover(const ProceduralTerrainDefinition &definition, const BiomeWeights &biomes, const TerrainSurface &surface,
                           const IRuleInputs &inputs, std::vector<std::string> foliageTypes, float crownScale = 1.0f);
        [[nodiscard]] float Cover(std::string_view type, glm::vec2 world, float reach) const override;

    private:
        struct Entry
        {
            std::size_t biome;
            const ProceduralScatterRule *rule;
            std::size_t type;
        };
        const ProceduralTerrainDefinition &m_definition;
        const BiomeWeights &m_biomes;
        const TerrainSurface &m_surface;
        const IRuleInputs &m_inputs;
        std::vector<std::string> m_foliageTypes;
        float m_crownScale;
        glm::mat4 m_toLocal{1.0f};
        std::vector<Entry> m_entries;
    };

    struct ProceduralGenerationInput
    {
        const ProceduralTerrainDefinition *definition = nullptr;
        const TerrainSurface *surface = nullptr;
        const ProceduralInputs *inputs = nullptr;
        std::vector<std::string> layerNames;   // the terrain's material layers, by index
        std::vector<std::string> foliageTypes; // the foliage component's types, by index (empty: no scatter)
        std::vector<WaterHabitat> foliageHabitats; // each type's water habitat, by index (missing: anywhere)
        int weightResolution = 256;
        bool texture = true;
        bool scatter = true;
    };

    struct ProceduralGenerationResult
    {
        // Set when texturing ran and some biome paints a layer the terrain has.
        std::optional<TerrainWeightMap> weights;
        // Per foliage type index: the procedural instances only.
        std::vector<std::vector<ScatterInstance>> instances;
        std::vector<std::string> warnings;
        [[nodiscard]] std::size_t InstanceCount() const;
    };

    [[nodiscard]] BiomeWeights EvaluateBiomeWeights(const ProceduralTerrainDefinition &definition, const TerrainSurface &surface,
                                                    const ProceduralInputs &inputs, int resolution);
    // Layer weights from the biomes' layer rules. Painted layers the biomes do not name get no weight; texels no
    // biome paints go to layer 0. Cover rules read `cover` (nothing covered without one).
    [[nodiscard]] TerrainWeightMap BakeLayerWeights(const ProceduralTerrainDefinition &definition, const BiomeWeights &biomes,
                                                    const TerrainSurface &surface, const ProceduralInputs &inputs,
                                                    const std::vector<std::string> &layerNames, std::vector<std::string> &warnings,
                                                    const ICoverSource *cover = nullptr);
    // Whether any enabled layer rule of an enabled biome reads Cover (Generate then scatters before it paints).
    [[nodiscard]] bool LayersUseCover(const ProceduralTerrainDefinition &definition);
    // Foliage from the biomes' scatter rules. Candidates sit on a grid aligned to the world, so neighbouring terrain
    // tiles continue each other's pattern and an instance belongs to the one tile it stands on. `habitats` (by type
    // index, may be shorter) drop candidates in water a type does not grow in, or out of water it needs.
    //
    // Cover rules (density and scale) read the plants placed before them. When any rule reads Cover (or `coverReach`
    // asks for it), candidates are also evaluated over a margin past the terrain's edge, so plants near a seam see the
    // neighbouring tile's: those count for Cover and footprints but are not returned. `cover`, when given, receives
    // every plant placed (margin included) for layer rules that read Cover over a reach of up to `coverReach`.
    [[nodiscard]] std::vector<std::vector<ScatterInstance>> Scatter(const ProceduralTerrainDefinition &definition, const BiomeWeights &biomes,
                                                                    const TerrainSurface &surface, const ProceduralInputs &inputs,
                                                                    const std::vector<std::string> &foliageTypes, std::vector<std::string> &warnings,
                                                                    std::span<const WaterHabitat> habitats = {},
                                                                    PlantCover *cover = nullptr, float coverReach = 0.0f);
    // Everything: biome weights, then layer weights and scatter (scatter first when layer rules read Cover, so the
    // layers follow the plants). Pure: safe to run on a worker thread.
    [[nodiscard]] ProceduralGenerationResult Generate(const ProceduralGenerationInput &input);
}
