#include "SurfaceCacheGrid.h"

#include "PlutoGE/render/SurfaceCacheConfig.h"

#include <algorithm>
#include <array>
#include <span>
#include <cmath>
#include <limits>

namespace PlutoGE::render
{
    namespace
    {
        // Mirrors SurfaceCacheGridParameters in SurfaceCacheSampling.slang.
        struct alignas(16) SurfaceCacheGridParameters
        {
            glm::vec4 grid{0.0f};     // xyz origin, w chunk size
            glm::uvec4 counts{0u};    // x chunks per axis, y objects, z atlas size, w objects walked per chunk
        };

        std::uint32_t PackCard(const AtlasRect &card)
        {
            return card.Valid() ? (card.x | (card.y << 16)) : 0u;
        }
        std::uint32_t PackCardSize(const AtlasRect &card)
        {
            return card.Valid() ? (card.width | (card.height << 16)) : 0u;
        }
    }

    SurfaceCacheObjectRecord MakeSurfaceCacheObjectRecord(const SurfaceCacheObject &object,
                                                          const CardResidency::Object &cards) noexcept
    {
        SurfaceCacheObjectRecord record;
        const glm::mat4 worldToLocal = glm::inverse(object.model);
        for (int row = 0; row < 3; ++row)
            record.worldToLocal[row] = {worldToLocal[0][row], worldToLocal[1][row], worldToLocal[2][row], worldToLocal[3][row]};
        const float scale = (glm::length(glm::vec3(object.model[0])) + glm::length(glm::vec3(object.model[1])) +
                             glm::length(glm::vec3(object.model[2]))) / 3.0f;
        record.boxMin = glm::vec4(object.boxMin, scale > 1.0e-6f ? 1.0f / scale : 1.0f);
        record.boxSize = glm::vec4(object.boxSize, 0.0f);
        for (int face = 0; face < PLUTO_SURFACE_CACHE_FACES; ++face)
        {
            auto &packed = record.cards[face / 2];
            const auto &card = cards.cards[face];
            if (face % 2 == 0)
            {
                packed.x = PackCard(card);
                packed.y = PackCardSize(card);
            }
            else
            {
                packed.z = PackCard(card);
                packed.w = PackCardSize(card);
            }
        }
        return record;
    }

    void BuildSurfaceCacheGrid(std::span<const SurfaceCacheObject> objects, const CardResidency &residency, glm::vec3 center,
                               float extent, std::uint32_t chunks, float margin, SurfaceCacheGridContents &contents)
    {
        chunks = std::clamp(chunks, 1u, 64u);
        extent = std::max(extent, 1.0e-3f);
        contents.layout = {center - glm::vec3(extent * 0.5f), extent / float(chunks), chunks};
        contents.objects.clear();
        contents.data.clear();
        contents.busiestChunk = 0;
        const std::size_t cellCount = std::size_t(chunks) * chunks * chunks;

        // Each object's chunk range, kept for the two passes of a counting sort.
        struct Range
        {
            glm::ivec3 low, high;
        };
        std::vector<Range> ranges;
        ranges.reserve(objects.size());
        std::vector<std::uint32_t> counts(cellCount, 0u);
        const auto &layout = contents.layout;
        for (const auto &object : objects)
        {
            const auto *cards = residency.Find(object.key);
            if (!cards)
                continue;
            // The world box: the transformed local box's corners.
            glm::vec3 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 local = object.boxMin + object.boxSize * glm::vec3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
                const glm::vec3 world = glm::vec3(object.model * glm::vec4(local, 1.0f));
                low = glm::min(low, world);
                high = glm::max(high, world);
            }
            low -= margin;
            high += margin;
            const glm::ivec3 first = glm::ivec3(glm::floor((low - layout.origin) / layout.chunkSize));
            const glm::ivec3 last = glm::ivec3(glm::floor((high - layout.origin) / layout.chunkSize));
            const glm::ivec3 limit(int(chunks) - 1);
            if (glm::any(glm::lessThan(last, glm::ivec3(0))) || glm::any(glm::greaterThan(first, limit)))
                continue;
            const Range range{glm::clamp(first, glm::ivec3(0), limit), glm::clamp(last, glm::ivec3(0), limit)};
            contents.objects.push_back(MakeSurfaceCacheObjectRecord(object, *cards));
            ranges.push_back(range);
            for (int z = range.low.z; z <= range.high.z; ++z)
                for (int y = range.low.y; y <= range.high.y; ++y)
                    for (int x = range.low.x; x <= range.high.x; ++x)
                        ++counts[(std::size_t(z) * chunks + y) * chunks + x];
        }

        // Offsets, then the lists.
        contents.data.assign(cellCount * 2, 0u);
        std::uint32_t offset = static_cast<std::uint32_t>(cellCount * 2);
        for (std::size_t cell = 0; cell < cellCount; ++cell)
        {
            contents.data[cell * 2] = offset;
            offset += counts[cell];
            contents.busiestChunk = std::max(contents.busiestChunk, counts[cell]);
        }
        contents.data.resize(offset, 0u);
        for (std::uint32_t object = 0; object < ranges.size(); ++object)
        {
            const auto &range = ranges[object];
            for (int z = range.low.z; z <= range.high.z; ++z)
                for (int y = range.low.y; y <= range.high.y; ++y)
                    for (int x = range.low.x; x <= range.high.x; ++x)
                    {
                        const std::size_t cell = (std::size_t(z) * chunks + y) * chunks + x;
                        contents.data[contents.data[cell * 2] + contents.data[cell * 2 + 1]++] = object;
                    }
        }
    }

    void SurfaceCacheGrid::Initialize(rhi::IRenderDevice &device)
    {
        Shutdown();
        m_device = &device;
    }

    void SurfaceCacheGrid::Shutdown()
    {
        m_objects.Reset();
        m_data.Reset();
        m_objectCapacity = m_dataCapacity = 0;
        m_contents = {};
        m_device = nullptr;
    }

    void SurfaceCacheGrid::Upload(rhi::Buffer &buffer, std::size_t &capacity, std::span<const std::byte> bytes, const char *name)
    {
        if (!buffer || capacity < bytes.size())
        {
            capacity = std::max<std::size_t>(bytes.size() * 3 / 2, 256);
            buffer = rhi::Buffer(*m_device, m_device->CreateBuffer({capacity, rhi::BufferUsage::Storage, name}));
        }
        if (!bytes.empty())
            m_device->UpdateBuffer(buffer.Get(), 0, bytes);
    }

    void SurfaceCacheGrid::Update(const SurfaceCacheScene &scene, glm::vec3 center, const Settings &settings)
    {
        if (!m_device)
            return;
        BuildSurfaceCacheGrid(scene.Objects(), scene.Residency(), center, settings.extent, settings.chunksPerAxis,
                              settings.margin, m_contents);
        Upload(m_objects, m_objectCapacity, std::as_bytes(std::span(m_contents.objects)), "Surface cache grid objects");
        Upload(m_data, m_dataCapacity, std::as_bytes(std::span(m_contents.data)), "Surface cache grid");
    }

    void SurfaceCacheBinding::Describe(std::vector<rhi::GraphicsPipelineDescriptor::ResourceBinding> &bindings,
                                       rhi::ShaderStageMask stages)
    {
        const auto bind = [&](std::uint32_t slot, std::uint32_t binding, rhi::ResourceBindingType type)
        { bindings.push_back({slot, 0, binding, type, stages}); };
        bind(PLUTO_SURFACE_CACHE_GRID_PARAMETERS_SLOT, PLUTO_SURFACE_CACHE_GRID_PARAMETERS_BINDING, rhi::ResourceBindingType::UniformBuffer);
        bind(PLUTO_SURFACE_CACHE_RADIANCE_SLOT, PLUTO_SURFACE_CACHE_RADIANCE_BINDING, rhi::ResourceBindingType::SampledTexture);
        bind(PLUTO_SURFACE_CACHE_DEPTH_SLOT, PLUTO_SURFACE_CACHE_DEPTH_BINDING, rhi::ResourceBindingType::SampledTexture);
        bind(PLUTO_SURFACE_CACHE_EMISSION_SLOT, PLUTO_SURFACE_CACHE_EMISSION_BINDING, rhi::ResourceBindingType::SampledTexture);
        bind(PLUTO_SURFACE_CACHE_OBJECTS_SLOT, PLUTO_SURFACE_CACHE_OBJECTS_BINDING, rhi::ResourceBindingType::StorageBuffer);
        bind(PLUTO_SURFACE_CACHE_GRID_SLOT, PLUTO_SURFACE_CACHE_GRID_BINDING, rhi::ResourceBindingType::StorageBuffer);
    }

    rhi::BufferHandle SurfaceCacheBinding::Upload(ScreenSpaceUniforms &uniforms, const SurfaceCacheLookup &lookup)
    {
        SurfaceCacheGridParameters parameters;
        if (lookup.Valid())
        {
            parameters.grid = glm::vec4(lookup.layout.origin, lookup.layout.chunkSize);
            parameters.counts = {lookup.layout.chunksPerAxis, lookup.objectCount, lookup.atlasSize, PLUTO_SURFACE_CACHE_CHUNK_OBJECTS};
        }
        return uniforms.Push(parameters);
    }

    void SurfaceCacheBinding::Bind(rhi::ICommandContext &commands, rhi::BufferHandle parameters, const SurfaceCacheLookup &lookup,
                                   rhi::SamplerHandle pointSampler, rhi::TextureHandle placeholderTexture,
                                   rhi::BufferHandle placeholderBuffer)
    {
        const bool valid = lookup.Valid();
        commands.BindUniformBuffer(PLUTO_SURFACE_CACHE_GRID_PARAMETERS_SLOT, parameters);
        commands.BindTexture(PLUTO_SURFACE_CACHE_RADIANCE_SLOT, valid ? lookup.radiance : placeholderTexture, pointSampler);
        commands.BindTexture(PLUTO_SURFACE_CACHE_DEPTH_SLOT, valid ? lookup.depth : placeholderTexture, pointSampler);
        commands.BindTexture(PLUTO_SURFACE_CACHE_EMISSION_SLOT, valid ? lookup.emission : placeholderTexture, pointSampler);
        commands.BindStorageBuffer(PLUTO_SURFACE_CACHE_OBJECTS_SLOT, valid ? lookup.objects : placeholderBuffer);
        commands.BindStorageBuffer(PLUTO_SURFACE_CACHE_GRID_SLOT, valid ? lookup.grid : placeholderBuffer);
    }

    bool SurfaceCacheEmptyLookup::Initialize(rhi::IRenderDevice &device, const char *name)
    {
        rhi::TextureDescriptor placeholder{1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, name};
        placeholder.mipLevels = 1;
        const std::array<std::uint8_t, 4> black{};
        m_texture = rhi::Texture(device, device.CreateTexture(placeholder, std::as_bytes(std::span(black))));
        const std::array<std::uint32_t, 4> empty{};
        m_buffer = rhi::Buffer(device, device.CreateBuffer({sizeof(empty), rhi::BufferUsage::Storage, name},
                                                           std::as_bytes(std::span(empty))));
        rhi::SamplerDescriptor point;
        point.linearFiltering = false;
        point.repeat = false;
        point.debugName = name;
        m_sampler = rhi::Sampler(device, device.CreateSampler(point));
        // The parameters never change: pushed once, never recycled.
        m_uniforms.Initialize(device, name);
        m_parameters = SurfaceCacheBinding::Upload(m_uniforms, {});
        return Available();
    }

    void SurfaceCacheEmptyLookup::Bind(rhi::ICommandContext &commands) const
    {
        SurfaceCacheBinding::Bind(commands, m_parameters, {}, m_sampler.Get(), m_texture.Get(), m_buffer.Get());
    }

    void SurfaceCacheEmptyLookup::Reset() noexcept
    {
        m_texture.Reset();
        m_buffer.Reset();
        m_sampler.Reset();
        m_uniforms.Reset();
        m_parameters = {};
    }
}
