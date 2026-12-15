#include "RayTracingScene.h"

#include "PlutoGE/render/RayTracingConfig.h"

#include <algorithm>
#include <array>
#include <bit>

namespace PlutoGE::render
{
    namespace
    {
        std::uint64_t Pack(rhi::BufferHandle buffer)
        {
            return (std::uint64_t{buffer.generation} << 32) | buffer.index;
        }

        std::uint64_t PackTexture(rhi::TextureHandle texture)
        {
            return (std::uint64_t{texture.generation} << 32) | texture.index;
        }

        // The object-to-world matrix's top three rows, row-major.
        std::array<float, 12> RowMajorTransform(const glm::mat4 &model)
        {
            std::array<float, 12> rows{};
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 4; ++column)
                    rows[row * 4 + column] = model[column][row];
            return rows;
        }

        // A mesh-relative index range clamped to the mesh; a zero count means the rest of it.
        std::pair<std::uint32_t, std::uint32_t> ClampedRange(const BasicDraw &draw, std::uint32_t first, std::uint32_t count)
        {
            const auto total = draw.mesh->GetIndexCount();
            first = std::min(first, total);
            const auto available = total - first;
            return {first, count ? std::min(count, available) : available};
        }
    }

    std::pair<std::uint32_t, std::uint32_t> RayTracingScene::TracedRange(const BasicDraw &draw,
                                                                         RayTracedGeometryDetail detail) noexcept
    {
        if (!draw.mesh)
            return {0, 0};
        const bool instanced = draw.instanceModels && draw.instanceModels->size() > 1;
        if (detail == RayTracedGeometryDetail::CoarsestLod && instanced && draw.instanceLods && !draw.instanceLods->lods.empty())
        {
            // The chain runs finest to coarsest; it holds mesh LODs only (impostor cards are draws of their own).
            const auto &coarsest = draw.instanceLods->lods.back();
            if (coarsest.indexCount >= 3)
                return ClampedRange(draw, coarsest.firstIndex, coarsest.indexCount);
        }
        return ClampedRange(draw, draw.firstIndex, draw.indexCount);
    }

    bool RayTracingScene::Initialize(rhi::IRenderDevice &device)
    {
        Shutdown();
        if (!device.GetRayTracingSupport().supported)
            return false;
        m_device = &device;
        // Without textured hits, records hold the means alone.
        if (device.GetRayTracingSupport().texturedHits)
            (void)m_textures.Initialize(device);
        return true;
    }

    void RayTracingScene::Shutdown()
    {
        m_textures.Shutdown();
        m_texturedRecordCount = 0;
        m_textureRefused = false;
        m_textureRetryCountdown = 0;
        m_bottomLevels.clear();
        m_topLevel.Reset();
        m_instanceRecords.Reset();
        m_topLevelCapacity = 0;
        m_recordCapacity = 0;
        m_instanceCount = 0;
        m_skippedInstanceCount = 0;
        m_outOfRangeInstanceCount = 0;
        m_builtSignature.reset();
        m_rebuilt = false;
        m_device = nullptr;
    }

    bool RayTracingScene::Traceable(const BasicDraw &draw) noexcept
    {
        return draw.mesh && draw.mesh->IsValid() && draw.mesh->HasStaticGpuVertices() && draw.contributesToGi &&
               draw.surfaceType != 1 && draw.alphaMode != 2;
    }

    RayTracingScene::Selection RayTracingScene::Select(const BasicDraw &draw) const noexcept
    {
        if (draw.maxInstanceRadius >= 0.0f && draw.maxInstanceRadius < m_settings.minimumInstanceRadius)
            return Selection::TooSmall;
        if (m_settings.range > 0.0f && draw.shadowBoundsRadius >= 0.0f)
        {
            const float reach = m_settings.range + draw.shadowBoundsRadius;
            const glm::vec3 offset = draw.shadowBoundsCenter - m_settings.center;
            if (glm::dot(offset, offset) > reach * reach)
                return Selection::OutOfRange;
        }
        return Selection::Traced;
    }

    std::optional<std::uint64_t> RayTracingScene::InputSignature(std::span<const BasicDraw> draws) const
    {
        // FNV-1a over a few words per draw: tens of thousands of draws cost well under a millisecond.
        std::uint64_t hash = 14695981039346656037ull;
        const auto mix = [&](std::uint64_t value)
        {
            hash ^= value;
            hash *= 1099511628211ull;
        };
        mix(std::bit_cast<std::uint32_t>(m_settings.minimumInstanceRadius));
        mix(std::bit_cast<std::uint32_t>(m_settings.range));
        mix(static_cast<std::uint64_t>(m_settings.detail));
        const bool textured = SamplesTextures();
        mix(textured ? 1u : 0u);
        for (int axis = 0; axis < 3; ++axis)
            mix(std::bit_cast<std::uint32_t>(m_settings.center[axis]));
        for (const auto &draw : draws)
        {
            if (!Traceable(draw))
                continue;
            // A traceable draw left out still counts: crossing a threshold must rebuild.
            if (!draw.preparationRevision)
                return std::nullopt;
            mix(draw.preparationRevision);
            mix(draw.mesh->GetRevision());
            // The hit surface too: texture means arrive once a texture's pixels are read, without a new packet. Textured
            // records also depend on the textures and buffers they name; placeholder addresses and indices stand in for
            // what the build acquires, so the factors are hashed as built.
            RayTracedGeometryAddresses placeholder;
            RayTracedTextureIndices indices;
            if (textured)
            {
                const auto wanted = RayTracedTexturesOf(draw);
                mix(Pack(draw.mesh->VertexBuffer()));
                mix(Pack(draw.mesh->IndexBuffer()));
                mix(PackTexture(wanted.baseColor));
                mix(PackTexture(wanted.emission));
                placeholder = {1, 1, 0};
                indices = {wanted.baseColor ? 0u : rhi::InvalidBindlessIndex, wanted.emission ? 0u : rhi::InvalidBindlessIndex};
            }
            const auto surface = MakeRayTracedInstance(draw, placeholder, indices);
            for (const auto word : std::bit_cast<std::array<std::uint32_t, sizeof(RayTracedInstance) / 4>>(surface))
                mix(word);
        }
        return hash;
    }

    bool RayTracingScene::TraceableMoving(const BasicDraw &draw) noexcept
    {
        return Traceable(draw) && draw.diffuseTransmission <= 0.0f;
    }

    std::uint64_t RayTracingScene::MovingSignature(std::span<const BasicDraw> movingDraws) const
    {
        std::uint64_t hash = 14695981039346656037ull;
        const auto mix = [&](std::uint64_t value)
        {
            hash ^= value;
            hash *= 1099511628211ull;
        };
        const auto mixModel = [&](const glm::mat4 &model)
        {
            for (const auto value : RowMajorTransform(model))
                mix(std::bit_cast<std::uint32_t>(value));
        };
        for (const auto &draw : movingDraws)
        {
            if (!TraceableMoving(draw) || Select(draw) != Selection::Traced)
                continue;
            const auto [firstIndex, indexCount] = TracedRange(draw, m_settings.detail);
            mix(Pack(draw.mesh->VertexBuffer()));
            mix(Pack(draw.mesh->IndexBuffer()));
            mix(draw.mesh->GetRevision());
            mix((std::uint64_t{firstIndex} << 32) | indexCount);
            if (draw.instanceModels && !draw.instanceModels->empty())
                for (const auto &model : *draw.instanceModels)
                    mixModel(model);
            else
                mixModel(draw.model);
            mix(0x9E3779B97F4A7C15ull); // draw boundary
        }
        return hash;
    }

    RayTracingScene::Appended RayTracingScene::Append(rhi::ICommandContext &commands, const BasicDraw &draw, bool moving,
                                                      std::size_t &built)
    {
        const auto [firstIndex, indexCount] = TracedRange(draw, m_settings.detail);
        if (indexCount < 3)
            return Appended::Empty;
        const auto &mesh = *draw.mesh;
        const bool foliage = !moving && draw.diffuseTransmission > 0.0f;
        const Key key{Pack(mesh.VertexBuffer()), Pack(mesh.IndexBuffer()), mesh.BaseVertex(),
                      mesh.BaseIndex() + firstIndex, indexCount, mesh.GetRevision(), foliage};
        auto found = m_bottomLevels.find(key);
        if (found == m_bottomLevels.end())
        {
            // A deferred or failed level leaves the top level incomplete: the next update rebuilds it.
            if (built == BuildBudget)
                return Appended::Deferred;
            // Indices are stored rebased by the mesh's first vertex (BasicMesh::VertexBuffer), so they address the
            // buffer from its start, as draws do with a vertex offset of zero; the highest is BaseVertex past the
            // mesh's own count.
            rhi::BottomLevelAccelerationStructureDescriptor descriptor;
            descriptor.geometries.push_back({
                .vertices = mesh.VertexBuffer(),
                .vertexOffset = 0,
                .vertexStride = static_cast<std::uint32_t>(sizeof(BasicVertex)),
                .vertexCount = static_cast<std::uint32_t>(mesh.BaseVertex() + mesh.VertexCount()),
                .indices = mesh.IndexBuffer(),
                .indexOffset = std::size_t(mesh.BaseIndex() + firstIndex) * sizeof(std::uint32_t),
                .indexCount = indexCount - indexCount % 3,
                .opaque = !foliage,
            });
            descriptor.debugName = "Ray-traced mesh";
            const auto handle = m_device->CreateBottomLevelAccelerationStructure(descriptor);
            if (!handle)
                return Appended::Deferred;
            commands.BuildBottomLevelAccelerationStructure(handle);
            ++built;
            found = m_bottomLevels.emplace(key, BottomLevel{rhi::AccelerationStructure(*m_device, handle), 0}).first;
        }
        found->second.lastUsed = m_frame;
        const auto recordIndex = static_cast<std::uint32_t>(m_records.size());
        // Moving records keep to surface means: their textures would hold slots of the bindless table that only the
        // static build manages, and only shadow tests trace them.
        m_records.push_back(moving ? MakeRayTracedInstance(draw) : RecordOf(draw, firstIndex));
        m_texturedRecordCount += m_records.back().geometry.x != 0 || m_records.back().geometry.y != 0 ? 1 : 0;
        const auto bottomLevel = found->second.structure.Get();
        const std::uint8_t mask = moving ? PLUTO_RT_MASK_MOVING : foliage ? PLUTO_RT_MASK_FOLIAGE : PLUTO_RT_MASK_SOLID;
        if (draw.instanceModels && !draw.instanceModels->empty())
            for (const auto &model : *draw.instanceModels)
                m_instances.push_back({bottomLevel, RowMajorTransform(model), recordIndex, mask});
        else
            m_instances.push_back({bottomLevel, RowMajorTransform(draw.model), recordIndex, mask});
        return Appended::Yes;
    }

    void RayTracingScene::CollectStatic(rhi::ICommandContext &commands, std::span<const BasicDraw> draws,
                                        std::optional<std::uint64_t> signature, std::size_t &built)
    {
        m_rebuilt = true;
        ++m_frame;
        m_instances.clear();
        m_records.clear();
        m_skippedInstanceCount = 0;
        m_outOfRangeInstanceCount = 0;
        m_texturedRecordCount = 0;
        m_textureRefused = false;
        m_textures.BeginBuild();
        bool complete = true;
        for (const auto &draw : draws)
        {
            if (!Traceable(draw))
                continue;
            const std::size_t instanceCount = draw.instanceModels && !draw.instanceModels->empty()
                ? draw.instanceModels->size() : 1;
            if (const auto selection = Select(draw); selection != Selection::Traced)
            {
                (selection == Selection::TooSmall ? m_skippedInstanceCount : m_outOfRangeInstanceCount) += instanceCount;
                continue;
            }
            complete &= Append(commands, draw, false, built) != Appended::Deferred;
        }
        std::erase_if(m_bottomLevels, [&](const auto &entry) { return entry.second.lastUsed + RetainFrames < m_frame; });
        m_textures.EndBuild();
        m_textureRetryCountdown = m_textureRefused ? TextureRetryUpdates : 0;
        m_staticInstanceCount = m_instances.size();
        m_staticRecordCount = m_records.size();
        m_builtSignature = complete ? signature : std::nullopt;
    }

    bool RayTracingScene::BuildTopLevel(rhi::ICommandContext &commands, std::span<const BasicDraw> movingDraws,
                                        std::size_t firstRecord, std::size_t built)
    {
        m_instances.resize(m_staticInstanceCount);
        m_records.resize(m_staticRecordCount);
        bool complete = true;
        for (const auto &draw : movingDraws)
            if (TraceableMoving(draw) && Select(draw) == Selection::Traced)
                complete &= Append(commands, draw, true, built) != Appended::Deferred;
        m_movingSignature = complete ? std::optional(MovingSignature(movingDraws)) : std::nullopt;
        m_instanceCount = m_instances.size();
        if (m_instances.empty())
            return false;
        if (m_instances.size() > m_topLevelCapacity)
        {
            m_topLevelCapacity = std::bit_ceil(std::max<std::uint32_t>(static_cast<std::uint32_t>(m_instances.size()), 1024u));
            m_topLevel = rhi::AccelerationStructure(*m_device, m_device->CreateTopLevelAccelerationStructure(
                {m_topLevelCapacity, "Ray-traced scene"}));
        }
        if (m_records.size() > m_recordCapacity)
        {
            m_recordCapacity = std::bit_ceil(std::max<std::size_t>(m_records.size(), 256u));
            m_instanceRecords = rhi::Buffer(*m_device, m_device->CreateBuffer(
                {m_recordCapacity * sizeof(RayTracedInstance), rhi::BufferUsage::Storage, "Ray-traced instance records"}));
            firstRecord = 0;
        }
        if (!m_topLevel || !m_instanceRecords)
        {
            m_builtSignature.reset();
            m_movingSignature.reset();
            m_instanceCount = 0;
            return false;
        }
        if (firstRecord < m_records.size())
            m_device->UpdateBuffer(m_instanceRecords.Get(), firstRecord * sizeof(RayTracedInstance),
                                   std::as_bytes(std::span(m_records).subspan(firstRecord)));
        commands.BuildTopLevelAccelerationStructure(m_topLevel.Get(), m_instances);
        m_topLevelFrame = m_currentFrame;
        return true;
    }

    bool RayTracingScene::Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws,
                                 std::span<const BasicDraw> movingDraws)
    {
        if (!Available())
            return false;
        // The same scene list and settings again this frame (the light visibility mask's update, then DDGI's): the
        // first call left it current, without hashing every draw twice.
        if (m_updateFrame == m_currentFrame && draws.data() == m_updateDraws.data() && draws.size() == m_updateDraws.size() &&
            m_settings == m_updateSettings)
            return UpdateMoving(commands, movingDraws);
        m_updateFrame = m_currentFrame;
        m_updateDraws = draws;
        m_updateSettings = m_settings;
        if (m_textureRetryCountdown != 0 && --m_textureRetryCountdown == 0)
            m_builtSignature.reset();
        const auto signature = InputSignature(draws);
        m_rebuilt = false;
        const bool built = m_topLevel && m_instanceCount != 0;
        if (signature && signature == m_builtSignature && built && m_staticInstanceCount != 0)
            return UpdateMoving(commands, movingDraws);
        // A build this frame already wrote the frame's instance region: rebuild the static part next frame.
        if (built && m_topLevelFrame == m_currentFrame)
            return true;
        std::size_t bottomLevelsBuilt = 0;
        CollectStatic(commands, draws, signature, bottomLevelsBuilt);
        return BuildTopLevel(commands, movingDraws, 0, bottomLevelsBuilt);
    }

    bool RayTracingScene::UpdateMoving(rhi::ICommandContext &commands, std::span<const BasicDraw> movingDraws)
    {
        const bool built = Available() && m_topLevel && m_instanceCount != 0;
        if (!built)
            return false;
        if (m_topLevelFrame == m_currentFrame)
            return true;
        // Nothing moving, before and now: the static top level stands (the common case outside traced shadows).
        if (m_instanceCount == m_staticInstanceCount && m_movingSignature && movingDraws.empty())
            return true;
        if (m_movingSignature && *m_movingSignature == MovingSignature(movingDraws))
            return true;
        return BuildTopLevel(commands, movingDraws, m_staticRecordCount, 0);
    }

    RayTracedInstance RayTracingScene::RecordOf(const BasicDraw &draw, std::uint32_t firstIndex)
    {
        if (!SamplesTextures())
            return MakeRayTracedInstance(draw);
        const auto wanted = RayTracedTexturesOf(draw);
        if (!wanted.Any())
            return MakeRayTracedInstance(draw);
        // Bottom levels index the buffers from their starts (see Update), so the hit's primitive counts from the
        // range's first index in the whole index buffer.
        const auto &mesh = *draw.mesh;
        const RayTracedGeometryAddresses geometry{m_device->GetBufferDeviceAddress(mesh.VertexBuffer()),
                                                  m_device->GetBufferDeviceAddress(mesh.IndexBuffer()),
                                                  mesh.BaseIndex() + firstIndex};
        if (!geometry.Valid())
            return MakeRayTracedInstance(draw);
        const RayTracedTextureIndices indices{m_textures.Acquire(wanted.baseColor), m_textures.Acquire(wanted.emission)};
        m_textureRefused |= (wanted.baseColor && indices.baseColor == rhi::InvalidBindlessIndex) ||
                            (wanted.emission && indices.emission == rhi::InvalidBindlessIndex);
        return MakeRayTracedInstance(draw, geometry, indices);
    }

    void RayTracedSceneBinding::Describe(rhi::ComputePipelineDescriptor &descriptor, bool instances)
    {
        descriptor.resourceBindings.push_back(
            {SceneSlot, 0, SceneSlot, rhi::ResourceBindingType::AccelerationStructure, rhi::ShaderStageMask::Compute});
        if (instances)
            descriptor.resourceBindings.push_back(
                {InstancesSlot, 0, InstancesSlot, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Compute});
    }

    void RayTracedSceneBinding::Bind(rhi::ICommandContext &commands, const RayTracingScene &scene, bool instances)
    {
        commands.BindAccelerationStructure(SceneSlot, scene.TopLevel());
        if (instances)
            commands.BindStorageBuffer(InstancesSlot, scene.Instances());
    }
}
