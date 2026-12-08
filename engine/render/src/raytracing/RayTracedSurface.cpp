#include "RayTracedSurface.h"

#include "PlutoGE/render/RayTracingConfig.h"

#include <algorithm>
#include <cstddef>

namespace PlutoGE::render
{
    static_assert(PLUTO_RT_VERTEX_STRIDE == sizeof(BasicVertex), "RayTracingConfig.h's vertex stride is stale");
    static_assert(PLUTO_RT_VERTEX_UV_OFFSET == offsetof(BasicVertex, uv), "RayTracingConfig.h's uv offset is stale");
    static_assert(PLUTO_RT_VERTEX_UV2_OFFSET == offsetof(BasicVertex, uv2), "RayTracingConfig.h's uv2 offset is stale");
    static_assert(PLUTO_RT_NO_TEXTURE == rhi::InvalidBindlessIndex);

    namespace
    {
        constexpr glm::vec3 Luminance{0.2126f, 0.7152f, 0.0722f};

        std::uint64_t Pack(rhi::TextureHandle texture)
        {
            return (std::uint64_t{texture.generation} << 32) | texture.index;
        }

        // The share of the base colour that is metal: the mean over a metallic texture where one is read, else the
        // factor. Negative when a metallic texture's mean is not known yet.
        float Metalness(const BasicDraw &draw)
        {
            if (draw.meanMetalness >= 0.0f)
                return std::clamp(draw.meanMetalness, 0.0f, 1.0f);
            return draw.metallicTexture ? -1.0f : std::clamp(draw.metallic, 0.0f, 1.0f);
        }

        // The material's means over its textures where known, else its factors.
        RayTracedInstance MeanSurface(const BasicDraw &draw)
        {
            const glm::vec3 diffuse = draw.meanDiffuse.x >= 0.0f
                ? draw.meanDiffuse : glm::vec3(draw.baseColor) * (1.0f - std::clamp(draw.metallic, 0.0f, 1.0f));
            const glm::vec3 emission = draw.meanEmission.x >= 0.0f ? draw.meanEmission : draw.emission;
            const glm::vec3 clamped = glm::clamp(diffuse, glm::vec3(0.0f), glm::vec3(1.0f));
            const float factor = std::clamp(draw.diffuseTransmission, 0.0f, 1.0f);
            // A leaf stops a ray where it covers a triangle (the mean alpha, for cards) and passes on what it does not
            // absorb by transmission. Stops are bounded below so that a canopy always shades what lies under it.
            const glm::vec3 tint = glm::mix(glm::vec3(1.0f), glm::clamp(clamped * 2.5f, glm::vec3(0.0f), glm::vec3(1.0f)),
                                            std::clamp(draw.diffuseTransmissionAlbedoTint, 0.0f, 1.0f));
            const glm::vec3 transmittance = factor * glm::clamp(draw.diffuseTransmissionColor, glm::vec3(0.0f), glm::vec3(1.0f)) * tint;
            const float coverage = draw.alphaMode == 1 && draw.meanCoverage >= 0.0f ? std::clamp(draw.meanCoverage, 0.05f, 1.0f) :
                                   draw.alphaMode == 1 ? 0.5f : 1.0f;
            const float stopChance = factor > 0.0f
                ? std::clamp(coverage * (1.0f - glm::dot(transmittance, Luminance)), 0.05f, 0.95f)
                : 1.0f;
            RayTracedInstance record;
            record.albedo = glm::vec4(clamped * (1.0f - factor), 1.0f);
            record.emission = glm::vec4(glm::max(emission, glm::vec3(0.0f)), 0.0f);
            record.foliage = glm::vec4(transmittance, stopChance);
            return record;
        }
    }

    RayTracedSurfaceTextures RayTracedTexturesOf(const BasicDraw &draw) noexcept
    {
        RayTracedSurfaceTextures textures;
        if (draw.baseColorTexture && Metalness(draw) >= 0.0f)
            textures.baseColor = draw.baseColorTexture;
        if (draw.emissionTexture && !draw.emissionChannelMask)
            textures.emission = draw.emissionTexture;
        return textures;
    }

    RayTracedInstance MakeRayTracedInstance(const BasicDraw &draw, const RayTracedGeometryAddresses &geometry,
                                            const RayTracedTextureIndices &textures) noexcept
    {
        auto record = MeanSurface(draw);
        const auto wanted = RayTracedTexturesOf(draw);
        const bool baseColor = wanted.baseColor && textures.baseColor != rhi::InvalidBindlessIndex;
        const bool emission = wanted.emission && textures.emission != rhi::InvalidBindlessIndex;
        if (!geometry.Valid() || (!baseColor && !emission))
            return record;
        record.geometry = {static_cast<std::uint32_t>(geometry.vertices), static_cast<std::uint32_t>(geometry.vertices >> 32),
                           static_cast<std::uint32_t>(geometry.indices), static_cast<std::uint32_t>(geometry.indices >> 32)};
        record.surface = {geometry.firstIndex, baseColor ? textures.baseColor : rhi::InvalidBindlessIndex,
                          emission ? textures.emission : rhi::InvalidBindlessIndex,
                          emission && draw.emissionTexCoord == 1 ? PLUTO_RT_SURFACE_EMISSION_UV2 : 0u};
        // The sampled texel stands in for the albedo texture's mean: the same factors as the means scale it by.
        if (baseColor)
            record.albedoFactor = glm::vec4(glm::vec3(draw.baseColor) * (1.0f - Metalness(draw)) *
                                            (1.0f - std::clamp(draw.diffuseTransmission, 0.0f, 1.0f)), 1.0f);
        if (emission)
            record.emissionFactor = glm::vec4(glm::max(draw.emission, glm::vec3(0.0f)), 1.0f);
        record.uvScale = glm::vec4(draw.uvScale, 0.0f, 0.0f);
        return record;
    }

    bool RayTracedTextureTable::Initialize(rhi::IRenderDevice &device)
    {
        Shutdown();
        if (device.BindlessTextureCapacity() == 0)
            return false;
        // Hits choose their mip level from the ray's footprint (DDGIRayQueryTrace.slang), so no anisotropy.
        rhi::SamplerDescriptor descriptor;
        descriptor.linearFiltering = true;
        descriptor.repeat = true;
        descriptor.mipFiltering = true;
        descriptor.debugName = "Ray-traced hit textures";
        m_sampler = rhi::Sampler(device, device.CreateSampler(descriptor));
        if (!m_sampler)
            return false;
        m_device = &device;
        return true;
    }

    void RayTracedTextureTable::Shutdown()
    {
        if (m_device)
            for (const auto &[texture, entry] : m_entries)
                m_device->ReleaseBindlessTexture(entry.index);
        m_entries.clear();
        m_sampler.Reset();
        m_device = nullptr;
    }

    std::uint32_t RayTracedTextureTable::Acquire(rhi::TextureHandle texture)
    {
        if (!m_device || !texture)
            return rhi::InvalidBindlessIndex;
        if (const auto found = m_entries.find(Pack(texture)); found != m_entries.end())
        {
            found->second.lastBuild = m_build;
            return found->second.index;
        }
        // A refusal is not remembered: the next build asks again.
        const auto index = m_device->RegisterBindlessTexture(texture, m_sampler.Get());
        if (index != rhi::InvalidBindlessIndex)
            m_entries.emplace(Pack(texture), Entry{index, m_build});
        return index;
    }

    void RayTracedTextureTable::EndBuild()
    {
        if (!m_device)
            return;
        std::erase_if(m_entries, [&](const auto &entry)
        {
            if (entry.second.lastBuild == m_build)
                return false;
            m_device->ReleaseBindlessTexture(entry.second.index);
            return true;
        });
    }
}
