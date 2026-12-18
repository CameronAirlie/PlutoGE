#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/assets/Project.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr std::array<char, 8> kMagic{'P', 'L', 'P', 'R', 'B', 0, 0, 0};
        constexpr std::uint32_t kFileVersion = 1;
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

        // Builds the bricks and probe lattice points of one attempt; false when the lattice is too large to address.
        bool BuildLayout(AdaptiveProbeVolume &volume, std::span<const glm::vec3> corners)
        {
            const int topLattice = volume.TopLattice();
            const glm::ivec3 units = volume.topResolution * topLattice;
            if (glm::any(glm::greaterThan(units, glm::ivec3(kMaxLatticeUnits))))
                return false;
            // Level-0 bricks a triangle passes within one finest cell of.
            const float brickWorld = kAdaptiveProbeBrickCells * volume.spacing;
            const glm::ivec3 level0Bricks = units / kAdaptiveProbeBrickCells;
            const float margin = volume.spacing;
            std::vector<std::unordered_set<std::uint64_t>> occupied(static_cast<std::size_t>(volume.levels));
            for (std::size_t triangle = 0; triangle + 2 < corners.size(); triangle += 3)
            {
                const glm::vec3 *points = &corners[triangle];
                const glm::vec3 low = glm::min(points[0], glm::min(points[1], points[2])) - margin - volume.origin;
                const glm::vec3 high = glm::max(points[0], glm::max(points[1], points[2])) + margin - volume.origin;
                const glm::ivec3 first = glm::max(glm::ivec3(glm::floor(low / brickWorld)), glm::ivec3(0));
                const glm::ivec3 last = glm::min(glm::ivec3(glm::floor(high / brickWorld)), level0Bricks - 1);
                if (glm::any(glm::lessThan(last, first)))
                    continue;
                const glm::vec3 half(brickWorld * 0.5f + margin);
                for (int z = first.z; z <= last.z; ++z)
                    for (int y = first.y; y <= last.y; ++y)
                        for (int x = first.x; x <= last.x; ++x)
                        {
                            const glm::ivec3 brick(x, y, z);
                            if (occupied[0].contains(Key(brick)))
                                continue;
                            const glm::vec3 centre = volume.origin + (glm::vec3(brick) + 0.5f) * brickWorld;
                            if (TriangleOverlapsBox(centre, half, points))
                                occupied[0].insert(Key(brick));
                        }
            }
            // A node of level l (in level-l brick units) holds geometry when a level-0 brick inside it does.
            for (int level = 1; level < volume.levels; ++level)
            {
                const int scale = Pow3(level);
                for (const auto key : occupied[0])
                {
                    const glm::ivec3 brick(static_cast<int>(key & 0x1FFFFF), static_cast<int>((key >> 21) & 0x1FFFFF),
                                           static_cast<int>((key >> 42) & 0x1FFFFF));
                    occupied[static_cast<std::size_t>(level)].insert(Key(brick / scale));
                }
            }
            volume.bricks.clear();
            const std::function<void(int, glm::ivec3)> visit = [&](int level, glm::ivec3 node)
            {
                if (level > 0 && occupied[static_cast<std::size_t>(level)].contains(Key(node)))
                {
                    for (int z = 0; z < 3; ++z)
                        for (int y = 0; y < 3; ++y)
                            for (int x = 0; x < 3; ++x)
                                visit(level - 1, node * 3 + glm::ivec3(x, y, z));
                    return;
                }
                volume.bricks.push_back({node * Pow3(level + 1), level});
            };
            for (int z = 0; z < volume.topResolution.z; ++z)
                for (int y = 0; y < volume.topResolution.y; ++y)
                    for (int x = 0; x < volume.topResolution.x; ++x)
                        visit(volume.levels - 1, {x, y, z});
            // Shared lattice points are one probe.
            std::unordered_map<std::uint64_t, std::uint32_t> probes;
            probes.reserve(volume.bricks.size() * 27);
            volume.brickProbes.resize(volume.bricks.size() * 64);
            volume.probeLattice.clear();
            for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            {
                const auto &record = volume.bricks[brick];
                const int cell = Pow3(record.level);
                for (int k = 0; k < 4; ++k)
                    for (int j = 0; j < 4; ++j)
                        for (int i = 0; i < 4; ++i)
                        {
                            const glm::ivec3 lattice = record.lattice + glm::ivec3(i, j, k) * cell;
                            const auto [found, added] = probes.try_emplace(Key(lattice), static_cast<std::uint32_t>(volume.probeLattice.size()));
                            if (added)
                                volume.probeLattice.push_back(lattice);
                            volume.brickProbes[brick * 64 + i + 4 * (j + 4 * k)] = found->second;
                        }
            }
            return true;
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
        return std::ranges::all_of(brickProbes, [&](std::uint32_t probe) { return probe < probeLattice.size(); });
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

    std::optional<AdaptiveProbeVolume> PlanAdaptiveProbeVolume(const AdaptiveProbeLayoutSettings &settings,
                                                               std::span<const glm::vec3> triangleCorners, std::string *message)
    {
        AdaptiveProbeVolume volume;
        volume.origin = settings.origin;
        volume.size = glm::max(settings.size, glm::vec3(0.001f));
        volume.levels = std::clamp(settings.levels, 1, kAdaptiveProbeMaxLevels);
        volume.spacing = std::max(settings.spacing, 0.05f);
        const glm::vec3 size = glm::max(settings.size, glm::vec3(0.001f));
        const std::size_t budget = std::clamp<std::size_t>(settings.probeBudget, 64, kAdaptiveProbeMaxCount);
        // The layout at a finest spacing, if its probes fit the budget; `count` its probes (0: too fine to address).
        const auto plan = [&](float spacing, std::size_t &count) -> std::optional<AdaptiveProbeVolume> {
            AdaptiveProbeVolume candidate = volume;
            candidate.spacing = spacing;
            const float topWorld = static_cast<float>(candidate.TopLattice()) * spacing;
            candidate.topResolution = glm::max(glm::ivec3(glm::ceil(size / topWorld)), glm::ivec3(1));
            const bool built = BuildLayout(candidate, triangleCorners);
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
        {
            const auto &record = volume.bricks[brick];
            const std::size_t top = topIndex(record.lattice);
            const int depth = static_cast<int>(index.words[top] & 3u);
            const std::size_t block = index.words[top] >> 2;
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
                        index.words[block + static_cast<std::size_t>(e.x) + n * (static_cast<std::size_t>(e.y) + n * e.z)] =
                            static_cast<std::uint32_t>(brick) | (static_cast<std::uint32_t>(record.level) << 30);
                    }
        }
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
        if (!volume.IsValid())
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
        if (!file || magic != kMagic || version != kFileVersion)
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
