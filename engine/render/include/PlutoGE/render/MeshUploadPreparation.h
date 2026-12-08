#pragma once

namespace PlutoGE::render
{
    class Mesh;

    // Does the CPU work of the mesh's first upload to the renderer (its vertex layout, packed LOD ranges and shadow
    // clusters) now, on the calling thread, and keeps it on the mesh (Mesh::SetPreparedUpload). For a producer that
    // builds a large mesh on a worker, such as a streamed terrain tile: the renderer then spends only the GPU copy on
    // the frame that first draws it. Call before the mesh is shared with the renderer.
    void PrepareMeshUpload(Mesh &mesh);
}
