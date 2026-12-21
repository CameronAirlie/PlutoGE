#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/assets/Project.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <thread>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr std::array<char, 8> kMagic{'P', 'L', 'P', 'R', 'B', 0, 0, 0};
        constexpr std::uint32_t kFileVersion = 2;
        constexpr int kMaxLatticeUnits = (1 << 21) - 1;

        void Fail(std::string *error, std::string message)
        {
            if (error)
                *error = std::move(message);
        }

        int Pow3(int exponent)
        {
            int value = 1;
            for (int i = 0; i < exponent; ++i)
                value *= 3;
            return value;
        }

        std::uint64_t Key(glm::ivec3 coordinates)
        {
            return static_cast<std::uint64_t>(coordinates.x) | (static_cast<std::uint64_t>(coordinates.y) << 21) |
                   (static_cast<std::uint64_t>(coordinates.z) << 42);
        }

        std::uint16_t Half(float value)
        {
            if (!std::isfinite(value))
                value = 0.0f;
            return glm::packHalf1x16(std::clamp(value, -65504.0f, 65504.0f));
        }

        float Float(std::uint16_t value) { return glm::unpackHalf1x16(value); }

        // Akenine-Moller's separating-axis test: does the triangle overlap the box?
        bool TriangleOverlapsBox(glm::vec3 centre, glm::vec3 half, const glm::vec3 *corners)
        {
            const glm::vec3 v0 = corners[0] - centre, v1 = corners[1] - centre, v2 = corners[2] - centre;
            const glm::vec3 edges[3] = {v1 - v0, v2 - v1, v0 - v2};
            // The nine cross products of the box axes and the edges.
            for (const auto &edge : edges)
                for (int axis = 0; axis < 3; ++axis)
                {
                    glm::vec3 unit(0.0f);
                    unit[axis] = 1.0f;
                    const glm::vec3 a = glm::cross(unit, edge);
                    const float p0 = glm::dot(a, v0), p1 = glm::dot(a, v1), p2 = glm::dot(a, v2);
                    const float radius = half.x * std::abs(a.x) + half.y * std::abs(a.y) + half.z * std::abs(a.z);
                    if (std::min({p0, p1, p2}) > radius || std::max({p0, p1, p2}) < -radius)
                        return false;
                }
            // The box's faces.
            for (int axis = 0; axis < 3; ++axis)
                if (std::min({v0[axis], v1[axis], v2[axis]}) > half[axis] || std::max({v0[axis], v1[axis], v2[axis]}) < -half[axis])
                    return false;
            // The triangle's plane.
            const glm::vec3 normal = glm::cross(edges[0], edges[1]);
            const float radius = half.x * std::abs(normal.x) + half.y * std::abs(normal.y) + half.z * std::abs(normal.z);
            return std::abs(glm::dot(normal, v0)) <= radius;
        }

        // Who placed geometry in a brick or node: the scene itself and/or streamed sections (sorted).
        struct Owners
        {
            bool persistent = false;
            std::vector<std::int32_t> sections;

            bool Has(std::int32_t owner) const
            {
                return owner < 0 ? persistent : std::ranges::binary_search(sections, owner);
            }
            void Add(std::int32_t owner)
            {
                if (owner < 0)
                {
                    persistent = true;
                    return;
                }
                const auto at = std::ranges::lower_bound(sections, owner);
                if (at == sections.end() || *at != owner)
                    sections.insert(at, owner);
            }
            void Merge(const Owners &other)
            {
                persistent = persistent || other.persistent;
                for (const auto owner : other.sections)
                    Add(owner);
            }
        };
        using Occupancy = std::unordered_map<std::uint64_t, Owners>;

        glm::ivec3 Unkey(std::uint64_t key)
        {
            return {static_cast<int>(key & 0x1FFFFF), static_cast<int>((key >> 21) & 0x1FFFFF),
                    static_cast<int>((key >> 42) & 0x1FFFFF)};
        }

        // Level-0 bricks a triangle passes within one finest cell of, with the owners of those triangles. The
        // separating-axis tests run over all cores: each worker takes a slice of the triangles and the slices merge.
        // Nothing (std::nullopt) once one worker has marked more than `limit` bricks: callers pass a count no layout within
        // its budget reaches, so the huge maps of a far too fine spacing are never built.
        std::optional<Occupancy> OccupiedBricks(const AdaptiveProbeVolume &volume, std::span<const glm::vec3> corners,
                                                std::span<const std::int32_t> sections, std::size_t limit)
        {
            std::atomic<bool> over{false};
            const glm::ivec3 units = volume.topResolution * volume.TopLattice();
            const float brickWorld = kAdaptiveProbeBrickCells * volume.spacing;
            const glm::ivec3 level0Bricks = units / kAdaptiveProbeBrickCells;
            const float margin = volume.spacing;
            const std::size_t triangles = corners.size() / 3;
            const auto mark = [&](std::size_t first, std::size_t last, Occupancy &occupied)
            {
                for (std::size_t triangle = first; triangle < last && !over.load(std::memory_order_relaxed); ++triangle)
                {
                    const glm::vec3 *points = &corners[triangle * 3];
                    const std::int32_t owner = triangle < sections.size() ? sections[triangle] : -1;
                    const glm::vec3 low = glm::min(points[0], glm::min(points[1], points[2])) - margin - volume.origin;
                    const glm::vec3 high = glm::max(points[0], glm::max(points[1], points[2])) + margin - volume.origin;
                    const glm::ivec3 lowBrick = glm::max(glm::ivec3(glm::floor(low / brickWorld)), glm::ivec3(0));
                    const glm::ivec3 highBrick = glm::min(glm::ivec3(glm::floor(high / brickWorld)), level0Bricks - 1);
                    if (glm::any(glm::lessThan(highBrick, lowBrick)))
                        continue;
                    const glm::vec3 half(brickWorld * 0.5f + margin);
                    for (int z = lowBrick.z; z <= highBrick.z; ++z)
                        for (int y = lowBrick.y; y <= highBrick.y; ++y)
                            for (int x = lowBrick.x; x <= highBrick.x; ++x)
                            {
                                const glm::ivec3 brick(x, y, z);
                                const auto found = occupied.find(Key(brick));
                                if (found != occupied.end() && found->second.Has(owner))
                                    continue;
                                const glm::vec3 centre = volume.origin + (glm::vec3(brick) + 0.5f) * brickWorld;
                                if (TriangleOverlapsBox(centre, half, points))
                                {
                                    occupied[Key(brick)].Add(owner);
                                    if (occupied.size() > limit)
                                    {
                                        over.store(true, std::memory_order_relaxed);
                                        return;
                                    }
                                }
                            }
                }
            };
            // Slices of at least 4096 triangles: below that a thread costs more than it saves.
            const std::size_t workers = std::clamp<std::size_t>(triangles / 4096, 1,
                                                                std::max(1u, std::thread::hardware_concurrency()));
            std::vector<Occupancy> slices(workers);
            {
                std::vector<std::jthread> threads;
                for (std::size_t worker = 1; worker < workers; ++worker)
                    threads.emplace_back([&, worker] {
                        mark(triangles * worker / workers, triangles * (worker + 1) / workers, slices[worker]);
                    });
                mark(0, triangles / workers, slices[0]);
            }
            if (over.load())
                return std::nullopt;
            for (std::size_t worker = 1; worker < workers; ++worker)
                for (auto &[key, owners] : slices[worker])
                    slices[0][key].Merge(owners);
            return std::move(slices[0]);
        }

        // Builds the bricks and probe lattice points of one attempt; false when the lattice is too large to address.
        // A finest brick adds at least its 2 x 2 x 2 inner probes, which no other brick shares.
        constexpr std::size_t kMinProbesPerBrick = 8;

        // False when the lattice is too fine to address, or when the layout cannot fit `probeBudget`: more occupied
        // finest bricks than that alone hold more probes.
        bool BuildLayout(AdaptiveProbeVolume &volume, std::span<const glm::vec3> corners, std::span<const std::int32_t> sections,
                         std::size_t probeBudget)
        {
            const int topLattice = volume.TopLattice();
            const glm::ivec3 units = volume.topResolution * topLattice;
            if (glm::any(glm::greaterThan(units, glm::ivec3(kMaxLatticeUnits))))
                return false;
            const bool sectioned = std::ranges::any_of(sections, [](std::int32_t owner) { return owner >= 0; });
            std::vector<Occupancy> occupied(static_cast<std::size_t>(volume.levels));
            auto finest = OccupiedBricks(volume, corners, sections, probeBudget);
            if (!finest)
                return false;
            occupied[0] = std::move(*finest);
            // A node of level l (in level-l brick units) holds the geometry of the level-0 bricks inside it.
            for (int level = 1; level < volume.levels; ++level)
            {
                const int scale = Pow3(level);
                auto &nodes = occupied[static_cast<std::size_t>(level)];
                for (const auto &[key, owners] : occupied[0])
                    nodes[Key(Unkey(key) / scale)].Merge(owners);
            }
            volume.bricks.clear();
            volume.groups.clear();
            std::map<std::vector<std::int32_t>, std::int32_t> groups;
            const auto groupOf = [&](const std::vector<std::int32_t> &owners) {
                const auto [found, added] = groups.try_emplace(owners, static_cast<std::int32_t>(volume.groups.size()));
                if (added)
                    volume.groups.push_back({std::vector<std::uint32_t>(owners.begin(), owners.end())});
                return found->second;
            };
            // `group` is that of the fallback brick above (-1: none). A node refined for streamed sections' geometry
            // alone is a fallback brick of their group, and the bricks refining it belong to the group.
            const std::function<void(int, glm::ivec3, std::int32_t)> visit = [&](int level, glm::ivec3 node, std::int32_t group)
            {
                const Owners *owners = nullptr;
                if (level > 0)
                    if (const auto found = occupied[static_cast<std::size_t>(level)].find(Key(node));
                        found != occupied[static_cast<std::size_t>(level)].end())
                        owners = &found->second;
                const glm::ivec3 lattice = node * Pow3(level + 1);
                if (owners && sectioned && group < 0 && !owners->persistent)
                {
                    group = groupOf(owners->sections);
                    volume.bricks.push_back({lattice, level, group, true});
                }
                if (owners)
                {
                    for (int z = 0; z < 3; ++z)
                        for (int y = 0; y < 3; ++y)
                            for (int x = 0; x < 3; ++x)
                                visit(level - 1, node * 3 + glm::ivec3(x, y, z), group);
                    return;
                }
                volume.bricks.push_back({lattice, level, group, false});
            };
            for (int z = 0; z < volume.topResolution.z; ++z)
                for (int y = 0; y < volume.topResolution.y; ++y)
                    for (int x = 0; x < volume.topResolution.x; ++x)
                        visit(volume.levels - 1, {x, y, z}, -1);
            // Shared lattice points are one probe: an open-addressed table of lattice keys with room for every brick's
            // 64 points, so it never fills (bricks share most of theirs: it stays under half full). About four times
            // faster than a node-based map at millions of probes.
            std::size_t capacity = 64;
            while (capacity < volume.bricks.size() * 64)
                capacity *= 2;
            constexpr std::uint64_t EmptyKey = ~std::uint64_t(0);
            std::vector<std::uint64_t> keys(capacity, EmptyKey);
            std::vector<std::uint32_t> values(capacity);
            const int shift = 64 - std::countr_zero(capacity);
            volume.brickProbes.resize(volume.bricks.size() * 64);
            volume.probeLattice.clear();
            volume.probeLattice.reserve(volume.bricks.size() * 30);
            for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            {
                const auto &record = volume.bricks[brick];
                const int cell = Pow3(record.level);
                for (int k = 0; k < 4; ++k)
                    for (int j = 0; j < 4; ++j)
                        for (int i = 0; i < 4; ++i)
                        {
                            const glm::ivec3 lattice = record.lattice + glm::ivec3(i, j, k) * cell;
                            const std::uint64_t key = Key(lattice);
                            std::size_t slot = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift);
                            while (keys[slot] != key && keys[slot] != EmptyKey)
                                slot = (slot + 1) & (capacity - 1);
                            if (keys[slot] == EmptyKey)
                            {
                                keys[slot] = key;
                                values[slot] = static_cast<std::uint32_t>(volume.probeLattice.size());
                                volume.probeLattice.push_back(lattice);
                            }
                            volume.brickProbes[brick * 64 + i + 4 * (j + 4 * k)] = values[slot];
                        }
            }
            return true;
        }

        // Calls `visit` with each entry word (an index into `words`, the top cells' words already written) the brick covers.
        template <typename Visit>
        void ForEachBrickEntry(const AdaptiveProbeVolume &volume, const std::vector<std::uint32_t> &words, std::size_t brick,
                               Visit &&visit)
        {
            const int topLattice = volume.TopLattice();
            const glm::ivec3 resolution = volume.topResolution;
            const auto &record = volume.bricks[brick];
            const glm::ivec3 topCell = glm::clamp(record.lattice / topLattice, glm::ivec3(0), resolution - 1);
            const std::size_t top = static_cast<std::size_t>(topCell.x) +
                resolution.x * (static_cast<std::size_t>(topCell.y) + resolution.y * topCell.z);
            const int depth = static_cast<int>(words[top] & 3u);
            const std::size_t block = words[top] >> 2;
            const int n = Pow3(depth);
            const int entry = topLattice / n;
            const glm::ivec3 topOrigin = (record.lattice / topLattice) * topLattice;
            const glm::ivec3 first = (record.lattice - topOrigin) / entry;
            const int span = std::max(Pow3(record.level + 1) / entry, 1);
            for (int z = 0; z < span; ++z)
                for (int y = 0; y < span; ++y)
                    for (int x = 0; x < span; ++x)
                    {
                        const glm::ivec3 e = first + glm::ivec3(x, y, z);
                        visit(block + static_cast<std::size_t>(e.x) + n * (static_cast<std::size_t>(e.y) + n * e.z));
                    }
        }

        // Trilinear lighting of brick `brick` at lattice point `lattice` over its valid probes; false without one.
        bool InterpolateBrick(const AdaptiveProbeVolume &volume, std::size_t brick, glm::vec3 lattice, AdaptiveProbe &result)
        {
            const auto &record = volume.bricks[brick];
            const float cell = static_cast<float>(Pow3(record.level));
            const glm::vec3 grid = (lattice - glm::vec3(record.lattice)) / cell;
            const glm::ivec3 base = glm::clamp(glm::ivec3(glm::floor(grid)), glm::ivec3(0), glm::ivec3(2));
            const glm::vec3 fraction = glm::clamp(grid - glm::vec3(base), glm::vec3(0.0f), glm::vec3(1.0f));
            AdaptiveProbe sum;
            sum.sunVisibility = 0.0f;
            float weights = 0.0f;
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::ivec3 offset(corner & 1, (corner >> 1) & 1, corner >> 2);
                const glm::ivec3 c = base + offset;
                const auto probe = volume.GetProbe(volume.brickProbes[brick * 64 + c.x + 4 * (c.y + 4 * c.z)]);
                if (!probe.valid)
                    continue;
                const glm::vec3 w = glm::mix(1.0f - fraction, fraction, glm::vec3(offset));
                const float weight = w.x * w.y * w.z;
                if (weight <= 0.0f)
                    continue;
                for (int coefficient = 0; coefficient < 9; ++coefficient)
                    sum.sh[coefficient] += probe.sh[coefficient] * weight;
                sum.skyVisibility += probe.skyVisibility * weight;
                sum.sunVisibility += probe.sunVisibility * weight;
                weights += weight;
            }
            if (weights <= 0.0f)
                return false;
            for (auto &coefficient : sum.sh)
                coefficient /= weights;
            result.sh = sum.sh;
            result.skyVisibility = sum.skyVisibility / weights;
            result.sunVisibility = sum.sunVisibility / weights;
            return true;
        }
    }

    int AdaptiveProbeVolume::TopLattice() const noexcept
    {
        return Pow3(std::clamp(levels, 1, kAdaptiveProbeMaxLevels));
    }

    bool AdaptiveProbeVolume::IsValid() const noexcept
    {
        if (levels < 1 || levels > kAdaptiveProbeMaxLevels || !(spacing > 0.0f) || glm::any(glm::lessThan(topResolution, glm::ivec3(1))) ||
            bricks.empty() || brickProbes.size() != bricks.size() * 64 || probeLattice.empty() ||
            probeLattice.size() > kAdaptiveProbeMaxCount ||
            probeTexels.size() != probeLattice.size() * kAdaptiveProbeTexels * 4)
            return false;
        const bool bricksValid = std::ranges::all_of(bricks, [&](const AdaptiveProbeBrick &brick) {
            return brick.group >= -1 && brick.group < static_cast<std::int32_t>(groups.size()) && (!brick.fallback || brick.group >= 0);
        });
        return bricksValid && std::ranges::all_of(brickProbes, [&](std::uint32_t probe) { return probe < probeLattice.size(); });
    }

    AdaptiveProbe AdaptiveProbeVolume::GetProbe(std::size_t index) const
    {
        AdaptiveProbe probe;
        const std::uint16_t *texels = probeTexels.data() + index * kAdaptiveProbeTexels * 4;
        for (int coefficient = 0; coefficient < 9; ++coefficient)
            probe.sh[coefficient] = {Float(texels[coefficient * 4]), Float(texels[coefficient * 4 + 1]), Float(texels[coefficient * 4 + 2])};
        probe.skyVisibility = {Float(texels[1 * 4 + 3]), Float(texels[2 * 4 + 3]), Float(texels[3 * 4 + 3]), Float(texels[0 * 4 + 3])};
        probe.sunVisibility = Float(texels[4 * 4 + 3]);
        probe.offset = {Float(texels[5 * 4 + 3]), Float(texels[6 * 4 + 3]), Float(texels[7 * 4 + 3])};
        probe.valid = Float(texels[8 * 4 + 3]) > 0.5f;
        for (int distance = 0; distance < 64; ++distance)
            probe.distances[distance] = Float(texels[9 * 4 + distance]);
        return probe;
    }

    void AdaptiveProbeVolume::SetProbe(std::size_t index, const AdaptiveProbe &probe)
    {
        std::uint16_t *texels = probeTexels.data() + index * kAdaptiveProbeTexels * 4;
        for (int coefficient = 0; coefficient < 9; ++coefficient)
            for (int channel = 0; channel < 3; ++channel)
                texels[coefficient * 4 + channel] = Half(probe.sh[coefficient][channel]);
        texels[0 * 4 + 3] = Half(probe.skyVisibility.w);
        texels[1 * 4 + 3] = Half(probe.skyVisibility.x);
        texels[2 * 4 + 3] = Half(probe.skyVisibility.y);
        texels[3 * 4 + 3] = Half(probe.skyVisibility.z);
        texels[4 * 4 + 3] = Half(probe.sunVisibility);
        texels[5 * 4 + 3] = Half(probe.offset.x);
        texels[6 * 4 + 3] = Half(probe.offset.y);
        texels[7 * 4 + 3] = Half(probe.offset.z);
        texels[8 * 4 + 3] = Half(probe.valid ? 1.0f : 0.0f);
        for (int distance = 0; distance < 64; ++distance)
            texels[9 * 4 + distance] = Half(probe.distances[distance]);
    }

    glm::vec3 AdaptiveProbeVolume::ProbePosition(std::size_t index) const
    {
        const std::uint16_t *texels = probeTexels.data() + index * kAdaptiveProbeTexels * 4;
        return LatticePosition(probeLattice[index]) +
               glm::vec3(Float(texels[5 * 4 + 3]), Float(texels[6 * 4 + 3]), Float(texels[7 * 4 + 3]));
    }

    std::size_t AdaptiveProbeVolume::MemoryBytes() const noexcept
    {
        return probeTexels.size() * sizeof(std::uint16_t) + brickProbes.size() * sizeof(std::uint32_t) +
               bricks.size() * sizeof(AdaptiveProbeBrick) + probeLattice.size() * sizeof(glm::ivec3);
    }

    std::optional<ProbeBounds> FitAutomaticProbeBounds(std::span<const glm::vec3> triangleCorners)
    {
        const std::size_t triangles = triangleCorners.size() / 3;
        if (triangles == 0)
            return std::nullopt;
        // Percentiles per axis: a cut of 0.1% from each end drops stray geometry (a far-off plane, a lost prop) once
        // there are enough triangles for it to mean anything.
        constexpr double kTrim = 0.001;
        const std::size_t trim = triangles >= 1000 ? static_cast<std::size_t>(double(triangles) * kTrim) : 0;
        std::vector<float> values(triangles);
        glm::vec3 low(0.0f), high(0.0f);
        for (int axis = 0; axis < 3; ++axis)
        {
            for (std::size_t index = 0; index < triangles; ++index)
                values[index] = (triangleCorners[index * 3][axis] + triangleCorners[index * 3 + 1][axis] +
                                 triangleCorners[index * 3 + 2][axis]) / 3.0f;
            std::nth_element(values.begin(), values.begin() + std::ptrdiff_t(trim), values.end());
            low[axis] = values[trim];
            std::nth_element(values.begin(), values.end() - 1 - std::ptrdiff_t(trim), values.end());
            high[axis] = values[triangles - 1 - trim];
        }
        // Whole triangles centred near the core (within a quarter of its size), so walls, floors and the trimmed
        // fringe of the level are covered to their edges while far-off strays stay out. A triangle wider than twice the
        // core's diagonal and 500 m (a ground plane kilometres wide) would stretch the box to its own size: it is left
        // to cross the box, refining bricks where it does.
        const float reach = std::max(2.0f * glm::length(high - low), 500.0f);
        const glm::vec3 grow = (high - low) * 0.25f;
        const glm::vec3 coreLow = low - grow, coreHigh = high + grow;
        for (std::size_t index = 0; index < triangles; ++index)
        {
            const glm::vec3 &a = triangleCorners[index * 3], &b = triangleCorners[index * 3 + 1], &c = triangleCorners[index * 3 + 2];
            const glm::vec3 triangleLow = glm::min(a, glm::min(b, c)), triangleHigh = glm::max(a, glm::max(b, c));
            if (glm::length(triangleHigh - triangleLow) > reach)
                continue;
            const glm::vec3 centroid = (a + b + c) / 3.0f;
            if (glm::any(glm::lessThan(centroid, coreLow)) || glm::any(glm::greaterThan(centroid, coreHigh)))
                continue;
            low = glm::min(low, triangleLow);
            high = glm::max(high, triangleHigh);
        }
        // Room for moving objects beside and above the geometry: 5% of the widest side, at least 2 m.
        const glm::vec3 extent = high - low;
        const float margin = std::max(2.0f, 0.05f * std::max({extent.x, extent.y, extent.z}));
        ProbeBounds bounds;
        bounds.origin = low - margin;
        bounds.size = extent + 2.0f * margin;
        return bounds;
    }

    std::optional<AdaptiveProbeVolume> PlanAdaptiveProbeVolume(const AdaptiveProbeLayoutSettings &settings,
                                                               std::span<const glm::vec3> triangleCorners, std::string *message,
                                                               std::span<const std::int32_t> triangleSections)
    {
        AdaptiveProbeVolume volume;
        volume.origin = settings.origin;
        volume.size = glm::max(settings.size, glm::vec3(0.001f));
        volume.levels = std::clamp(settings.levels, 1, kAdaptiveProbeMaxLevels);
        volume.spacing = std::max(settings.spacing, 0.05f);
        const glm::vec3 size = glm::max(settings.size, glm::vec3(0.001f));
        const std::size_t budget = std::clamp<std::size_t>(settings.probeBudget, 64, kAdaptiveProbeMaxCount);
        // The largest triangle wholly inside the box passes through at least its area over a brick's largest cross
        // section (sqrt(2) b^2) of finest bricks, whatever the rest of the scene: a cheap proof that a spacing is far
        // too fine (a 10 km floor at 0.5 m), checked before any brick is marked.
        double largestArea = 0.0;
        for (std::size_t triangle = 0; triangle < triangleCorners.size() / 3; ++triangle)
        {
            const glm::vec3 *points = &triangleCorners[triangle * 3];
            const auto inside = [&](glm::vec3 point) {
                return glm::all(glm::greaterThanEqual(point, settings.origin)) && glm::all(glm::lessThanEqual(point, settings.origin + size));
            };
            if (inside(points[0]) && inside(points[1]) && inside(points[2]))
                largestArea = std::max(largestArea, 0.5 * static_cast<double>(glm::length(glm::cross(points[1] - points[0], points[2] - points[0]))));
        }
        // The layout at a finest spacing, if its probes fit the budget; `count` its probes (0: too fine to address or
        // far over the budget).
        const auto plan = [&](float spacing, std::size_t &count) -> std::optional<AdaptiveProbeVolume> {
            const double brick = static_cast<double>(kAdaptiveProbeBrickCells) * spacing;
            if (const double bricks = largestArea / (std::sqrt(2.0) * brick * brick);
                bricks * static_cast<double>(kMinProbesPerBrick) > static_cast<double>(budget))
            {
                count = static_cast<std::size_t>(std::min(bricks * static_cast<double>(kMinProbesPerBrick), 1e18));
                return std::nullopt;
            }
            AdaptiveProbeVolume candidate = volume;
            candidate.spacing = spacing;
            const float topWorld = static_cast<float>(candidate.TopLattice()) * spacing;
            candidate.topResolution = glm::max(glm::ivec3(glm::ceil(size / topWorld)), glm::ivec3(1));
            const bool built = BuildLayout(candidate, triangleCorners, triangleSections, budget);
            count = built ? candidate.ProbeCount() : 0;
            if (!built || count > budget)
                return std::nullopt;
            return candidate;
        };
        const auto finish = [&](AdaptiveProbeVolume &fitted, bool coarsened) {
            fitted.probeTexels.assign(fitted.ProbeCount() * kAdaptiveProbeTexels * 4, 0);
            if (message)
                *message = !coarsened ? std::string()
                    : "The probe budget raised the finest spacing to " + std::to_string(fitted.spacing) + " (coarsest " +
                      std::to_string(fitted.spacing * static_cast<float>(Pow3(fitted.levels - 1))) + ").";
            return std::move(fitted);
        };
        float spacing = volume.spacing, over = 0.0f;
        for (int attempt = 0; attempt < 24; ++attempt)
        {
            std::size_t count = 0;
            auto fitted = plan(spacing, count);
            if (!fitted)
            {
                // Too many probes: widen every level's spacing, keeping the levels. Near surfaces, where the probes
                // are, their count falls about with the square of the spacing (faster in open air), so the excess sets
                // the step. A layout too fine to address doubles it.
                over = spacing;
                const double excess = count ? static_cast<double>(count) / static_cast<double>(budget) : 8.0;
                spacing *= std::clamp(static_cast<float>(std::sqrt(excess)) * 1.05f, 1.1f, 3.0f);
                continue;
            }
            if (over <= 0.0f)
                return finish(*fitted, false);
            // Whole top cells and refined slabs make the count jump with the spacing: narrow down between the last
            // spacing over the budget and this one, so the probes use most of it.
            for (int step = 0; step < 3; ++step)
            {
                const float middle = std::sqrt(over * fitted->spacing);
                if (auto closer = plan(middle, count))
                    fitted = std::move(closer);
                else
                    over = middle;
            }
            return finish(*fitted, true);
        }
        Fail(message, "The adaptive probe volume does not fit its probe budget at any spacing.");
        return std::nullopt;
    }

    AdaptiveProbeIndex BuildAdaptiveProbeIndex(const AdaptiveProbeVolume &volume)
    {
        AdaptiveProbeIndex index;
        if (!volume.IsValid())
            return index;
        const int topLattice = volume.TopLattice();
        const glm::ivec3 resolution = volume.topResolution;
        const std::size_t topCount = static_cast<std::size_t>(resolution.x) * resolution.y * resolution.z;
        const auto topIndex = [&](glm::ivec3 lattice) {
            const glm::ivec3 top = glm::clamp(lattice / topLattice, glm::ivec3(0), resolution - 1);
            return static_cast<std::size_t>(top.x) + resolution.x * (static_cast<std::size_t>(top.y) + resolution.y * top.z);
        };
        std::vector<int> finest(topCount, volume.levels - 1);
        for (const auto &brick : volume.bricks)
            finest[topIndex(brick.lattice)] = std::min(finest[topIndex(brick.lattice)], brick.level);
        index.words.resize(topCount);
        std::size_t offset = topCount;
        for (std::size_t top = 0; top < topCount; ++top)
        {
            const int depth = volume.levels - 1 - finest[top];
            index.words[top] = static_cast<std::uint32_t>(offset << 2) | static_cast<std::uint32_t>(depth);
            const std::size_t n = static_cast<std::size_t>(Pow3(depth));
            offset += n * n * n;
        }
        // Block offsets share their word with a two-bit depth.
        if (offset >= (std::size_t(1) << 30))
            return {};
        index.words.resize(offset, 0xFFFFFFFFu);
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            if (!volume.bricks[brick].fallback)
                ForEachBrickEntry(volume, index.words, brick, [&](std::size_t entry) {
                    index.words[entry] = AdaptiveProbeEntryWord(volume, brick);
                });
        index.bricksBase = static_cast<std::uint32_t>(index.words.size());
        index.words.reserve(index.words.size() + volume.bricks.size() * kAdaptiveProbeBrickRecord);
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
        {
            const auto &record = volume.bricks[brick];
            index.words.push_back(static_cast<std::uint32_t>(record.lattice.x));
            index.words.push_back(static_cast<std::uint32_t>(record.lattice.y));
            index.words.push_back(static_cast<std::uint32_t>(record.lattice.z));
            index.words.push_back(static_cast<std::uint32_t>(record.level));
            index.words.insert(index.words.end(), volume.brickProbes.begin() + static_cast<std::ptrdiff_t>(brick * 64),
                               volume.brickProbes.begin() + static_cast<std::ptrdiff_t>(brick * 64 + 64));
        }
        return index;
    }

    std::vector<std::uint32_t> AdaptiveProbeBrickEntries(const AdaptiveProbeVolume &volume, const AdaptiveProbeIndex &index,
                                                         std::size_t brick)
    {
        std::vector<std::uint32_t> entries;
        if (brick < volume.bricks.size() && !index.words.empty())
            ForEachBrickEntry(volume, index.words, brick, [&](std::size_t entry) {
                entries.push_back(static_cast<std::uint32_t>(entry));
            });
        return entries;
    }

    AdaptiveProbePaging BuildAdaptiveProbePaging(const AdaptiveProbeVolume &volume)
    {
        AdaptiveProbePaging paging;
        paging.groups.resize(volume.groups.size());
        // Per probe: -2 unused so far, -1 always resident, otherwise the one group whose loaded bricks use it.
        std::vector<std::int32_t> owner(volume.ProbeCount(), -2);
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
        {
            const auto &record = volume.bricks[brick];
            const bool paged = record.group >= 0 && !record.fallback;
            if (record.group >= 0 && static_cast<std::size_t>(record.group) < paging.groups.size())
                (record.fallback ? paging.groups[record.group].fallbacks : paging.groups[record.group].bricks)
                    .push_back(static_cast<std::uint32_t>(brick));
            for (std::size_t probe = 0; probe < 64; ++probe)
            {
                auto &probeOwner = owner[volume.brickProbes[brick * 64 + probe]];
                const std::int32_t wanted = paged ? record.group : -1;
                probeOwner = probeOwner == -2 || probeOwner == wanted ? wanted : -1;
            }
        }
        for (std::size_t probe = 0; probe < owner.size(); ++probe)
            (owner[probe] >= 0 ? paging.groups[owner[probe]].probes : paging.residentProbes).push_back(static_cast<std::uint32_t>(probe));
        return paging;
    }

    AdaptiveProbeCell FindAdaptiveProbeCell(const AdaptiveProbeVolume &volume, const AdaptiveProbeIndex &index,
                                            glm::vec3 position)
    {
        AdaptiveProbeCell result;
        if (index.words.empty())
            return result;
        const int topLattice = volume.TopLattice();
        const glm::vec3 units = glm::vec3(volume.topResolution * topLattice);
        glm::vec3 local = (position - volume.origin) / volume.spacing;
        if (glm::any(glm::lessThan(local, glm::vec3(0.0f))) || glm::any(glm::greaterThan(local, units)))
            return result;
        local = glm::min(local, units - 0.0001f);
        const glm::ivec3 top = glm::clamp(glm::ivec3(glm::floor(local / static_cast<float>(topLattice))), glm::ivec3(0),
                                          volume.topResolution - 1);
        const std::uint32_t entry = index.words[static_cast<std::size_t>(top.x) +
            volume.topResolution.x * (static_cast<std::size_t>(top.y) + volume.topResolution.y * top.z)];
        const int n = Pow3(static_cast<int>(entry & 3u));
        const float extent = static_cast<float>(topLattice / n);
        const glm::ivec3 sub = glm::clamp(glm::ivec3(glm::floor((local - glm::vec3(top * topLattice)) / extent)), glm::ivec3(0),
                                          glm::ivec3(n - 1));
        const std::uint32_t word = index.words[(entry >> 2) + static_cast<std::size_t>(sub.x) + n * (static_cast<std::size_t>(sub.y) + n * sub.z)];
        const std::uint32_t brick = word & kAdaptiveProbeBrickMask;
        if (word == kAdaptiveProbeNoBrick || brick >= volume.bricks.size())
            return result;
        // Bricks are aligned to their own size, so the entry's level places it.
        const int level = static_cast<int>(word >> 30);
        const float cell = static_cast<float>(Pow3(level));
        const glm::vec3 lattice = glm::floor(local / (cell * kAdaptiveProbeBrickCells)) * (cell * kAdaptiveProbeBrickCells);
        const glm::vec3 grid = (local - lattice) / cell;
        result.brick = static_cast<int>(brick);
        result.cell = glm::clamp(glm::ivec3(glm::floor(grid)), glm::ivec3(0), glm::ivec3(2));
        result.fraction = glm::clamp(grid - glm::vec3(result.cell), glm::vec3(0.0f), glm::vec3(1.0f));
        return result;
    }

    void StitchAdaptiveProbeVolume(AdaptiveProbeVolume &volume)
    {
        if (!volume.IsValid() || volume.levels < 2)
            return;
        const auto index = BuildAdaptiveProbeIndex(volume);
        // Coarser bricks first, so a brick reads neighbours that are already final.
        std::vector<std::size_t> order(volume.bricks.size());
        std::iota(order.begin(), order.end(), 0);
        std::ranges::stable_sort(order, std::greater{}, [&](std::size_t brick) { return volume.bricks[brick].level; });
        for (const std::size_t brick : order)
        {
            const auto &record = volume.bricks[brick];
            if (record.level >= volume.levels - 1)
                continue;
            const int cell = Pow3(record.level);
            const float extent = static_cast<float>(cell * kAdaptiveProbeBrickCells);
            for (int axis = 0; axis < 3; ++axis)
                for (int side = 0; side < 2; ++side)
                {
                    // Across the face's centre: a coarser brick there spans the whole face (bricks refine as nodes).
                    glm::vec3 across = glm::vec3(record.lattice) + glm::vec3(extent * 0.5f);
                    across[axis] = static_cast<float>(record.lattice[axis]) + (side ? extent + 0.5f : -0.5f);
                    const auto neighbour = FindAdaptiveProbeCell(volume, index, volume.LatticePosition(glm::ivec3(0)) +
                                                                 across * volume.spacing);
                    if (neighbour.brick < 0 || volume.bricks[static_cast<std::size_t>(neighbour.brick)].level <= record.level)
                        continue;
                    for (int b = 0; b < 4; ++b)
                        for (int a = 0; a < 4; ++a)
                        {
                            glm::ivec3 ijk(0);
                            ijk[axis] = side ? 3 : 0;
                            ijk[(axis + 1) % 3] = a;
                            ijk[(axis + 2) % 3] = b;
                            const std::uint32_t probeIndex = volume.brickProbes[brick * 64 + ijk.x + 4 * (ijk.y + 4 * ijk.z)];
                            auto probe = volume.GetProbe(probeIndex);
                            if (!probe.valid)
                                continue;
                            if (InterpolateBrick(volume, static_cast<std::size_t>(neighbour.brick),
                                                 glm::vec3(volume.probeLattice[probeIndex]), probe))
                                volume.SetProbe(probeIndex, probe);
                        }
                }
        }
    }

    bool WriteAdaptiveProbeFile(const std::filesystem::path &path, const AdaptiveProbeVolume &volume, std::string *error)
    {
        const bool groupsNamed = std::ranges::all_of(volume.groups, [&](const AdaptiveProbeGroup &group) {
            return !group.sections.empty() &&
                   std::ranges::all_of(group.sections, [&](std::uint32_t section) { return section < volume.sections.size(); });
        });
        if (!volume.IsValid() || !groupsNamed)
        {
            Fail(error, "Invalid adaptive probe volume.");
            return false;
        }
        std::error_code ignored;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ignored);
        auto temporary = path;
        temporary += ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            const auto put = [&](const auto &value) { file.write(reinterpret_cast<const char *>(&value), sizeof(value)); };
            file.write(kMagic.data(), kMagic.size());
            put(kFileVersion);
            put(volume.origin);
            put(volume.size);
            put(volume.spacing);
            put(static_cast<std::int32_t>(volume.levels));
            put(volume.topResolution);
            put(volume.skyIrradianceScale);
            put(static_cast<std::uint32_t>((volume.hasSkyVisibility ? 1u : 0u) | (volume.hasSunVisibility ? 2u : 0u)));
            put(volume.sunVisibilityDirection);
            put(static_cast<std::uint32_t>(volume.bricks.size()));
            put(static_cast<std::uint32_t>(volume.ProbeCount()));
            for (const auto &brick : volume.bricks)
            {
                put(brick.lattice);
                put(static_cast<std::int32_t>(brick.level));
            }
            file.write(reinterpret_cast<const char *>(volume.brickProbes.data()),
                       static_cast<std::streamsize>(volume.brickProbes.size() * sizeof(std::uint32_t)));
            file.write(reinterpret_cast<const char *>(volume.probeTexels.data()),
                       static_cast<std::streamsize>(volume.probeTexels.size() * sizeof(std::uint16_t)));
            put(static_cast<std::uint32_t>(volume.sections.size()));
            for (const auto &section : volume.sections)
            {
                put(static_cast<std::uint32_t>(section.size()));
                file.write(section.data(), static_cast<std::streamsize>(section.size()));
            }
            put(static_cast<std::uint32_t>(volume.groups.size()));
            for (const auto &group : volume.groups)
            {
                put(static_cast<std::uint32_t>(group.sections.size()));
                for (const auto section : group.sections)
                    put(section);
            }
            for (const auto &brick : volume.bricks)
            {
                put(static_cast<std::int32_t>(brick.group));
                put(static_cast<std::uint32_t>(brick.fallback ? 1u : 0u));
            }
            if (!file)
            {
                Fail(error, "Could not write " + temporary.string());
                return false;
            }
        }
        std::filesystem::rename(temporary, path, ignored);
        if (ignored)
        {
            std::filesystem::remove(path, ignored);
            std::error_code renamed;
            std::filesystem::rename(temporary, path, renamed);
            if (renamed)
            {
                Fail(error, "Could not replace " + path.string() + ": " + renamed.message());
                return false;
            }
        }
        return true;
    }

    std::optional<AdaptiveProbeVolume> ReadAdaptiveProbeFile(const std::filesystem::path &path, std::string *error)
    {
        // Through the content layer: an exported game's probes are inside its content pack.
        content::InputFile file(path, std::ios::binary);
        if (!file.is_open())
        {
            Fail(error, "Could not open " + path.string());
            return std::nullopt;
        }
        const auto get = [&](auto &value) { file.read(reinterpret_cast<char *>(&value), sizeof(value)); };
        std::array<char, 8> magic{};
        std::uint32_t version = 0;
        file.read(magic.data(), magic.size());
        get(version);
        if (!file || magic != kMagic || version < 1 || version > kFileVersion)
        {
            Fail(error, path.string() + " is not an adaptive probe volume of a supported version.");
            return std::nullopt;
        }
        AdaptiveProbeVolume volume;
        std::int32_t levels = 0;
        std::uint32_t flags = 0, bricks = 0, probes = 0;
        get(volume.origin);
        get(volume.size);
        get(volume.spacing);
        get(levels);
        get(volume.topResolution);
        get(volume.skyIrradianceScale);
        get(flags);
        get(volume.sunVisibilityDirection);
        get(bricks);
        get(probes);
        volume.levels = levels;
        volume.hasSkyVisibility = (flags & 1u) != 0;
        volume.hasSunVisibility = (flags & 2u) != 0;
        if (!file || levels < 1 || levels > kAdaptiveProbeMaxLevels || probes == 0 || probes > kAdaptiveProbeMaxCount ||
            bricks == 0 || bricks > probes * 64ull)
        {
            Fail(error, path.string() + " has an unsupported adaptive probe layout.");
            return std::nullopt;
        }
        volume.bricks.resize(bricks);
        for (auto &brick : volume.bricks)
        {
            std::int32_t level = 0;
            get(brick.lattice);
            get(level);
            brick.level = level;
        }
        volume.brickProbes.resize(static_cast<std::size_t>(bricks) * 64);
        file.read(reinterpret_cast<char *>(volume.brickProbes.data()),
                  static_cast<std::streamsize>(volume.brickProbes.size() * sizeof(std::uint32_t)));
        volume.probeTexels.resize(static_cast<std::size_t>(probes) * kAdaptiveProbeTexels * 4);
        file.read(reinterpret_cast<char *>(volume.probeTexels.data()),
                  static_cast<std::streamsize>(volume.probeTexels.size() * sizeof(std::uint16_t)));
        if (version >= 2)
        {
            // Streamed sections, their groups and each brick's group.
            std::uint32_t sections = 0, groups = 0;
            get(sections);
            if (!file || sections > bricks)
            {
                Fail(error, path.string() + " has an unsupported section list.");
                return std::nullopt;
            }
            volume.sections.resize(sections);
            for (auto &section : volume.sections)
            {
                std::uint32_t length = 0;
                get(length);
                if (!file || length > 4096)
                {
                    Fail(error, path.string() + " has an unsupported section name.");
                    return std::nullopt;
                }
                section.resize(length);
                file.read(section.data(), length);
            }
            get(groups);
            if (!file || groups > bricks)
            {
                Fail(error, path.string() + " has an unsupported group list.");
                return std::nullopt;
            }
            volume.groups.resize(groups);
            for (auto &group : volume.groups)
            {
                std::uint32_t count = 0;
                get(count);
                if (!file || count == 0 || count > sections)
                {
                    Fail(error, path.string() + " has an unsupported group.");
                    return std::nullopt;
                }
                group.sections.resize(count);
                for (auto &section : group.sections)
                {
                    get(section);
                    if (section >= sections)
                    {
                        Fail(error, path.string() + " has a group naming a missing section.");
                        return std::nullopt;
                    }
                }
            }
            for (auto &brick : volume.bricks)
            {
                std::int32_t group = -1;
                std::uint32_t flags = 0;
                get(group);
                get(flags);
                brick.group = group;
                brick.fallback = (flags & 1u) != 0;
            }
        }
        if (!file)
        {
            Fail(error, path.string() + " is truncated.");
            return std::nullopt;
        }
        volume.probeLattice.assign(probes, glm::ivec3(0));
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
        {
            const auto &record = volume.bricks[brick];
            if (record.level < 0 || record.level >= volume.levels)
            {
                Fail(error, path.string() + " has a brick of an unsupported level.");
                return std::nullopt;
            }
            const int cell = Pow3(record.level);
            for (int probe = 0; probe < 64; ++probe)
            {
                const std::uint32_t id = volume.brickProbes[brick * 64 + static_cast<std::size_t>(probe)];
                if (id >= probes)
                {
                    Fail(error, path.string() + " has a brick naming a missing probe.");
                    return std::nullopt;
                }
                volume.probeLattice[id] = record.lattice + glm::ivec3(probe % 4, (probe / 4) % 4, probe / 16) * cell;
            }
        }
        if (!volume.IsValid())
        {
            Fail(error, path.string() + " is not a valid adaptive probe volume.");
            return std::nullopt;
        }
        return volume;
    }

    std::optional<std::string> SaveAdaptiveProbeAsset(assets::Project &project, const AdaptiveProbeVolume &volume,
                                                      const std::string &name, const std::string &folder, std::string *error)
    {
        if (name.empty() || name.find_first_of("/\\:") != std::string::npos)
        {
            Fail(error, "Invalid adaptive probe volume name.");
            return std::nullopt;
        }
        const auto path = project.GetAssetDirectoryPath() / std::filesystem::path(folder).relative_path() /
                          (name + kAdaptiveProbeFileExtension);
        if (!WriteAdaptiveProbeFile(path, volume, error))
            return std::nullopt;
        return RegisterBakedDataAsset(project, path, error);
    }
}
