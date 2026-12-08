#include "SunOcclusionBuilder.h"

#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace PlutoGE::render
{
    namespace
    {
        // World XZ lower (xy) and upper (zw) corners of a terrain's footprint.
        glm::vec4 TerrainFootprint(const scene::TerrainComponent &terrain, const glm::mat4 &world)
        {
            const float sizeX = static_cast<float>(terrain.GetWidth() - 1) * terrain.GetCellSize();
            const float sizeZ = static_cast<float>(terrain.GetDepth() - 1) * terrain.GetCellSize();
            glm::vec2 lower(std::numeric_limits<float>::max()), upper(std::numeric_limits<float>::lowest());
            for (const glm::vec2 corner : {glm::vec2(0.0f), glm::vec2(sizeX, 0.0f), glm::vec2(0.0f, sizeZ), glm::vec2(sizeX, sizeZ)})
            {
                const glm::vec3 point = glm::vec3(world * glm::vec4(corner.x, 0.0f, corner.y, 1.0f));
                lower = glm::min(lower, glm::vec2(point.x, point.z));
                upper = glm::max(upper, glm::vec2(point.x, point.z));
            }
            return {lower, upper};
        }

        // The enabled terrains with heights, in the scene's order.
        template <typename Visit>
        void ForEachTerrain(const scene::Scene &scene, Visit &&visit)
        {
            for (const auto *terrain : scene.GetTerrainComponents())
            {
                const auto *owner = terrain ? terrain->GetOwner() : nullptr;
                if (!owner || !terrain->IsEnabled() || !owner->IsActiveInHierarchy() || terrain->GetHeightSamples().empty())
                    continue;
                visit(*terrain, owner->GetWorldTransform());
            }
        }

        // The texels whose centres a world XZ footprint can reach, with a texel of margin: first x, first z, last x,
        // last z (inclusive).
        glm::ivec4 FootprintTexels(const SunOcclusionGrid &grid, const glm::vec4 &footprint)
        {
            const float texel = grid.TexelSize();
            const auto range = [&](float lower, float upper, float origin)
            {
                const int first = static_cast<int>(std::floor((lower - origin) / texel - 0.5f)) - 1;
                const int last = static_cast<int>(std::ceil((upper - origin) / texel - 0.5f)) + 1;
                return glm::ivec2(std::clamp(first, 0, grid.resolution - 1), std::clamp(last, 0, grid.resolution - 1));
            };
            const glm::ivec2 x = range(footprint.x, footprint.z, grid.origin.x);
            const glm::ivec2 z = range(footprint.y, footprint.w, grid.origin.y);
            return {x.x, z.x, x.y, z.y};
        }

        bool Overlaps(const glm::ivec4 &a, const glm::ivec4 &b)
        {
            return a.x <= b.z && b.x <= a.z && a.y <= b.w && b.y <= a.w;
        }

        std::uint64_t HashBytes(std::uint64_t hash, const void *data, std::size_t size)
        {
            const auto *bytes = static_cast<const unsigned char *>(data);
            for (std::size_t index = 0; index < size; ++index)
                hash = (hash ^ bytes[index]) * 1099511628211ull;
            return hash;
        }

        template <typename Value>
        std::uint64_t Hash(std::uint64_t hash, const Value &value)
        {
            return HashBytes(hash, &value, sizeof(Value));
        }
    }

    void FoliageCanopySource::Collect(const scene::Scene &scene, const DistantShadowSettings &settings,
                                      std::vector<CanopyContributor> &contributors) const
    {
        for (const auto *foliage : scene.GetFoliageComponents())
        {
            const auto *owner = foliage ? foliage->GetOwner() : nullptr;
            if (!owner || !foliage->IsEnabled() || !owner->IsActiveInHierarchy() || foliage->GetTotalInstanceCount() == 0)
                continue;
            const glm::mat4 world = owner->GetWorldTransform();
            // How far its trees cast realtime shadows: per type, its own switch and distance over the component's.
            float reach = 0.0f;
            for (std::size_t index = 0; index < foliage->GetTypeCount(); ++index)
            {
                const auto *type = foliage->GetType(index);
                const bool casts = type->asset.shadows == scene::FoliageShadowMode::Inherit
                                       ? foliage->GetCastShadows()
                                       : type->asset.shadows == scene::FoliageShadowMode::On;
                if (casts)
                    reach = std::max(reach, type->asset.maxShadowDistance > 0.0f ? type->asset.maxShadowDistance
                                                                                 : foliage->GetMaxShadowDistance());
            }
            std::uint64_t key = 14695981039346656037ull;
            key = Hash(key, foliage->GetRevision());
            key = Hash(key, world);
            key = Hash(key, settings.canopyMinHeight);
            const float minHeight = settings.canopyMinHeight;
            contributors.push_back({foliage, key, reach, [foliage, minHeight](const SunOcclusionGrid &grid)
            {
                std::vector<CanopyTree> trees;
                trees.reserve(foliage->GetTotalInstanceCount());
                foliage->ForEachInstanceBounds({}, [&](std::size_t, const scene::FoliageInstanceBounds &bounds)
                {
                    // The instance's world box: its crown's height and spread.
                    const glm::vec3 centre = glm::vec3(bounds.model * glm::vec4((bounds.localMin + bounds.localMax) * 0.5f, 1.0f));
                    const glm::vec3 half = (bounds.localMax - bounds.localMin) * 0.5f;
                    const glm::mat3 linear(bounds.model);
                    const glm::vec3 extent = glm::abs(linear[0]) * half.x + glm::abs(linear[1]) * half.y + glm::abs(linear[2]) * half.z;
                    if (2.0f * extent.y < minHeight)
                        return;
                    trees.push_back({glm::vec2(centre.x, centre.z), centre.y - extent.y, centre.y + extent.y,
                                     0.5f * (extent.x + extent.z)});
                });
                return CanopyCoverage(grid, trees);
            }});
        }
    }

    SunOcclusionBuilder::SunOcclusionBuilder()
    {
        m_canopySources.push_back(std::make_unique<FoliageCanopySource>());
    }

    SunOcclusionBuilder::~SunOcclusionBuilder()
    {
        if (m_sweep.valid())
            m_sweep.wait();
        if (m_horizonJob.valid())
            m_horizonJob.wait();
    }

    void SunOcclusionBuilder::AddCanopySource(std::unique_ptr<ICanopySource> source)
    {
        if (source)
            m_canopySources.push_back(std::move(source));
    }

    bool SunOcclusionBuilder::PlaceGrid(const scene::Scene &scene, int maxResolution)
    {
        glm::vec2 lower(std::numeric_limits<float>::max()), upper(std::numeric_limits<float>::lowest());
        float finestCell = std::numeric_limits<float>::max();
        bool any = false;
        ForEachTerrain(scene, [&](const scene::TerrainComponent &terrain, const glm::mat4 &world)
        {
            const glm::vec4 footprint = TerrainFootprint(terrain, world);
            lower = glm::min(lower, glm::vec2(footprint.x, footprint.y));
            upper = glm::max(upper, glm::vec2(footprint.z, footprint.w));
            const float scale = glm::length(glm::vec3(world[0]));
            finestCell = std::min(finestCell, terrain.GetCellSize() * std::max(scale, 1.0e-3f));
            any = true;
        });
        if (!any)
        {
            const bool changed = m_grid.Valid();
            m_grid = {};
            m_footprint = glm::vec4(0.0f);
            m_finestCell = std::numeric_limits<float>::max();
            return changed;
        }
        // The finest cell only ever shrinks while the footprint holds: a streaming world's detailed tiles come and go,
        // and the grid should not change size with them.
        const glm::vec4 footprint(lower, upper);
        if (glm::any(glm::greaterThan(glm::abs(footprint - m_footprint), glm::vec4(1.0e-3f))))
        {
            m_footprint = footprint;
            m_finestCell = finestCell;
        }
        else
            m_finestCell = std::min(m_finestCell, finestCell);
        SunOcclusionGrid grid;
        grid.origin = lower;
        grid.extent = std::max(std::max(upper.x - lower.x, upper.y - lower.y), 1.0e-3f);
        grid.resolution = std::clamp(static_cast<int>(std::ceil(grid.extent / std::max(m_finestCell, 1.0e-3f))) + 1, 2,
                                     maxResolution);
        if (grid == m_grid)
            return false;
        m_grid = grid;
        return true;
    }

    bool SunOcclusionBuilder::UpdateGround(const scene::Scene &scene, bool everything)
    {
        if (everything)
        {
            m_terrains.clear();
            m_ground.assign(m_grid.TexelCount(), kSunOcclusionNoHeight);
        }
        std::vector<glm::ivec4> dirty;
        std::unordered_map<const scene::TerrainComponent *, TerrainEntry> current;
        current.reserve(m_terrains.size());
        ForEachTerrain(scene, [&](const scene::TerrainComponent &terrain, const glm::mat4 &world)
        {
            TerrainEntry entry{terrain.GetHeightsRevision(), terrain.GetHolesRevision(), world};
            entry.texels = FootprintTexels(m_grid, TerrainFootprint(terrain, world));
            if (const auto found = m_terrains.find(&terrain); found == m_terrains.end())
                dirty.push_back(entry.texels);
            else if (!(found->second == entry))
            {
                dirty.push_back(found->second.texels);
                dirty.push_back(entry.texels);
            }
            current.emplace(&terrain, entry);
        });
        for (const auto &[terrain, entry] : m_terrains)
            if (!current.contains(terrain))
                dirty.push_back(entry.texels);
        m_terrains = std::move(current);
        if (dirty.empty())
            return false;
        core::CpuScope scope("Sun occlusion ground heights", core::CpuCategory::Rendering);
        for (const auto &texels : dirty)
            RasterizeGround(texels);
        return true;
    }

    void SunOcclusionBuilder::RasterizeGround(const glm::ivec4 &texels)
    {
        const std::size_t size = static_cast<std::size_t>(m_grid.resolution);
        for (int z = texels.y; z <= texels.w; ++z)
            std::fill_n(m_ground.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(z) * size + static_cast<std::size_t>(texels.x)),
                        texels.z - texels.x + 1, kSunOcclusionNoHeight);
        const float texel = m_grid.TexelSize();
        // Every terrain over the rectangle raises its texels to its surface: where terrains overlap the highest wins.
        for (const auto &[terrain, entry] : m_terrains)
        {
            if (!Overlaps(entry.texels, texels))
                continue;
            const glm::mat4 toLocal = glm::inverse(entry.world);
            const glm::ivec4 range(std::max(entry.texels.x, texels.x), std::max(entry.texels.y, texels.y),
                                   std::min(entry.texels.z, texels.z), std::min(entry.texels.w, texels.w));
            for (int z = range.y; z <= range.w; ++z)
                for (int x = range.x; x <= range.z; ++x)
                {
                    const glm::vec2 worldXz = m_grid.origin + (glm::vec2(static_cast<float>(x), static_cast<float>(z)) + 0.5f) * texel;
                    const glm::vec3 local = glm::vec3(toLocal * glm::vec4(worldXz.x, 0.0f, worldXz.y, 1.0f));
                    float height = 0.0f;
                    glm::vec3 normal(0.0f, 1.0f, 0.0f);
                    if (!terrain->TrySampleSurface(local.x, local.z, height, normal))
                        continue;
                    const float worldHeight = glm::vec3(entry.world * glm::vec4(local.x, height, local.z, 1.0f)).y;
                    float &cell = m_ground[static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x)];
                    cell = std::max(cell, worldHeight);
                }
        }
    }

    void SunOcclusionBuilder::ClearCanopy()
    {
        if (m_canopy || !m_canopyCoverage.Empty())
            m_canopySolidChanged = true;
        m_canopyEntries.clear();
        m_canopyCoverage = {};
        m_canopy.reset();
        m_canopyShadowReach = 0.0f;
    }

    bool SunOcclusionBuilder::UpdateCanopy(const scene::Scene &scene, const SunOcclusionRequest &request, bool everything)
    {
        if (!request.canopy)
        {
            ClearCanopy();
            return false;
        }
        if (everything)
            ClearCanopy();
        std::vector<CanopyContributor> contributors;
        for (const auto &source : m_canopySources)
            source->Collect(scene, request.settings, contributors);

        bool changed = request.settings.canopyDensity != m_canopyDensity;
        float reach = 0.0f;
        std::unordered_map<const void *, CanopyEntry> current;
        current.reserve(contributors.size());
        for (auto &contributor : contributors)
        {
            reach = std::max(reach, contributor.shadowReach);
            if (const auto found = m_canopyEntries.find(contributor.object);
                found != m_canopyEntries.end() && found->second.key == contributor.key)
            {
                current.emplace(contributor.object, std::move(found->second));
                continue;
            }
            core::CpuScope scope("Sun occlusion canopy coverage", core::CpuCategory::Rendering);
            current.emplace(contributor.object,
                            CanopyEntry{contributor.key, contributor.shadowReach, contributor.summarise(m_grid)});
            changed = true;
        }
        changed = changed || current.size() != m_canopyEntries.size();
        m_canopyEntries = std::move(current);
        m_canopyShadowReach = std::min(reach, request.shadowDistance);
        if (!changed)
            return false;

        // The window over every contributor's coverage, square, and their sum in it.
        m_canopyDensity = request.settings.canopyDensity;
        glm::ivec2 first(std::numeric_limits<int>::max()), last(std::numeric_limits<int>::lowest());
        for (const auto &[object, entry] : m_canopyEntries)
            if (!entry.coverage.Empty())
            {
                first = glm::min(first, entry.coverage.First());
                last = glm::max(last, entry.coverage.First() + entry.coverage.Size() - 1);
            }
        m_canopySolidChanged = true;
        if (first.x > last.x)
        {
            m_canopyCoverage = {};
            m_canopy.reset();
            return true;
        }
        const int resolution = std::max(last.x - first.x, last.y - first.y) + 1;
        m_canopyCoverage = CanopyCoverage::Window(first, glm::ivec2(resolution));
        for (const auto &[object, entry] : m_canopyEntries)
            m_canopyCoverage.Add(entry.coverage);
        const float texel = m_grid.TexelSize();
        auto canopy = std::make_shared<CanopySunOcclusion>();
        canopy->grid = {m_grid.origin + glm::vec2(first) * texel, static_cast<float>(resolution) * texel, resolution};
        canopy->texels = ResolveCanopyTexels(m_canopyCoverage, resolution, texel, m_canopyDensity);
        canopy->revision = ++m_revision;
        m_canopy = std::move(canopy);
        return true;
    }

    std::vector<float> SunOcclusionBuilder::OccluderInput() const
    {
        std::vector<float> input = m_ground;
        if (m_canopyCoverage.Empty())
            return input;
        const float texel = m_grid.TexelSize();
        const glm::ivec2 first = glm::max(m_canopyCoverage.First(), glm::ivec2(0));
        const glm::ivec2 last = glm::min(m_canopyCoverage.First() + m_canopyCoverage.Size() - 1, glm::ivec2(m_grid.resolution - 1));
        for (int z = first.y; z <= last.y; ++z)
            for (int x = first.x; x <= last.x; ++x)
            {
                float &cell = input[static_cast<std::size_t>(z) * static_cast<std::size_t>(m_grid.resolution) + static_cast<std::size_t>(x)];
                cell = std::max(cell, CanopyOccluderHeight(m_canopyCoverage.At(x, z), texel, m_canopyDensity));
            }
        return input;
    }

    void SunOcclusionBuilder::CollectSweep()
    {
        if (m_sweep.valid() && m_sweep.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            m_terrain = m_sweep.get().layer;
            AttachHorizons(true);
        }
    }

    void SunOcclusionBuilder::LaunchSweep(const glm::vec3 &sun, bool wait)
    {
        auto layer = std::make_shared<TerrainSunOcclusion>();
        layer->grid = m_grid;
        layer->revision = ++m_revision;
        m_sweep = std::async(std::launch::async, [layer, input = OccluderInput(), ground = m_ground, sun]() mutable
        {
            core::CpuScope scope("Sun occlusion sweep", core::CpuCategory::Rendering);
            const auto occluders = ComputeSunOccluderHeights(input, layer->grid.resolution, layer->grid.TexelSize(), sun);
            const auto slopes = ComputeGroundSlopes(ground, layer->grid.resolution, layer->grid.TexelSize());
            layer->texels.resize(ground.size());
            for (std::size_t index = 0; index < ground.size(); ++index)
            {
                const glm::vec2 slope = index < slopes.size() ? slopes[index] : glm::vec2(0.0f);
                layer->texels[index] = {index < occluders.size() ? occluders[index] : kSunOcclusionNoHeight, ground[index],
                                        slope.x, slope.y};
            }
            return SweepResult{std::move(layer)};
        });
        m_sweptSun = sun;
        m_lastSweep = std::chrono::steady_clock::now();
        m_groundChanged = m_canopySolidChanged = false;
        if (wait)
        {
            m_terrain = m_sweep.get().layer;
            AttachHorizons(true);
        }
    }

    void SunOcclusionBuilder::UpdateHorizons(const SunOcclusionRequest &request, bool regrid)
    {
        const auto drop = [&]
        {
            if (m_horizonJob.valid())
                m_horizonJob.wait();
            m_horizonJob = {};
            m_horizons.reset();
            m_horizonsDirty = true;
        };
        if (!request.horizons || !request.terrain)
        {
            drop();
            AttachHorizons(false);
            return;
        }
        if (regrid)
            drop();
        if (m_horizonJob.valid() && m_horizonJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto horizons = m_horizonJob.get();
            if (horizons && horizons->size() == m_grid.TexelCount())
            {
                m_horizons = std::move(horizons);
                AttachHorizons(false);
            }
        }
        if (m_horizonsDirty && !m_horizonJob.valid())
        {
            const bool first = !m_horizons;
            if (first || std::chrono::steady_clock::now() - m_lastHorizons >= kHorizonInterval)
                LaunchHorizons(first && m_grid.TexelCount() <= kHorizonWaitTexels);
        }
    }

    void SunOcclusionBuilder::LaunchHorizons(bool wait)
    {
        m_horizonJob = std::async(std::launch::async,
                                  [input = OccluderInput(), resolution = m_grid.resolution, cell = m_grid.TexelSize()]
        {
            core::CpuScope scope("Sun occlusion sky horizons", core::CpuCategory::Rendering);
            return std::make_shared<const std::vector<glm::vec4>>(ComputeSkyHorizons(input, resolution, cell));
        });
        m_horizonsDirty = false;
        m_lastHorizons = std::chrono::steady_clock::now();
        if (wait)
        {
            m_horizons = m_horizonJob.get();
            AttachHorizons(false);
        }
    }

    void SunOcclusionBuilder::AttachHorizons(bool fresh)
    {
        if (!m_terrain)
            return;
        auto horizons = m_horizons && m_horizons->size() == m_terrain->texels.size() ? m_horizons : nullptr;
        if (m_terrain->horizons == horizons)
            return;
        if (fresh)
        {
            // Nothing has seen this layer yet.
            m_terrain->horizons = std::move(horizons);
            return;
        }
        auto layer = std::make_shared<TerrainSunOcclusion>(*m_terrain);
        layer->horizons = std::move(horizons);
        layer->revision = ++m_revision;
        m_terrain = std::move(layer);
    }

    SunOcclusionLayers SunOcclusionBuilder::Update(const scene::Scene &scene, const SunOcclusionRequest &input)
    {
        SunOcclusionRequest request = input;
        request.settings = input.settings.Sanitized();
        if ((!request.terrain && !request.canopy) || !(request.directionToSun.y > 0.0f))
            return {};
        CollectSweep();
        const bool regrid = PlaceGrid(scene, request.settings.resolution);
        if (!m_grid.Valid())
        {
            if (m_sweep.valid())
                m_sweep.wait();
            m_sweep = {};
            m_terrains.clear();
            m_ground.clear();
            ClearCanopy();
            m_terrain.reset();
            if (m_horizonJob.valid())
                m_horizonJob.wait();
            m_horizonJob = {};
            m_horizons.reset();
            m_horizonsDirty = true;
            return {};
        }
        if (regrid)
        {
            // Everything is rebuilt on the new grid; a sweep still running on the old one is dropped.
            if (m_sweep.valid())
                m_sweep.wait();
            m_sweep = {};
            m_terrain.reset();
        }
        if (UpdateGround(scene, regrid))
            m_groundChanged = m_horizonsDirty = true;
        if (UpdateCanopy(scene, request, regrid))
            m_horizonsDirty = true;
        UpdateHorizons(request, regrid);

        if (request.terrain && !m_sweep.valid())
        {
            const glm::vec3 sun = glm::normalize(request.directionToSun);
            const bool sunTurned = glm::dot(sun, m_sweptSun) < kSunTurnCosine;
            if (!m_terrain)
                LaunchSweep(sun, true);
            else if ((m_groundChanged || m_canopySolidChanged || sunTurned) &&
                     std::chrono::steady_clock::now() - m_lastSweep >= kSweepInterval)
                LaunchSweep(sun, false);
        }

        SunOcclusionLayers layers;
        if (request.terrain)
            layers.terrain = m_terrain;
        if (request.canopy)
        {
            layers.canopy = m_canopy;
            layers.canopyShadowReach = m_canopyShadowReach;
        }
        return layers;
    }
}
