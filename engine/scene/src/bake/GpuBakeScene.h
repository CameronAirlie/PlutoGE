#pragma once

// The bake snapshot (BakeKernel.h) flattened for the GPU lightmap integrator (render/GpuLightmapBaker.h): triangles in
// shadow/alpha buckets, deduplicated materials, the albedo texture cache as RGBA8, shader graphs sampled at triangle
// corners, the lights, and the environment tabulated as cube faces. Internal to the scene library.

#include "BakeKernel.h"
#include "PlutoGE/render/GpuLightmapBaker.h"

#include <memory>
#include <vector>

namespace PlutoGE::scene::bake
{
    struct GpuBakeSceneStats
    {
        std::size_t graphTriangles = 0; // triangles whose material is a shader graph (run by the GPU interpreter)
    };

    std::shared_ptr<const render::GpuBakeScene> BuildGpuBakeScene(const std::vector<BakeTriangle> &triangles,
                                                                  const TextureCache &textures,
                                                                  const std::vector<BakeLight> &lights,
                                                                  const BakeEnvironment &environment,
                                                                  GpuBakeSceneStats *stats = nullptr);
}
