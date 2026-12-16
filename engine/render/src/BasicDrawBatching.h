#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_map>

namespace PlutoGE::render
{
    struct UncachedDrawRevision
    {
        std::uint64_t operator()() const { return 0; }
    };
    // Equal shading: everything a draw's pipelines, material bindings and pass eligibility derive from. The normalized
    // LOD is left out: only the geometry diagnostics output shows it (SameBasicDrawSurface compares it too).
    inline bool SameBasicDrawShading(const BasicDraw &a, const BasicDraw &b)
    {
        return a.probeDebug == b.probeDebug
            && a.baseColor == b.baseColor
            && a.uvScale == b.uvScale
            && a.baseColorTexture == b.baseColorTexture
            && a.normalTexture == b.normalTexture
            && a.normalEncoding == b.normalEncoding
            && a.metallicTexture == b.metallicTexture
            && a.roughnessTexture == b.roughnessTexture
            && a.surfaceTextures == b.surfaceTextures && a.surfaceTextureChannels == b.surfaceTextureChannels
            && a.occlusionStrength == b.occlusionStrength
            && a.clearCoat == b.clearCoat && a.clearCoatRoughness == b.clearCoatRoughness
            && a.anisotropy == b.anisotropy && a.anisotropyRotation == b.anisotropyRotation
            && a.sheenColor == b.sheenColor && a.sheenRoughness == b.sheenRoughness
            && a.graphTextures==b.graphTextures && a.graphSamplers==b.graphSamplers
            && a.graphPassOrder == b.graphPassOrder
            && a.metallic == b.metallic
            && a.roughness == b.roughness
            && a.emission == b.emission
            && a.emissionTexture == b.emissionTexture
            && a.emissionTexCoord == b.emissionTexCoord
            && a.emissionChannelMask == b.emissionChannelMask && a.emissionChannels == b.emissionChannels
            && a.subsurface == b.subsurface
            && a.subsurfaceColor == b.subsurfaceColor
            && a.subsurfaceRadius == b.subsurfaceRadius
            && a.diffuseTransmission == b.diffuseTransmission
            && a.diffuseTransmissionColor == b.diffuseTransmissionColor
            && a.diffuseTransmissionAlbedoTint == b.diffuseTransmissionAlbedoTint
            && a.lightChannels == b.lightChannels
            && a.receivesDecals == b.receivesDecals
            && a.surfaceType == b.surfaceType
            && a.transmission == b.transmission
            && a.ior == b.ior
            && a.thickness == b.thickness
            && a.attenuationColor == b.attenuationColor
            && a.attenuationDistance == b.attenuationDistance
            && (a.shaderGraphProgram == b.shaderGraphProgram ||
                (a.shaderGraphProgram && b.shaderGraphProgram && a.shaderGraphProgram->hash == b.shaderGraphProgram->hash &&
                 std::memcmp(&a.shaderGraphProgram->data, &b.shaderGraphProgram->data, sizeof(ShaderGraphProgramData)) == 0))
            && a.outlineWidth == b.outlineWidth
            && a.outlineColor == b.outlineColor
            && a.outlinePass == b.outlinePass
            && a.twoSided == b.twoSided
            && a.alphaCutoff == b.alphaCutoff
            && a.alphaMode == b.alphaMode
            && a.metallicChannel == b.metallicChannel
            && a.roughnessChannel == b.roughnessChannel
            && a.flipNormalY == b.flipNormalY
            && a.castsShadow == b.castsShadow
            && a.staticGeometry == b.staticGeometry
            && a.contributesToGi == b.contributesToGi
            && (a.terrainLayers == b.terrainLayers ||
                (a.terrainLayers && b.terrainLayers && *a.terrainLayers == *b.terrainLayers))
            && a.foliageWind == b.foliageWind
            && a.foliageCrown == b.foliageCrown
            && a.foliageCrownVerticalScale == b.foliageCrownVerticalScale;
    }

    // Batch only after per-object visibility/LOD selection. Shadow and GI source
    // lists retain their original bounds and identities for cache validation.
    inline bool SameBasicDrawSurface(const BasicDraw &a, const BasicDraw &b)
    {
        return a.normalizedLod == b.normalizedLod && SameBasicDrawShading(a, b);
    }

    inline bool SameBasicDrawMaterial(const BasicDraw &a, const BasicDraw &b)
    {
        return a.mesh == b.mesh && a.firstIndex == b.firstIndex && a.indexCount == b.indexCount &&
               SameBasicDrawSurface(a, b);
    }

    // Whether two instanced draws bind the same state in every pass, so one multi-draw may draw both (GpuInstanceCulling
    // batches): equal shading, from which pipelines, materials and every pass's eligibility derive; the same vertex
    // and index buffers (one mesh, or meshes in one geometry arena page); and the same impostor cards. Their instance
    // arrays, LOD chains and draw distances may differ: each keeps its own bins. Their normalized LODs (the frontend's
    // whole-cluster choice, not the per-instance LODs the bins draw) must match only when `diagnosticOutput` shows them.
    inline bool SameInstancedDrawBindings(const BasicDraw &a, const BasicDraw &b, bool diagnosticOutput)
    {
        if (!a.mesh || !b.mesh || a.detailGrass || b.detailGrass || a.impostor != b.impostor)
            return false;
        // Cards draw from the shared card index buffer and read no vertex input.
        if (!a.impostor && (a.mesh->VertexBuffer() != b.mesh->VertexBuffer() || a.mesh->IndexBuffer() != b.mesh->IndexBuffer()))
            return false;
        return (!diagnosticOutput || a.normalizedLod == b.normalizedLod) && SameBasicDrawShading(a, b);
    }

    // Packing at mesh upload arranges same-material ranges next to one another.
    // Merge only consecutive visible ranges with identical transforms/history.
    // Gaps left by culling, different LODs and moving objects stay separate.
    template<class AllocateRevision = UncachedDrawRevision>
    inline void MergeAdjacentOpaqueDraws(std::vector<BasicDraw> &draws, AllocateRevision allocateRevision = {})
    {
        std::size_t output = 0;
        for (std::size_t input = 0; input < draws.size(); ++input)
        {
            auto &draw = draws[input];
            if (output != 0)
            {
                auto &previous = draws[output - 1];
                if (draw.mesh && previous.mesh == draw.mesh && draw.surfaceType == 0 && draw.alphaMode != 2 &&
                    !draw.instanceModels && !previous.instanceModels && draw.previousModel && previous.previousModel &&
                    draw.indexCount != 0 && previous.indexCount != 0 &&
                    std::uint64_t(previous.firstIndex) + previous.indexCount == draw.firstIndex &&
                    std::uint64_t(previous.indexCount) + draw.indexCount <= std::numeric_limits<std::uint32_t>::max() &&
                    previous.model == draw.model && previous.previousModel == draw.previousModel &&
                    previous.lightmap == draw.lightmap && SameBasicDrawSurface(previous, draw))
                {
                    previous.indexCount += draw.indexCount;
                    // Aggregates no longer describe an immutable source packet.
                    previous.preparationRevision = previous.preparationRevision && draw.preparationRevision
                        ? allocateRevision() : 0;
                    if (previous.shadowBoundsRadius >= 0 && draw.shadowBoundsRadius >= 0)
                        previous.shadowBoundsRadius = std::max(previous.shadowBoundsRadius,
                            glm::length(draw.shadowBoundsCenter - previous.shadowBoundsCenter) + draw.shadowBoundsRadius);
                    else
                        previous.shadowBoundsRadius = -1;
                    previous.maxInstanceRadius = previous.maxInstanceRadius >= 0 && draw.maxInstanceRadius >= 0
                        ? std::max(previous.maxInstanceRadius, draw.maxInstanceRadius) : -1.0f;
                    // Both ranges share the model, so their local spheres share a space.
                    if (previous.localBoundingSphere.w >= 0 && draw.localBoundingSphere.w >= 0)
                        previous.localBoundingSphere.w = std::max(previous.localBoundingSphere.w,
                            glm::length(glm::vec3(draw.localBoundingSphere - previous.localBoundingSphere)) +
                                draw.localBoundingSphere.w);
                    else
                        previous.localBoundingSphere.w = -1.0f;
                    // The aggregate sphere is conservative; the first object's
                    // tight AABB is no longer a valid bound for the merged draw.
                    previous.occlusionBoundsExtents = glm::vec3(-1);
                    continue;
                }
            }
            if (input != output)
                draws[output] = std::move(draw);
            ++output;
        }
        draws.resize(output);
    }

    template<class T> inline void HashBatchValue(std::size_t &hash, const T &value)
    {
        // Avoid running the library's byte-string hash for every scalar of
        // every draw. Normalize signed zero to match material equality.
        std::size_t bits;
        if constexpr (std::is_pointer_v<T>) bits = reinterpret_cast<std::size_t>(value);
        else if constexpr (std::is_same_v<T, float>) bits = value == 0.0f ? 0u : std::bit_cast<std::uint32_t>(value);
        else bits = static_cast<std::size_t>(value);
        hash ^= bits + 0x9e3779b9u + (hash << 6) + (hash >> 2);
    }
    template<glm::length_t N, class T, glm::qualifier Q>
    inline void HashBatchValue(std::size_t &hash, const glm::vec<N, T, Q> &value)
    {
        for (glm::length_t i = 0; i < N; ++i) HashBatchValue(hash, value[i]);
    }
    template<class T> inline void HashBatchValue(std::size_t &hash, rhi::Handle<T> value)
    {
        HashBatchValue(hash, value.index);
        HashBatchValue(hash, value.generation);
    }

    inline std::size_t BasicMaterialBatchHash(const BasicDraw &draw)
    {
        std::size_t hash = 0;
        HashBatchValue(hash, draw.baseColor);
        HashBatchValue(hash, draw.uvScale);
        HashBatchValue(hash, draw.baseColorTexture);
        HashBatchValue(hash, draw.normalTexture);
        HashBatchValue(hash, draw.normalEncoding);
        HashBatchValue(hash, draw.metallicTexture);
        HashBatchValue(hash, draw.roughnessTexture);
        for (std::size_t index = 0; index < BasicSurfaceTextureCount; ++index)
        {
            HashBatchValue(hash, draw.surfaceTextures[index]);
            HashBatchValue(hash, draw.surfaceTextureChannels[index]);
        }
        HashBatchValue(hash, draw.occlusionStrength);
        HashBatchValue(hash, draw.clearCoat);
        HashBatchValue(hash, draw.clearCoatRoughness);
        HashBatchValue(hash, draw.anisotropy);
        HashBatchValue(hash, draw.anisotropyRotation);
        HashBatchValue(hash, draw.sheenColor);
        HashBatchValue(hash, draw.sheenRoughness);
        HashBatchValue(hash, draw.metallic);
        HashBatchValue(hash, draw.roughness);
        HashBatchValue(hash, draw.emission);
        HashBatchValue(hash, draw.emissionTexture);
        HashBatchValue(hash, draw.emissionTexCoord);
        HashBatchValue(hash, draw.emissionChannelMask);
        for (const auto &channel : draw.emissionChannels) HashBatchValue(hash, channel);
        HashBatchValue(hash, draw.subsurface);
        HashBatchValue(hash, draw.subsurfaceColor);
        HashBatchValue(hash, draw.subsurfaceRadius);
        HashBatchValue(hash, draw.diffuseTransmission);
        HashBatchValue(hash, draw.diffuseTransmissionColor);
        HashBatchValue(hash, draw.diffuseTransmissionAlbedoTint);
        HashBatchValue(hash, draw.lightChannels);
        HashBatchValue(hash, draw.receivesDecals);
        HashBatchValue(hash, draw.surfaceType);
        HashBatchValue(hash, draw.transmission);
        HashBatchValue(hash, draw.ior);
        HashBatchValue(hash, draw.thickness);
        HashBatchValue(hash, draw.attenuationColor);
        HashBatchValue(hash, draw.attenuationDistance);
        HashBatchValue(hash, draw.shaderGraphProgram ? draw.shaderGraphProgram->hash : 0ull);
        if (draw.foliageWind.enabled) // by field: the struct has padding after its flag
        {
            HashBatchValue(hash, draw.foliageWind.stiffness);
            HashBatchValue(hash, draw.foliageWind.flutter);
            HashBatchValue(hash, draw.foliageWind.bendHeight);
            HashBatchValue(hash, draw.foliageWind.pivotHeight);
        }
        HashBatchValue(hash, draw.foliageCrown);
        HashBatchValue(hash, draw.foliageCrownVerticalScale);
        HashBatchValue(hash, draw.outlineWidth);
        HashBatchValue(hash, draw.outlineColor);
        HashBatchValue(hash, draw.twoSided);
        HashBatchValue(hash, draw.alphaCutoff);
        HashBatchValue(hash, draw.alphaMode);
        HashBatchValue(hash, draw.metallicChannel);
        HashBatchValue(hash, draw.roughnessChannel);
        HashBatchValue(hash, draw.flipNormalY);
        for (const auto texture : draw.graphTextures)
            HashBatchValue(hash, texture);
        for (const auto sampler : draw.graphSamplers)
            HashBatchValue(hash, sampler);
        HashBatchValue(hash, draw.graphPassOrder);
        if (const auto *terrain = draw.terrainLayers.get())
        {
            for (const auto texture : terrain->weights)
                HashBatchValue(hash, texture);
            HashBatchValue(hash, terrain->albedo);
            HashBatchValue(hash, terrain->normal);
            HashBatchValue(hash, terrain->layerCount);
            HashBatchValue(hash, terrain->heightBlend);
            HashBatchValue(hash, terrain->detailDistance);
            HashBatchValue(hash, terrain->detailFade);
            for (std::uint32_t layer = 0; layer < terrain->layerCount; ++layer)
            {
                HashBatchValue(hash, terrain->tiling[layer]);
                HashBatchValue(hash, terrain->tint[layer]);
            }
            for (const auto &roughness : terrain->farRoughness)
                HashBatchValue(hash, roughness);
            HashBatchValue(hash, terrain->groundCoverCount);
            for (std::uint32_t vector = 0; vector < terrain->groundCoverCount * BasicTerrainLayers::kTerrainGroundCoverVectors; ++vector)
                HashBatchValue(hash, terrain->groundCover[vector]);
        }
        return hash;
    }

    // Buckets instanced draws for SameInstancedDrawBindings, which decides: draws binding the same state hash equally.
    // A few discriminating fields keep it cheap enough to run for every binned draw each frame.
    inline std::size_t InstancedDrawBindingHash(const BasicDraw &draw, bool diagnosticOutput)
    {
        std::size_t hash = 0;
        HashBatchValue(hash, draw.baseColorTexture);
        HashBatchValue(hash, draw.normalTexture);
        HashBatchValue(hash, draw.alphaMode);
        HashBatchValue(hash, draw.foliageWind.enabled ? draw.foliageWind.stiffness : 0.0f);
        HashBatchValue(hash, draw.shaderGraphProgram ? draw.shaderGraphProgram->hash : 0ull);
        HashBatchValue(hash, draw.impostor.get());
        if (!draw.impostor && draw.mesh)
        {
            HashBatchValue(hash, draw.mesh->VertexBuffer());
            HashBatchValue(hash, draw.mesh->IndexBuffer());
        }
        if (diagnosticOutput) HashBatchValue(hash, draw.normalizedLod);
        return hash;
    }

    template<class AllocateRevision = UncachedDrawRevision>
    inline void BatchOpaqueDraws(std::vector<BasicDraw> &draws, AllocateRevision allocateRevision = {})
    {
        struct Group
        {
            std::size_t index, next;
            std::shared_ptr<std::vector<glm::mat4>> models, previous;
        };
        // Most architectural submeshes never instance. Avoid allocating a map
        // node and a candidate vector for each of those singleton groups.
        constexpr auto end = std::numeric_limits<std::size_t>::max();
        std::vector<std::size_t> heads(std::bit_ceil(std::max(std::size_t{1}, draws.size() * 2)), end);
        std::vector<Group> groups;
        groups.reserve(draws.size());
        std::size_t output = 0;
        for (std::size_t input = 0; input < draws.size(); ++input)
        {
            auto &draw = draws[input];
            // Existing instances, skinned sources and order-dependent surfaces
            // keep their original packets. Explicit history is required: draw
            // index history would be invalid after compaction.
            // Lightmapped draws each sample their own texels (BasicDraw::lightmap).
            if (draw.mesh && draw.surfaceType == 0 && draw.alphaMode != 2 && !draw.lightmap.IsValid() &&
                draw.contributesToGi && !draw.instanceModels && draw.previousModel)
            {
                std::size_t hash = 0;
                HashBatchValue(hash, draw.mesh);
                HashBatchValue(hash, draw.firstIndex);
                HashBatchValue(hash, draw.indexCount);
                HashBatchValue(hash, draw.normalizedLod);
                HashBatchValue(hash,
                               draw.preparationRevision ? draw.preparedMaterialHash : BasicMaterialBatchHash(draw));
                HashBatchValue(hash, draw.outlinePass);
                HashBatchValue(hash, draw.castsShadow);
                HashBatchValue(hash, draw.staticGeometry);
                HashBatchValue(hash, draw.contributesToGi);
                auto &head = heads[hash & (heads.size() - 1)];
                Group *found = nullptr;
                for (auto candidate = head; candidate != end; candidate = groups[candidate].next)
                    if (SameBasicDrawMaterial(draws[groups[candidate].index], draw))
                    {
                        found = &groups[candidate];
                        break;
                    }
                if (found)
                {
                    auto &first = draws[found->index];
                    first.preparationRevision = first.preparationRevision && draw.preparationRevision
                        ? allocateRevision() : 0;
                    if (!found->models)
                    {
                        found->models = std::make_shared<std::vector<glm::mat4>>();
                        found->previous = std::make_shared<std::vector<glm::mat4>>();
                        found->models->reserve(16);
                        found->previous->reserve(16);
                        found->models->push_back(first.model);
                        found->previous->push_back(*first.previousModel);
                        first.instanceModels = found->models;
                        first.previousInstanceModels = found->previous;
                    }
                    found->models->push_back(draw.model);
                    found->previous->push_back(*draw.previousModel);
                    if (first.shadowBoundsRadius >= 0 && draw.shadowBoundsRadius >= 0)
                        first.shadowBoundsRadius = std::max(first.shadowBoundsRadius,
                            glm::length(draw.shadowBoundsCenter - first.shadowBoundsCenter) + draw.shadowBoundsRadius);
                    else
                        first.shadowBoundsRadius = -1;
                    first.maxInstanceRadius = first.maxInstanceRadius >= 0 && draw.maxInstanceRadius >= 0
                        ? std::max(first.maxInstanceRadius, draw.maxInstanceRadius) : -1.0f;
                    // Instances share the mesh, so their local spheres share its space.
                    if (first.localBoundingSphere.w >= 0 && draw.localBoundingSphere.w >= 0)
                        first.localBoundingSphere.w = std::max(first.localBoundingSphere.w,
                            glm::length(glm::vec3(draw.localBoundingSphere - first.localBoundingSphere)) +
                                draw.localBoundingSphere.w);
                    else
                        first.localBoundingSphere.w = -1.0f;
                    continue;
                }
                groups.push_back({output, head, {}, {}});
                head = groups.size() - 1;
            }
            if (input != output) draws[output] = std::move(draw);
            ++output;
        }
        draws.resize(output);
    }
}
