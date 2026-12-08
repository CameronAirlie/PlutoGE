#pragma once

#include "PlutoGE/render/SunOcclusion.h"

#include <glm/glm.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

namespace PlutoGE::scene
{
    class Scene;
    class TerrainComponent;
}

namespace PlutoGE::render
{
    // What a frame needs of the sun occlusion layers (SunOcclusion.h).
    struct SunOcclusionRequest
    {
        glm::vec3 directionToSun{0.0f, 1.0f, 0.0f};
        DistantShadowSettings settings; // sanitized by the builder
        // The terrain layer (volumetric fog, or surfaces with terrain shadows or impostor ground shading) and the
        // canopy layer (surfaces with canopy shading).
        bool terrain = false;
        bool canopy = false;
        // The terrain layer's sky horizons (DistantShadowSettings::terrainSkyOcclusion); needs `terrain`.
        bool horizons = false;
        // No tree's own shadow reaches past the sun's shadow distance (SunOcclusionLayers::canopyShadowReach).
        float shadowDistance = std::numeric_limits<float>::max();
    };

    // One scene object summarised as canopy. `key` changes whenever its trees do (instances, transform, settings), and
    // `summarise` builds its coverage on a grid when they did. `shadowReach` is how far from the camera its trees cast
    // realtime shadows (0: none).
    struct CanopyContributor
    {
        const void *object = nullptr;
        std::uint64_t key = 0;
        float shadowReach = 0.0f;
        std::function<CanopyCoverage(const SunOcclusionGrid &)> summarise;
    };

    // A kind of scene object that forms canopy: lists the scene's contributors each frame. Foliage is the built-in one
    // (FoliageCanopySource); a new kind (forest HLOD proxies, buildings seen as porous) adds a source.
    class ICanopySource
    {
    public:
        virtual ~ICanopySource() = default;
        virtual void Collect(const scene::Scene &scene, const DistantShadowSettings &settings,
                             std::vector<CanopyContributor> &contributors) const = 0;
    };

    // Foliage components' instances at least DistantShadowSettings::canopyMinHeight tall, each a crown over its box.
    class FoliageCanopySource final : public ICanopySource
    {
    public:
        void Collect(const scene::Scene &scene, const DistantShadowSettings &settings,
                     std::vector<CanopyContributor> &contributors) const override;
    };

    // Keeps a scene's sun occlusion layers current (docs/DISTANT_SHADOWS.md):
    //   - the grid covers the enabled terrains' XZ footprint, at their finest cell size up to the settings' resolution;
    //   - ground heights are resampled only over the footprints of terrains that changed (heights, holes, transform,
    //     enabled), so a streaming world swapping a tile for its overview costs that tile's texels;
    //   - each canopy contributor's coverage is rebuilt only when its key changes, and the layer re-sums them on a
    //     worker (the first canopy, and its removal, at once);
    //   - the occluder sweep runs on a worker when the ground, the canopy's solid heights or the sun moved, at most every
    //     kSweepInterval (the first one, and one after the grid changes, runs at once so the frame has a layer);
    //   - the sky horizons (ComputeSkyHorizons) run on a worker when the ground or the canopy's solid heights changed, at
    //     most every kHorizonInterval, and attach to the terrain layer. They do not follow the sun. The first set waits
    //     only on grids up to kHorizonWaitTexels; larger ones appear a few frames later.
    class SunOcclusionBuilder
    {
    public:
        static constexpr std::chrono::milliseconds kSweepInterval{250};
        // The sun turns this far (cosine) before the occluders are swept again: about 0.1 degree, invisible.
        static constexpr float kSunTurnCosine = 0.9999985f;
        static constexpr std::chrono::milliseconds kHorizonInterval{1000};
        static constexpr std::size_t kHorizonWaitTexels = 512u * 512u;

        SunOcclusionBuilder();
        ~SunOcclusionBuilder();
        SunOcclusionBuilder(const SunOcclusionBuilder &) = delete;
        SunOcclusionBuilder &operator=(const SunOcclusionBuilder &) = delete;

        // Sources beyond foliage (ICanopySource).
        void AddCanopySource(std::unique_ptr<ICanopySource> source);

        // Null layers when the scene has no enabled terrain, the sun is below the horizon, or the request leaves them out.
        [[nodiscard]] SunOcclusionLayers Update(const scene::Scene &scene, const SunOcclusionRequest &request);

    private:
        struct TerrainEntry
        {
            std::uint64_t heightsRevision = 0, holesRevision = 0;
            glm::mat4 world{1.0f};
            glm::ivec4 texels{0}; // footprint: first x, first z, last x, last z (inclusive)
            bool operator==(const TerrainEntry &other) const
            {
                return heightsRevision == other.heightsRevision && holesRevision == other.holesRevision && world == other.world;
            }
        };
        struct CanopyEntry
        {
            std::uint64_t key = 0;
            float shadowReach = 0.0f;
            std::shared_ptr<const CanopyCoverage> coverage; // shared with canopy jobs
        };
        // A canopy layer and the coverage sum it resolves (null when there are no trees).
        struct CanopyBuild
        {
            std::shared_ptr<const CanopyCoverage> sum;
            std::shared_ptr<CanopySunOcclusion> layer;
        };
        struct SweepResult
        {
            std::shared_ptr<TerrainSunOcclusion> layer;
        };

        // Places the grid; true when it moved or changed size (everything is rebuilt then).
        bool PlaceGrid(const scene::Scene &scene, int maxResolution);
        // Resamples ground heights over the changed terrains' footprints; true when any changed.
        bool UpdateGround(const scene::Scene &scene, bool everything);
        // The ground to change: copied first when a job still holds it.
        std::vector<float> &MutableGround();
        void RasterizeGround(std::vector<float> &ground, const glm::ivec4 &texels);
        // Rebuilds changed contributors' coverage and the canopy layer; true when the canopy's texels changed.
        bool UpdateCanopy(const scene::Scene &scene, const SunOcclusionRequest &request, bool everything);
        void ClearCanopy();
        // Sums the contributors' coverage and resolves the layer; true when that happened at once rather than on a worker.
        bool LaunchCanopy();
        void ApplyCanopy(CanopyBuild build);
        static CanopyBuild BuildCanopy(const std::vector<std::shared_ptr<const CanopyCoverage>> &coverages,
                                       const SunOcclusionGrid &grid, float density, std::uint64_t revision);
        // The sweep's and the horizons' input: ground raised by the canopy's solid heights. Run by the jobs.
        [[nodiscard]] static std::vector<float> OccluderInput(const std::vector<float> &ground, const CanopyCoverage *canopy,
                                                              const SunOcclusionGrid &grid, float density);
        void CollectSweep();
        void LaunchSweep(const glm::vec3 &sun, bool wait);
        // Horizons: collects a finished job, drops them when not requested or the grid changed, and launches a job when
        // the ground or the solid canopy changed.
        void UpdateHorizons(const SunOcclusionRequest &request, bool regrid);
        void LaunchHorizons(bool wait);
        // Gives the current terrain layer the current horizons, as a new revision (copied on a worker unless `wait`) if
        // the renderer may have seen it.
        void AttachHorizons(bool fresh, bool wait = false);

        std::vector<std::unique_ptr<ICanopySource>> m_canopySources;

        SunOcclusionGrid m_grid;
        glm::vec4 m_footprint{0.0f}; // world XZ lower and upper of the terrains
        float m_finestCell = std::numeric_limits<float>::max();
        std::unordered_map<const scene::TerrainComponent *, TerrainEntry> m_terrains;
        // Shared with the jobs launched from it and never changed while they hold it (MutableGround).
        std::shared_ptr<std::vector<float>> m_ground;

        std::unordered_map<const void *, CanopyEntry> m_canopyEntries;
        std::shared_ptr<const CanopyCoverage> m_canopyCoverage; // the sum over m_canopyEntries, on m_grid's texels
        float m_canopyDensity = -1.0f;
        float m_canopyShadowReach = 0.0f;
        std::shared_ptr<CanopySunOcclusion> m_canopy;
        bool m_canopySolidChanged = false;
        bool m_canopyDirty = false; // the entries changed since the last layer was launched
        std::future<CanopyBuild> m_canopyJob;

        bool m_groundChanged = false;
        glm::vec3 m_sweptSun{0.0f};
        std::chrono::steady_clock::time_point m_lastSweep{};
        std::future<SweepResult> m_sweep;
        std::shared_ptr<TerrainSunOcclusion> m_terrain;
        std::uint64_t m_revision = 0;

        std::shared_ptr<const std::vector<glm::vec4>> m_horizons;
        std::future<std::shared_ptr<const std::vector<glm::vec4>>> m_horizonJob;
        bool m_horizonsDirty = true;
        std::chrono::steady_clock::time_point m_lastHorizons{};
    };
}
