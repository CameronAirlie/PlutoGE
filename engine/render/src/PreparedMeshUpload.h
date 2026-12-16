#pragma once

#include "CanonicalGeometry.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/ShadowGeometry.h"

#include <cstdint>
#include <vector>

namespace PlutoGE::core
{
    class TaskPool;
}

namespace PlutoGE::render
{
    class Mesh;

    // The CPU side of a mesh's first upload in RhiSceneRenderer: its vertices in the renderer's layout, its LOD ranges
    // packed so neighbouring primitives merge (PackGeometryRanges), and the packed indices' shadow clusters. A large mesh
    // (a streamed terrain tile) takes milliseconds to prepare, so a producer that builds one on a worker prepares it
    // there too (PrepareMeshUpload) and the renderer only copies it to the GPU.
    struct PreparedMeshUpload
    {
        std::uint64_t contentRevision = 0; // the mesh's when prepared
        std::vector<BasicVertex> vertices;
        PackedGeometry packed;
        std::vector<ShadowGeometryCluster> shadowClusters;
        // Per submesh: every LOD range closes its surface (IsClosedSurface), so its shadow casters may cull the faces
        // turned from the light (BasicDraw::closedSurface).
        std::vector<std::uint8_t> closedSubmeshes; // bytes, not bits: workers write them in parallel
    };

    // Splits the work across `pool` when given one.
    [[nodiscard]] PreparedMeshUpload BuildMeshUpload(const Mesh &mesh, core::TaskPool *pool);
}
