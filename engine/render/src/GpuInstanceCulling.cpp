#include "GpuInstanceCulling.h"

#include "PlutoGE/render/FoliageWind.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <memory>

namespace PlutoGE::render
{
    namespace
    {
        // Mirrors of InstanceCulling.slang's blocks.
        struct alignas(16) CullParameters
        {
            std::array<glm::vec4, 4> planes{};
            glm::vec4 cameraLod{0.0f};
            glm::mat4 hierarchyViewProjection{1.0f};
            glm::uvec4 hierarchySource{0u};
            glm::uvec4 dispatch{0u};
            glm::uvec4 totals{0u}; // slots (every phase's), first instance in arguments, phase, first bin entry of the phase
            std::array<glm::uvec4, 16> hierarchyLevels{};
        };
        static_assert(sizeof(CullParameters) == 448);
        struct CullDraw
        {
            glm::uvec4 items{0u};   // first item, item count, first record, first slot (Bins::firstSlot)
            glm::uvec4 lodInfo{0u}; // LOD count, finest LOD drawn, switch count
            glm::vec4 bounds{0.0f};
            glm::vec4 screenRange{0.0f};
            std::array<glm::vec4, 3> switches{};  // BasicInstanceLodChain::BlendSwitches radii
            std::array<glm::uvec4, 3> coarser{};  // and the coarsest level each leads to
        };
        static_assert(sizeof(CullDraw) == 160);
        static_assert(GpuInstanceCulling::MaxLods + 1 <= 12, "CullDraw holds twelve switches");
        static_assert(sizeof(InstanceStorage::Record) == 128, "InstanceCulling.slang CullRecord");

        // Shader inputs are finite: unbounded limits become the largest float.
        float Finite(float value) { return std::min(value, std::numeric_limits<float>::max()); }

        // Left, right, bottom and top planes, as ClipFrustum::SidesIntersect uses them.
        std::array<glm::vec4, 4> SidePlanes(const glm::mat4 &viewProjection)
        {
            const auto row = [&](int index)
            { return glm::vec4(viewProjection[0][index], viewProjection[1][index], viewProjection[2][index], viewProjection[3][index]); };
            const std::array equations{row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1)};
            std::array<glm::vec4, 4> planes{};
            for (std::size_t index = 0; index < planes.size(); ++index)
            {
                const float length = glm::length(glm::vec3(equations[index]));
                planes[index] = length > 0.000001f ? equations[index] / length : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            return planes;
        }

        // A hierarchy's part of the parameters (flag 4 enables the test), or none.
        void SetHierarchy(CullParameters &parameters, const OcclusionDepthHierarchy *hierarchy)
        {
            parameters.hierarchyViewProjection = glm::mat4(1.0f);
            parameters.hierarchySource = glm::uvec4(0u);
            parameters.hierarchyLevels = {};
            if (!hierarchy) return;
            parameters.hierarchyViewProjection = hierarchy->viewProjection;
            const auto levels = std::min<std::uint32_t>(hierarchy->levelCount, static_cast<std::uint32_t>(parameters.hierarchyLevels.size()));
            parameters.hierarchySource = {hierarchy->width, hierarchy->height, levels, hierarchy->flags | 4u};
            std::copy_n(hierarchy->levels.begin(), levels, parameters.hierarchyLevels.begin());
        }
        bool Usable(const OcclusionDepthHierarchy *hierarchy)
        {
            return hierarchy && hierarchy->buffer && hierarchy->levelCount > 0;
        }

        template <class T> std::span<const std::byte> Bytes(const std::vector<T> &values) { return std::as_bytes(std::span(values)); }
        template <class T> std::span<const std::byte> Bytes(const T &value) { return std::as_bytes(std::span(&value, 1)); }
    }

    bool GpuInstanceCulling::Supports(const BasicDraw &draw) noexcept
    {
        return draw.instanceLods && !draw.instanceLods->lods.empty() && draw.instanceLods->lods.size() <= MaxLods &&
               draw.instanceModels && draw.instanceModels->size() > 1 && draw.mesh && draw.mesh->IsValid();
    }

    bool GpuInstanceCulling::Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
    {
        m_device = &device;
        if (!shaders.Available()) return false;
        using rhi::ResourceBindingType;
        std::vector<rhi::GraphicsPipelineDescriptor::ResourceBinding> bindings{{0, 0, 0, ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute}};
        for (std::uint32_t binding = 1; binding <= 9; ++binding)
            bindings.push_back({binding, 0, binding, ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Compute});
        m_count = rhi::GraphicsPipeline(device, device.CreateComputePipeline({shaders.count, bindings, "Instance culling count"}));
        m_scan = rhi::GraphicsPipeline(device, device.CreateComputePipeline({shaders.scan, bindings, "Instance culling scan"}));
        m_scatter = rhi::GraphicsPipeline(device, device.CreateComputePipeline({shaders.scatter, bindings, "Instance culling scatter"}));
        m_placeholder = rhi::Buffer(device, device.CreateBuffer({16, rhi::BufferUsage::Storage, "Instance culling placeholder"}));
        m_statCounters = rhi::Buffer(device, device.CreateBuffer({StatCount * sizeof(std::uint32_t), rhi::BufferUsage::Storage,
                                                                  "Instance culling statistics"}));
        // Batching a draw's LODs needs multi-draw with first instances the shader sees (MaxIndexedIndirectBatchSize).
        auto &context = device.GetImmediateContext();
        m_firstInstance = context.SupportsFirstInstance() && context.MaxIndexedIndirectBatchSize() > 0;
        m_maxBatchSlots = m_firstInstance ? context.MaxIndexedIndirectBatchSize() : 0u;
        if (!m_count || !m_scan || !m_scatter || !m_placeholder || !m_statCounters)
        {
            m_count = {}; m_scan = {}; m_scatter = {};
            return false;
        }
        return true;
    }

    void GpuInstanceCulling::Grow(rhi::IRenderDevice &device, rhi::Buffer &buffer, std::size_t &capacity, std::size_t bytes,
                                  rhi::BufferUsage usage, const char *name)
    {
        if (buffer && capacity >= bytes) return;
        // Geometric growth; the recorded copies that refill it are ordered after earlier frames' reads.
        capacity = std::max<std::size_t>(bytes + bytes / 2, 4096);
        buffer = rhi::Buffer(device, device.CreateBuffer({capacity, usage, name}));
    }

    const GpuInstanceCulling::Bins *GpuInstanceCulling::Find(const BasicDraw &draw) const
    {
        const auto found = m_bins.find({draw.instanceModels.get(), draw.instanceLods.get()});
        return found != m_bins.end() ? &found->second : nullptr;
    }

    void GpuInstanceCulling::Prepare(std::span<const Source> sources, const View &view)
    {
        m_bins.clear();
        m_batches.clear();
        m_pages.clear();
        m_slots = 0;
        m_twoPhase = false;
        if (!Available() || sources.empty()) return;
        auto &device = *m_device;

        // Draws grouped by records page: each page is one count and one scatter dispatch per phase. Within a page the
        // sources keep their order, so a batch's members stay in the caller's (and its passes') order.
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<const Source *>> byPage;
        for (const auto &source : sources)
            if (source.draw && source.records && Supports(*source.draw))
                byPage[{source.records.buffer.index, source.records.buffer.generation}].push_back(&source);
        const auto lodCount = [](const Source &source)
        { return static_cast<std::uint32_t>(source.draw->instanceLods->lods.size()); };
        std::vector<CullDraw> draws;
        std::vector<std::uint32_t> arguments, slotPhases;
        std::uint32_t items = 0;
        // Per page: its batches' members in list order, and (by source index) the page batch each source joined.
        std::vector<std::vector<const Source *>> pageBatches;
        std::vector<std::uint32_t> pageBatchSlots;
        constexpr std::size_t NoBatch = ~std::size_t(0);
        m_sourceBatches.assign(sources.size(), NoBatch);
        for (const auto &[pageKey, pageSources] : byPage)
        {
            const auto firstDraw = static_cast<std::uint32_t>(draws.size()), firstItem = items;
            pageBatches.clear();
            pageBatchSlots.clear();
            for (const auto *source : pageSources)
            {
                // The batch of the source it shares bindings with, if that is on this page (other pages' sources have
                // none here) and has room; else a new one.
                std::size_t batch = pageBatches.size();
                if (m_maxBatchSlots != 0 && source->sharesBindingsWith < sources.size())
                    if (const auto shared = m_sourceBatches[source->sharesBindingsWith];
                        shared != NoBatch && pageBatchSlots[shared] + lodCount(*source) <= m_maxBatchSlots)
                        batch = shared;
                if (batch == pageBatches.size())
                {
                    pageBatches.emplace_back();
                    pageBatchSlots.push_back(0u);
                }
                pageBatches[batch].push_back(source);
                pageBatchSlots[batch] += lodCount(*source);
                m_sourceBatches[static_cast<std::size_t>(source - sources.data())] = batch;
            }
            // Page batch indices mean nothing on the next page.
            for (const auto *source : pageSources)
                m_sourceBatches[static_cast<std::size_t>(source - sources.data())] = NoBatch;
            for (std::size_t pageBatch = 0; pageBatch < pageBatches.size(); ++pageBatch)
            {
                const auto batchSlots = pageBatchSlots[pageBatch];
                const std::span<const Source *const> members(pageBatches[pageBatch]);
                const auto batchIndex = static_cast<std::uint32_t>(m_batches.size());
                const auto batchFirstSlot = static_cast<std::uint32_t>(arguments.size() / 5);
                m_batches.push_back({batchFirstSlot, batchSlots, static_cast<std::uint32_t>(members.size())});
                // Each phase repeats every member's LOD index ranges, in member order; the scans fill in their instance
                // counts. Cards index their own buffer; meshes theirs, bound at zero, so their ranges start at the base
                // index.
                for (std::uint32_t phase = 0; phase < PhaseCount; ++phase)
                    for (const auto *source : members)
                    {
                        const auto &draw = *source->draw;
                        const std::uint32_t base = draw.impostor ? 0u : draw.mesh->BaseIndex();
                        for (const auto &range : draw.instanceLods->lods)
                        {
                            const std::uint32_t indexCount = draw.impostor ? range.indexCount
                                : range.firstIndex < draw.mesh->GetIndexCount()
                                    ? std::min(range.indexCount, draw.mesh->GetIndexCount() - range.firstIndex) : 0u;
                            arguments.insert(arguments.end(), {indexCount, 0u, base + range.firstIndex, 0u, 0u});
                            slotPhases.push_back(phase);
                        }
                    }
                std::uint32_t memberSlot = batchFirstSlot;
                for (std::uint32_t member = 0; member < members.size(); ++member)
                {
                    const auto &source = *members[member];
                    const auto &draw = *source.draw;
                    const auto &chain = *draw.instanceLods;
                    const auto count = static_cast<std::uint32_t>(draw.instanceModels->size());
                    const auto lods = lodCount(source);
                    const auto switches = chain.BlendSwitches();
                    CullDraw entry;
                    entry.items = {items, count, source.records.first, memberSlot};
                    entry.lodInfo = {lods, switches.first, switches.count, batchSlots};
                    entry.bounds = glm::vec4(chain.boundsCenter, chain.boundsRadius);
                    // Swaying instances reach past their rest bounds by this share of the rest radius: this frame's
                    // wind's reach at the mesh's top (as virtual shadow maps pad casters), else any wind's (as
                    // InstanceBinning).
                    const float displacement = view.wind
                        ? view.wind->MaxDisplacement(draw.foliageWind, chain.boundsCenter.y + chain.boundsRadius)
                        : FoliageWindMaxDisplacement(draw.foliageWind);
                    const float windReach = chain.boundsRadius > 0.0f ? displacement / chain.boundsRadius : 0.0f;
                    entry.screenRange = {windReach, chain.switchSpread, Finite(draw.instanceDrawDistance * view.drawDistanceScale),
                                         chain.distanceScale};
                    for (std::uint32_t k = 0; k < switches.count; ++k)
                    {
                        entry.switches[k / 4][k % 4] = Finite(switches.radius[k]);
                        entry.coarser[k / 4][k % 4] = switches.coarser[k];
                    }
                    m_bins[{draw.instanceModels.get(), draw.instanceLods.get()}] = {memberSlot, lods, batchSlots, batchIndex, member};
                    draws.push_back(entry);
                    items += count;
                    memberSlot += lods;
                }
            }
            m_pages.push_back({pageSources.front()->records.buffer,
                               {firstDraw, static_cast<std::uint32_t>(draws.size()) - firstDraw, firstItem, items}});
        }
        if (draws.empty()) return;
        m_slots = static_cast<std::uint32_t>(arguments.size() / 5);
        // Phase 1 needs both hierarchies; phase 0 occludes only when phase 1 can draw what it hid.
        m_twoPhase = Usable(view.previous) && Usable(view.current);
        const auto phases = m_twoPhase ? PhaseCount : 1u;

        // Each instance bins into at most two LODs (a crossfade) and one phase. The bin buffer holds every slot's
        // header, then each phase's region of entries.
        const std::size_t slotCount = m_slots;
        const std::size_t phaseEntries = std::size_t(items) * 2;
        Grow(device, m_draws, m_drawCapacity, draws.size() * sizeof(CullDraw), rhi::BufferUsage::Storage, "Instance culling draws");
        Grow(device, m_counters, m_counterCapacity, slotCount * 2 * sizeof(std::uint32_t), rhi::BufferUsage::Storage,
             "Instance culling counters");
        Grow(device, m_indices, m_indexCapacity, (slotCount + phaseEntries * PhaseCount) * sizeof(std::uint32_t),
             rhi::BufferUsage::Storage, "Instance culling bins");
        Grow(device, m_slotPhases, m_slotPhaseCapacity, slotCount * sizeof(std::uint32_t), rhi::BufferUsage::Storage,
             "Instance culling slot phases");
        Grow(device, m_arguments, m_argumentCapacity, arguments.size() * sizeof(std::uint32_t), rhi::BufferUsage::Storage,
             "Instance culling indirect draws");
        Grow(device, m_occludedItems, m_occludedCapacity, std::size_t(items) * sizeof(std::uint32_t), rhi::BufferUsage::Storage,
             "Instance culling occluded items");
        device.UpdateBuffer(m_draws.Get(), 0, Bytes(draws));
        device.UpdateBuffer(m_arguments.Get(), 0, Bytes(arguments));
        device.UpdateBuffer(m_slotPhases.Get(), 0, Bytes(slotPhases));
        device.UpdateBuffer(m_counters.Get(), 0, Bytes(std::vector<std::uint32_t>(slotCount, 0u)));
        device.UpdateBuffer(m_statCounters.Get(), 0, Bytes(std::array<std::uint32_t, StatCount>{}));

        CullParameters parameters;
        parameters.planes = SidePlanes(view.viewProjection);
        parameters.cameraLod = glm::vec4(view.cameraPosition, view.lodProjection);
        for (std::uint32_t phase = 0; phase < phases; ++phase)
        {
            const auto *hierarchy = phase == 0 ? (m_twoPhase ? view.previous : nullptr) : view.current;
            SetHierarchy(parameters, hierarchy);
            m_hierarchies[phase] = hierarchy ? hierarchy->buffer : m_placeholder.Get();
            parameters.totals = {m_slots, m_firstInstance ? 1u : 0u, phase,
                                 static_cast<std::uint32_t>(slotCount + phaseEntries * phase)};
            auto &blocks = m_dispatchParameters[phase];
            while (blocks.size() < m_pages.size() + 1)
                blocks.emplace_back(device, device.CreateBuffer({sizeof(CullParameters), rhi::BufferUsage::Uniform,
                                                                 "Instance culling parameters"}));
            for (std::size_t page = 0; page <= m_pages.size(); ++page)
            {
                parameters.dispatch = page < m_pages.size() ? m_pages[page].dispatch : glm::uvec4(0u);
                device.UpdateBuffer(blocks[page].Get(), 0, Bytes(parameters));
            }
        }
    }

    void GpuInstanceCulling::RecordPhase(rhi::ICommandContext &commands, std::uint32_t phase)
    {
        if (m_pages.empty() || phase >= (m_twoPhase ? PhaseCount : 1u)) return;
        const auto &blocks = m_dispatchParameters[phase];
        const auto bindShared = [&]
        {
            commands.BindStorageBuffer(2, m_draws.Get());
            commands.BindStorageBuffer(3, m_counters.Get());
            commands.BindStorageBuffer(4, m_indices.Get());
            commands.BindStorageBuffer(5, m_arguments.Get());
            commands.BindStorageBuffer(6, m_hierarchies[phase]);
            commands.BindStorageBuffer(7, m_occludedItems.Get());
            commands.BindStorageBuffer(8, m_slotPhases.Get());
            commands.BindStorageBuffer(9, m_statCounters.Get());
        };
        const auto perPage = [&](rhi::PipelineHandle pipeline)
        {
            commands.BindPipeline(pipeline);
            bindShared();
            for (std::size_t page = 0; page < m_pages.size(); ++page)
            {
                commands.BindUniformBuffer(0, blocks[page].Get());
                commands.BindStorageBuffer(1, m_pages[page].records);
                commands.Dispatch((m_pages[page].dispatch.w - m_pages[page].dispatch.z + 63) / 64, 1, 1);
            }
        };
        using rhi::BarrierAccess;
        commands.BeginGpuScope(phase == 0 ? "RHI Instance culling" : "RHI Instance culling / Second phase");
        // Phase 0 rewrites the bins and arguments the previous frame's draws read; phase 1 reads phase 0's occluded
        // items and its hierarchy, and writes slots phase 0's draws do not read.
        commands.PipelineBarrier(BarrierAccess::IndirectCommandRead | BarrierAccess::VertexShaderRead | BarrierAccess::ComputeShaderRead |
                                 BarrierAccess::ComputeShaderWrite,
                                 BarrierAccess::ComputeShaderWrite | BarrierAccess::ComputeShaderRead);
        perPage(m_count.Get());
        commands.PipelineBarrier(BarrierAccess::ComputeShaderWrite, BarrierAccess::Compute);
        commands.BindPipeline(m_scan.Get());
        bindShared();
        commands.BindUniformBuffer(0, blocks[m_pages.size()].Get());
        commands.BindStorageBuffer(1, m_pages.front().records);
        commands.Dispatch(1, 1, 1);
        commands.PipelineBarrier(BarrierAccess::ComputeShaderWrite, BarrierAccess::Compute);
        perPage(m_scatter.Get());
        commands.PipelineBarrier(BarrierAccess::ComputeShaderWrite,
                                 BarrierAccess::IndirectCommandRead | BarrierAccess::VertexShaderRead | BarrierAccess::TransferRead);
        commands.EndGpuScope();
        // After the frame's last phase, its statistics come back when the GPU has finished; nothing waits for them.
        if (phase + 1 == (m_twoPhase ? PhaseCount : 1u))
        {
            const auto frame = ++m_frame;
            const bool secondPhase = m_twoPhase;
            const std::weak_ptr<InstanceCullingStats> weakStats = m_stats;
            commands.QueueBufferReadback(m_statCounters.Get(), StatCount * sizeof(std::uint32_t),
                [weakStats, frame, secondPhase](std::span<const std::byte> bytes)
                {
                    const auto stats = weakStats.lock();
                    if (!stats || bytes.size() != StatCount * sizeof(std::uint32_t) || frame <= stats->frame) return;
                    std::array<std::uint32_t, StatCount> values{};
                    std::memcpy(values.data(), bytes.data(), bytes.size());
                    *stats = {frame, true, values[0], values[1], values[2], values[3], values[4], values[5], secondPhase, values[6]};
                });
        }
    }
}
