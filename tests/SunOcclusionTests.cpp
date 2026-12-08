// SunOcclusion.h, SunOcclusionBuilder.h and DistantShadowLanes.h: the distant shadow layers' maths, how a scene's
// terrains and foliage become layers, and the frame lanes that fade them in past the shadow maps.
#include "PlutoGE/render/SunOcclusion.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"

#include "DistantShadowLanes.h"
#include "SunOcclusionBuilder.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace PlutoGE;
using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 0.05f) { return std::abs(a - b) <= tolerance; }

    // A ridge in front of a low sun shadows what lies behind it, not in front of it, and not its own top.
    void CheckOccluderSweep()
    {
        constexpr int size = 64;
        constexpr int ridge = 40;
        std::vector<float> heights(size * size, 0.0f);
        for (int z = 0; z < size; ++z)
            heights[z * size + ridge] = 30.0f; // a one-texel wall along Z
        const auto at = [&](const std::vector<float> &grid, int x, int z) { return grid[z * size + x]; };

        // Sun toward +X at 45 degrees: the shadow falls toward -X, dropping a metre per one-metre texel.
        const auto occluders = ComputeSunOccluderHeights(heights, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
        Require(occluders.size() == heights.size(), "The occluder grid matches the height grid");
        Require(Near(at(occluders, ridge - 1, 10), 29.0f) && Near(at(occluders, ridge - 2, 10), 28.0f) &&
                    Near(at(occluders, ridge - 15, 30), 15.0f),
                "A ridge's occluder height falls with the sun's slope behind it (thin ridges included)");
        Require(at(occluders, ridge - 35, 10) < 0.0f, "The shadow ends where it reaches the ground");
        Require(at(occluders, ridge + 5, 10) < 0.0f, "The sunward side is lit");
        Require(at(occluders, ridge, 10) < 30.0f, "A ridge is not its own occluder: its top is lit");
        Require(Near(at(occluders, ridge + 5, 10), -1.0f), "Flat ground clears its occluder by the sun's rise over a texel");

        // A diagonal sun stays finite and still shadows behind the ridge.
        const auto diagonal = ComputeSunOccluderHeights(heights, size, 1.0f, glm::normalize(glm::vec3(1.0f, 0.5f, 0.7f)));
        bool finite = true;
        for (const float value : diagonal)
            finite &= std::isfinite(value) && value >= kSunOcclusionNoHeight;
        Require(finite && at(diagonal, ridge - 3, 32) > 20.0f, "A diagonal sun shadows behind the ridge");

        // A sun below the horizon or overhead, or a grid with nothing on it, occludes nothing.
        const std::vector<float> nothing(size * size, kSunOcclusionNoHeight);
        Require(ComputeSunOccluderHeights(heights, size, 1.0f, glm::vec3(1.0f, -0.2f, 0.0f)) == nothing,
                "A sun below the horizon is occluded by nothing");
        Require(ComputeSunOccluderHeights(heights, size, 1.0f, glm::vec3(0.0f, 1.0f, 0.0f)) == nothing,
                "An overhead sun casts nothing sideways");
        Require(ComputeSunOccluderHeights(nothing, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f))) == nothing,
                "No terrain casts no shadow");
        Require(ComputeSunOccluderHeights(heights, size + 1, 1.0f, glm::vec3(1.0f)).empty(), "A mismatched grid is rejected");

        // Terrain beside empty texels: the shadow carries onto them instead of fading into "nothing".
        std::vector<float> island(size * size, kSunOcclusionNoHeight);
        island[10 * size + ridge] = 30.0f;
        const auto islandShadow = ComputeSunOccluderHeights(island, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
        Require(Near(at(islandShadow, ridge - 10, 10), 20.0f), "Terrain shadows the empty texels behind it");
    }

    // Crowns spread their area over the texels they overlap, coverages add, and the slab follows the cover.
    // A plane's slope everywhere on it, one-sided at its edges and beside holes, flat where there is no ground.
    void CheckGroundSlopes()
    {
        constexpr int size = 8;
        constexpr float cell = 2.0f;
        std::vector<float> heights(size * size);
        for (int z = 0; z < size; ++z)
            for (int x = 0; x < size; ++x)
                heights[z * size + x] = 0.5f * cell * x - 0.25f * cell * z; // 0.5 m per metre along X, -0.25 along Z
        heights[3 * size + 3] = kSunOcclusionNoHeight;
        const auto slopes = ComputeGroundSlopes(heights, size, cell);
        Require(slopes.size() == heights.size(), "A slope per texel");
        const auto at = [&](int x, int z) { return slopes[z * size + x]; };
        Require(Near(at(4, 5).x, 0.5f, 1e-4f) && Near(at(4, 5).y, -0.25f, 1e-4f), "Central differences inside the plane");
        Require(Near(at(0, 0).x, 0.5f, 1e-4f) && Near(at(7, 7).y, -0.25f, 1e-4f), "One-sided differences at the edges");
        Require(Near(at(2, 3).x, 0.5f, 1e-4f) && Near(at(3, 2).y, -0.25f, 1e-4f), "One-sided differences beside a hole");
        Require(at(3, 3) == glm::vec2(0.0f), "No slope where there is no ground");
        Require(ComputeGroundSlopes(heights, size + 1, cell).empty(), "A mismatched grid has no slopes");
    }

    void CheckCanopy()
    {
        const SunOcclusionGrid grid{{0.0f, 0.0f}, 100.0f, 10}; // 10 m texels
        Require(grid.Valid() && Near(grid.TexelSize(), 10.0f) && grid.TexelCount() == 100u, "Grid geometry");

        const CanopyTree centred{{55.0f, 35.0f}, 2.0f, 12.0f, 2.0f};
        const CanopyCoverage one(grid, std::vector{centred});
        Require(!one.Empty() && one.First() == glm::ivec2(5, 3) && one.Size() == glm::ivec2(1, 1),
                "A crown inside one texel covers only that texel");
        const auto &cell = one.At(5, 3);
        Require(Near(cell.crownArea, 3.14159265f * 4.0f, 1e-3f) && Near(cell.baseArea / cell.crownArea, 2.0f, 1e-4f) &&
                    Near(cell.topArea / cell.crownArea, 12.0f, 1e-4f),
                "A crown adds its area, base and top");

        const CanopyTree straddling{{50.0f, 35.0f}, 0.0f, 10.0f, 2.0f};
        const CanopyCoverage split(grid, std::vector{straddling});
        Require(split.Size() == glm::ivec2(2, 1) && Near(split.At(4, 3).crownArea, split.At(5, 3).crownArea, 1e-4f) &&
                    Near(split.At(4, 3).crownArea + split.At(5, 3).crownArea, 3.14159265f * 4.0f, 1e-3f),
                "A crown across a texel edge splits its area between them");
        Require(CanopyCoverage(grid, std::vector{CanopyTree{{-50.0f, -50.0f}, 0.0f, 10.0f, 2.0f}}).Empty(),
                "A crown off the grid covers nothing");

        auto window = CanopyCoverage::Window({4, 3}, {2, 2});
        window.Add(one);
        window.Add(split);
        Require(Near(window.At(5, 3).crownArea, cell.crownArea + split.At(5, 3).crownArea, 1e-4f) &&
                    window.At(9, 9).crownArea == 0.0f,
                "Coverages add over the window");

        // A fully covered texel: straight down it transmits e^-crownDepth, spread over its height.
        std::vector<CanopyTree> wood;
        for (int z = 0; z < 5; ++z)
            for (int x = 0; x < 5; ++x)
                wood.push_back({{51.0f + 2.0f * x, 31.0f + 2.0f * z}, 0.0f, 20.0f, 1.2f});
        const CanopyCoverage dense(grid, wood);
        // Edge crowns spill into the neighbours: resolve the window over texel (5, 3) alone.
        auto closed = CanopyCoverage::Window({5, 3}, {1, 1});
        closed.Add(dense);
        Require(closed.At(5, 3).crownArea >= 100.0f, "The wood closes over its texel");
        const auto texels = ResolveCanopyTexels(closed, 1, 10.0f, 1.0f);
        Require(texels.size() == 1u && Near(texels[0].x, 20.0f, 1e-3f) &&
                    Near(texels[0].y, kCanopyCrownOpticalDepth / 20.0f, 1e-3f),
                "A closed canopy's extinction carries the crowns' optical depth over its height");
        Require(Near(ResolveCanopyTexels(closed, 1, 10.0f, 2.0f)[0].y, 2.0f * texels[0].y, 1e-4f), "Density scales extinction");
        const auto sparse = ResolveCanopyTexels(one, 1, 10.0f, 1.0f);
        Require(sparse[0].y > 0.0f && sparse[0].y < texels[0].y, "A lone tree's canopy is thinner than a closed one's");
        const auto none = ResolveCanopyTexels(CanopyCoverage::Window({0, 0}, {1, 1}), 1, 10.0f, 1.0f);
        Require(none[0].x == kSunOcclusionNoHeight && none[0].y == 0.0f, "A texel without crowns has no canopy");

        // As occluders: a closed wood is a wall up to near its top, a lone tree almost nothing.
        Require(dense.At(5, 3).crownArea > 0.0f && CanopyOccluderHeight(dense.At(5, 3), 10.0f, 1.0f) > 15.0f,
                "A closed wood occludes grazing light almost to its top");
        Require(CanopyOccluderHeight(one.At(5, 3), 10.0f, 1.0f) < 2.0f + 0.3f * 10.0f, "A lone tree barely occludes");
        Require(CanopyOccluderHeight({}, 10.0f, 1.0f) == kSunOcclusionNoHeight, "No crowns occlude nothing");
    }

    void CheckSettings()
    {
        DistantShadowSettings wild;
        wild.canopyDensity = 99.0f;
        wild.canopyMinHeight = -2.0f;
        wild.impostorGroundShading = std::nanf("");
        wild.resolution = 1;
        wild.canopySkyOcclusion = 3.0f;
        const auto sane = wild.Sanitized();
        Require(sane.canopyDensity == DistantShadowSettings::MaxCanopyDensity && sane.canopyMinHeight == 0.0f &&
                    sane.impostorGroundShading == 0.0f && sane.resolution == DistantShadowSettings::MinResolution &&
                    sane.canopySkyOcclusion == 1.0f,
                "Settings clamp to their ranges");
        wild.canopySkyOcclusion = std::nanf("");
        Require(wild.Sanitized().canopySkyOcclusion == DistantShadowSettings{}.canopySkyOcclusion, "A broken sky occlusion takes its default");
        Require(DistantShadowSettings{}.Sanitized() == DistantShadowSettings{}, "Defaults are in range");
    }

    // The layers take over across the last quarter of the reach they continue, and only for a light with shadows.
    void CheckLanes()
    {
        BasicLighting lighting;
        lighting.shadowsEnabled = true;
        lighting.directionalIntensity = 3.0f;
        lighting.shadowDistance = 200.0f;
        const SunOcclusionGrid terrain{{-100.0f, -50.0f}, 1000.0f, 64};
        const SunOcclusionGrid canopy{{0.0f, 0.0f}, 300.0f, 30};

        const auto lanes = PackDistantShadowLanes(lighting, &terrain, &canopy, 350.0f);
        Require(lanes.Active() && lanes.terrain == glm::vec4(-100.0f, -50.0f, 1000.0f, 150.0f) && Near(lanes.parameters.x, 50.0f),
                "The terrain layer fades in over the shadow distance's last quarter");
        Require(lanes.canopy == glm::vec4(0.0f, 0.0f, 300.0f, 150.0f) && Near(lanes.parameters.y, 50.0f),
                "No tree's own shadow reaches past the sun's shadow distance");
        Require(lanes.parameters.w == 1.0f && Near(lanes.parameters.z, 0.5f), "Terrain shadows on; default ground shading");
        Require(Near(PackDistantShadowLanes(lighting, &terrain, &canopy, 80.0f).canopy.w, 60.0f),
                "The canopy fades in past its trees' own shadow distance");
        Require(PackDistantShadowLanes(lighting, &terrain, &canopy, 0.0f).canopy.w == 0.0f,
                "Trees without shadows of their own are canopy from the camera on");
        Require(Near(lanes.canopySky.x, DistantShadowSettings{}.canopySkyOcclusion), "The canopy dims the sky near the camera by default");
        lighting.distantShadows.canopySkyOcclusion = 0.0f;
        Require(PackDistantShadowLanes(lighting, &terrain, &canopy, 350.0f).canopySky.x == 0.0f, "Near sky occlusion can be turned off");
        lighting.distantShadows.canopySkyOcclusion = 0.8f;
        Require(PackDistantShadowLanes(lighting, &terrain, nullptr, 350.0f).canopySky.x == 0.0f, "No canopy layer dims no sky");
        lighting.distantShadows.canopy = false;
        Require(PackDistantShadowLanes(lighting, &terrain, &canopy, 350.0f).canopySky.x == 0.0f, "Canopy shadows off dims no sky");
        lighting.distantShadows = {};

        lighting.distantShadows.terrain = false;
        const auto groundOnly = PackDistantShadowLanes(lighting, &terrain, nullptr, 0.0f);
        Require(groundOnly.terrain.z > 0.0f && groundOnly.parameters.w == 0.0f && groundOnly.canopy.z == 0.0f,
                "Without terrain shadows the layer stays bound for the impostors' ground");
        lighting.distantShadows.impostorGroundShading = 0.0f;
        Require(!PackDistantShadowLanes(lighting, &terrain, nullptr, 0.0f).Active(), "Nothing left to read the layer");

        lighting.distantShadows = {};
        lighting.shadowsEnabled = false;
        Require(!PackDistantShadowLanes(lighting, &terrain, &canopy, 0.0f).Active(), "A light without shadows gets none far away");
        lighting.shadowsEnabled = true;
        lighting.directionalIntensity = 0.0f;
        Require(!PackDistantShadowLanes(lighting, &terrain, &canopy, 0.0f).Active(), "A dark sun gets none");
        lighting.directionalIntensity = 1.0f;
        lighting.shadowDistance = 0.0f;
        Require(PackDistantShadowLanes(lighting, &terrain, nullptr, 0.0f).terrain.w > 1.0e20f,
                "Shadow maps reaching the far plane leave nothing for the terrain layer");
    }

    scene::TerrainComponent *AddTerrain(scene::Scene &scene, int samples, float cell, float heightScale,
                                        const std::vector<float> &heights)
    {
        auto *entity = scene.AddEntity(std::make_unique<scene::Entity>(scene::EntityConfig{.name = "Ground"}));
        auto *terrain = entity->CreateComponent<scene::TerrainComponent>(scene::TerrainComponentConfig{
            .width = samples, .depth = samples, .cellSize = cell, .heightScale = heightScale});
        scene::TerrainHeightData data;
        data.field = {samples, samples, heights};
        terrain->SetHeightData(data);
        return terrain;
    }

    // A box `height` tall and `width` wide standing on its base: a tree's bounds.
    render::Mesh TreeMesh(float width, float height)
    {
        render::MeshConfig config{};
        const float h = width * 0.5f;
        for (const float y : {0.0f, height})
            for (const float z : {-h, h})
                for (const float x : {-h, h})
                    config.data.vertices.push_back({{x, y, z}, {0, 1, 0}, {0, 0}, {1, 0, 0, 1}});
        config.data.indices = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7, 0, 1, 4, 4, 1, 5};
        return render::Mesh(config);
    }

    // A scene's terrain becomes the terrain layer and its foliage the canopy, rebuilt only when they change.
    void CheckBuilder()
    {
        constexpr int samples = 65;
        constexpr float cell = 4.0f;
        // Samples are metres, clamped to the height scale: ground at 10 m, a ridge at 90 m along Z, east of the middle.
        std::vector<float> heights(samples * samples, 10.0f);
        for (int z = 0; z < samples; ++z)
            heights[z * samples + 48] = 90.0f;
        scene::Scene scene;
        auto *terrain = AddTerrain(scene, samples, cell, 100.0f, heights);

        SunOcclusionBuilder builder;
        SunOcclusionRequest request;
        request.directionToSun = glm::normalize(glm::vec3(1.0f, 0.4f, 0.0f)); // low, in the east
        request.terrain = true;
        request.shadowDistance = 150.0f;
        Require(!builder.Update(scene, {}).terrain, "A request for nothing builds nothing");
        auto night = request;
        night.directionToSun = {1.0f, -0.1f, 0.0f};
        Require(!builder.Update(scene, night).terrain, "A sun below the horizon needs no layers");

        const auto layers = builder.Update(scene, request);
        Require(layers.terrain && layers.terrain->Valid(), "The first frame has its terrain layer at once");
        const auto &layer = *layers.terrain;
        Require(Near(layer.grid.origin.x, 0.0f) && Near(layer.grid.extent, cell * (samples - 1)) && layer.grid.resolution >= 64,
                "The grid covers the terrain at its cell size");
        const auto texelAt = [&](float worldX, float worldZ)
        {
            const glm::ivec2 texel(glm::floor((glm::vec2(worldX, worldZ) - layer.grid.origin) / layer.grid.TexelSize()));
            return layer.texels[static_cast<std::size_t>(texel.y) * static_cast<std::size_t>(layer.grid.resolution) +
                                static_cast<std::size_t>(texel.x)];
        };
        float ground = 0.0f;
        glm::vec3 normal;
        Require(terrain->TrySampleSurface(40.0f, 120.0f, ground, normal), "Sampling the terrain");
        const glm::vec4 west = texelAt(40.0f, 120.0f), east = texelAt(250.0f, 120.0f);
        Require(Near(west.y, ground, 0.5f), "The ground channel holds the terrain's height");
        Require(texelAt(180.0f, 120.0f).x > ground + 20.0f, "Behind the ridge the occluder rises above the ground");
        Require(east.x < east.y, "In front of the ridge the ground is lit");
        Require(builder.Update(scene, request).terrain == layers.terrain, "An unchanged scene keeps its layer");

        // A dense wood west of the ridge: canopy, with its trees' shadow reach capped by the sun's.
        render::Mesh mesh = TreeMesh(3.0f, 12.0f);
        auto *owner = scene.AddEntity(std::make_unique<scene::Entity>(scene::EntityConfig{.name = "Wood"}));
        auto *foliage = owner->CreateComponent<scene::FoliageComponent>();
        foliage->SetMesh(&mesh);
        foliage->SetCastShadows(true);
        foliage->SetMaxShadowDistance(350.0f);
        const auto onGround = [&](float x, float z) -> std::optional<scene::FoliageSurfaceSample>
        {
            float height = 0.0f;
            glm::vec3 up;
            if (!terrain->TrySampleSurface(x, z, height, up)) return std::nullopt;
            return scene::FoliageSurfaceSample{height, up};
        };
        Require(foliage->ApplyBrush({.mode = scene::FoliageBrushMode::Add, .radius = 30.0f, .density = 400}, {60.0f, 0.0f, 120.0f},
                                    onGround) && foliage->GetTotalInstanceCount() > 20,
                "Planting the wood");
        request.canopy = true;
        const auto wooded = builder.Update(scene, request);
        Require(wooded.canopy && wooded.canopy->Valid(), "Foliage tall enough forms a canopy layer");
        Require(Near(wooded.canopyShadowReach, 150.0f), "The trees' shadow reach is capped by the sun's shadow distance");
        const auto &canopy = *wooded.canopy;
        // The trees stand at random, so a texel may fall between crowns: judge the wood's heart as a whole.
        int heart = 0, filled = 0;
        bool standing = true;
        for (int z = 0; z < canopy.grid.resolution; ++z)
            for (int x = 0; x < canopy.grid.resolution; ++x)
            {
                const glm::vec2 centre = canopy.grid.origin + (glm::vec2(x, z) + 0.5f) * canopy.grid.TexelSize();
                if (glm::distance(centre, glm::vec2(60.0f, 120.0f)) > 20.0f)
                    continue;
                ++heart;
                const glm::vec2 slab = canopy.texels[static_cast<std::size_t>(z) * static_cast<std::size_t>(canopy.grid.resolution) +
                                                     static_cast<std::size_t>(x)];
                if (slab.y <= 0.0f)
                    continue;
                ++filled;
                standing = standing && slab.x > ground + 6.0f && slab.x < ground + 16.0f;
            }
        Require(heart > 0 && filled * 2 > heart, "The wood's heart is mostly canopy");
        Require(standing, "The wood's slab stands a tree's height over the ground");
        Require(builder.Update(scene, request).canopy == wooded.canopy, "Unchanged foliage keeps its canopy");

        auto tall = request;
        tall.settings.canopyMinHeight = 20.0f;
        Require(!builder.Update(scene, tall).canopy, "Foliage shorter than the minimum is undergrowth, not canopy");
        foliage->ClearInstances();
        Require(!builder.Update(scene, request).canopy, "Removing the trees removes the canopy");
    }

    // Sky horizons: a pit ringed by a wall 20 m high, 10 texels (40 m) out, hides sin^2(atan(0.5)) of an upward face's
    // sky at its centre.
    void CheckSkyHorizons()
    {
        constexpr int size = 128;
        constexpr float cell = 4.0f, slope = 0.5f;
        const glm::vec2 centre(64.0f);
        std::vector<float> pit(size * size, 0.0f), flat(size * size, 10.0f);
        for (int z = 0; z < size; ++z)
            for (int x = 0; x < size; ++x)
            {
                const float distance = glm::distance(glm::vec2(x, z), centre);
                if (distance >= 9.5f && distance <= 11.0f)
                    pit[z * size + x] = 10.0f * cell * slope * (distance >= 10.0f ? 1.0f : distance / 10.0f);
            }
        const auto flatHorizons = ComputeSkyHorizons(flat, size, cell);
        const SkyHorizon open = DecodeSkyHorizon(flatHorizons[64 * size + 64], cell);
        Require(Near(open.base, 10.0f, 1e-4f) && SkyHorizonBlockedShare(open, {0.0f, 1.0f, 0.0f}, 0.0f) == 0.0f,
                "Flat ground sees the whole sky");

        const auto horizons = ComputeSkyHorizons(pit, size, cell);
        Require(horizons.size() == pit.size(), "One horizon per texel");
        const SkyHorizon floor = DecodeSkyHorizon(horizons[64 * size + 64], cell);
        const float expectedSine = slope / std::sqrt(1.0f + slope * slope);
        for (float sine : floor.sine)
            Require(Near(sine, expectedSine, 0.03f), "The pit's horizon rises to its wall's top");
        const float up = SkyHorizonBlockedShare(floor, {0.0f, 1.0f, 0.0f}, 0.0f);
        Require(Near(up, expectedSine * expectedSine, 0.03f), "An upward face loses sin^2 of the horizon's elevation");
        const float side = SkyHorizonBlockedShare(floor, {1.0f, 0.0f, 0.0f}, 0.0f);
        Require(side > up, "A face turned to the wall loses more of its sky than the floor");
        Require(Near(floor.rise, 20.0f, 2.0f), "The wall rises 20 m above the pit");
        Require(SkyHorizonBlockedShare(floor, {0.0f, 1.0f, 0.0f}, floor.rise * 2.0f) == 0.0f,
                "A receiver above the wall sees the whole sky");
        const float halfway = SkyHorizonBlockedShare(floor, {0.0f, 1.0f, 0.0f}, floor.rise * 0.5f);
        Require(halfway > 0.0f && halfway < up, "A receiver partway up sees over part of the horizon");

        SkyHorizon packed;
        for (int k = 0; k < kSkyHorizonDirections; ++k)
            packed.sine[static_cast<std::size_t>(k)] = static_cast<float>(k) / 7.0f;
        packed.rise = 81.0f;
        packed.base = -12.5f;
        const SkyHorizon unpacked = DecodeSkyHorizon(EncodeSkyHorizon(packed, cell), cell);
        for (int k = 0; k < kSkyHorizonDirections; ++k)
            Require(Near(unpacked.sine[static_cast<std::size_t>(k)], packed.sine[static_cast<std::size_t>(k)], 0.5f / 255.0f + 1e-5f),
                    "Horizon sines survive the packing");
        Require(Near(unpacked.rise, 81.0f, 1.0f) && unpacked.base == -12.5f, "Rise and base survive the packing");
    }
}

int main()
{
    try
    {
        CheckSkyHorizons();
        CheckOccluderSweep();
        CheckGroundSlopes();
        CheckCanopy();
        CheckSettings();
        CheckLanes();
        CheckBuilder();
    }
    catch (const std::exception &error)
    {
        std::cerr << "SunOcclusionTests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "SunOcclusionTests passed\n";
    return 0;
}
