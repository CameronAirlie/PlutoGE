#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "RayTracedSurface.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

namespace PlutoGE::render
{
    // The triangles hardware ray queries trace: a bottom-level acceleration structure per mesh range (built once per
    // geometry revision, released when unused for a while) and a top-level structure over the draws given, with a
    // record per draw. The top level is rebuilt only when the traced draws change: retained draw packets
    // (BasicDraw::preparationRevision) identify unchanged ones, so a static scene builds it once. Like GI, it leaves
    // out GPU-skinned and transparent geometry. A draw's record (RayTracedInstance) holds its material's mean diffuse
    // reflectance and emission over its textures (BasicDraw::meanDiffuse) and, with Settings::texturedHits, its
    // vertex and index buffer addresses and bindless base colour and emission textures, for ray sources that sample
    // them (RayTracedTextureTable). Draws with diffuse transmission are foliage: non-opaque instances under their own
    // mask that stop a ray by chance (docs/FOLIAGE_TRANSMISSION.md).
    //
    // Moving draws (rigid, not marked Static) can join under PLUTO_RT_MASK_MOVING, which only local light shadows trace
    // (docs/LIGHT_OCCLUSION.md). The static instances stay cached; the top level is rebuilt over them and the moving
    // instances whenever those moved, at most once a frame (BeginFrame), since a build's instances live in a per-frame
    // region of the device's instance buffer.
    class RayTracingScene
    {
    public:
        // Bottom levels built per frame at most, so a level appearing does not stall one frame.
        static constexpr std::size_t BuildBudget = 64;
        // Top-level builds a bottom level stays alive unused.
        static constexpr std::uint64_t RetainFrames = 240;
        // Updates after a build in which the bindless table refused a texture (still uploading, or the table full)
        // before the top level is rebuilt to ask again; meanwhile those records use their means.
        static constexpr std::uint32_t TextureRetryUpdates = 120;

        // Which draws are traced.
        struct Settings
        {
            // Draws whose largest instance's bounding radius (BasicDraw::maxInstanceRadius) is below this, in world
            // units, are left out: grass and debris add top-level instances far out of proportion to the light they
            // bounce or block. 0 traces every draw.
            float minimumInstanceRadius = 0.0f;
            // Draws whose bounds lie wholly farther than `range` from `center` are left out: rays from a probe volume
            // seldom reach far, and the rest of a large map is most of its instances. 0 traces at every distance.
            // Callers snap `center` so the traced set changes only every so often as the camera travels.
            glm::vec3 center{0.0f};
            float range = 0.0f;
            // Which triangles of a traced draw (TracedRange).
            RayTracedGeometryDetail detail = RayTracedGeometryDetail::AsDrawn;
            // Whether records name textures and geometry addresses for textured hits. Takes effect only where the
            // device supports them (rhi::RayTracingSupport::texturedHits); set by the consumer that samples them, as
            // each texture takes a slot of the device's bindless table.
            bool texturedHits = false;
            bool operator==(const Settings &) const = default;
        };

        // False (and unavailable) without hardware ray tracing.
        bool Initialize(rhi::IRenderDevice &device);
        void Shutdown();
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }
        // Takes effect at the next Update, which then rebuilds the top level.
        void SetSettings(const Settings &settings) noexcept { m_settings = settings; }
        [[nodiscard]] const Settings &GetSettings() const noexcept { return m_settings; }
        // Builds the bottom levels `draws` need (within the budget) and, when the traced draws changed, the top level
        // over every traced instance whose bottom level exists, recording the builds outside rendering. False when
        // nothing can be traced. `movingDraws` join under the moving mask (see UpdateMoving).
        bool Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws,
                    std::span<const BasicDraw> movingDraws = {});
        // Rebuilds the top level over the cached static instances and `movingDraws` when those moved, changed or
        // left since the last build; the static draws are not revisited. Draws with diffuse transmission are left
        // out, and records hold surface means only. Does nothing (and returns whether a top level exists) before
        // the first Update, or when the top level was already built this frame.
        bool UpdateMoving(rhi::ICommandContext &commands, std::span<const BasicDraw> movingDraws);
        // Starts a frame: the top level is built at most once between calls. A static change arriving after a build
        // in the same frame waits for the next one.
        void BeginFrame() noexcept { ++m_currentFrame; }
        [[nodiscard]] rhi::AccelerationStructureHandle TopLevel() const noexcept { return m_topLevel.Get(); }
        [[nodiscard]] rhi::BufferHandle Instances() const noexcept { return m_instanceRecords.Get(); }
        [[nodiscard]] std::size_t InstanceCount() const noexcept { return m_instanceCount; }
        // Of InstanceCount, the moving instances of the last top-level build.
        [[nodiscard]] std::size_t MovingInstanceCount() const noexcept { return m_instanceCount - m_staticInstanceCount; }
        // Instances of traceable draws the settings left out at the last top-level build: too small, or out of range.
        [[nodiscard]] std::size_t SkippedInstanceCount() const noexcept { return m_skippedInstanceCount; }
        [[nodiscard]] std::size_t OutOfRangeInstanceCount() const noexcept { return m_outOfRangeInstanceCount; }
        // Whether the last Update rebuilt the top level (false when it reused the previous one).
        [[nodiscard]] bool Rebuilt() const noexcept { return m_rebuilt; }
        [[nodiscard]] std::size_t BottomLevelCount() const noexcept { return m_bottomLevels.size(); }
        // Records of the last top-level build that sample at least one texture, and textures they name.
        [[nodiscard]] std::size_t TexturedRecordCount() const noexcept { return m_texturedRecordCount; }
        [[nodiscard]] std::size_t HitTextureCount() const noexcept { return m_textures.Size(); }
        // Whether ray queries see `draw`: static opaque geometry that contributes to GI.
        [[nodiscard]] static bool Traceable(const BasicDraw &draw) noexcept;
        // The index range (first, count; mesh-relative, as BasicDraw::firstIndex) traced for `draw` under `detail`:
        // with CoarsestLod an instanced draw's coarsest LOD of its camera chain (BasicDraw::instanceLods), otherwise
        // the range the geometry pass draws. Clamped to the mesh.
        [[nodiscard]] static std::pair<std::uint32_t, std::uint32_t> TracedRange(const BasicDraw &draw,
                                                                                 RayTracedGeometryDetail detail) noexcept;

    private:
        // Geometry identity: buffers (with generations), the range and the mesh revision; and whether it is opaque.
        using Key = std::tuple<std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, bool>;
        struct BottomLevel
        {
            rhi::AccelerationStructure structure;
            std::uint64_t lastUsed = 0;
        };

        // Traceable draws the settings keep or leave out.
        enum class Selection { Traced, TooSmall, OutOfRange };
        [[nodiscard]] Selection Select(const BasicDraw &draw) const noexcept;
        // Identifies the traced input: every traced draw's retained packet with its geometry and surface. None when a
        // traced draw is not retained (its packet may change in place), which forces a rebuild.
        [[nodiscard]] std::optional<std::uint64_t> InputSignature(std::span<const BasicDraw> draws) const;
        // Whether this build's records sample textures: asked for, and the device can.
        [[nodiscard]] bool SamplesTextures() const noexcept { return m_settings.texturedHits && m_textures.Available(); }
        // `draw`'s record over its traced range starting at `firstIndex` (mesh-relative).
        [[nodiscard]] RayTracedInstance RecordOf(const BasicDraw &draw, std::uint32_t firstIndex);
        // Identifies the moving input: each traced moving draw's geometry, range and transforms.
        [[nodiscard]] std::uint64_t MovingSignature(std::span<const BasicDraw> movingDraws) const;
        [[nodiscard]] static bool TraceableMoving(const BasicDraw &draw) noexcept;
        enum class Appended { Yes, Empty, Deferred };
        // Appends `draw`'s instances and record, building its bottom level within `built` of BuildBudget.
        Appended Append(rhi::ICommandContext &commands, const BasicDraw &draw, bool moving, std::size_t &built);
        // Collects the static instances and records of `draws`.
        void CollectStatic(rhi::ICommandContext &commands, std::span<const BasicDraw> draws,
                           std::optional<std::uint64_t> signature, std::size_t &built);
        // Appends the moving instances to the static ones, uploads records from `firstRecord` (or all when buffers
        // were recreated) and builds the top level.
        bool BuildTopLevel(rhi::ICommandContext &commands, std::span<const BasicDraw> movingDraws,
                           std::size_t firstRecord, std::size_t built);

        rhi::IRenderDevice *m_device = nullptr;
        Settings m_settings;
        std::map<Key, BottomLevel> m_bottomLevels;
        rhi::AccelerationStructure m_topLevel;
        std::uint32_t m_topLevelCapacity = 0;
        rhi::Buffer m_instanceRecords;
        std::size_t m_recordCapacity = 0;
        std::size_t m_instanceCount = 0, m_skippedInstanceCount = 0, m_outOfRangeInstanceCount = 0;
        // The static part of m_instances and m_records, which moving instances follow.
        std::size_t m_staticInstanceCount = 0, m_staticRecordCount = 0;
        // The moving input of the last top level, when it held every moving draw.
        std::optional<std::uint64_t> m_movingSignature;
        std::uint64_t m_currentFrame = 0, m_topLevelFrame = ~std::uint64_t{0};
        // The scene list and settings Update last checked, and in which frame.
        std::uint64_t m_updateFrame = ~std::uint64_t{0};
        std::span<const BasicDraw> m_updateDraws;
        Settings m_updateSettings;
        std::vector<rhi::AccelerationStructureInstance> m_instances;
        std::vector<RayTracedInstance> m_records;
        RayTracedTextureTable m_textures;
        std::size_t m_texturedRecordCount = 0;
        bool m_textureRefused = false;
        std::uint32_t m_textureRetryCountdown = 0;
        // The last top level's input, valid when it held every traced draw (no bottom level was deferred).
        std::optional<std::uint64_t> m_builtSignature;
        bool m_rebuilt = false;
        std::uint64_t m_frame = 0; // top-level builds
    };

    // How passes bind a RayTracingScene for RayTracedScene.slang: the top-level structure at set 0 binding 5 and the
    // instance records at 6 (command slots equal to the bindings).
    struct RayTracedSceneBinding
    {
        static constexpr std::uint32_t SceneSlot = 5, InstancesSlot = 6;

        // Adds the scene's bindings to a compute pipeline; `instances` when the shader reads the records.
        static void Describe(rhi::ComputePipelineDescriptor &descriptor, bool instances = true);
        static void Bind(rhi::ICommandContext &commands, const RayTracingScene &scene, bool instances = true);
    };
}
