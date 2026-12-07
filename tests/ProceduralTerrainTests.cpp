// Procedural terrain without a GPU: deterministic noise, rules and stacks, masks and distance sources, the terrain
// surface rules read, the biome definition's text format, biome blending, layer weight baking, foliage scatter
// (determinism, limits, exclusion, tile seams) and the component that applies it all to a terrain and its foliage.
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/ProceduralTerrainComponent.h"
#include "PlutoGE/scene/components/SettlementComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/procedural/ProceduralGeneration.h"
#include "PlutoGE/scene/procedural/SettlementLayout.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <iostream>
#include <memory>
#include <set>
#include <unordered_set>
#include <stdexcept>
#include <string>

using namespace PlutoGE;
using namespace PlutoGE::scene;
using namespace PlutoGE::scene::procedural;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 1e-4f) { return std::abs(a - b) <= tolerance; }

    // A surface from a height function of local x, z (metres).
    template <typename Height>
    TerrainSurface Surface(int samples, float cellSize, Height &&height, glm::vec3 origin = glm::vec3(0.0f))
    {
        return TerrainSurface(samples, samples, cellSize, glm::translate(glm::mat4(1.0f), origin),
                              [&](int x, int z) { return height(x * cellSize, z * cellSize); });
    }

    void Noise()
    {
        NoiseSettings settings;
        settings.seed = 7;
        const float a = EvaluateNoise(settings, {12.5f, -40.25f}, 3);
        Require(a == EvaluateNoise(settings, {12.5f, -40.25f}, 3), "Noise must be deterministic");
        Require(a != EvaluateNoise(settings, {12.5f, -40.25f}, 4), "The global seed changes the noise");
        float sum = 0.0f, low = 1.0f, high = 0.0f;
        for (int i = 0; i < 2000; ++i)
        {
            const float value = EvaluateNoise(settings, {i * 13.7f, i * 7.3f});
            low = std::min(low, value), high = std::max(high, value), sum += value;
        }
        Require(low >= 0.0f && high <= 1.0f && Near(sum / 2000.0f, 0.5f, 0.08f) && high - low > 0.4f, "Noise covers 0..1 around 0.5");
        Require(std::abs(EvaluateNoise(settings, {100.0f, 100.0f}) - EvaluateNoise(settings, {100.05f, 100.0f})) < 0.01f,
                "Noise is continuous");
        settings.type = NoiseType::Ridged;
        Require(EvaluateNoise(settings, {5.0f, 5.0f}) >= 0.0f, "Ridged noise is in range");
        Require(Hash(1, 2, 3, 4) == Hash(1, 2, 3, 4) && Hash(1, 2, 3, 4) != Hash(1, 2, 3, 5) && HashName("Pine") != HashName("Fir"),
                "Hashes are stable and distinct");
    }

    struct FixedInputs final : IRuleInputs
    {
        float mask = 0.5f, distance = 3.0f;
        float Mask(std::string_view name, glm::vec2) const override { return name == "Forest" ? mask : 0.0f; }
        float Distance(std::string_view, glm::vec2, float limit) const override { return std::min(distance, limit); }
        std::uint32_t Seed() const override { return 1; }
    };

    void Rules()
    {
        FixedInputs inputs;
        TerrainPoint point;
        point.slope = 35.0f;
        point.height = 20.0f;

        auto slope = TerrainRule::Make(RuleInput::Slope); // 30..90, falloff 5
        Require(Near(slope.Evaluate(point, inputs), 1.0f), "Inside the band");
        point.slope = 27.5f;
        Require(Near(slope.Evaluate(point, inputs), 0.5f), "Half way down the falloff");
        point.slope = 20.0f;
        Require(Near(slope.Evaluate(point, inputs), 0.0f), "Outside the falloff");
        slope.invert = true;
        Require(Near(slope.Evaluate(point, inputs), 1.0f), "Inverted");

        auto mask = TerrainRule::Make(RuleInput::Mask);
        mask.source = "Forest";
        Require(Near(mask.Evaluate(point, inputs), 0.5f), "A mask passes through a linear remap");
        mask.min = 0.25f;
        mask.max = 0.75f;
        Require(Near(mask.Evaluate(point, inputs), 0.5f), "Linear remap of the middle");
        mask.source = "Missing";
        Require(mask.Evaluate(point, inputs) == 0.0f, "A missing mask reads 0");

        auto distance = TerrainRule::Make(RuleInput::Distance); // 0..5, falloff 5
        Require(Near(distance.DistanceLimit(), 10.0f) && Near(distance.Evaluate(point, inputs), 1.0f), "Distance band");

        TerrainRuleStack stack;
        Require(stack.Evaluate(point, inputs) == 1.0f, "An empty stack is 1");
        auto half = TerrainRule::Make(RuleInput::Constant);
        half.constant = 0.5f;
        stack.rules.push_back(half);
        Require(Near(stack.Evaluate(point, inputs), 0.5f), "Multiply");
        auto add = half;
        add.blend = RuleBlend::Add;
        add.constant = 0.25f;
        stack.rules.push_back(add);
        Require(Near(stack.Evaluate(point, inputs), 0.75f), "Add");
        auto replace = half;
        replace.blend = RuleBlend::Replace;
        replace.constant = 0.9f;
        replace.opacity = 0.5f;
        stack.rules.push_back(replace);
        Require(Near(stack.Evaluate(point, inputs), 0.825f), "Replace at half opacity blends");
        auto subtract = half;
        subtract.blend = RuleBlend::Subtract;
        subtract.constant = 1.0f;
        stack.rules.push_back(subtract);
        Require(stack.Evaluate(point, inputs) == 0.0f, "The running value is clamped");
        stack.rules.back().enabled = false;
        Require(Near(stack.Evaluate(point, inputs), 0.825f), "Disabled rules are skipped");
        Require(stack.Uses(RuleInput::Constant) && !stack.Uses(RuleInput::Slope), "Uses");
    }

    void Inputs()
    {
        PolylineDistanceSet distances(4.0f);
        const std::vector<glm::vec2> river{{0.0f, 0.0f}, {100.0f, 0.0f}, {100.0f, 100.0f}};
        distances.Add("River", river, 2.0f);
        Require(Near(distances.Distance("River", {50.0f, 10.0f}, 100.0f), 8.0f), "Distance from the edge of a wide polyline");
        Require(distances.Distance("River", {50.0f, 1.0f}, 100.0f) == 0.0f, "Inside the width is 0");
        Require(distances.Distance("River", {50.0f, 60.0f}, 20.0f) == 20.0f, "Beyond the limit reads the limit");
        Require(distances.Distance("Road", {50.0f, 1.0f}, 30.0f) == 30.0f && !distances.Has("Road"), "Unknown sources are far away");
        // The grid finds the same nearest segment as testing every one.
        for (int i = 0; i < 200; ++i)
        {
            const glm::vec2 p(std::fmod(i * 37.1f, 140.0f) - 20.0f, std::fmod(i * 53.3f, 140.0f) - 20.0f);
            float brute = 1e9f;
            for (std::size_t s = 0; s + 1 < river.size(); ++s)
            {
                const glm::vec2 e = river[s + 1] - river[s];
                const float t = std::clamp(glm::dot(p - river[s], e) / glm::dot(e, e), 0.0f, 1.0f);
                brute = std::min(brute, std::max(glm::length(p - (river[s] + e * t)) - 2.0f, 0.0f));
            }
            Require(Near(distances.Distance("River", p, 30.0f), std::min(brute, 30.0f), 1e-3f), "Grid search disagrees with brute force");
        }

        ProceduralMask mask;
        auto values = std::make_shared<TerrainHeightField>(TerrainHeightField{2, 2, {0.0f, 1.0f, 0.0f, 1.0f}});
        mask.values = values;
        mask.worldMin = {100.0f, 100.0f};
        mask.worldSize = {50.0f, 50.0f};
        Require(Near(mask.Sample({125.0f, 125.0f}), 0.5f) && Near(mask.Sample({150.0f, 100.0f}), 1.0f) && mask.Sample({0.0f, 0.0f}) == 0.0f,
                "Masks are placed over their world rectangle and clamp outside it");

        // A 30 degree plane: slope 30 everywhere, curvature 0; a bowl: positive curvature.
        const float rise = std::tan(glm::radians(30.0f));
        const auto plane = Surface(9, 2.0f, [&](float x, float) { return x * rise; }, {10.0f, 5.0f, 0.0f});
        const auto point = plane.PointAt({8.0f, 8.0f});
        Require(Near(point.slope, 30.0f, 0.01f) && Near(point.curvature, 0.0f) && Near(point.height, 5.0f + 8.0f * rise, 1e-3f) &&
                    Near(point.world.x, 18.0f) && Near(point.world.y, 8.0f),
                "Plane surface attributes");
        const auto bowl = Surface(9, 1.0f, [](float x, float z) { return 0.1f * ((x - 4) * (x - 4) + (z - 4) * (z - 4)); });
        Require(bowl.PointAt({4.0f, 4.0f}).curvature > 0.3f && bowl.PointAt({4.0f, 4.0f}).slope < 0.01f, "A bowl's bottom is a hollow");
        Require(Near(glm::length(plane.NormalAt({4.0f, 4.0f})), 1.0f) && plane.NormalAt({4.0f, 4.0f}).x < -0.4f, "Normals lean downhill");
    }

    ProceduralTerrainDefinition TwoBiomes()
    {
        ProceduralTerrainDefinition definition;
        definition.seed = 42;
        definition.biomeBlend = 0.0f;
        ProceduralBiome lowland;
        lowland.name = "Low land";
        auto low = TerrainRule::Make(RuleInput::Height);
        low.min = -100.0f, low.max = 10.0f, low.falloff = 0.0f;
        lowland.weight.rules.push_back(low);
        lowland.layers.push_back({"Grass", {}});
        auto rock = TerrainRule::Make(RuleInput::Slope);
        rock.min = 30.0f, rock.max = 90.0f, rock.falloff = 0.0f;
        lowland.layers.push_back({"Rock", {{rock}}});
        ProceduralScatterRule trees;
        trees.foliageType = "Pine";
        trees.spacing = 4.0f;
        trees.slopeLimits = {0.0f, 25.0f};
        lowland.scatter.push_back(trees);

        ProceduralBiome highland;
        highland.name = "High=land";
        auto high = low;
        high.min = 10.0f, high.max = 1000.0f;
        highland.weight.rules.push_back(high);
        highland.layers.push_back({"Snow", {}});
        definition.biomes = {lowland, highland};
        definition.masks.push_back({"Forest map", "project://Masks/forest.png", 2, {1.0f, 2.0f}, {300.0f, 400.0f}});
        return definition;
    }

    void DefinitionFormat()
    {
        auto definition = TwoBiomes();
        definition.biomes[0].scatter[0].density.rules.push_back(TerrainRule::Make(RuleInput::Noise));
        definition.biomes[0].scatter[0].density.rules.back().noise.seed = 99;
        definition.biomes[0].scatter[0].density.rules.back().source = "a b%c";
        const auto text = definition.Encode();
        const auto decoded = ProceduralTerrainDefinition::Decode(text);
        Require(decoded && *decoded == definition, "The definition must round-trip:\n" + text);
        Require(decoded->ReferencedLayers() == std::vector<std::string>{"Grass", "Rock", "Snow"} &&
                    decoded->ReferencedFoliageTypes() == std::vector<std::string>{"Pine"},
                "Referenced names");
        Require(ProceduralTerrainDefinition::Decode("")->biomes.empty(), "Empty text is an empty definition");
        std::string error;
        Require(!ProceduralTerrainDefinition::Decode("PROCEDURAL version=99\n", &error) && !error.empty(), "Future versions are refused");
        Require(!ProceduralTerrainDefinition::Decode("BIOME name=x\n", &error), "Text without a header is refused");
        const auto future = ProceduralTerrainDefinition::Decode(text + "FUTURE thing=1\nRULE input=Slope future=2\n");
        Require(future && future->biomes.size() == 2, "Unknown records and keys are skipped");

        // Caves (terrain volumes, phase 6): written only when set, read back whole.
        Require(text.find("CAVES") == std::string::npos, "Default caves are not written");
        auto caved = definition;
        caved.caves.enabled = true;
        caved.caves.seed = 7;
        caved.caves.tunnelsPerCell = 3;
        caved.caves.radius = {1.0f, 2.5f};
        caved.caves.altitude = {-30.0f, 4.5f};
        caved.caves.wobble = 0.0f;
        const auto cavedText = caved.Encode();
        const auto cavedBack = ProceduralTerrainDefinition::Decode(cavedText);
        Require(cavedBack && *cavedBack == caved && cavedBack->caves.enabled, "Caves round-trip:\n" + cavedText);
        const auto wild = ProceduralTerrainDefinition::Decode("PROCEDURAL version=1\nCAVES enabled=1 cell=0 tunnels=900 step=0\n");
        Require(wild && wild->caves.cellSize >= 1.0f && wild->caves.tunnelsPerCell == 64 && wild->caves.stepLength >= 0.5f,
                "Cave settings are clamped");
    }

    // A terrain 64 m wide: flat at 2 m for x < 24, then a 45 degree ramp up to 42 m, then flat (the high land).
    float Ramp(float x, float) { return x < 24.0f ? 2.0f : (x < 64.0f ? 2.0f + (x - 24.0f) : 42.0f); }

    void BiomesAndTexturing()
    {
        const auto definition = TwoBiomes();
        const auto surface = Surface(33, 2.0f, Ramp);
        ProceduralInputs inputs;
        const auto biomes = EvaluateBiomeWeights(definition, surface, inputs, 32);
        // Texel 2 (x = 5 m) is low land, texel 30 (x = 61 m) high land.
        Require(Near(biomes.At(0, 2, 10), 1.0f) && Near(biomes.At(1, 2, 10), 0.0f), "Low ground is low land");
        Require(Near(biomes.At(1, 30, 10), 1.0f) && Near(biomes.At(0, 30, 10), 0.0f), "High ground is high land");
        for (int x = 0; x < 32; ++x)
            Require(biomes.At(0, x, 5) + biomes.At(1, x, 5) <= 1.0001f, "Biome weights never sum past 1");

        auto blended = definition;
        blended.biomeBlend = 16.0f;
        const auto soft = EvaluateBiomeWeights(blended, surface, inputs, 32);
        bool sharedTexel = false;
        for (int x = 0; x < 32; ++x)
            sharedTexel |= soft.At(0, x, 5) > 0.1f && soft.At(1, x, 5) > 0.1f;
        Require(sharedTexel, "A blend distance shares texels between neighbouring biomes");

        std::vector<std::string> warnings;
        const std::vector<std::string> layers{"Grass", "Rock", "Snow", "Sand"};
        const auto weights = BakeLayerWeights(definition, biomes, surface, inputs, layers, warnings);
        Require(warnings.empty(), "No warnings expected");
        Require(weights.GetWeight(2, 10, 0) == 255, "Flat low land is grass");
        // Texel 13 is x = 27 m: 5 m up the 45 degree ramp, still low land.
        Require(weights.GetWeight(13, 10, 1) == 255, "The ramp below 10 m is rock: " + std::to_string(weights.GetWeight(13, 10, 1)));
        Require(weights.GetWeight(30, 10, 2) == 255, "High land is snow");
        for (int x = 0; x < 32; ++x)
        {
            int sum = 0;
            for (std::size_t layer = 0; layer < TerrainWeightMap::kLayers; ++layer)
                sum += weights.GetWeight(x, 7, layer);
            Require(sum == 255, "Weights sum to 255");
        }

        auto unknown = definition;
        unknown.biomes[1].layers[0].layer = "Lava";
        warnings.clear();
        const auto partial = BakeLayerWeights(unknown, biomes, surface, inputs, layers, warnings);
        Require(warnings.size() == 1 && warnings[0].find("Lava") != std::string::npos, "Unknown layers warn");
        Require(partial.GetWeight(30, 10, 0) == 255, "A biome that paints nothing known leaves the base layer");
    }

    void Scattering()
    {
        const auto definition = TwoBiomes();
        const auto surface = Surface(33, 2.0f, Ramp);
        ProceduralInputs inputs;
        const auto biomes = EvaluateBiomeWeights(definition, surface, inputs, 32);
        std::vector<std::string> warnings;
        const std::vector<std::string> types{"Rock", "Pine"};
        const auto first = Scatter(definition, biomes, surface, inputs, types, warnings);
        const auto second = Scatter(definition, biomes, surface, inputs, types, warnings);
        Require(first == second, "Scatter must be deterministic");
        Require(first[0].empty() && !first[1].empty(), "Only the pines grow");
        std::set<std::uint64_t> ids;
        for (const auto &instance : first[1])
        {
            Require(IsProceduralFoliageInstanceId(instance.id) && ids.insert(instance.id).second, "IDs are procedural and unique");
            Require(instance.position.x < 24.5f, "Pines stay off the ramp (slope limit) and out of the high land");
            Require(Near(instance.position.y, 2.0f, 1e-3f), "Pines stand on the ground");
            Require(instance.scale.x >= 0.8f && instance.scale.x <= 1.2f, "Scale range");
        }
        for (std::size_t a = 0; a < first[1].size(); ++a)
            for (std::size_t b = a + 1; b < first[1].size(); ++b)
                Require(glm::distance(glm::vec2(first[1][a].position.x, first[1][a].position.z),
                                      glm::vec2(first[1][b].position.x, first[1][b].position.z)) >= 4.0f - 1e-3f,
                        "Footprints keep instances apart");

        auto sparse = definition;
        sparse.biomes[0].scatter[0].densityScale = 0.0f;
        Require(Scatter(sparse, biomes, surface, inputs, types, warnings)[1].empty(), "Zero density grows nothing");
        warnings.clear();
        (void)Scatter(definition, biomes, surface, inputs, {"Rock"}, warnings);
        Require(warnings.size() == 1 && warnings[0].find("Pine") != std::string::npos, "Missing foliage types warn");

        // Two tiles side by side grow what one terrain over both does: candidates sit on the world grid.
        auto seamless = definition;
        seamless.biomes[0].scatter[0].footprint = 0.01f;
        seamless.biomes[0].scatter[0].slopeLimits = {0.0f, 90.0f};
        const auto flat = [](float, float) { return 1.0f; };
        const auto whole = Surface(65, 1.0f, flat);
        const auto left = Surface(33, 1.0f, flat);
        const auto right = Surface(33, 1.0f, flat, {32.0f, 0.0f, 0.0f});
        const auto grown = [&](const TerrainSurface &tile, glm::vec2 offset) {
            std::vector<std::string> ignored;
            const auto weights = EvaluateBiomeWeights(seamless, tile, inputs, 16);
            std::set<std::pair<int, int>> positions;
            const auto scattered = Scatter(seamless, weights, tile, inputs, types, ignored);
            for (const auto &instance : scattered[1])
                positions.insert({static_cast<int>(std::lround((instance.position.x + offset.x) * 100.0f)),
                                  static_cast<int>(std::lround((instance.position.z + offset.y) * 100.0f))});
            return positions;
        };
        auto tiles = grown(left, {0.0f, 0.0f});
        const auto rightTile = grown(right, {32.0f, 0.0f});
        for (const auto &position : rightTile)
            Require(tiles.insert(position).second, "An instance was grown by both tiles");
        auto all = grown(whole, {0.0f, 0.0f});
        // The whole terrain's far edges are inclusive of 64 m only through the right tile's half-open edge; compare
        // what both cover.
        std::erase_if(all, [](const auto &position) { return position.first >= 6400 || position.second >= 3200; });
        std::erase_if(tiles, [](const auto &position) { return position.second >= 3200; });
        Require(all == tiles, "Tiles must continue each other's scatter");
    }

    // Woodland structure (docs/dev/DENSE_WOODLAND_PLAN.md): clumps, plants that read the plants placed before them, and
    // scale rules.
    void ClumpNoise()
    {
        NoiseSettings clumps;
        clumps.type = NoiseType::Clumps;
        clumps.scale = 40.0f;
        clumps.gain = 0.35f;
        clumps.octaves = 1;
        clumps.seed = 3;
        Require(EvaluateNoise(clumps, {17.0f, 23.0f}) == EvaluateNoise(clumps, {17.0f, 23.0f}), "Clumps are deterministic");
        int empty = 0, core = 0;
        float low = 1.0f, high = 0.0f;
        for (int z = 0; z < 100; ++z)
            for (int x = 0; x < 100; ++x)
            {
                const float value = EvaluateNoise(clumps, {x * 4.0f, z * 4.0f});
                low = std::min(low, value), high = std::max(high, value);
                empty += value <= 0.0f ? 1 : 0;
                core += value > 0.5f ? 1 : 0;
            }
        Require(low >= 0.0f && high <= 1.0f, "Clumps stay in 0..1");
        Require(empty > 2000 && core > 300, "Clumps leave gaps between dense cores: " + std::to_string(empty) + " empty, " +
                                                std::to_string(core) + " core of 10000");
        Require(std::abs(EvaluateNoise(clumps, {100.0f, 100.0f}) - EvaluateNoise(clumps, {100.05f, 100.0f})) < 0.02f, "Clumps are continuous");
        auto larger = clumps;
        larger.gain = MaxClumpRadius;
        int largerEmpty = 0;
        for (int z = 0; z < 100; ++z)
            for (int x = 0; x < 100; ++x)
                largerEmpty += EvaluateNoise(larger, {x * 4.0f, z * 4.0f}) <= 0.0f ? 1 : 0;
        Require(largerEmpty < empty, "Larger clumps leave less ground between them");
        auto broken = clumps;
        broken.octaves = 4;
        Require(EvaluateNoise(broken, {57.0f, 11.0f}) != EvaluateNoise(clumps, {57.0f, 11.0f}) ||
                    EvaluateNoise(broken, {91.0f, 33.0f}) != EvaluateNoise(clumps, {91.0f, 33.0f}),
                "Edge breakup changes the clumps' outlines");
    }

    void PlantCoverQueries()
    {
        PlantCover cover({"Pine", "Fern"});
        Require(cover.Cover({}, {0.0f, 0.0f}, 5.0f) == 0.0f, "Nothing placed covers nothing");
        cover.Add({10.0f, 10.0f}, 2.0f, 0);
        Require(cover.Count() == 1, "Count");
        Require(cover.Cover({}, {11.0f, 10.0f}, 0.0f) == 1.0f, "Under a crown is covered");
        Require(cover.Cover({}, {13.0f, 10.0f}, 0.0f) == 0.0f, "Past a crown with no reach is open");
        Require(Near(cover.Cover({}, {13.0f, 10.0f}, 2.0f), 0.5f), "Cover eases out over the reach");
        Require(cover.Cover({}, {15.0f, 10.0f}, 2.0f) == 0.0f, "Beyond the reach is open");
        Require(cover.Cover("Pine", {11.0f, 10.0f}, 0.0f) == 1.0f && cover.Cover("Fern", {11.0f, 10.0f}, 0.0f) == 0.0f,
                "Cover can read one type");
        Require(cover.Cover("Oak", {11.0f, 10.0f}, 0.0f) == 0.0f, "Unknown types cover nothing");
        cover.Add({-20.0f, -20.0f}, 1.0f, 1);
        Require(cover.Cover({}, {-20.5f, -20.0f}, 0.0f) == 1.0f, "Negative cells are found");
    }

    // One biome on flat ground: trees on a coarse grid, ferns on a fine one that read the trees' cover.
    ProceduralTerrainDefinition Woodland()
    {
        ProceduralTerrainDefinition definition;
        definition.seed = 5;
        definition.biomeBlend = 0.0f;
        auto &biome = definition.biomes.emplace_back();
        biome.name = "Wood";
        biome.layers.push_back({"Grass", {}});
        auto &floor = biome.layers.emplace_back();
        floor.layer = "Floor";
        auto under = TerrainRule::Make(RuleInput::Cover);
        under.source = "Tree";
        under.radius = 0.0f;
        floor.coverage.rules.push_back(under);

        auto &trees = biome.scatter.emplace_back();
        trees.foliageType = "Tree";
        trees.spacing = 12.0f;
        trees.footprint = 2.5f;
        trees.densityScale = 0.6f;
        trees.scaleRange = {1.0f, 1.0f};
        trees.seed = 1;
        auto &ferns = biome.scatter.emplace_back();
        ferns.foliageType = "Fern";
        ferns.spacing = 1.5f;
        ferns.footprint = 0.2f;
        ferns.scaleRange = {0.5f, 1.5f};
        ferns.seed = 2;
        auto near = TerrainRule::Make(RuleInput::Cover);
        near.source = "Tree";
        near.radius = 1.0f;
        ferns.density.rules.push_back(near);
        return definition;
    }

    void CoverScatter()
    {
        const auto definition = Woodland();
        const auto surface = Surface(65, 1.0f, [](float, float) { return 0.0f; });
        ProceduralInputs inputs;
        const auto biomes = EvaluateBiomeWeights(definition, surface, inputs, 32);
        const std::vector<std::string> types{"Tree", "Fern"};
        std::vector<std::string> warnings;
        const auto grown = Scatter(definition, biomes, surface, inputs, types, warnings);
        Require(grown == Scatter(definition, biomes, surface, inputs, types, warnings), "Cover scatter is deterministic");
        Require(!grown[0].empty() && !grown[1].empty(), "Trees and ferns grow");

        // Trees in the margin past the edge count too: collect every tree a fern could have seen by growing a larger
        // terrain around this one.
        const auto around = Surface(97, 1.0f, [](float, float) { return 0.0f; }, {-16.0f, 0.0f, -16.0f});
        const auto aroundBiomes = EvaluateBiomeWeights(definition, around, inputs, 32);
        const auto aroundTrees = Scatter(definition, aroundBiomes, around, inputs, types, warnings)[0];
        for (const auto &fern : grown[1])
        {
            bool near = false;
            for (const auto &tree : aroundTrees)
                near |= glm::distance(glm::vec2(fern.position.x, fern.position.z),
                                      glm::vec2(tree.position.x - 16.0f, tree.position.z - 16.0f)) <= 2.5f + 1.0f + 1e-3f;
            Require(near, "Every fern grows under or beside a tree's crown");
        }

        auto open = definition;
        open.biomes[0].scatter[1].density.rules[0].invert = true;
        const auto clearing = Scatter(open, biomes, surface, inputs, types, warnings);
        Require(clearing[0] == grown[0], "Ferns do not move the trees placed before them");
        for (const auto &fern : clearing[1])
            for (const auto &tree : grown[0])
                Require(glm::distance(glm::vec2(fern.position.x, fern.position.z), glm::vec2(tree.position.x, tree.position.z)) > 2.5f - 1e-3f,
                        "Inverted cover keeps ferns out from under the crowns");

        // Scale rules: a constant puts every plant at that point of its range; jitter strays from it.
        auto sized = definition;
        sized.biomes[0].scatter[1].scale.rules.push_back(TerrainRule::Make(RuleInput::Constant));
        sized.biomes[0].scatter[1].scaleJitter = 0.0f;
        // Kept in locals: a range-for over Scatter(...)[1] would read a destroyed temporary.
        const auto top = Scatter(sized, biomes, surface, inputs, types, warnings);
        Require(top[1].size() == grown[1].size(), "Scale rules do not change where plants grow");
        for (const auto &fern : top[1])
            Require(Near(fern.scale.x, 1.5f), "A scale rule of 1 grows the range's top");
        sized.biomes[0].scatter[1].scale.rules[0].constant = 0.0f;
        const auto bottom = Scatter(sized, biomes, surface, inputs, types, warnings);
        for (const auto &fern : bottom[1])
            Require(Near(fern.scale.x, 0.5f), "A scale rule of 0 grows the range's bottom");
        sized.biomes[0].scatter[1].scale.rules[0].constant = 0.5f;
        sized.biomes[0].scatter[1].scaleJitter = 0.5f;
        float low = 10.0f, high = 0.0f;
        const auto jittered = Scatter(sized, biomes, surface, inputs, types, warnings);
        for (const auto &fern : jittered[1])
            low = std::min(low, fern.scale.x), high = std::max(high, fern.scale.x);
        Require(low >= 0.75f - 1e-3f && high <= 1.25f + 1e-3f && high - low > 0.2f,
                "Jitter strays up to half its width either way: " + std::to_string(low) + ".." + std::to_string(high));

        // Asking for the cover hands back every plant placed, the margin's included.
        auto plain = definition;
        plain.biomes[0].scatter[1].density.rules.clear();
        PlantCover kept(types);
        const auto placed = Scatter(plain, biomes, surface, inputs, types, warnings, {}, &kept, 0.0f);
        Require(kept.Count() >= placed[0].size() + placed[1].size(), "Asking for the cover hands back every plant placed");

        warnings.clear();
        auto unknown = definition;
        unknown.biomes[0].scatter[1].density.rules[0].source = "Oak";
        (void)Scatter(unknown, biomes, surface, inputs, types, warnings);
        Require(std::any_of(warnings.begin(), warnings.end(), [](const std::string &warning) { return warning.find("Oak") != std::string::npos; }),
                "Cover of a type the component lacks warns");
    }

    void CoverLayers()
    {
        const auto definition = Woodland();
        const auto surface = Surface(65, 1.0f, [](float, float) { return 0.0f; });
        ProceduralInputs inputs;
        ProceduralGenerationInput input;
        input.definition = &definition;
        input.surface = &surface;
        input.inputs = &inputs;
        input.layerNames = {"Grass", "Floor"};
        input.foliageTypes = {"Tree", "Fern"};
        input.weightResolution = 64;
        const auto result = Generate(input);
        Require(result.weights && !result.instances[0].empty(), "Woodland generates");
        // Texel centres sit at (i + 0.5) / 64 of the 64 m terrain: texel i covers metres i..i+1.
        for (const auto &tree : result.instances[0])
        {
            const int x = std::clamp(static_cast<int>(tree.position.x), 0, 63), z = std::clamp(static_cast<int>(tree.position.z), 0, 63);
            Require(result.weights->GetWeight(x, z, 1) == 255, "The forest floor lies under every tree");
        }
        // Away from the edges, where trees in the margin past them may reach in.
        int open = 0;
        for (int z = 4; z < 60; ++z)
            for (int x = 4; x < 60; ++x)
            {
                const glm::vec2 centre(x + 0.5f, z + 0.5f);
                bool covered = false;
                for (const auto &tree : result.instances[0])
                    covered |= glm::distance(centre, glm::vec2(tree.position.x, tree.position.z)) < 2.5f + 0.75f;
                if (!covered)
                {
                    Require(result.weights->GetWeight(x, z, 0) == 255, "Away from the trees the ground stays grass");
                    ++open;
                }
            }
        Require(open > 100, "The wood has open ground to check");

        // Texturing alone still finds the trees, and grows nothing.
        auto textureOnly = input;
        textureOnly.scatter = false;
        const auto painted = Generate(textureOnly);
        Require(painted.instances.empty() && painted.weights && *painted.weights == *result.weights,
                "Texturing alone paints the same floor");

        // Where no plants are placed, the expected cover stands in (the overview bake).
        const auto biomes = EvaluateBiomeWeights(definition, surface, inputs, 32);
        const ExpectedPlantCover expected(definition, biomes, surface, inputs, input.foliageTypes);
        const float trees = expected.Cover("Tree", {32.0f, 32.0f}, 0.0f);
        // Tree chance 0.6 times a 2.5 m crown's share of a 12 m cell.
        Require(Near(trees, 0.6f * 3.14159265f * 2.5f * 2.5f / 144.0f, 1e-3f), "Expected tree cover: " + std::to_string(trees));
        Require(expected.Cover({}, {32.0f, 32.0f}, 0.0f) > trees, "Every type's cover includes the ferns");
        Require(expected.Cover("Oak", {32.0f, 32.0f}, 0.0f) == 0.0f, "Unknown types are expected nowhere");
        std::vector<std::string> warnings;
        const auto far = BakeLayerWeights(definition, biomes, surface, inputs, input.layerNames, warnings, &expected);
        const int floor = far.GetWeight(16, 16, 1);
        Require(floor > 0 && floor < 255, "Expected cover paints a partial floor: " + std::to_string(floor));
    }

    void WoodlandFormat()
    {
        const auto plainText = TwoBiomes().Encode();
        Require(plainText.find("radius=") == std::string::npos && plainText.find("scaleJitter") == std::string::npos &&
                    plainText.find("SCALERULE") == std::string::npos,
                "Definitions without the woodland features write the text they always did");
        auto definition = Woodland();
        definition.biomes[0].scatter[1].density.rules[0].radius = 2.25f;
        auto clumps = TerrainRule::Make(RuleInput::Noise);
        clumps.noise.type = NoiseType::Clumps;
        clumps.noise.gain = 0.4f;
        definition.biomes[0].scatter[0].density.rules.push_back(clumps);
        definition.biomes[0].scatter[0].scale.rules.push_back(clumps);
        definition.biomes[0].scatter[0].scaleJitter = 0.3f;
        const auto text = definition.Encode();
        const auto decoded = ProceduralTerrainDefinition::Decode(text);
        Require(decoded && *decoded == definition, "Cover, clumps and scale rules round-trip:\n" + text);
        Require(decoded->biomes[0].scatter[0].density.rules.size() == 1 && decoded->biomes[0].scatter[0].scale.rules.size() == 1,
                "Scale rules stay apart from density rules");
    }

    void ComponentGeneration()
    {
        Scene scene;
        auto *entity = scene.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Terrain"}));
        auto *terrain = entity->CreateComponent<TerrainComponent>(TerrainComponentConfig{.width = 33, .depth = 33, .cellSize = 2.0f, .heightScale = 100.0f});
        TerrainHeightData data;
        data.field = {33, 33, std::vector<float>(33 * 33)};
        for (int z = 0; z < 33; ++z)
            for (int x = 0; x < 33; ++x)
                data.field.At(x, z) = Ramp(x * 2.0f, z * 2.0f);
        terrain->SetHeightData(data);
        terrain->Deserialize({{"SurfaceSmoothing", PropertyType::Float, "0"}});
        for (const char *name : {"Grass", "Rock", "Snow"})
        {
            TerrainLayer layer;
            layer.name = name;
            terrain->GetLayers().AddLayer(layer);
        }
        auto *foliage = entity->CreateComponent<FoliageComponent>();
        foliage->AddType("Pine");
        auto manual = foliage->CaptureInstanceSnapshot();
        manual[0].push_back({5, {1.0f, 2.0f, 1.0f}, {}, glm::vec3(1.0f)});
        foliage->RestoreInstanceSnapshot(manual);

        auto *procedural = entity->CreateComponent<ProceduralTerrainComponent>();
        procedural->SetDefinition(TwoBiomes());
        procedural->SetWeightResolution(32);
        const auto result = procedural->Generate();
        Require(result.weights.has_value(), "Weights were generated");
        bool maskWarning = false;
        for (const auto &warning : result.warnings)
            maskWarning |= warning.find("Forest map") != std::string::npos;
        Require(maskWarning, "A mask that cannot load is reported");
        Require(terrain->GetLayers().GetWeights().GetResolution() == 32 && terrain->GetLayers().GetWeights().GetWeight(30, 10, 2) == 255,
                "The terrain took the generated weights");

        const auto *type = foliage->GetType(0);
        const auto count = type->instances.size();
        Require(count > 1 && result.InstanceCount() == count - 1, "Generated pines join the foliage");
        Require(std::any_of(type->instances.begin(), type->instances.end(), [](const FoliageInstance &instance) { return instance.id == 5; }),
                "Hand-placed foliage is kept");
        procedural->Generate();
        Require(foliage->GetType(0)->instances.size() == count, "Regenerating replaces, rather than adds to, procedural foliage");

        // A manual instance placed after generation still counts up from the hand-placed IDs.
        foliage->SetSelectedTypeIndex(0);
        auto next = foliage->CaptureInstanceSnapshot();
        next[0].push_back({0, {3.0f, 2.0f, 3.0f}, {}, glm::vec3(1.0f)});
        foliage->RestoreInstanceSnapshot(next);
        bool counted = false;
        for (const auto &instance : foliage->GetType(0)->instances)
            counted |= !IsProceduralFoliageInstanceId(instance.id) && instance.id != 5 && instance.id < 100;
        Require(counted, "Procedural IDs must not move the hand-placed ID count");

        Scene other;
        auto *copyEntity = other.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Copy"}));
        auto *copy = copyEntity->CreateComponent<ProceduralTerrainComponent>();
        procedural->SetGenerateOnLoad(true);
        copy->Deserialize(procedural->Serialize());
        Require(copy->GetDefinition() == procedural->GetDefinition() && copy->GetGenerateOnLoad() && copy->GetWeightResolution() == 32,
                "The component round-trips");
        Require(!copy->Prepare(), "Without a terrain there is nothing to prepare");
    }
    // A town's building list: dense rows in the core, houses outside, slabs, halls and a church.
    std::vector<SettlementBuildingType> TownBuildings()
    {
        return {
            {"Terrace", SettlementBuildingRole::Terrace, {30.0f, 12.0f}, {0.35f, 1.0f}, 1.0f},
            {"House", SettlementBuildingRole::House, {14.0f, 11.0f}, {0.0f, 0.5f}, 1.0f},
            {"Slab", SettlementBuildingRole::Tower, {48.0f, 14.0f}, {0.2f, 0.8f}, 1.0f},
            {"Hall", SettlementBuildingRole::Industrial, {40.0f, 30.0f}, {0.0f, 0.6f}, 1.0f},
            {"Church", SettlementBuildingRole::Landmark, {20.0f, 50.0f}, {0.5f, 1.0f}, 1.0f},
        };
    }

    SettlementSettings Town()
    {
        SettlementSettings settings;
        settings.seed = 11;
        settings.radius = 600.0f;
        settings.buildings = TownBuildings();
        return settings;
    }

    // Flat land at 10 m with the sea (below the water level) east of x = 300.
    std::optional<float> Coast(glm::vec2 world) { return world.x > 300.0f ? -5.0f : 10.0f; }

    void SettlementFormat()
    {
        auto buildings = TownBuildings();
        buildings[0].foliageType = "Old Row = A"; // escaped
        const auto text = EncodeSettlementBuildings(buildings);
        Require(DecodeSettlementBuildings(text) == buildings, "The building list round-trips:\n" + text);
        Require(DecodeSettlementBuildings("").empty(), "No text, no buildings");
        for (std::size_t part = 0; part < SettlementPartCount; ++part)
            Require(ParseSettlementPart(ToString(static_cast<SettlementPart>(part))) == static_cast<SettlementPart>(part), "Part names");
        for (std::size_t role = 0; role < SettlementBuildingRoleCount; ++role)
            Require(ParseSettlementBuildingRole(ToString(static_cast<SettlementBuildingRole>(role))) == static_cast<SettlementBuildingRole>(role),
                    "Role names");
        Require(!ParseSettlementPart("Harbour"), "Unknown parts do not parse");
    }

    void SettlementLayouts()
    {
        const glm::vec2 centre(0.0f, 0.0f);
        const auto layout = SettlementLayout::Generate(Town(), centre, Coast);
        const auto again = SettlementLayout::Generate(Town(), centre, Coast);
        const auto &buildings = layout->Buildings();
        Require(buildings.size() > 150, "A town has many buildings: " + std::to_string(buildings.size()));
        Require(buildings.size() == again->Buildings().size(), "Layouts are deterministic");
        for (std::size_t index = 0; index < buildings.size(); ++index)
            Require(buildings[index].id == again->Buildings()[index].id && buildings[index].position == again->Buildings()[index].position &&
                        buildings[index].yaw == again->Buildings()[index].yaw,
                    "The same settings give the same buildings");
        auto other = Town();
        other.seed = 12;
        const auto reseeded = SettlementLayout::Generate(other, centre, Coast);
        Require(reseeded->Buildings().size() != buildings.size() || reseeded->Buildings()[0].position != buildings[0].position,
                "Another seed, another town");

        std::unordered_set<std::uint64_t> ids;
        std::array<std::size_t, 5> byType{};
        for (const auto &building : buildings)
        {
            Require(IsProceduralFoliageInstanceId(building.id) && ids.insert(building.id).second, "Building IDs are generated and unique");
            Require(building.position.x < 300.0f && Near(building.position.y, 9.85f, 0.01f), "Buildings stand on dry ground (sunk 15 cm): type " + std::to_string(building.type) + " at " + std::to_string(building.position.x) + ", " +
                        std::to_string(building.position.y) + ", " + std::to_string(building.position.z));
            Require(building.position.x >= layout->BoundsMin().x && building.position.z >= layout->BoundsMin().y &&
                        building.position.x <= layout->BoundsMax().x && building.position.z <= layout->BoundsMax().y,
                    "Buildings lie in the layout's bounds");
            Require(building.type < byType.size(), "Building types index the list");
            ++byType[building.type];
            Require(layout->Coverage(SettlementPart::Roofs, {building.position.x, building.position.z}) > 0.99f, "Roofs cover buildings");
            Require(layout->Coverage(SettlementPart::Streets, {building.position.x, building.position.z}) < 0.01f, "Buildings keep off streets");
        }
        Require(byType[0] > byType[1] && byType[0] > 50, "The dense town is mostly terraces");
        Require(byType[1] > 0, "Houses fill the outskirts");

        // Streets and blocks share the town between them, and nothing is laid out at sea or far away.
        int streets = 0, blocks = 0, both = 0, samples = 0;
        for (float z = -150.0f; z <= 150.0f; z += 3.0f)
            for (float x = -150.0f; x <= 150.0f; x += 3.0f)
            {
                const float street = layout->Coverage(SettlementPart::Streets, {x, z});
                const float block = layout->Coverage(SettlementPart::Blocks, {x, z});
                streets += street > 0.5f, blocks += block > 0.5f, both += street > 0.5f && block > 0.5f, ++samples;
                Require(layout->Coverage(SettlementPart::Urban, {x, z}) >= std::max(street, block) - 1e-4f, "Urban covers its parts");
            }
        const float streetShare = static_cast<float>(streets) / static_cast<float>(samples);
        Require(streetShare > 0.1f && streetShare < 0.5f, "The core is a quarter or so streets: " + std::to_string(streetShare));
        Require(blocks > samples / 3 && both == 0, "Blocks fill the rest, apart from the streets");
        Require(layout->Coverage(SettlementPart::Urban, {450.0f, 0.0f}) == 0.0f, "Nothing is laid out at sea");
        Require(layout->Coverage(SettlementPart::Urban, {3000.0f, 0.0f}) == 0.0f && layout->Coverage(SettlementPart::Urban, {-3000.0f, 0.0f}) == 0.0f,
                "Nothing is laid out past the edge");

        // Without building types the streets are still laid out.
        auto bare = Town();
        bare.buildings.clear();
        const auto empty = SettlementLayout::Generate(bare, centre, Coast);
        Require(empty->Buildings().empty() && empty->Stats().blocks > 0, "A town without building types has blocks only");
    }

    struct SettlementInputs final : IRuleInputs
    {
        std::shared_ptr<const SettlementSet> set;
        float Mask(std::string_view, glm::vec2) const override { return 0.0f; }
        float Distance(std::string_view, glm::vec2, float limit) const override { return limit; }
        std::uint32_t Seed() const override { return 1; }
        float Settlement(std::string_view query, glm::vec2 world) const override { return set ? set->Coverage(query, world) : 0.0f; }
    };

    void SettlementRules()
    {
        const auto layout = SettlementLayout::Generate(Town(), {0.0f, 0.0f}, Coast);
        auto set = std::make_shared<SettlementSet>();
        set->Add("Lyon", layout);
        SettlementInputs inputs;
        inputs.set = set;
        auto rule = TerrainRule::Make(RuleInput::Settlement);
        Require(rule.source == "Streets" && rule.remap == RuleRemap::Linear, "A new Settlement rule reads the streets");
        int matched = 0;
        for (float x = -100.0f; x <= 100.0f; x += 7.0f)
        {
            TerrainPoint point;
            point.world = {x, 13.0f};
            const float streets = layout->Coverage(SettlementPart::Streets, point.world);
            Require(Near(rule.Evaluate(point, inputs), streets), "The rule reads the coverage");
            rule.source = "Lyon:Streets";
            Require(Near(rule.Evaluate(point, inputs), streets), "A settlement's own part");
            rule.source = "Paris:Streets";
            Require(rule.Evaluate(point, inputs) == 0.0f, "Another settlement's part is nowhere here");
            rule.source = "Streets";
            matched += streets > 0.5f;
        }
        Require(matched > 0, "The sampled line crosses a street");
        auto keepOut = TerrainRule::Make(RuleInput::Settlement);
        keepOut.source = "Urban";
        keepOut.invert = true;
        TerrainPoint inTown, outOfTown;
        outOfTown.world = {-3000.0f, 0.0f};
        Require(keepOut.Evaluate(inTown, inputs) < 0.01f && keepOut.Evaluate(outOfTown, inputs) > 0.99f, "An inverted Urban rule keeps out of town");
        Require(set->Coverage("Harbour", {0.0f, 0.0f}) == 0.0f, "Unknown parts read 0");
        glm::vec3 colour(0.0f);
        const auto &first = layout->Buildings().front();
        Require(set->Roofs({first.position.x, first.position.z}, colour) > 0.99f && colour == layout->LinearRoofColour(),
                "The overview bake reads the roofs and their colour");

        // The rule round-trips through the definition's text.
        ProceduralTerrainDefinition definition;
        definition.biomes.push_back({});
        definition.biomes[0].name = "Town";
        definition.biomes[0].weight.rules.push_back(keepOut);
        const auto decoded = ProceduralTerrainDefinition::Decode(definition.Encode());
        Require(decoded && *decoded == definition, "Settlement rules round-trip:\n" + definition.Encode());
    }

    void SettlementComponents()
    {
        Scene scene;
        auto *entity = scene.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Lyon"}));
        entity->SetPosition({100.0f, 10.0f, 50.0f});
        auto *foliage = entity->CreateComponent<FoliageComponent>();
        foliage->AddType("Terrace");
        foliage->AddType("House");
        auto manual = foliage->CaptureInstanceSnapshot();
        manual[1].push_back({7, {1.0f, 0.0f, 1.0f}, {}, glm::vec3(1.0f)});
        foliage->RestoreInstanceSnapshot(manual);

        auto *settlement = entity->CreateComponent<SettlementComponent>();
        auto settings = Town();
        settings.buildings.resize(2); // Terrace and House, matching the foliage types
        settings.buildings.push_back({"Tram Depot", SettlementBuildingRole::Industrial, {40.0f, 30.0f}, {0.0f, 0.6f}, 1.0f});
        settlement->SetSettings(settings);
        Require(!settlement->HasGenerated() && settlement->RequiresFrameUpdate(), "A new settlement generates on its first update");
        const auto result = settlement->Generate();
        Require(settlement->HasGenerated() && settlement->IsUpToDate() && !settlement->RequiresFrameUpdate(), "Generated");
        bool missingType = false, flat = false;
        for (const auto &warning : result.warnings)
            missingType |= warning.find("Tram Depot") != std::string::npos, flat |= warning.find("flat") != std::string::npos;
        Require(missingType && flat, "Missing building types and the missing terrain are reported");
        const std::size_t placed = foliage->GetType(0)->instances.size() + foliage->GetType(1)->instances.size() - 1;
        Require(result.buildings > 100 && placed == result.buildings, "The buildings join the foliage: " + std::to_string(result.buildings));
        Require(std::any_of(foliage->GetType(1)->instances.begin(), foliage->GetType(1)->instances.end(),
                            [](const FoliageInstance &instance) { return instance.id == 7; }),
                "Hand-placed instances are kept");
        // Instances are local to the entity: a building at the town's middle sits near the entity's origin, on the ground.
        const auto layout = settlement->GetLayout();
        Require(layout && layout->Centre() == glm::vec2(100.0f, 50.0f), "The town is laid out around its entity");
        Require(std::all_of(foliage->GetType(0)->instances.begin(), foliage->GetType(0)->instances.end(),
                            [](const FoliageInstance &instance) { return Near(instance.position.y, -0.15f, 0.01f); }),
                "Buildings stand on the flat ground at the entity's height, sunk a little into it");
        settlement->Generate();
        Require(foliage->GetType(0)->instances.size() + foliage->GetType(1)->instances.size() - 1 == placed,
                "Regenerating replaces the buildings");

        // The buildings are not saved; the settings are.
        Require(!foliage->GetSaveProceduralInstances(), "Generated buildings are not saved with the scene");
        Scene other;
        auto *copyEntity = other.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Copy"}));
        auto *copy = copyEntity->CreateComponent<SettlementComponent>();
        copy->Deserialize(settlement->Serialize());
        Require(copy->GetSettings() == settlement->GetSettings(), "The settings round-trip");

        const auto set = SettlementComponent::Collect(scene);
        Require(set && set->Coverage("Lyon:Urban", {100.0f, 50.0f}) > 0.99f && set->Coverage("Paris:Urban", {100.0f, 50.0f}) == 0.0f,
                "Collect names settlements after their entities");

        settings.seed = 99;
        settlement->SetSettings(settings);
        Require(!settlement->IsUpToDate(), "New settings need generating again");
        entity->SetPosition({120.0f, 10.0f, 50.0f});
        Require(settlement->GetLayout()->Centre() == glm::vec2(120.0f, 50.0f), "Moving the entity moves the town");
    }
}

int main()
{
    try
    {
        Noise();
        Rules();
        Inputs();
        DefinitionFormat();
        BiomesAndTexturing();
        Scattering();
        ClumpNoise();
        PlantCoverQueries();
        CoverScatter();
        CoverLayers();
        WoodlandFormat();
        ComponentGeneration();
        SettlementFormat();
        SettlementLayouts();
        SettlementRules();
        SettlementComponents();
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAILED: " << error.what() << "\n";
        return 1;
    }
    std::cout << "Procedural terrain tests passed.\n";
    return 0;
}
