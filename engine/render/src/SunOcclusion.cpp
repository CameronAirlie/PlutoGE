#include "PlutoGE/render/SunOcclusion.h"

#include <algorithm>
#include <cmath>
#include <execution>
#include <limits>
#include <numeric>

namespace PlutoGE::render
{
    DistantShadowSettings DistantShadowSettings::Sanitized() const noexcept
    {
        DistantShadowSettings result = *this;
        const auto finite = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
        result.canopyDensity = std::clamp(finite(canopyDensity, 1.0f), 0.0f, MaxCanopyDensity);
        result.canopyMinHeight = std::max(finite(canopyMinHeight, 3.0f), 0.0f);
        result.canopySkyOcclusion = std::clamp(finite(canopySkyOcclusion, 0.5f), 0.0f, 1.0f);
        result.impostorGroundShading = std::clamp(finite(impostorGroundShading, 0.0f), 0.0f, 1.0f);
        result.terrainSkyOcclusion = std::clamp(finite(terrainSkyOcclusion, 1.0f), 0.0f, 1.0f);
        result.resolution = std::clamp(resolution, MinResolution, MaxResolution);
        return result;
    }

    std::vector<float> ComputeSunOccluderHeights(std::span<const float> heights, int resolution, float cellSize,
                                                 const glm::vec3 &directionToSun)
    {
        const std::size_t size = static_cast<std::size_t>(std::max(resolution, 0));
        if (size == 0 || heights.size() != size * size || !(cellSize > 0.0f))
            return {};
        std::vector<float> occluders(heights.size(), kSunOcclusionNoHeight);

        const glm::vec2 horizontal(directionToSun.x, directionToSun.z);
        const float horizontalLength = glm::length(horizontal);
        // Below the horizon there is no sun to occlude; straight overhead nothing casts sideways.
        if (!(directionToSun.y > 0.0f) || horizontalLength < 1.0e-4f)
            return occluders;
        const glm::vec2 toSun = horizontal / horizontalLength;
        // The sun's rise per texel walked toward it.
        const float slope = directionToSun.y / horizontalLength * cellSize;

        const int last = resolution - 1;
        // A grid's value `steps` texels sunward of (x, z), filtered: bilinear where every corner has a value, else the
        // highest corner (so an edge does not fade into "nothing"). False when no corner has one.
        const auto sample = [&](std::span<const float> grid, int x, int z, float steps, float &value)
        {
            const float ux = static_cast<float>(x) + toSun.x * steps;
            const float uz = static_cast<float>(z) + toSun.y * steps;
            const int x0 = static_cast<int>(std::floor(ux)), z0 = static_cast<int>(std::floor(uz));
            const float fx = ux - static_cast<float>(x0), fz = uz - static_cast<float>(z0);
            const float weights[4] = {(1.0f - fx) * (1.0f - fz), fx * (1.0f - fz), (1.0f - fx) * fz, fx * fz};
            const int cornersX[4] = {x0, x0 + 1, x0, x0 + 1}, cornersZ[4] = {z0, z0, z0 + 1, z0 + 1};
            float blended = 0.0f, highest = kSunOcclusionNoHeight;
            bool allValid = true, any = false;
            for (int corner = 0; corner < 4; ++corner)
            {
                if (weights[corner] <= 1.0e-6f)
                    continue;
                const int cx = cornersX[corner], cz = cornersZ[corner];
                const float cornerValue = cx < 0 || cz < 0 || cx > last || cz > last
                    ? kSunOcclusionNoHeight
                    : grid[static_cast<std::size_t>(cz) * size + static_cast<std::size_t>(cx)];
                if (cornerValue <= kSunOcclusionNoHeight)
                {
                    allValid = false;
                    continue;
                }
                any = true;
                blended += weights[corner] * cornerValue;
                highest = std::max(highest, cornerValue);
            }
            value = allValid ? blended : highest;
            return any;
        };

        // One sweep from the sun's side. `ceiling` is the highest of a texel's own height and its occluder: what the
        // texels behind it see. A texel's occluder is the higher of the height one texel sunward and the ceiling two
        // texels sunward, each lowered by the sun's rise over the distance. The two-texel read lies strictly sunward in
        // scan order (a one-texel one could read texels not swept yet), and the one-texel height read keeps ridges a
        // texel thin from slipping between the two-texel steps.
        std::vector<float> ceiling(heights.begin(), heights.end());
        const bool xDescending = toSun.x > 0.0f, zDescending = toSun.y > 0.0f;
        for (int zi = 0; zi < resolution; ++zi)
        {
            const int z = zDescending ? last - zi : zi;
            for (int xi = 0; xi < resolution; ++xi)
            {
                const int x = xDescending ? last - xi : xi;
                const std::size_t index = static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x);
                float occluder = kSunOcclusionNoHeight, value = 0.0f;
                if (sample(heights, x, z, 1.0f, value))
                    occluder = std::max(occluder, value - slope);
                if (sample(ceiling, x, z, 2.0f, value))
                    occluder = std::max(occluder, value - 2.0f * slope);
                occluders[index] = std::max(occluder, kSunOcclusionNoHeight);
                ceiling[index] = std::max(ceiling[index], occluders[index]);
            }
        }
        return occluders;
    }

    std::vector<glm::vec2> ComputeGroundSlopes(std::span<const float> heights, int resolution, float cellSize)
    {
        const std::size_t size = static_cast<std::size_t>(std::max(resolution, 0));
        if (size == 0 || heights.size() != size * size || !(cellSize > 0.0f))
            return {};
        std::vector<glm::vec2> slopes(heights.size(), glm::vec2(0.0f));
        const int last = resolution - 1;
        const auto height = [&](int x, int z, float &value)
        {
            if (x < 0 || z < 0 || x > last || z > last)
                return false;
            value = heights[static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x)];
            return value > kSunOcclusionNoHeight;
        };
        // The rise per metre across a texel's two neighbours along one axis.
        const auto slopeAlong = [&](int x, int z, int dx, int dz, float centre)
        {
            float before = 0.0f, after = 0.0f;
            const bool hasBefore = height(x - dx, z - dz, before), hasAfter = height(x + dx, z + dz, after);
            if (hasBefore && hasAfter)
                return (after - before) / (2.0f * cellSize);
            if (hasAfter)
                return (after - centre) / cellSize;
            if (hasBefore)
                return (centre - before) / cellSize;
            return 0.0f;
        };
        for (int z = 0; z < resolution; ++z)
            for (int x = 0; x < resolution; ++x)
            {
                float centre = 0.0f;
                if (!height(x, z, centre))
                    continue;
                slopes[static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x)] =
                    {slopeAlong(x, z, 1, 0, centre), slopeAlong(x, z, 0, 1, centre)};
            }
        return slopes;
    }

    CanopyCoverage::CanopyCoverage(const SunOcclusionGrid &grid, std::span<const CanopyTree> trees)
    {
        if (!grid.Valid() || trees.empty())
            return;
        const float texel = grid.TexelSize();
        // The texel rectangle every crown reaches, clamped to the grid.
        glm::vec2 lower(std::numeric_limits<float>::max()), upper(std::numeric_limits<float>::lowest());
        for (const auto &tree : trees)
        {
            lower = glm::min(lower, tree.position - tree.radius);
            upper = glm::max(upper, tree.position + tree.radius);
        }
        const glm::ivec2 first = glm::clamp(glm::ivec2(glm::floor((lower - grid.origin) / texel)), glm::ivec2(0),
                                            glm::ivec2(grid.resolution - 1));
        const glm::ivec2 last = glm::clamp(glm::ivec2(glm::floor((upper - grid.origin) / texel)), glm::ivec2(0),
                                           glm::ivec2(grid.resolution - 1));
        if (upper.x < grid.origin.x || upper.y < grid.origin.y || lower.x >= grid.origin.x + grid.extent ||
            lower.y >= grid.origin.y + grid.extent)
            return;
        *this = Window(first, last - first + 1);

        // Each crown's area spreads over the texels its square footprint overlaps, by the overlap: separable, and exact
        // for the total.
        for (const auto &tree : trees)
        {
            const float radius = std::max(tree.radius, 1.0e-3f);
            const float area = 3.14159265f * radius * radius;
            const glm::vec2 crownLower = (tree.position - radius - grid.origin) / texel;
            const glm::vec2 crownUpper = (tree.position + radius - grid.origin) / texel;
            const glm::ivec2 from = glm::max(glm::ivec2(glm::floor(crownLower)), m_first);
            const glm::ivec2 to = glm::min(glm::ivec2(glm::floor(crownUpper)), m_first + m_size - 1);
            const glm::vec2 span = crownUpper - crownLower;
            for (int z = from.y; z <= to.y; ++z)
            {
                const float overlapZ = std::min(crownUpper.y, float(z + 1)) - std::max(crownLower.y, float(z));
                if (overlapZ <= 0.0f)
                    continue;
                for (int x = from.x; x <= to.x; ++x)
                {
                    const float overlapX = std::min(crownUpper.x, float(x + 1)) - std::max(crownLower.x, float(x));
                    if (overlapX <= 0.0f)
                        continue;
                    const float share = area * (overlapX / span.x) * (overlapZ / span.y);
                    auto &cell = m_cells[static_cast<std::size_t>(z - m_first.y) * static_cast<std::size_t>(m_size.x) +
                                         static_cast<std::size_t>(x - m_first.x)];
                    cell.crownArea += share;
                    cell.baseArea += share * tree.base;
                    cell.topArea += share * tree.top;
                }
            }
        }
    }

    CanopyCoverage CanopyCoverage::Window(glm::ivec2 first, glm::ivec2 size)
    {
        CanopyCoverage coverage;
        if (size.x <= 0 || size.y <= 0)
            return coverage;
        coverage.m_first = first;
        coverage.m_size = size;
        coverage.m_cells.assign(static_cast<std::size_t>(size.x) * static_cast<std::size_t>(size.y), Cell{});
        return coverage;
    }

    const CanopyCoverage::Cell &CanopyCoverage::At(int x, int z) const noexcept
    {
        static const Cell empty{};
        const glm::ivec2 local = glm::ivec2(x, z) - m_first;
        if (local.x < 0 || local.y < 0 || local.x >= m_size.x || local.y >= m_size.y)
            return empty;
        return m_cells[static_cast<std::size_t>(local.y) * static_cast<std::size_t>(m_size.x) + static_cast<std::size_t>(local.x)];
    }

    void CanopyCoverage::Add(const CanopyCoverage &other)
    {
        for (int z = 0; z < other.m_size.y; ++z)
            for (int x = 0; x < other.m_size.x; ++x)
            {
                const glm::ivec2 local = other.m_first + glm::ivec2(x, z) - m_first;
                if (local.x < 0 || local.y < 0 || local.x >= m_size.x || local.y >= m_size.y)
                    continue;
                const auto &source = other.m_cells[static_cast<std::size_t>(z) * static_cast<std::size_t>(other.m_size.x) +
                                                   static_cast<std::size_t>(x)];
                auto &target = m_cells[static_cast<std::size_t>(local.y) * static_cast<std::size_t>(m_size.x) +
                                       static_cast<std::size_t>(local.x)];
                target.crownArea += source.crownArea;
                target.baseArea += source.baseArea;
                target.topArea += source.topArea;
            }
    }

    namespace
    {
        struct CanopySlab
        {
            float base = 0.0f, top = 0.0f;
            float extinction = 0.0f; // per metre
        };

        // A texel's crowns as a homogeneous slab (ResolveCanopyTexels).
        bool ResolveSlab(const CanopyCoverage::Cell &cell, float texelArea, float density, CanopySlab &slab)
        {
            if (!(cell.crownArea > 0.0f) || !(texelArea > 0.0f))
                return false;
            slab.base = cell.baseArea / cell.crownArea;
            slab.top = cell.topArea / cell.crownArea;
            const float height = slab.top - slab.base;
            if (!(height > 1.0e-3f))
                return false;
            const float cover = std::clamp(cell.crownArea / texelArea, 0.0f, 1.0f);
            const float transmitted = 1.0f - cover * (1.0f - std::exp(-kCanopyCrownOpticalDepth));
            slab.extinction = density * -std::log(std::max(transmitted, 1.0e-6f)) / height;
            return slab.extinction > 0.0f;
        }
    }

    std::vector<glm::vec2> ResolveCanopyTexels(const CanopyCoverage &coverage, int resolution, float texelSize, float density)
    {
        const std::size_t size = static_cast<std::size_t>(std::max(resolution, 0));
        std::vector<glm::vec2> texels(size * size, glm::vec2(kSunOcclusionNoHeight, 0.0f));
        const float texelArea = texelSize * texelSize;
        const glm::ivec2 first = coverage.First();
        for (int z = 0; z < resolution; ++z)
            for (int x = 0; x < resolution; ++x)
            {
                CanopySlab slab;
                if (ResolveSlab(coverage.At(first.x + x, first.y + z), texelArea, density, slab))
                    texels[static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x)] = {slab.top, slab.extinction};
            }
        return texels;
    }

    float CanopyOccluderHeight(const CanopyCoverage::Cell &cell, float texelSize, float density) noexcept
    {
        CanopySlab slab;
        if (!ResolveSlab(cell, texelSize * texelSize, density, slab))
            return kSunOcclusionNoHeight;
        // Grazing light crosses about a texel of canopy: a dense wood is a wall, a few lone trees almost nothing.
        const float opacity = 1.0f - std::exp(-slab.extinction * texelSize);
        return slab.base + (slab.top - slab.base) * opacity;
    }
    namespace
    {
        constexpr float kHalfPi = 1.57079632679f;

        // Direction k's unit step across the grid (x, z).
        glm::vec2 SkyHorizonDirection(int k) noexcept
        {
            const float angle = static_cast<float>(k) * (0.5f * kHalfPi);
            return {std::cos(angle), std::sin(angle)};
        }

        // Distances (texels) the horizon search samples: every texel close by, then steps doubling every two samples.
        // A sample stands for the span since the previous one, read from the window maxima (HeightWindows) of that
        // span, so spans are powers of two.
        constexpr std::array<int, 16> kSkyHorizonSteps{1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
        static_assert(kSkyHorizonSteps.back() == kSkyHorizonReach);

        // Sliding-window maxima of a square height grid: level l holds, at each texel, the highest height of the
        // 2^l x 2^l window whose first texel it is (windows past the grid's edge are cut short).
        struct HeightWindows
        {
            std::vector<std::vector<float>> levels;
            int resolution = 0;

            HeightWindows(std::span<const float> heights, int size, int levelCount) : resolution(size)
            {
                levels.emplace_back(heights.begin(), heights.end());
                for (int l = 1; l < levelCount; ++l)
                {
                    const int half = 1 << (l - 1);
                    const auto &source = levels.back();
                    std::vector<float> level(source.size());
                    for (int z = 0; z < size; ++z)
                    {
                        const int z1 = std::min(z + half, size - 1);
                        for (int x = 0; x < size; ++x)
                        {
                            const int x1 = std::min(x + half, size - 1);
                            const auto at = [&](int px, int pz)
                            { return source[static_cast<std::size_t>(pz) * static_cast<std::size_t>(size) + static_cast<std::size_t>(px)]; };
                            level[static_cast<std::size_t>(z) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)] =
                                std::max(std::max(at(x, z), at(x1, z)), std::max(at(x, z1), at(x1, z1)));
                        }
                    }
                    levels.push_back(std::move(level));
                }
            }

            // The highest height of the level-l window starting at texel (x, z), clamped onto the grid.
            [[nodiscard]] float At(int level, int x, int z) const noexcept
            {
                x = std::clamp(x, 0, resolution - 1);
                z = std::clamp(z, 0, resolution - 1);
                return levels[static_cast<std::size_t>(level)][static_cast<std::size_t>(z) * static_cast<std::size_t>(resolution) +
                                                               static_cast<std::size_t>(x)];
            }
        };

        // log2 of a span between horizon samples (every span is a power of two).
        constexpr int SkyHorizonLevel(int span) noexcept
        {
            int level = 0;
            while ((1 << level) < span)
                ++level;
            return level;
        }

        constexpr bool SkyHorizonSpansArePowersOfTwo() noexcept
        {
            int previous = 0;
            for (int step : kSkyHorizonSteps)
            {
                const int span = step - previous;
                if (span <= 0 || (span & (span - 1)) != 0)
                    return false;
                previous = step;
            }
            return true;
        }
        static_assert(SkyHorizonSpansArePowersOfTwo());
    }

    std::vector<glm::vec4> ComputeSkyHorizons(std::span<const float> heights, int resolution, float cellSize)
    {
        const std::size_t size = static_cast<std::size_t>(std::max(resolution, 0));
        if (size == 0 || heights.size() != size * size || !(cellSize > 0.0f))
            return {};
        std::array<glm::vec2, kSkyHorizonDirections> directions{};
        for (int k = 0; k < kSkyHorizonDirections; ++k)
            directions[static_cast<std::size_t>(k)] = SkyHorizonDirection(k);
        std::array<int, kSkyHorizonSteps.size()> levels{};
        int levelCount = 1;
        for (std::size_t step = 0; step < kSkyHorizonSteps.size(); ++step)
        {
            levels[step] = SkyHorizonLevel(kSkyHorizonSteps[step] - (step > 0 ? kSkyHorizonSteps[step - 1] : 0));
            levelCount = std::max(levelCount, levels[step] + 1);
        }
        const HeightWindows windows(heights, resolution, levelCount);

        std::vector<glm::vec4> result(size * size, EncodeSkyHorizon({}, cellSize));
        std::vector<int> rows(static_cast<std::size_t>(resolution));
        std::iota(rows.begin(), rows.end(), 0);
        std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int z)
        {
            for (int x = 0; x < resolution; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(z) * size + static_cast<std::size_t>(x);
                SkyHorizon horizon;
                horizon.base = heights[index];
                if (horizon.base <= kSunOcclusionNoHeight)
                {
                    result[index] = EncodeSkyHorizon(horizon, cellSize);
                    continue;
                }
                float riseSum = 0.0f;
                int risen = 0;
                for (int k = 0; k < kSkyHorizonDirections; ++k)
                {
                    const glm::vec2 direction = directions[static_cast<std::size_t>(k)];
                    float steepest = 0.0f, peak = 0.0f;
                    for (std::size_t step = 0; step < kSkyHorizonSteps.size(); ++step)
                    {
                        // A sample stands for the texels since the previous one: the window of their span, centred
                        // between them, measured at its centre.
                        const float distance = static_cast<float>(kSkyHorizonSteps[step]);
                        const int level = levels[step];
                        const float span = static_cast<float>(1 << level);
                        const glm::vec2 far = glm::vec2(x, z) + direction * distance;
                        if (std::lround(far.x) < 0 || std::lround(far.y) < 0 || std::lround(far.x) >= resolution ||
                            std::lround(far.y) >= resolution)
                            break;
                        const float reach = distance - 0.5f * (span - 1.0f);
                        const glm::vec2 centre = glm::vec2(x, z) + direction * reach;
                        const float corner = 0.5f * (span - 1.0f);
                        const float height = windows.At(level, static_cast<int>(std::lround(centre.x - corner)),
                                                        static_cast<int>(std::lround(centre.y - corner)));
                        if (height <= kSunOcclusionNoHeight)
                            continue;
                        const float rise = height - horizon.base;
                        const float slope = rise / (reach * cellSize);
                        if (slope > steepest)
                        {
                            steepest = slope;
                            peak = rise;
                        }
                    }
                    horizon.sine[static_cast<std::size_t>(k)] = steepest / std::sqrt(1.0f + steepest * steepest);
                    if (steepest > 0.0f)
                    {
                        riseSum += peak;
                        ++risen;
                    }
                }
                horizon.rise = risen > 0 ? riseSum / static_cast<float>(risen) : 0.0f;
                result[index] = EncodeSkyHorizon(horizon, cellSize);
            }
        });
        return result;
    }

    glm::vec4 EncodeSkyHorizon(const SkyHorizon &horizon, float cellSize) noexcept
    {
        const auto byte = [](float value) { return std::clamp(std::round(value), 0.0f, 255.0f); };
        std::array<float, kSkyHorizonDirections> sines{};
        for (int k = 0; k < kSkyHorizonDirections; ++k)
            sines[static_cast<std::size_t>(k)] = byte(std::clamp(horizon.sine[static_cast<std::size_t>(k)], 0.0f, 1.0f) * 255.0f);
        const float rise = byte(4.0f * std::sqrt(std::max(horizon.rise, 0.0f) / std::max(cellSize, 1.0e-6f)));
        return {sines[0] + 256.0f * sines[1] + 65536.0f * sines[2], sines[3] + 256.0f * sines[4] + 65536.0f * sines[5],
                sines[6] + 256.0f * sines[7] + 65536.0f * rise, horizon.base};
    }

    SkyHorizon DecodeSkyHorizon(const glm::vec4 &texel, float cellSize) noexcept
    {
        SkyHorizon horizon;
        horizon.base = texel.w;
        std::array<std::uint32_t, 9> bytes{};
        for (int lane = 0; lane < 3; ++lane)
        {
            // Lanes hold whole numbers up to 2^24, where floats are a unit apart: round, never add a half.
            const auto packed = static_cast<std::uint32_t>(std::lround(std::max(texel[lane], 0.0f)));
            for (int b = 0; b < 3; ++b)
                bytes[static_cast<std::size_t>(lane * 3 + b)] = (packed >> (8 * b)) & 255u;
        }
        for (int k = 0; k < kSkyHorizonDirections; ++k)
            horizon.sine[static_cast<std::size_t>(k)] = static_cast<float>(bytes[static_cast<std::size_t>(k)]) / 255.0f;
        const float rise = static_cast<float>(bytes[8]) / 4.0f;
        horizon.rise = rise * rise * cellSize;
        return horizon;
    }

    float SkyHorizonBlockedShare(const SkyHorizon &horizon, const glm::vec3 &normal, float heightAboveBase) noexcept
    {
        if (horizon.base <= kSunOcclusionNoHeight)
            return 0.0f;
        // Raised above the base by h, the horizon's elevation shrinks as if every occluder were h lower.
        const float scale = heightAboveBase <= 0.0f ? 1.0f
                            : horizon.rise > 0.0f ? std::clamp(1.0f - heightAboveBase / horizon.rise, 0.0f, 1.0f) : 0.0f;
        float blocked = 0.0f;
        for (int k = 0; k < kSkyHorizonDirections; ++k)
        {
            const float sine = horizon.sine[static_cast<std::size_t>(k)];
            if (!(sine > 0.0f) || scale <= 0.0f)
                continue;
            const float elevation = std::atan(sine / std::sqrt(std::max(1.0f - sine * sine, 1.0e-4f)) * scale);
            const glm::vec2 direction = SkyHorizonDirection(k);
            // The sector's cosine-weighted solid angle from the horizon down, divided by its azimuth width: the integral
            // of (p cos t + q sin t) cos t over elevations 0..e, toward the sector at elevation t.
            const float along = normal.x * direction.x + normal.z * direction.y;
            const float cosines = 0.5f * elevation + 0.25f * std::sin(2.0f * elevation);
            const float sines = 0.5f * std::sin(elevation) * std::sin(elevation);
            blocked += std::max(along * cosines + normal.y * sines, 0.0f);
        }
        // Eight sectors of pi / 4 each, over the pi a whole unoccluded hemisphere's cosine weights sum to.
        return std::clamp(blocked * 0.25f, 0.0f, 1.0f);
    }
}
