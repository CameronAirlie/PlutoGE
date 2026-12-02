// FogFroxels.h: the froxel grid, its slice spacing, the per-frame jitter and when history may be reused.
#include "PlutoGE/render/FogFroxels.h"
#include "PlutoGE/render/FogTerrainShadow.h"

#include <cmath>
#include <iostream>
#include <set>
#include <tuple>
#include <vector>
#include <stdexcept>

using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const char *message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // FogTerrainShadow.h: a ridge in front of a low sun shadows the fog behind it, not in front of or above it.
    void CheckTerrainShadow()
    {
        constexpr int size = 64;
        constexpr int ridge = 40;
        std::vector<float> heights(size * size, 0.0f);
        for (int z = 0; z < size; ++z)
            heights[z * size + ridge] = 30.0f; // a one-texel wall along Z
        const auto at = [&](const std::vector<float> &grid, int x, int z) { return grid[z * size + x]; };
        const auto approx = [](float a, float b) { return std::abs(a - b) < 0.05f; };

        // Sun toward +X at 45 degrees: the shadow falls toward -X, dropping a metre per one-metre texel.
        const auto shadow = ComputeFogTerrainShadowHeights(heights, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
        Require(shadow.size() == heights.size(), "The shadow grid matches the height grid");
        Require(approx(at(shadow, ridge - 1, 10), 29.0f) && approx(at(shadow, ridge - 2, 10), 28.0f) &&
                    approx(at(shadow, ridge - 15, 30), 15.0f),
                "A ridge's shadow height falls with the sun's slope behind it (thin ridges included)");
        Require(approx(at(shadow, ridge - 35, 10), 0.0f), "The shadow ends where it reaches the ground");
        Require(approx(at(shadow, ridge + 5, 10), 0.0f), "The sunward side is lit");
        Require(approx(at(shadow, ridge, 10), 30.0f), "The ridge itself keeps its height");

        // A diagonal sun stays finite and still shadows behind the ridge.
        const auto diagonal = ComputeFogTerrainShadowHeights(heights, size, 1.0f, glm::normalize(glm::vec3(1.0f, 0.5f, 0.7f)));
        bool finite = true;
        for (const float value : diagonal)
            finite &= std::isfinite(value) && value >= kFogTerrainNoHeight;
        Require(finite && at(diagonal, ridge - 3, 32) > 20.0f, "A diagonal sun shadows behind the ridge");

        // A sun below the horizon, or a grid without terrain, shadows nothing.
        const auto night = ComputeFogTerrainShadowHeights(heights, size, 1.0f, glm::vec3(1.0f, -0.2f, 0.0f));
        Require(night == heights, "A sun below the horizon casts no terrain shadow");
        const std::vector<float> empty(size * size, kFogTerrainNoHeight);
        Require(ComputeFogTerrainShadowHeights(empty, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f))) == empty,
                "No terrain casts no shadow");

        // Terrain beside empty texels: the shadow carries onto them instead of fading into "no terrain".
        std::vector<float> island(size * size, kFogTerrainNoHeight);
        island[10 * size + ridge] = 30.0f;
        const auto islandShadow = ComputeFogTerrainShadowHeights(island, size, 1.0f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
        Require(approx(at(islandShadow, ridge - 10, 10), 20.0f), "Terrain shadows the empty texels behind it");
    }

    void CheckGrid()
    {
        const FogFroxelSettings settings;
        const auto grid = FogFroxelGrid::For(1920, 1080, settings);
        Require(grid.width == 120 && grid.height == 68 && grid.slices == 64, "1080p takes 120 x 68 x 64 froxels");
        Require(grid.AtlasWidth() == 120 * 64 && grid.AtlasHeight() == 68, "The atlas lays the slices side by side");
        const auto tiny = FogFroxelGrid::For(1, 1, {.tilePixels = 0, .slices = 1000});
        Require(tiny.width == 1 && tiny.height == 1 && tiny.slices == FogFroxelGrid::kMaxSlices,
                "Degenerate settings still give a valid grid");
    }

    void CheckSlices()
    {
        Require(FogFroxelSliceDistance(0, 64, 80) == 0 && FogFroxelSliceDistance(64, 64, 80) == 80,
                "Slices span the detail distance");
        // Quadratic spacing: the near half of the slices covers the nearest quarter of the range.
        Require(std::abs(FogFroxelSliceDistance(32, 64, 80) - 20) < 1e-4f, "Slices are finer near the camera");
    }

    void CheckScatteringLayout()
    {
        Require(!FogScatteringLayout{}.Present() && FogScatteringLayout{}.Lanes() == glm::vec4(0.0f),
                "A frame without a scattering volume gives readers zero lanes, so they march");
        const FogScatteringLayout layout{FogFroxelGrid::For(1920, 1080, {}), 80.0f};
        Require(layout.Present() && layout.Lanes() == glm::vec4(120.0f, 68.0f, 64.0f, 80.0f),
                "The scattering volume's lanes are its froxel grid and range");
        Require(!FogScatteringLayout{layout.grid, 0.0f}.Present(), "A volume spanning no distance is absent");
    }

    void CheckJitter()
    {
        std::set<std::tuple<float, float, float>> points;
        for (std::uint64_t frame = 0; frame < 16; ++frame)
        {
            const auto jitter = FogFroxelJitter(frame);
            Require(jitter.x >= 0 && jitter.x < 1 && jitter.y >= 0 && jitter.y < 1 && jitter.z >= 0 && jitter.z < 1,
                    "Jitter stays inside the froxel");
            points.emplace(jitter.x, jitter.y, jitter.z);
        }
        Require(points.size() == 16, "Sixteen frames light sixteen distinct points");
        Require(FogFroxelJitter(3) == FogFroxelJitter(19), "The jitter repeats every sixteen frames");
    }

    void CheckHistory()
    {
        const auto grid = FogFroxelGrid::For(640, 360, {});
        FogFroxelHistory::Appearance appearance{};
        appearance[0] = {1, 1, 1, .05f};
        FogFroxelLighting lighting{.sunDirection = {0, -1, 0}, .sunRadiance = {4, 4, 4}, .ambient = 1, .shadows = true};
        FogFroxelHistory history;
        Require(!history.Observe(grid, appearance, lighting), "The first frame has no history");
        Require(history.Observe(grid, appearance, lighting), "An unchanged frame reuses history");

        auto drifting = lighting;
        drifting.sunRadiance *= 1.02f;
        drifting.sunDirection = glm::normalize(glm::vec3(.01f, -1, 0));
        Require(history.Observe(grid, appearance, drifting), "Gradual lighting changes converge through history");
        auto switched = drifting;
        switched.sunRadiance *= .5f;
        Require(!history.Observe(grid, appearance, switched), "A light step discards history");
        auto toggled = switched;
        toggled.cloudShadows = true;
        Require(!history.Observe(grid, appearance, toggled), "Toggling cloud shadows discards history");

        Require(history.Observe(grid, appearance, toggled), "History returns once the state holds");
        auto easing = appearance;
        easing[0].w = .0505f;
        Require(history.Observe(grid, easing, toggled), "A script easing the fog's density keeps history");
        auto denser = easing;
        denser[0].w = .06f;
        Require(!history.Observe(grid, denser, toggled), "A fog parameter step discards history");
        Require(history.Observe(grid, denser, toggled), "History returns once the fog holds");
        Require(!history.Observe(FogFroxelGrid::For(1280, 720, {}), denser, toggled), "A new grid discards history");
        history.Invalidate();
        Require(!history.Observe(FogFroxelGrid::For(1280, 720, {}), denser, toggled), "Invalidate discards history");
    }
}

int main()
{
    try
    {
        CheckGrid();
        CheckSlices();
        CheckScatteringLayout();
        CheckJitter();
        CheckHistory();
        CheckTerrainShadow();
        std::cout << "Fog froxel tests passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
