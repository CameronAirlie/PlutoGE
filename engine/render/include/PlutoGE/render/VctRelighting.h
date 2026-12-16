#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <glm/glm.hpp>

namespace PlutoGE::render
{
    // The voxel scene's update speed scales its per-frame budgets and history (DDGI's Voxel Update Speed).
    inline float VctUpdateSpeed(float speed)
    { return std::isfinite(speed) ? std::clamp(speed, 0.125f, 16.0f) : 1.0f; }
    inline float VctHistoryWeight(float base, float speed)
    { return std::pow(std::clamp(base, 0.0f, 0.98f), VctUpdateSpeed(speed)); }
    inline std::uint32_t VctUpdateBudget(std::uint32_t base, float speed)
    { return std::max(1u, static_cast<std::uint32_t>(std::ceil(base * VctUpdateSpeed(speed)))); }
    inline std::uint32_t VctUpdateInterval(std::uint32_t frames, float speed)
    { return std::max(1u, static_cast<std::uint32_t>(std::ceil(frames / VctUpdateSpeed(speed)))); }
    inline std::uint32_t VctBounceSlices(std::uint32_t resolution, float speed)
    {
        const auto baseGroups = std::max(1u, 32768u / (resolution * resolution) / 4u);
        return std::min(resolution, VctUpdateBudget(baseGroups, speed) * 4u);
    }

    struct VctLocalLight
    {
        glm::vec4 positionRange{}, colorIntensity{}, directionSpot{}, cone{};
        bool operator==(const VctLocalLight &) const = default;
    };

    // Both the old and new influence must be updated when a light moves,
    // turns off, or changes slots. Bounds are conservative for spot cones.
    struct alignas(16) VctRelightRegion
    {
        glm::uvec4 origin{}, extent{};
        std::uint64_t VoxelCount() const { return std::uint64_t(extent.x) * extent.y * extent.z; }
    };
    static_assert(sizeof(VctRelightRegion) == 32);

    inline VctRelightRegion VctUnionRegion(VctRelightRegion a, VctRelightRegion b)
    {
        if (!a.VoxelCount()) return b;
        if (!b.VoxelCount()) return a;
        const auto low = glm::min(a.origin, b.origin);
        return {low, glm::max(a.origin + a.extent, b.origin + b.extent) - low};
    }

    // Resolve reads the six opacity neighbours. Include the halo before
    // propagating half-open bounds up the directional mip chain.
    inline VctRelightRegion VctResolveRegion(VctRelightRegion region, std::uint32_t resolution)
    {
        if (!region.VoxelCount()) return {};
        const auto low = glm::max(glm::ivec3(region.origin) - 1, glm::ivec3(0));
        const auto high = glm::min(glm::uvec3(region.origin + region.extent) + 1u, glm::uvec3(resolution));
        return {glm::uvec4(low, 0), glm::uvec4(high - glm::uvec3(low), 0)};
    }

    // The `slab`th of `slabs` z-slabs of a cascade, wrapping: the surface cache's rolling refresh relights one per pass,
    // so every voxel follows the cache's light within `slabs` passes.
    inline VctRelightRegion VctSlabRegion(std::uint32_t slab, std::uint32_t slabs, std::uint32_t resolution)
    {
        if (resolution == 0) return {};
        slabs = std::clamp(slabs, 1u, resolution);
        slab %= slabs;
        const std::uint32_t begin = resolution * slab / slabs, end = resolution * (slab + 1) / slabs;
        return {{0, 0, begin, 0}, {resolution, resolution, end - begin, 0}};
    }

    inline VctRelightRegion VctNextMipRegion(VctRelightRegion region)
    {
        if (!region.VoxelCount()) return {};
        const auto low = glm::uvec3(region.origin) / 2u;
        const auto high = (glm::uvec3(region.origin + region.extent) + 1u) / 2u;
        return {glm::uvec4(low, 0), glm::uvec4(high - low, 0)};
    }

    inline VctRelightRegion VctChangedLightRegion(std::span<const VctLocalLight> previous,
        std::span<const VctLocalLight> current, glm::vec3 volumeOrigin, float volumeSize,
        std::uint32_t resolution, bool fullRefresh)
    {
        if (fullRefresh) return {{0,0,0,0}, {resolution,resolution,resolution,0}};
        glm::vec3 low(volumeOrigin + volumeSize), high(volumeOrigin);
        const auto include = [&](const VctLocalLight &light) {
            if (light.positionRange.w <= 0 || light.colorIntensity.w <= 0) return;
            low = glm::min(low, glm::vec3(light.positionRange) - light.positionRange.w);
            high = glm::max(high, glm::vec3(light.positionRange) + light.positionRange.w);
        };
        for (std::size_t i = 0; i < std::max(previous.size(), current.size()); ++i)
        {
            if (i < previous.size() && i < current.size() && previous[i] == current[i]) continue;
            if (i < previous.size()) include(previous[i]);
            if (i < current.size()) include(current[i]);
        }
        const glm::vec3 scale(float(resolution) / volumeSize);
        const auto start = glm::ivec3(glm::clamp(glm::floor((low - volumeOrigin) * scale), glm::vec3(0), glm::vec3(resolution)));
        const auto end = glm::ivec3(glm::clamp(glm::ceil((high - volumeOrigin) * scale), glm::vec3(0), glm::vec3(resolution)));
        return {glm::uvec4(start, 0), glm::uvec4(glm::max(end - start, glm::ivec3(0)), 0)};
    }
}
