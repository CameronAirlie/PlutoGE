#include "PlutoGE/render/SunOcclusion.h"

#include <algorithm>
#include <cmath>
#include <limits>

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
}
