#pragma once

#include "BasicSurfaceParameters.h"
#include "ChangedBufferRecords.h"
#include "PlutoGE/render/OcclusionCulling.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace PlutoGE::render
{
    struct BasicDraw;

    // Matches BindlessMaterials.slang's BindlessMaterial: every member is 16 bytes, so storage and uniform layouts
    // agree.
    struct alignas(16) BindlessMaterialRecord
    {
        glm::vec4 baseColor{1.0f};
        glm::vec4 uvScaleMetallicRoughness{1.0f, 1.0f, 0.0f, 1.0f};
        glm::vec4 emissionAlphaCutoff{0.0f, 0.0f, 0.0f, 0.5f};
        glm::uvec4 flags{0u}; // alpha mode, BindlessMaterialFlag bits, metallic channel, roughness channel
        glm::vec4 subsurfaceColorStrength{0.0f};
        glm::vec4 subsurfaceRadiusPadding{0.0f};
        glm::vec4 glassParameters{0.0f};
        glm::vec4 attenuationColorDistance{0.0f};
        glm::uvec4 emissionParameters{0u};
        std::array<glm::vec4, 3> emissionChannels{};
        glm::uvec4 textures{0u}; // bindless indices: base colour, normal, metallic, roughness
        // Bindless indices: emission, then each BasicSurfaceTexture in order.
        std::array<glm::uvec4, 2> extraTextures{};
        BasicSurfaceParameters surface;
    };
    static_assert(sizeof(BindlessMaterialRecord) == 15 * 16 + sizeof(BasicSurfaceParameters));

    // Every texture a bindless record references: the four in `textures`, then those in `extraTextures`.
    inline constexpr std::size_t BindlessMaterialTextureCount = 5 + BasicSurfaceTextureCount;
    static_assert(BindlessMaterialTextureCount <= 4 + 8, "extraTextures holds the emission and seven surface textures");

    // Matches BindlessMaterials.slang's BindlessInstance.
    struct alignas(16) BindlessInstanceRecord
    {
        glm::mat4 model{1.0f};
        glm::mat4 previousModel{1.0f};
        glm::vec4 debugParameters{0.0f};
        glm::uvec4 material{0u};
        glm::vec4 lightmapScaleOffset{0.0f}; // BasicDraw::lightmap
    };
    static_assert(sizeof(BindlessInstanceRecord) == 176);

    // Textures standing in for a material's absent maps, and the sampler every material texture uses.
    struct BindlessMaterialFallbacks
    {
        rhi::TextureHandle baseColor, normal, data;
        rhi::SamplerHandle sampler;
    };

    // Standard materials as records in a storage buffer, their textures registered in the device's bindless table.
    // Records live while draws use them: one unused for `RetainFrames` frames is evicted and its textures' table
    // slots released. Record contents are validated, never identified by hash alone.
    class BindlessMaterialTable
    {
    public:
        using Fallbacks = BindlessMaterialFallbacks;
        static constexpr std::uint64_t RetainFrames = 8;

        void Reset(rhi::IRenderDevice &device, const Fallbacks &fallbacks);
        // The draw's record index, or rhi::InvalidBindlessIndex when a texture cannot enter the bindless table.
        [[nodiscard]] std::uint32_t Acquire(rhi::IRenderDevice &device, const BasicDraw &draw);
        // Uploads changed records and evicts records unused since `RetainFrames` frames ago.
        void EndFrame(rhi::IRenderDevice &device);
        void Release(rhi::IRenderDevice &device);
        [[nodiscard]] rhi::BufferHandle Buffer() const noexcept { return m_records.Get(); }
        [[nodiscard]] std::size_t Size() const noexcept { return m_entries.size() - m_free.size(); }

    private:
        struct TextureEntry
        {
            std::uint32_t index = rhi::InvalidBindlessIndex;
            std::uint32_t references = 0;
        };
        struct Entry
        {
            BindlessMaterialRecord record; // texture members hold bindless indices
            std::array<rhi::TextureHandle, BindlessMaterialTextureCount> textures{};
            std::size_t key = 0;
            std::uint64_t lastUsed = 0;
            bool live = false;
        };
        [[nodiscard]] std::uint32_t AcquireTexture(rhi::IRenderDevice &device, rhi::TextureHandle texture);
        void ReleaseTexture(rhi::IRenderDevice &device, rhi::TextureHandle texture);
        void Evict(rhi::IRenderDevice &device, std::uint32_t slot);

        Fallbacks m_fallbacks;
        std::vector<Entry> m_entries;
        std::vector<std::uint32_t> m_free;
        std::unordered_multimap<std::size_t, std::uint32_t> m_byKey;
        std::unordered_map<std::uint64_t, TextureEntry> m_textures; // by packed handle
        std::vector<BindlessMaterialRecord> m_upload;
        // The last record acquired, by its values without texture indices and its textures.
        std::uint32_t m_lastSlot = rhi::InvalidBindlessIndex;
        BindlessMaterialRecord m_lastValues;
        std::array<rhi::TextureHandle, BindlessMaterialTextureCount> m_lastTextures{};
        GpuRecordTable m_records{"Bindless materials"};
        std::uint64_t m_frame = 0;
    };

    // GPU-driven opaque geometry (docs/dev/renderer-modernisation.md, Phase 3). Standard opaque draws become instance and
    // material records in storage buffers and draw as one multi-draw-indirect call per pipeline and geometry
    // buffer pair, sampling material textures from the bindless table. A compute pass copies GPU occlusion results
    // into the commands. Every other draw keeps the bound-material path.
    class GpuDrivenOpaque
    {
    public:
        // Storage-buffer slots the bindless lit pipelines declare (BindlessMaterials.slang).
        static constexpr std::uint32_t InstancesSlot = 5;
        static constexpr std::uint32_t MaterialsSlot = 6;

        // One eligible draw, with the per-object values the bound path would upload for it.
        struct Source
        {
            const BasicDraw *draw = nullptr;
            std::size_t drawIndex = 0;  // in the frame's draw list (and GPU occlusion's commands)
            glm::mat4 model{1.0f}, previousModel{1.0f};
            glm::vec4 debugParameters{0.0f};
            rhi::PipelineHandle pipeline;
            glm::vec4 lightmapScaleOffset{0.0f};
        };
        struct Stats
        {
            std::size_t draws = 0, batches = 0, materials = 0;
            std::uint64_t triangles = 0;
            // Multi-draw calls whose draw count came from compaction this frame (included in `batches`).
            std::size_t countBatches = 0;
            // Indirect commands (one per draw, or per draw cluster of draws split into them), draws split into
            // clusters, and whether this frame's depth hierarchy tested the clusters.
            std::size_t commands = 0, clusteredDraws = 0;
            bool clusterTested = false;
        };
        // Commands that survived occlusion culling and compaction, read back from an earlier frame.
        struct VisibleStats
        {
            std::uint64_t frame = 0;
            std::size_t commands = 0, visible = 0;
            bool valid = false;
        };

        // Requires bindless textures, multi-draw indirect and the visibility shader; otherwise unavailable.
        void Initialize(rhi::IRenderDevice &device, const rhi::ComputePipelineDescriptor::ShaderCode &visibility,
                        const BindlessMaterialTable::Fallbacks &fallbacks);
        void Shutdown(rhi::IRenderDevice &device);
        // Re-registers materials, e.g. after the material sampler changed.
        void ResetMaterials(rhi::IRenderDevice &device, const BindlessMaterialFallbacks &fallbacks)
        {
            m_materials.Reset(device, fallbacks);
        }
        [[nodiscard]] bool Available() const noexcept { return static_cast<bool>(m_visibilityPipeline); }
        // Material eligibility: standard (no graph or terrain), opaque, one object. The draw also needs bindless
        // textures, which Prepare decides.
        [[nodiscard]] static bool Eligible(const BasicDraw &draw) noexcept;

        // Builds this frame's tables and buckets from `sources` (drawIndex ascending); draws whose textures cannot
        // be bindless stay with the bound path.
        // With `clusterCulling`, draws of meshes with several draw clusters (BasicMesh::GetDrawClusters) become one
        // command per cluster, for RecordVisibility to test.
        void Prepare(rhi::IRenderDevice &device, std::span<const Source> sources, std::size_t drawCount,
                     bool clusterCulling = false);
        [[nodiscard]] bool Handles(std::size_t drawIndex) const noexcept
        {
            return drawIndex < m_handled.size() && m_handled[drawIndex];
        }
        // Outside rendering, after GPU occlusion testing: sets each command's instance count from
        // `occlusionCommands` (OcclusionCulling's per-draw commands), or to one without them. With `hierarchy` (this
        // frame's depth, the one occlusion tested), cluster commands whose boxes are outside its view or behind its
        // depth get none.
        void RecordVisibility(rhi::IRenderDevice &device, rhi::ICommandContext &commands,
                              rhi::BufferHandle occlusionCommands, const OcclusionDepthHierarchy *hierarchy = nullptr);
        // Inside the geometry pass, with its frame and pass resources bound. Returns the multi-draw calls recorded.
        std::size_t Draw(rhi::ICommandContext &commands);
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }
        [[nodiscard]] VisibleStats LatestVisibleStats() const noexcept { return m_visible ? *m_visible : VisibleStats{}; }
        // Count-buffer draws need Vulkan 1.2 drawIndirectCount. Without compaction, culled commands stay in the
        // multi-draws with no instances; with it, they are left out. The image is identical.
        [[nodiscard]] bool CompactionAvailable() const noexcept { return m_indirectCount; }
        void SetCompactionEnabled(bool enabled) noexcept { m_compactionEnabled = enabled; }

    private:
        // Matches GpuDrivenVisibility.slang's VisibilityParameters.
        struct VisibilityParameters
        {
            glm::uvec4 counts{0u}; // commands, occlusion results present, compaction on, cluster tests on
            glm::mat4 hierarchyViewProjection{1.0f};
            glm::uvec4 hierarchySource{0u}; // depth width, height, level count, flags
            std::array<glm::uvec4, 16> hierarchyLevels{};
        };
        struct Bucket
        {
            rhi::PipelineHandle pipeline;
            rhi::BufferHandle vertices, indices;
            std::uint32_t firstCommand = 0, commandCount = 0;
        };

        BindlessMaterialTable m_materials;
        rhi::GraphicsPipeline m_visibilityPipeline;
        rhi::Buffer m_visibilityParameters, m_noOcclusion;
        // Compaction: visible commands packed per bucket, the per-bucket counts, and each command's bucket.
        rhi::Buffer m_compacted, m_bucketCounts;
        std::size_t m_compactedCapacity = 0, m_bucketCountCapacity = 0;
        GpuRecordTable m_commandBuckets{"GPU-driven command buckets"};
        std::vector<glm::uvec2> m_commandBucketWords;
        // Per command: object-space box centre (w 1 when testable) and extents.
        GpuRecordTable m_clusterBounds{"GPU-driven cluster bounds"};
        std::vector<glm::vec4> m_clusterBoundWords;
        std::vector<std::uint32_t> m_zeroCounts;
        std::shared_ptr<VisibleStats> m_visible = std::make_shared<VisibleStats>();
        std::uint64_t m_frame = 0;
        bool m_indirectCount = false, m_compactionEnabled = true, m_compactThisFrame = false;
        GpuRecordTable m_instances{"GPU-driven instances"};
        GpuRecordTable m_commands{"GPU-driven indirect commands"};
        GpuRecordTable m_occlusionDraws{"GPU-driven occlusion draws"};
        std::vector<BindlessInstanceRecord> m_instanceRecords;
        std::vector<std::uint32_t> m_commandWords, m_occlusionIndices;
        std::vector<Bucket> m_buckets;
        std::vector<bool> m_handled;
        std::uint32_t m_maxBatch = 0;
        Stats m_stats;
    };
}
