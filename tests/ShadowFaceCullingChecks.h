#pragma once
// Closed-mesh shadow casters (docs/dev/renderer-parity-plan.md step 10): IsClosedSurface accepts watertight,
// consistently wound surfaces only, and cascades that cull the faces turned from the light hold exactly the depth of
// cascades that draw every face, batched or not, mirrored or not.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/ShadowGeometry.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace ShadowFaceCullingDetail
{
    // A unit cube with split vertices per face (as imported meshes and Mesh::Cube have), wound counter-clockwise
    // seen from outside.
    inline void BuildCube(std::vector<PlutoGE::render::BasicVertex> &vertices, std::vector<std::uint32_t> &indices)
    {
        const glm::vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto &n : normals)
        {
            const glm::vec3 u = std::abs(n.y) > 0.5f ? glm::vec3(1, 0, 0) : glm::normalize(glm::cross(glm::vec3(0, 1, 0), n));
            const glm::vec3 v = glm::cross(n, u); // u x v = n: corners in this order wind counter-clockwise about n
            const auto base = static_cast<std::uint32_t>(vertices.size());
            for (const auto &corner : {-u - v, u - v, u + v, -u + v})
            {
                PlutoGE::render::BasicVertex vertex{};
                const glm::vec3 p = 0.5f * (n + corner);
                vertex.position = {p.x, p.y, p.z};
                vertex.normal = {n.x, n.y, n.z};
                vertices.push_back(vertex);
            }
            indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
    }
}

inline void CheckClosedSurfaceDetection()
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const char *message) { if (!value) throw std::runtime_error(message); };
    std::vector<BasicVertex> vertices;
    std::vector<std::uint32_t> indices;
    ShadowFaceCullingDetail::BuildCube(vertices, indices);
    const std::span<const BasicVertex> v(vertices);
    require(IsClosedSurface(v, std::span<const std::uint32_t>(indices)), "A split-vertex cube was not closed");
    auto open = indices;
    open.resize(open.size() - 6);
    require(!IsClosedSurface(v, std::span<const std::uint32_t>(open)), "An open box was closed");
    auto flipped = indices;
    std::swap(flipped[1], flipped[2]);
    std::swap(flipped[4], flipped[5]);
    require(!IsClosedSurface(v, std::span<const std::uint32_t>(flipped)), "A cube with one inverted face was closed");
    auto doubled = indices;
    doubled.insert(doubled.end(), indices.begin(), indices.begin() + 6);
    require(!IsClosedSurface(v, std::span<const std::uint32_t>(doubled)), "A cube with a doubled face was closed");
    // A plane (two triangles) is open.
    require(!IsClosedSurface(v, std::span<const std::uint32_t>(indices).first(6)), "A quad was closed");
}

template<class ReadFloat>
void CheckShadowFaceCulling(PlutoGE::render::BasicRenderer &renderer, ReadFloat readFloat)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const char *message) { if (!value) throw std::runtime_error(message); };
    require(renderer.Resize(128, 96), "Shadow face culling fixture resize failed");
    std::vector<BasicVertex> vertices;
    std::vector<std::uint32_t> indices;
    ShadowFaceCullingDetail::BuildCube(vertices, indices);
    auto cube = renderer.CreateMesh({vertices, indices});
    // The same cube wound inside out, for the negative control.
    auto inverted = indices;
    for (std::size_t i = 0; i < inverted.size(); i += 3) std::swap(inverted[i + 1], inverted[i + 2]);
    auto insideOut = renderer.CreateMesh({vertices, inverted});

    // Casters between the light and a receiver: plain, rotated, mirrored and instanced cubes.
    std::vector<BasicDraw> casters(5);
    for (std::size_t i = 0; i < casters.size(); ++i)
    {
        auto &draw = casters[i];
        draw.mesh = &cube;
        draw.closedSurface = true;
        draw.model = glm::translate(glm::mat4(1), glm::vec3(float(i) * 3.0f - 6.0f, 0.0f, 0.5f)) *
                     glm::rotate(glm::mat4(1), 0.4f * float(i), glm::normalize(glm::vec3(1, 2, 0.5f))) *
                     glm::scale(glm::mat4(1), glm::vec3(1.2f, 0.8f, 0.4f) * 0.5f); // inside the light's depth range
    }
    casters[2].model = casters[2].model * glm::scale(glm::mat4(1), glm::vec3(-1, 1, 1)); // mirrored
    auto instances = std::make_shared<std::vector<glm::mat4>>();
    for (int k = 0; k < 3; ++k)
        instances->push_back(glm::translate(glm::mat4(1), glm::vec3(-6.0f + 3.0f * k, 4.0f, 0.5f)) *
                             glm::scale(glm::mat4(1), glm::vec3(0.9f, 0.9f, 0.3f)));
    casters[4].instanceModels = instances;
    // World bounding spheres (the scene renderer sets them from the entities' bounds).
    const auto sphereOf = [](const glm::mat4 &model)
    {
        const float scale = std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                                      glm::length(glm::vec3(model[2]))});
        return glm::vec4(glm::vec3(model[3]), 0.8661f * scale);
    };
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto sphere = sphereOf(casters[i].model);
        casters[i].shadowBoundsCenter = glm::vec3(sphere);
        casters[i].shadowBoundsRadius = sphere.w;
    }
    casters[4].shadowBoundsCenter = {-3.0f, 4.0f, 0.5f};
    casters[4].shadowBoundsRadius = 3.7f; // all three instances
    BasicDraw receiver;
    receiver.mesh = &cube;
    receiver.castsShadow = false;
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, 0.95f)) * glm::scale(glm::mat4(1), glm::vec3(60, 60, 0.01f));
    BasicLighting lighting;
    lighting.shadowsEnabled = true;
    lighting.shadowMethod = ShadowMethod::Cascaded;
    lighting.shadowCascadeCount = 1;
    lighting.shadowResolution = 512;
    lighting.directionalDirection = {0, 0, -1};
    lighting.view = glm::scale(glm::mat4(1), glm::vec3(1, 1, -1));
    lighting.shadowCascadeSplits = {1, 2, 3, 10};
    for (unsigned cascade = 0; cascade < 4; ++cascade)
        // World z from -10 to 10 maps to depth 0 to 1.
        lighting.shadowMatrices[cascade] = glm::translate(glm::mat4(1), glm::vec3(0, 0, 0.5f)) *
                                           glm::scale(glm::mat4(1), glm::vec3(0.08f, 0.08f, 0.05f));
    const auto projection = glm::scale(glm::mat4(1), glm::vec3(0.08f, 0.08f, 1));
    renderer.SetStaticShadowCachingEnabled(false);

    const auto depth = [&](bool culling, bool batching)
    {
        renderer.SetShadowFaceCullingEnabled(culling);
        renderer.SetOpaqueShadowBatchingEnabled(batching);
        renderer.Render(projection, lighting, std::span(&receiver, 1), {}, casters);
        auto values = readFloat(renderer.GetShadowCascadeTexture(0));
        require(values.size() == 512u * 512u * 4u, "Shadow cascade readback failed");
        return std::pair{std::move(values), renderer.GetFrameStats().shadowFaceCulledDraws};
    };
    // Depth where both cascades hold a caster, and texels only one covers. The fill rule can give a silhouette texel
    // to the far triangle of the fold, so culled cascades may lose a few edge texels but never change a depth.
    struct Difference
    {
        double worstDepth = 0.0;
        std::size_t covered = 0, coverageMismatch = 0, interiorMismatch = 0;
    };
    const auto compare = [&](const std::vector<float> &a, const std::vector<float> &b)
    {
        Difference result;
        for (std::size_t i = 0; i < a.size(); i += 4)
        {
            const bool inA = a[i] < 0.999f, inB = b[i] < 0.999f;
            result.covered += inA ? 1u : 0u;
            if (inA != inB)
            {
                ++result.coverageMismatch;
                // On the silhouette: some neighbour of the texel is empty in the reference.
                const int x = int((i / 4) % 512), y = int((i / 4) / 512);
                bool edge = false;
                for (int dy = -1; dy <= 1 && !edge; ++dy)
                    for (int dx = -1; dx <= 1 && !edge; ++dx)
                    {
                        const int nx = x + dx, ny = y + dy;
                        edge = nx < 0 || ny < 0 || nx >= 512 || ny >= 512 || a[(std::size_t(ny) * 512 + nx) * 4] >= 0.999f;
                    }
                result.interiorMismatch += edge ? 0u : 1u;
            }
            else if (inA)
                result.worstDepth = std::max(result.worstDepth, double(std::abs(a[i] - b[i])));
        }
        return result;
    };
    for (const bool batching : {false, true})
    {
        const auto [reference, referenceCulled] = depth(false, batching);
        const auto [culled, culledDraws] = depth(true, batching);
        const auto difference = compare(reference, culled);
        std::cout << "Shadow face culling (" << (batching ? "batched" : "per draw") << "): " << culledDraws
                  << " culled draws, " << difference.covered << " caster texels, " << difference.coverageMismatch
                  << " silhouette texels differ (" << difference.interiorMismatch << " inside), worst depth difference "
                  << difference.worstDepth << '\n';
        require(referenceCulled == 0, "Disabled shadow face culling still culled");
        require(culledDraws > 0, "No closed caster culled its faces");
        require(difference.covered > 1000, "The casters cover too little of the cascade");
        require(difference.worstDepth < 1e-6, "Culling the faces turned from the light changed the shadow depth");
        require(difference.interiorMismatch == 0, "Culling changed coverage away from the casters' silhouettes");
    }

    // A caster crossing the light's near plane draws every face: culled, the near plane would clip its faces toward
    // the light and leave holes.
    {
        auto crossing = casters;
        crossing[0].model = glm::translate(glm::mat4(1), glm::vec3(-6.0f, 0.0f, -10.0f)) *
                            glm::scale(glm::mat4(1), glm::vec3(0.6f, 0.4f, 0.6f));
        crossing[0].shadowBoundsCenter = glm::vec3(crossing[0].model[3]);
        crossing[0].shadowBoundsRadius = sphereOf(crossing[0].model).w;
        std::swap(crossing, casters);
        const auto [unused, culledDraws] = depth(true, false);
        std::swap(crossing, casters);
        require(culledDraws == 4, "A caster crossing the light's near plane culled its faces");
    }

    // Negative control: claiming an inside-out cube is closed culls its near faces, and the depth moves.
    for (auto &draw : casters) draw.mesh = &insideOut;
    const auto [reference, unused] = depth(false, false);
    const auto [wrong, wrongDraws] = depth(true, false);
    const auto wrongDifference = compare(reference, wrong);
    std::cout << "Shadow face culling negative control: worst depth difference " << wrongDifference.worstDepth << '\n';
    require(wrongDraws > 0 && wrongDifference.worstDepth > 0.002,
            "The face culling check cannot tell near faces from far ones");
    renderer.SetShadowFaceCullingEnabled(true);
    renderer.SetOpaqueShadowBatchingEnabled(true);
    renderer.SetStaticShadowCachingEnabled(true);
}

// Batched opaque cascade casters of geometry arena meshes read the packed position stream (12 bytes a vertex). The
// cascade must be bit-identical to reading the full vertices, and a mesh whose vertices are rewritten on the CPU must
// stop using its (now stale) position stream.
template<class ReadFloat>
void CheckShadowPositionStream(PlutoGE::render::BasicRenderer &renderer, ReadFloat readFloat)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const char *message) { if (!value) throw std::runtime_error(message); };
    require(renderer.Resize(128, 96), "Shadow position stream fixture resize failed");
    renderer.SetGeometryArenaEnabled(true);
    std::vector<BasicVertex> vertices;
    std::vector<std::uint32_t> indices;
    ShadowFaceCullingDetail::BuildCube(vertices, indices);
    auto cube = renderer.CreateMesh({vertices, indices});
    auto deformed = renderer.CreateMesh({vertices, indices});
    require(cube.PositionBuffer() && deformed.PositionBuffer(), "Arena meshes have no position stream");

    std::vector<BasicDraw> casters(6);
    for (std::size_t i = 0; i < casters.size(); ++i)
    {
        auto &draw = casters[i];
        draw.mesh = i == 5 ? &deformed : &cube;
        draw.model = glm::translate(glm::mat4(1), glm::vec3(float(i % 3) * 3.0f - 3.0f, i < 3 ? -2.0f : 2.0f, 0.5f)) *
                     glm::rotate(glm::mat4(1), 0.5f * float(i), glm::normalize(glm::vec3(1, 2, 0.5f))) *
                     glm::scale(glm::mat4(1), glm::vec3(2.0f, 1.4f, 0.4f));
    }
    BasicDraw receiver;
    receiver.mesh = &cube;
    receiver.castsShadow = false;
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, 0.95f)) * glm::scale(glm::mat4(1), glm::vec3(60, 60, 0.01f));
    BasicLighting lighting;
    lighting.shadowsEnabled = true;
    lighting.shadowMethod = ShadowMethod::Cascaded;
    lighting.shadowCascadeCount = 1;
    lighting.shadowResolution = 512;
    lighting.directionalDirection = {0, 0, -1};
    lighting.view = glm::scale(glm::mat4(1), glm::vec3(1, 1, -1));
    lighting.shadowCascadeSplits = {1, 2, 3, 10};
    for (unsigned cascade = 0; cascade < 4; ++cascade)
        lighting.shadowMatrices[cascade] = glm::translate(glm::mat4(1), glm::vec3(0, 0, 0.5f)) *
                                           glm::scale(glm::mat4(1), glm::vec3(0.08f, 0.08f, 0.05f));
    const auto projection = glm::scale(glm::mat4(1), glm::vec3(0.08f, 0.08f, 1));
    renderer.SetStaticShadowCachingEnabled(false);
    renderer.SetOpaqueShadowBatchingEnabled(true);

    const auto depth = [&](bool positionStream)
    {
        renderer.SetPositionStreamEnabled(positionStream);
        renderer.Render(projection, lighting, std::span(&receiver, 1), {}, casters);
        auto values = readFloat(renderer.GetShadowCascadeTexture(0));
        require(values.size() == 512u * 512u * 4u, "Shadow cascade readback failed");
        return std::pair{std::move(values), renderer.GetFrameStats().positionStreamShadowDraws};
    };
    const auto covered = [](const std::vector<float> &values)
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < values.size(); i += 4) count += values[i] < 0.999f ? 1u : 0u;
        return count;
    };
    const auto [full, fullDraws] = depth(false);
    const auto [packed, packedDraws] = depth(true);
    std::cout << "Shadow position stream: " << packedDraws << " position-only batches, " << covered(full)
              << " caster texels, identical " << (full == packed) << '\n';
    require(fullDraws == 0, "Disabled position stream still drew from it");
    require(packedDraws > 0, "No batched caster read the position stream");
    require(covered(full) > 1000, "The casters cover too little of the cascade");
    require(full == packed, "Reading the position stream changed the shadow depth");

    // Rewritten vertices: the mesh falls back to its full vertices, and the cascade shows the new shape.
    auto moved = vertices;
    for (auto &vertex : moved) vertex.position[0] += 0.75f;
    renderer.UpdateMeshVertices(deformed, moved, true);
    require(!deformed.PositionBuffer(), "A rewritten mesh kept its stale position stream");
    const auto [rewrittenFull, unusedFull] = depth(false);
    const auto [rewrittenPacked, rewrittenDraws] = depth(true);
    require(rewrittenPacked == rewrittenFull, "A rewritten mesh drew its stale position stream");
    require(rewrittenFull != full, "The rewritten mesh did not move its shadow");
    require(rewrittenDraws + 1 == packedDraws,
            "The rewritten mesh still counted as a position-only batch");
    renderer.SetPositionStreamEnabled(true);
    renderer.SetStaticShadowCachingEnabled(true);
}
