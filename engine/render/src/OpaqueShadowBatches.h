#pragma once
#include "FoliageWindDraws.h"
#include "PlutoGE/render/BasicRenderer.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <tuple>

namespace PlutoGE::render
{
    // The cull mode a shadow caster draws with: for a closed, one-sided, opaque and undeformed surface
    // (BasicDraw::closedSurface), the faces turned from the light, which never hold its nearest depth; for a
    // mirrored transform those are the front-wound ones. Anything else, or mixed mirroring, draws every face.
    inline rhi::CullMode ShadowCasterCullMode(const BasicDraw &draw, std::span<const glm::mat4> models)
    {
        if (!draw.closedSurface || draw.twoSided || draw.alphaMode != 0 || draw.surfaceType != 0 ||
            DeformsVertices(draw) || models.empty())
            return rhi::CullMode::None;
        int sign = 0;
        for (const auto &model : models)
        {
            const float determinant = glm::determinant(glm::mat3(model));
            const int modelSign = determinant > 0.0f ? 1 : determinant < 0.0f ? -1 : 0;
            if (modelSign == 0 || (sign != 0 && modelSign != sign))
                return rhi::CullMode::None;
            sign = modelSign;
        }
        return sign > 0 ? rhi::CullMode::Back : rhi::CullMode::Front;
    }
    inline rhi::CullMode ShadowCasterCullMode(const BasicDraw &draw)
    {
        return draw.instanceModels && draw.instanceModels->size() > 1
            ? ShadowCasterCullMode(draw, std::span<const glm::mat4>(*draw.instanceModels))
            : ShadowCasterCullMode(draw, std::span<const glm::mat4>(&draw.model, 1));
    }

    // ShadowCasterCullMode assumes a right-handed light projection (orthoRH_ZO * lookAt, whose determinant is
    // negative), as the cascades build. A light matrix without that z flip mirrors the winding: swap the side.
    inline rhi::CullMode OrientShadowCull(rhi::CullMode cull, const glm::mat4 &lightViewProjection)
    {
        if (cull == rhi::CullMode::None || glm::determinant(lightViewProjection) < 0.0f)
            return cull;
        return cull == rhi::CullMode::Back ? rhi::CullMode::Front : rhi::CullMode::Back;
    }

    // Whether a caster's world bounding sphere lies wholly past the light projection's near plane. Culled casters
    // need it: where the near plane clips a caster's faces toward the light, only its far faces cover those texels.
    inline bool ShadowCasterClearOfNearPlane(const glm::mat4 &lightViewProjection, const glm::vec3 &center, float radius)
    {
        if (!(radius > 0.0f))
            return false;
        const glm::vec3 depthRow(lightViewProjection[0][2], lightViewProjection[1][2], lightViewProjection[2][2]);
        const float depth = glm::dot(depthRow, center) + lightViewProjection[3][2];
        return depth - radius * glm::length(depthRow) >= 0.0f;
    }

    // Batch after cascade culling: merging never expands caster visibility.
    // Opaque coverage depends on geometry, not surface material. Masks and
    // vertex deformations (graph offsets, foliage wind) retain the general shadow pipeline.
    class OpaqueShadowBatches
    {
      public:
        static constexpr std::size_t Capacity = 64;
        struct Batch
        {
            const BasicMesh *mesh = nullptr;
            std::uint32_t firstIndex = 0, indexCount = 0, count = 0;
            rhi::CullMode cull = rhi::CullMode::None; // ShadowCasterCullMode of every model
            // Box around the batched draws' world bounding spheres (BasicDraw::shadowBounds*); empty when one lacks them.
            glm::vec3 boundsMin{std::numeric_limits<float>::max()}, boundsMax{-std::numeric_limits<float>::max()};
            bool bounded = true;
            std::array<glm::mat4, Capacity> models{};
        };
        static bool Eligible(const BasicDraw &draw)
        {
            return draw.alphaMode == 0 && draw.surfaceType == 0 && !DeformsVertices(draw);
        }
        void Build(std::span<const BasicDraw> draws, std::span<const std::size_t> visible)
        {
            m_indices.clear(); batches.clear(); fallback.clear();
            for (const auto index : visible)
                (Eligible(draws[index]) ? m_indices : fallback).push_back(index);
            std::sort(m_indices.begin(), m_indices.end(), [&](auto a, auto b) {
                const auto &left = draws[a], &right = draws[b];
                if (left.mesh != right.mesh) return std::less<const BasicMesh *>{}(left.mesh, right.mesh);
                return std::tie(left.firstIndex, left.indexCount, left.closedSurface, left.twoSided) <
                       std::tie(right.firstIndex, right.indexCount, right.closedSurface, right.twoSided);
            });
            for (const auto index : m_indices)
            {
                const auto &draw = draws[index];
                const auto append = [&](const glm::mat4 &model) {
                    const auto cull = ShadowCasterCullMode(draw, std::span<const glm::mat4>(&model, 1));
                    if (batches.empty() || batches.back().mesh != draw.mesh ||
                        batches.back().firstIndex != draw.firstIndex || batches.back().indexCount != draw.indexCount ||
                        batches.back().cull != cull || batches.back().count == Capacity)
                    {
                        batches.emplace_back();
                        auto &batch = batches.back();
                        batch.mesh = draw.mesh; batch.firstIndex = draw.firstIndex; batch.indexCount = draw.indexCount;
                        batch.cull = cull;
                    }
                    auto &batch = batches.back();
                    batch.models[batch.count++] = model;
                    if (draw.shadowBoundsRadius > 0.0f)
                    {
                        batch.boundsMin = glm::min(batch.boundsMin, draw.shadowBoundsCenter - glm::vec3(draw.shadowBoundsRadius));
                        batch.boundsMax = glm::max(batch.boundsMax, draw.shadowBoundsCenter + glm::vec3(draw.shadowBoundsRadius));
                    }
                    else
                        batch.bounded = false;
                };
                // Preserve the existing shadow path's singleton semantics.
                if (draw.instanceModels && draw.instanceModels->size() > 1)
                    for (const auto &model : *draw.instanceModels) append(model);
                else append(draw.model);
            }
        }
        std::vector<Batch> batches;
        std::vector<std::size_t> fallback;
      private:
        std::vector<std::size_t> m_indices;
    };
}
