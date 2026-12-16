#include "PreparedMeshUpload.h"

#include "PlutoGE/core/TaskPool.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/MeshUploadPreparation.h"

#include <functional>
#include <memory>

namespace PlutoGE::render
{
    namespace
    {
        void ForRanges(core::TaskPool *pool, std::size_t count, std::size_t grain,
                       const std::function<void(std::size_t, std::size_t)> &work)
        {
            if (pool)
                pool->RunRanges(count, grain, [&](std::size_t, std::size_t begin, std::size_t end) { work(begin, end); });
            else
                work(0, count);
        }
    }

    PreparedMeshUpload BuildMeshUpload(const Mesh &mesh, core::TaskPool *pool)
    {
        PreparedMeshUpload upload;
        upload.contentRevision = mesh.GetContentRevision();
        const auto &source = mesh.GetMeshData();
        upload.vertices.resize(source.vertices.size());
        ForRanges(pool, upload.vertices.size(), 16384, [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t v = begin; v < end; ++v)
            {
                const auto &vertex = source.vertices[v];
                upload.vertices[v] = {vertex.position, vertex.normal, vertex.uv, vertex.tangent, {}, vertex.uv2};
            }
        });
        std::vector<GeometryRange> ranges;
        for (std::size_t submesh = 0; submesh < mesh.GetSubmeshCount(); ++submesh)
            for (std::size_t lod = 0; lod < mesh.GetSubmeshLodCount(submesh); ++lod)
            {
                const auto range = mesh.GetSubmeshLodRange(submesh, lod);
                ranges.push_back({range.indexOffset, range.indexCount,
                                  (std::uint64_t(mesh.GetSubmesh(submesh).materialIndex) << 32) | lod});
            }
        // Closed surfaces, judged on the source ranges before packing (a submesh and all its LODs).
        upload.closedSubmeshes.assign(mesh.GetSubmeshCount(), 0);
        ForRanges(pool, upload.closedSubmeshes.size(), 1, [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t submesh = begin; submesh < end; ++submesh)
            {
                bool closed = mesh.GetSubmeshLodCount(submesh) > 0;
                for (std::size_t lod = 0; closed && lod < mesh.GetSubmeshLodCount(submesh); ++lod)
                {
                    const auto range = mesh.GetSubmeshLodRange(submesh, lod);
                    closed = range.indexOffset + std::size_t(range.indexCount) <= source.indices.size() &&
                             IsClosedSurface(std::span<const BasicVertex>(upload.vertices),
                                             std::span<const std::uint32_t>(source.indices).subspan(range.indexOffset, range.indexCount));
                }
                upload.closedSubmeshes[submesh] = closed ? 1 : 0;
            }
        });
        upload.packed = PackGeometryRanges({upload.vertices, source.indices}, ranges);
        const std::span<const BasicVertex> vertices(upload.vertices);
        const std::span<const std::uint32_t> indices(upload.packed.indices);
        upload.shadowClusters.resize(ShadowGeometryClusterCount(indices.size()));
        ForRanges(pool, upload.shadowClusters.size(), 64, [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t cluster = begin; cluster < end; ++cluster)
                upload.shadowClusters[cluster] = BuildShadowGeometryCluster(vertices, indices, cluster);
        });
        return upload;
    }

    void PrepareMeshUpload(Mesh &mesh)
    {
        if (mesh.GetMeshData().vertices.empty() || mesh.GetMeshData().indices.empty())
            return;
        mesh.SetPreparedUpload(std::make_shared<PreparedMeshUpload>(BuildMeshUpload(mesh, nullptr)));
    }
}
