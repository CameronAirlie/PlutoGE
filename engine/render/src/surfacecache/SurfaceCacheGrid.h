#pragma once

#include "SurfaceCacheScene.h"

#include "PlutoGE/render/rhi/Resource.h"
#include "../screenspace/ScreenSpacePass.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    // One cached object as lookups read it. Mirrors SurfaceCacheObjectRecord in SurfaceCacheSampling.slang.
    struct alignas(16) SurfaceCacheObjectRecord
    {
        // Rows of the world-to-local affine transform.
        std::array<glm::vec4, 3> worldToLocal{};
        // xyz the local box's minimum; w local units per world unit (the inverse of the model's mean scale).
        glm::vec4 boxMin{0.0f};
        glm::vec4 boxSize{1.0f};
        // The six cards, two per element (xy face 2k, zw face 2k + 1), each packed as (x | y << 16, width | height << 16);
        // zero for a face without a card.
        std::array<glm::uvec4, 3> cards{};
    };
    static_assert(sizeof(SurfaceCacheObjectRecord) == 128);

    // A camera-centred chunk grid of the cached objects, for lookups that know only a position (voxel relighting, the
    // debug views; docs/dev/surface-cache-plan.md, "Lookup"). Each chunk lists the objects whose box, widened by
    // `margin`, overlaps it.
    struct SurfaceCacheGridLayout
    {
        glm::vec3 origin{0.0f};
        float chunkSize = 1.0f;
        std::uint32_t chunksPerAxis = 0;
    };

    // The grid's contents: the object records, and per chunk (x fastest) its offset and count into the index list,
    // followed by the index list, in one array (`data`: offsets are into `data`).
    struct SurfaceCacheGridContents
    {
        SurfaceCacheGridLayout layout;
        std::vector<SurfaceCacheObjectRecord> objects;
        std::vector<std::uint32_t> data;
        // The most objects one chunk lists.
        std::uint32_t busiestChunk = 0;
    };

    // The record of `object` with its cards in `cards`.
    [[nodiscard]] SurfaceCacheObjectRecord MakeSurfaceCacheObjectRecord(const SurfaceCacheObject &object,
                                                                        const CardResidency::Object &cards) noexcept;

    // Builds the grid of `scene`'s resident objects around `center`: `chunks` per axis spanning `extent` (world units).
    // Pure CPU work, so it is tested without a device.
    void BuildSurfaceCacheGrid(std::span<const SurfaceCacheObject> objects, const CardResidency &residency, glm::vec3 center,
                               float extent, std::uint32_t chunks, float margin, SurfaceCacheGridContents &contents);

    // The device side: uploads the grid each frame for SurfaceCacheBinding.
    class SurfaceCacheGrid
    {
    public:
        struct Settings
        {
            // World units the grid spans, centred on the camera; objects outside it are not found.
            float extent = 128.0f;
            std::uint32_t chunksPerAxis = 16;
            // How far outside an object's box a lookup may still find it (the coarsest consumer's tolerance).
            float margin = 0.5f;
            bool operator==(const Settings &) const = default;
        };

        void Initialize(rhi::IRenderDevice &device);
        void Shutdown();
        // Rebuilds and uploads the grid of `scene` around `center`. Records buffer updates (outside rendering).
        void Update(const SurfaceCacheScene &scene, glm::vec3 center, const Settings &settings);

        [[nodiscard]] const SurfaceCacheGridContents &Contents() const noexcept { return m_contents; }
        [[nodiscard]] rhi::BufferHandle Objects() const noexcept { return m_objects.Get(); }
        [[nodiscard]] rhi::BufferHandle Data() const noexcept { return m_data.Get(); }
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr && m_objects && m_data; }

    private:
        void Upload(rhi::Buffer &buffer, std::size_t &capacity, std::span<const std::byte> bytes, const char *name);

        rhi::IRenderDevice *m_device = nullptr;
        SurfaceCacheGridContents m_contents;
        rhi::Buffer m_objects, m_data;
        std::size_t m_objectCapacity = 0, m_dataCapacity = 0;
    };

    // How a pass binds the surface cache for SurfaceCacheSampling.slang (bindings PLUTO_SURFACE_CACHE_*_BINDING in
    // SurfaceCacheConfig.h, through the _SLOT command slots), as VoxelSceneBinding binds the voxel scene.
    struct SurfaceCacheLookup
    {
        rhi::TextureHandle radiance, depth, emission;
        rhi::BufferHandle objects, grid;
        SurfaceCacheGridLayout layout;
        std::uint32_t objectCount = 0, atlasSize = 0;
        [[nodiscard]] bool Valid() const noexcept { return radiance && depth && emission && objects && grid && atlasSize > 0; }
    };

    struct SurfaceCacheBinding
    {
        // Adds the cache's bindings to a pipeline for `stages`.
        static void Describe(std::vector<rhi::GraphicsPipelineDescriptor::ResourceBinding> &bindings, rhi::ShaderStageMask stages);
        // Pushes the lookup's parameters (zero objects when `lookup` is invalid, so every lookup reports no coverage).
        [[nodiscard]] static rhi::BufferHandle Upload(ScreenSpaceUniforms &uniforms, const SurfaceCacheLookup &lookup);
        // Binds `lookup`, or `placeholders` (a texture and a storage buffer) in its place when it is invalid.
        static void Bind(rhi::ICommandContext &commands, rhi::BufferHandle parameters, const SurfaceCacheLookup &lookup,
                         rhi::SamplerHandle pointSampler, rhi::TextureHandle placeholderTexture, rhi::BufferHandle placeholderBuffer);
    };

    // An empty lookup (no objects, so every lookup reports no coverage) for passes whose pipelines declare the cache's
    // bindings but that run without a cache: DDGI's reflection trace and hardware ray source.
    class SurfaceCacheEmptyLookup
    {
    public:
        bool Initialize(rhi::IRenderDevice &device, const char *name);
        [[nodiscard]] bool Available() const noexcept { return m_texture && m_buffer && m_sampler && m_parameters; }
        void Bind(rhi::ICommandContext &commands) const;
        void Reset() noexcept;

    private:
        rhi::Texture m_texture;
        rhi::Buffer m_buffer;
        rhi::Sampler m_sampler;
        ScreenSpaceUniforms m_uniforms;
        rhi::BufferHandle m_parameters;
    };
}
