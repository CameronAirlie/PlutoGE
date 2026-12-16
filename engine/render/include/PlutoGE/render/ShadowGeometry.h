#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <cstring>
#include <span>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

namespace PlutoGE::render
{
    inline constexpr std::uint32_t ShadowClusterTriangleCount = 1024;

    // Contiguous index ranges preserve material/submesh boundaries and require
    // no duplicate GPU geometry. Importers can improve locality independently.
    struct ShadowGeometryCluster
    {
        std::uint32_t firstIndex = 0, indexCount = 0;
        glm::vec3 center{0}, extents{-1};
    };

    inline std::span<const ShadowGeometryCluster> SelectShadowGeometryClusters(
        std::span<const ShadowGeometryCluster> clusters, std::uint32_t firstIndex, std::uint32_t count)
    {
        const auto first = std::lower_bound(clusters.begin(), clusters.end(), firstIndex,
            [](const auto &cluster, auto index) { return cluster.firstIndex + cluster.indexCount <= index; });
        const auto last = std::lower_bound(first, clusters.end(), std::uint64_t(firstIndex) + count,
            [](const auto &cluster, auto index) { return cluster.firstIndex < index; });
        return {first, last};
    }

    inline ShadowGeometryCluster MergeShadowGeometryClusters(std::span<const ShadowGeometryCluster> clusters)
    {
        ShadowGeometryCluster result;
        glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
        for (const auto &cluster : clusters)
        {
            if (cluster.extents.x < 0) return result;
            lo = glm::min(lo, cluster.center - cluster.extents);
            hi = glm::max(hi, cluster.center + cluster.extents);
        }
        if (!clusters.empty())
        {
            result.firstIndex = clusters.front().firstIndex;
            result.indexCount = clusters.back().firstIndex + clusters.back().indexCount - result.firstIndex;
            result.center = (lo + hi) * 0.5f; result.extents = (hi - lo) * 0.5f;
        }
        return result;
    }

    inline constexpr std::uint32_t ShadowClusterIndexCount = ShadowClusterTriangleCount * 3;

    [[nodiscard]] inline std::size_t ShadowGeometryClusterCount(std::size_t indexCount) noexcept
    {
        return (indexCount + ShadowClusterIndexCount - 1) / ShadowClusterIndexCount;
    }

    // Draw clusters: the GPU-driven colour pass culls index ranges of this many triangles (renderer parity step 16).
    inline constexpr std::uint32_t DrawClusterTriangleCount = 256;
    inline constexpr std::uint32_t DrawClusterIndexCount = DrawClusterTriangleCount * 3;
    static_assert(ShadowClusterIndexCount % DrawClusterIndexCount == 0, "Shadow clusters merge whole draw clusters");

    // An index range's corners, before they become a cluster's centre and extents.
    struct GeometryClusterBox
    {
        std::uint32_t firstIndex = 0, indexCount = 0;
        glm::vec3 lo{std::numeric_limits<float>::max()}, hi{-std::numeric_limits<float>::max()};
        bool valid = true;

        [[nodiscard]] ShadowGeometryCluster Cluster() const noexcept
        {
            return {firstIndex, indexCount, valid ? (lo + hi) * 0.5f : glm::vec3(0), valid ? (hi - lo) * 0.5f : glm::vec3(-1)};
        }
        // The box of this range followed by `next`: exactly the box of reading both ranges' indices.
        void Append(const GeometryClusterBox &next) noexcept
        {
            indexCount = next.firstIndex + next.indexCount - firstIndex;
            valid = valid && next.valid;
            lo = glm::min(lo, next.lo); hi = glm::max(hi, next.hi);
        }
    };

    template<class Vertex>
    GeometryClusterBox BuildGeometryClusterBox(
        std::span<const Vertex> vertices, std::span<const std::uint32_t> indices, std::size_t cluster,
        std::uint32_t clusterIndexCount)
    {
        GeometryClusterBox box;
        const std::size_t first = cluster * clusterIndexCount;
        const auto count = std::min<std::size_t>(clusterIndexCount, indices.size() - first);
        box.firstIndex = static_cast<std::uint32_t>(first);
        box.indexCount = static_cast<std::uint32_t>(count);
        for (std::size_t i = first; i < first + count; ++i)
        {
            if (indices[i] >= vertices.size()) { box.valid = false; break; }
            const auto &position = vertices[indices[i]].position;
            const glm::vec3 p(position[0], position[1], position[2]);
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) { box.valid = false; break; }
            box.lo = glm::min(box.lo, p); box.hi = glm::max(box.hi, p);
        }
        return box;
    }

    // The cluster'th range of `clusterIndexCount` indices with its bounds. Clusters are independent, so callers may
    // build them in parallel.
    template<class Vertex>
    ShadowGeometryCluster BuildGeometryCluster(
        std::span<const Vertex> vertices, std::span<const std::uint32_t> indices, std::size_t cluster,
        std::uint32_t clusterIndexCount)
    {
        return BuildGeometryClusterBox(vertices, indices, cluster, clusterIndexCount).Cluster();
    }

    // The cluster'th cluster of BuildShadowGeometryClusters.
    template<class Vertex>
    ShadowGeometryCluster BuildShadowGeometryCluster(
        std::span<const Vertex> vertices, std::span<const std::uint32_t> indices, std::size_t cluster)
    {
        return BuildGeometryCluster(vertices, indices, cluster, ShadowClusterIndexCount);
    }

    template<class Vertex>
    std::vector<ShadowGeometryCluster> BuildShadowGeometryClusters(
        std::span<const Vertex> vertices, std::span<const std::uint32_t> indices)
    {
        const auto count = ShadowGeometryClusterCount(indices.size());
        std::vector<ShadowGeometryCluster> result;
        result.reserve(count);
        for (std::size_t cluster = 0; cluster < count; ++cluster)
            result.push_back(BuildShadowGeometryCluster(vertices, indices, cluster));
        return result;
    }

    struct ShadowWorldBounds
    {
        glm::vec4 sphere{0, 0, 0, -1};
        glm::vec4 extents{-1, -1, -1, 0};
    };

    inline ShadowWorldBounds ShadowClusterWorldBounds(const ShadowGeometryCluster &cluster,
                                                      std::span<const glm::mat4> models)
    {
        if (cluster.extents.x < 0 || models.empty()) return {};
        glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
        for (const auto &model : models)
        {
            const auto center = glm::vec3(model * glm::vec4(cluster.center, 1));
            const auto extents = glm::abs(glm::vec3(model[0])) * cluster.extents.x +
                glm::abs(glm::vec3(model[1])) * cluster.extents.y + glm::abs(glm::vec3(model[2])) * cluster.extents.z;
            lo = glm::min(lo, center - extents); hi = glm::max(hi, center + extents);
        }
        const auto center = (lo + hi) * 0.5f;
        const float radius = glm::length((hi - lo) * 0.5f);
        if (!std::isfinite(radius)) return {};
        return {{center, radius}, glm::vec4((hi - lo) * 0.5f, 0)};
    }

    inline glm::vec4 ShadowClusterWorldSphere(const ShadowGeometryCluster &cluster,
                                             std::span<const glm::mat4> models)
    {
        return ShadowClusterWorldBounds(cluster, models).sphere;
    }

    // Whether the triangles of `indices` close a surface with consistent winding: welded by position (split
    // vertices at hard edges count as one), every edge is used exactly once in each direction. Shadow maps of such a
    // surface keep only the faces turned toward the light, so drawing just those (culling the rest) leaves them
    // unchanged (docs/dev/renderer-parity-plan.md step 10). Open, non-manifold or inconsistently wound triangles
    // return false, as do ranges past `maxIndices` (to bound the work on huge meshes).
    template<class Vertex>
    bool IsClosedSurface(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices,
                         std::size_t maxIndices = 3u * 1024u * 1024u)
    {
        if (indices.size() < 12 || indices.size() % 3 != 0 || indices.size() > maxIndices)
            return false;
        struct PositionHash
        {
            std::size_t operator()(const glm::vec3 &p) const noexcept
            {
                std::uint32_t bits[3];
                std::memcpy(bits, &p, sizeof(bits));
                return (std::size_t(bits[0]) * 73856093u) ^ (std::size_t(bits[1]) * 19349663u) ^
                       (std::size_t(bits[2]) * 83492791u);
            }
        };
        std::unordered_map<glm::vec3, std::uint32_t, PositionHash> welded;
        welded.reserve(indices.size() / 2);
        std::vector<std::uint32_t> ids(indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i)
        {
            if (indices[i] >= vertices.size())
                return false;
            const auto &p = vertices[indices[i]].position; // glm::vec3 or std::array<float, 3>
            const auto [entry, inserted] = welded.try_emplace(glm::vec3(p[0], p[1], p[2]),
                                                              static_cast<std::uint32_t>(welded.size()));
            ids[i] = entry->second;
        }
        // Directed edges: each must appear once, and its reverse once.
        std::unordered_map<std::uint64_t, std::uint32_t> edges;
        edges.reserve(indices.size());
        std::size_t triangles = 0;
        for (std::size_t t = 0; t < ids.size(); t += 3)
        {
            const std::uint32_t a = ids[t], b = ids[t + 1], c = ids[t + 2];
            if (a == b || b == c || a == c)
                continue; // degenerate: covers nothing
            ++triangles;
            for (const auto [from, to] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}})
                if (++edges[(std::uint64_t(from) << 32) | to] > 1)
                    return false;
        }
        if (triangles < 4)
            return false;
        for (const auto &[edge, count] : edges)
            if (!edges.contains((edge << 32) | (edge >> 32)))
                return false;
        return true;
    }
}
