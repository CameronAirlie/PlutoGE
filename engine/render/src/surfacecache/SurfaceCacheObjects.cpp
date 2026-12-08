#include "SurfaceCacheObjects.h"

#include "CardLayout.h"

#include "../raytracing/RayTracedSurface.h"
#include "../raytracing/RayTracingScene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace PlutoGE::render
{
    namespace
    {
        struct Hash
        {
            std::uint64_t value = 14695981039346656037ull;
            void Mix(std::uint64_t word)
            {
                value ^= word;
                value *= 1099511628211ull;
            }
            void MixBytes(const void *data, std::size_t size)
            {
                const auto *bytes = static_cast<const unsigned char *>(data);
                for (std::size_t offset = 0; offset < size; offset += 4)
                {
                    std::uint32_t word = 0;
                    std::memcpy(&word, bytes + offset, std::min<std::size_t>(4, size - offset));
                    Mix(word);
                }
            }
        };

        template <class Handle>
        std::uint64_t Pack(Handle handle)
        {
            return (std::uint64_t{handle.generation} << 32) | handle.index;
        }
    }

    std::optional<std::pair<glm::vec3, glm::vec3>> SurfaceCacheBox(const BasicDraw &draw) noexcept
    {
        glm::vec3 minimum, maximum;
        if (glm::all(glm::lessThanEqual(draw.localBoundsMin, draw.localBoundsMax)))
        {
            minimum = draw.localBoundsMin;
            maximum = draw.localBoundsMax;
        }
        else if (draw.localBoundingSphere.w > 0.0f)
        {
            minimum = glm::vec3(draw.localBoundingSphere) - draw.localBoundingSphere.w;
            maximum = glm::vec3(draw.localBoundingSphere) + draw.localBoundingSphere.w;
        }
        else
            return std::nullopt;
        const glm::vec3 size = maximum - minimum;
        const float largest = std::max({size.x, size.y, size.z});
        if (!(largest > 0.0f))
            return std::nullopt;
        // A flat box (a quad) has no depth to capture into: give it a hundredth of its largest side.
        const glm::vec3 widened = glm::max(size, glm::vec3(std::max(largest * 0.01f, 1.0e-4f)));
        minimum -= (widened - size) * 0.5f;
        return std::pair{minimum, widened};
    }

    glm::mat4 SurfaceCacheCardToWorld(const SurfaceCacheObject &object, int face) noexcept
    {
        const auto axes = FaceAxes(face);
        const auto axis = [&](int index) {
            glm::vec3 direction(0.0f);
            direction[index] = object.boxSize[index];
            return direction;
        };
        // Local box point = boxMin + u * U + v * V + across * N, where across is depth from the - face, 1 - depth from
        // the + face.
        glm::vec3 origin = object.boxMin;
        glm::vec3 across = axis(axes.normal);
        if (axes.sign > 0.0f)
        {
            origin += across;
            across = -across;
        }
        const glm::mat4 local(glm::vec4(axis(axes.u), 0.0f), glm::vec4(axis(axes.v), 0.0f), glm::vec4(across, 0.0f),
                              glm::vec4(origin, 1.0f));
        return object.model * local;
    }

    void CollectSurfaceCacheObjects(std::span<const BasicDraw> draws, const SurfaceCacheSelection &selection,
                                    std::vector<SurfaceCacheObject> &objects)
    {
        objects.clear();
        for (std::size_t drawIndex = 0; drawIndex < draws.size(); ++drawIndex)
        {
            const auto &draw = draws[drawIndex];
            if (!RayTracingScene::Traceable(draw))
                continue;
            const bool instanced = draw.instanceModels && !draw.instanceModels->empty();
            // A draw that moved this frame would become a new object every frame.
            if (!instanced && draw.previousModel && *draw.previousModel != draw.model)
                continue;
            const auto box = SurfaceCacheBox(draw);
            if (!box)
                continue;
            const auto [firstIndex, indexCount] = RayTracingScene::TracedRange(draw, RayTracedGeometryDetail::AsDrawn);
            if (indexCount < 3)
                continue;
            const auto &mesh = *draw.mesh;

            // The surface as hits describe it, with placeholders where the build fills in addresses and indices.
            const auto wanted = RayTracedTexturesOf(draw);
            const auto surface = MakeRayTracedInstance(
                draw, {1, 1, 0}, {wanted.baseColor ? 0u : rhi::InvalidBindlessIndex, wanted.emission ? 0u : rhi::InvalidBindlessIndex});
            Hash revision;
            revision.Mix(mesh.GetRevision());
            revision.MixBytes(&surface, sizeof(surface));
            revision.Mix(Pack(wanted.baseColor));
            revision.Mix(Pack(wanted.emission));
            revision.Mix(static_cast<std::uint64_t>(draw.alphaMode));
            revision.Mix(std::bit_cast<std::uint32_t>(draw.alphaCutoff));
            revision.MixBytes(&box->first, sizeof(glm::vec3));
            revision.MixBytes(&box->second, sizeof(glm::vec3));

            const std::size_t count = instanced ? draw.instanceModels->size() : 1;
            for (std::size_t instance = 0; instance < count; ++instance)
            {
                const auto &model = instanced ? (*draw.instanceModels)[instance] : draw.model;
                const glm::vec3 worldSize = glm::vec3(glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                                                      glm::length(glm::vec3(model[2]))) * box->second;
                const float radius = 0.5f * glm::length(worldSize);
                if (radius < selection.minimumRadius)
                    continue;
                const glm::vec3 centre = glm::vec3(model * glm::vec4(box->first + box->second * 0.5f, 1.0f));
                const float distance = std::max(glm::length(centre - selection.camera) - radius, 0.0f);
                if (selection.range > 0.0f && distance > selection.range)
                    continue;
                Hash key;
                key.Mix(Pack(mesh.VertexBuffer()));
                key.Mix(Pack(mesh.IndexBuffer()));
                key.Mix(mesh.BaseVertex());
                key.Mix(mesh.BaseIndex() + firstIndex);
                key.Mix(indexCount);
                key.MixBytes(&model, sizeof(model));
                objects.push_back({key.value, revision.value, drawIndex, static_cast<std::uint32_t>(instance), model,
                                   box->first, box->second, distance});
            }
        }
        std::ranges::stable_sort(objects, {}, &SurfaceCacheObject::distance);
    }
}
