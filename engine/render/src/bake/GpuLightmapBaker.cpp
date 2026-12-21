#include "PlutoGE/render/GpuLightmapBaker.h"

#include "PlutoGE/render/ShaderArtifacts.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>

namespace PlutoGE::render
{
    glm::vec2 EncodeGpuBakeNormal(glm::vec3 normal) noexcept
    {
        const float sum = std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z);
        if (!(sum > 0.0f))
            return glm::vec2(0.0f);
        normal /= sum;
        if (normal.z < 0.0f)
        {
            const glm::vec2 folded = (1.0f - glm::abs(glm::vec2(normal.y, normal.x))) *
                                     glm::vec2(normal.x >= 0.0f ? 1.0f : -1.0f, normal.y >= 0.0f ? 1.0f : -1.0f);
            return folded;
        }
        return glm::vec2(normal.x, normal.y);
    }

    namespace
    {
        // Bindings of LightmapBakeIntegrate.slang (set 0; command slots equal them).
        enum Binding : std::uint32_t
        {
            Parameters = 0, Texels = 1, Results = 2, Vertices = 3, Materials = 4, Scene = 5, Textures = 6, Pixels = 7,
            GraphUv2 = 8, Lights = 9, Sky = 10, SkyDirections = 11, GraphMaterials = 12, GraphPrograms = 13, BindingCount = 14
        };
        constexpr std::uint32_t kGroupSize = 64;
        // Texels uploaded and read back together: 3 MB in, 5 MB out.
        constexpr std::size_t kChunkTexels = 65536;
        constexpr std::size_t kTexelBytes = sizeof(GpuBakeTexel);
        constexpr std::size_t kResultBytes = sizeof(GpuBakeTexelResult);
        // Probes per chunk: 256 KB in (in the texel buffer), 19 MB out (a buffer made while probes bake).
        constexpr std::size_t kChunkProbes = 16384;
        constexpr std::size_t kProbeInputBytes = sizeof(glm::vec4);
        constexpr std::size_t kProbeResultBytes = sizeof(GpuProbeResult);
        static_assert(kChunkProbes * kProbeInputBytes <= kChunkTexels * kTexelBytes);
        // Directions the shader reads before a probe bake's quadrature (LightmapBakeIntegrate.slang probeMain).
        constexpr std::size_t kPlacementDirections = 64;

        template <class T>
        std::span<const std::byte> Bytes(const std::vector<T> &values)
        {
            return std::as_bytes(std::span(values));
        }

        // An immutable storage buffer holding `bytes`, or 16 zero bytes for empty data (bindings need a buffer).
        rhi::Buffer ImmutableBuffer(rhi::IRenderDevice &device, std::span<const std::byte> bytes, rhi::BufferUsage usage,
                                    const char *name)
        {
            static const std::byte zeros[16]{};
            if (bytes.empty())
                bytes = std::span(zeros);
            return rhi::Buffer(device, device.CreateBuffer({bytes.size(), usage, name, true}, bytes));
        }

        // Where pass `pass` of `passes` starts in `count` items (pass == passes: the end).
        std::uint32_t PassShare(std::uint32_t count, std::uint32_t pass, std::uint32_t passes)
        {
            return std::uint32_t(std::uint64_t(count) * pass / passes);
        }

        // Rays one texel traces, roughly: what a dispatch's budget divides by.
        double RaysPerTexel(const GpuBakeScene &scene, const GpuBakeIntegration &integration)
        {
            double rays = double(integration.skyDirections.size());
            for (std::size_t index = 0; index < scene.lights.size(); ++index)
            {
                const auto &light = scene.lights[index];
                // Every shadow ray over the texel's footprint, with a ray along the surface to reach its point.
                const double shadowRays = 2.0 * double(std::clamp(integration.directShadowSamples, 1, 256));
                if (light.baked)
                    rays += shadowRays;
                if (int(index) == integration.shadowMaskLight)
                    rays += shadowRays;
            }
            const double perSegment = 1.0 + double(scene.lights.size());
            rays += double(std::max(integration.indirectSamples, 0)) * double(std::max(integration.bounces, 1)) * perSegment;
            return std::max(rays, 1.0);
        }

        // Rays one probe traces, roughly: placement (twice when it moves), distances, the quadrature with a shadow ray
        // per light at each hit, the sun's visibility and Baked lights'.
        double RaysPerProbe(const GpuBakeScene &scene, const GpuProbeBake &bake)
        {
            double rays = double(2 * kPlacementDirections + 1 + GpuProbeResult::VisibilityTexels);
            rays += double(bake.directions.size()) * (1.0 + double(scene.lights.size()));
            for (std::size_t index = 0; index < scene.lights.size(); ++index)
            {
                const auto &light = scene.lights[index];
                const bool soft = light.type == GpuBakeLight::Directional && light.directionSoftness.w > 0.001f;
                if (int(index) == bake.sunLight)
                    rays += soft ? double(std::clamp(bake.sunShadowSamples, 1, 256)) : 1.0;
                if (light.baked)
                    rays += soft ? 4.0 : 1.0;
            }
            return rays;
        }
    }

    // About how many rays one thread traces in one pass over a chunk (each pass a share of a texel's sky directions and
    // gather samples): a dispatch then lasts a share of a texel's work however few texels it covers, which is what
    // lets an editor keep its frame rate during a bake (a High-quality texel is thousands of rays, hundreds of ms).
    constexpr double kPassRaysPerTexel = 64.0;
    // The fewest rays an adaptive pump dispatches: below this, per-dispatch overhead dominates.
    constexpr double kMinAdaptiveRays = 2.0e5;

    // Dispatched work: an integration of texels (GpuLightmapBaker::Session::Integrate) or a probe bake (BakeProbes).
    // Both go through the same chunks, passes and readbacks; "items" are texels or probes.
    struct GpuBakeJob
    {
        bool probes = false;
        std::shared_ptr<GpuLightmapBaker::Session::State> session;
        GpuBakeIntegration integration;
        GpuProbeBake probeBake;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::shared_ptr<std::atomic<std::size_t>> completedItems;
        std::promise<std::vector<GpuBakeTexelResult>> promise;
        std::promise<std::vector<GpuProbeResult>> probePromise;
        std::vector<GpuBakeTexelResult> results;
        std::vector<GpuProbeResult> probeResults;
        double raysPerItem = 1.0;
        // Sky directions, or a probe bake's placement and quadrature directions with the environment.
        rhi::Buffer directions;
        // Dispatch progress: the chunk being integrated, its items dispatched, readbacks in flight.
        std::size_t nextItem = 0;
        std::size_t chunkFirst = 0, chunkCount = 0, chunkDispatched = 0;
        bool chunkOpen = false;
        std::uint32_t passCount = 1, pass = 0; // the chunk's passes, and the one being dispatched
        std::size_t readbacksInFlight = 0;
        bool stopped = false;   // no more dispatches (finished or cancelled)
        bool completed = false; // promise set
        std::string failure;

        std::size_t ItemCount() const { return probes ? probeBake.positions.size() : integration.texels.size(); }
        std::size_t ChunkItems() const { return probes ? kChunkProbes : kChunkTexels; }
        std::size_t ResultBytes() const { return probes ? kProbeResultBytes : kResultBytes; }
        std::byte *ResultData(std::size_t first)
        {
            return probes ? reinterpret_cast<std::byte *>(probeResults.data() + first)
                          : reinterpret_cast<std::byte *>(results.data() + first);
        }
        std::span<const std::byte> Inputs(std::size_t first, std::size_t count) const
        {
            return probes ? std::as_bytes(std::span(probeBake.positions.data() + first, count))
                          : std::as_bytes(std::span(integration.texels.data() + first, count));
        }
        // The directions a pass shares out: sky directions and gather samples, or the probes' quadrature.
        std::uint32_t ShareableCount() const
        {
            if (probes)
                return std::uint32_t(std::max<std::size_t>(probeBake.directions.size(), 1));
            return std::uint32_t(std::max<std::size_t>({integration.skyDirections.size(),
                                                        std::size_t(std::max(integration.indirectSamples, 0)), 1}));
        }
    };

    // Work queued by any thread, taken by the device's thread.
    struct GpuBakeQueue
    {
        std::mutex mutex;
        std::vector<std::shared_ptr<GpuLightmapBaker::Session::State>> sessions;
        std::deque<std::shared_ptr<GpuBakeJob>> jobs;
    };

    // A session's scene on the GPU: built at the first Pump that needs it.
    struct GpuLightmapBaker::Session::State
    {
        std::shared_ptr<const GpuBakeScene> scene;
        std::atomic<bool> released{false};
        bool built = false;
        std::string failure; // why the scene could not be built (jobs fail with it)
        rhi::Buffer vertices, indices, materials, textures, pixels, graphUv2, graphMaterials, graphPrograms, lights, sky;
        std::vector<rhi::AccelerationStructure> bottomLevels;
        rhi::AccelerationStructure topLevel;
        std::weak_ptr<GpuBakeQueue> queue;
    };

    struct GpuLightmapBaker::Impl
    {
        rhi::IRenderDevice *device = nullptr;
        rhi::GraphicsPipeline pipeline; // compute: the same wrapper
        rhi::GraphicsPipeline probePipeline;
        rhi::Buffer parameters, texels, results;
        rhi::Buffer probeResults; // while probe bakes are queued
        std::shared_ptr<GpuBakeQueue> queue = std::make_shared<GpuBakeQueue>();

        void BuildSession(rhi::ICommandContext &commands, Session::State &session)
        {
            session.built = true;
            const auto &scene = *session.scene;
            std::uint32_t triangleCount = 0, largestBucket = 0;
            for (const auto count : scene.bucketTriangles)
            {
                triangleCount += count;
                largestBucket = std::max(largestBucket, count);
            }
            if (triangleCount == 0 || scene.vertices.size() != std::size_t(triangleCount) * 3)
            {
                session.failure = "the bake has no triangles to trace";
                return;
            }
            // Every desktop GPU binds storage buffers of 2 GiB; a larger one would be read truncated, so such a scene
            // (some 20 million triangles) bakes on the CPU instead.
            constexpr std::size_t kMaxBufferBytes = (std::size_t(1) << 31) - 1;
            if (scene.vertices.size() * sizeof(GpuBakeVertex) > kMaxBufferBytes || scene.pixels.size() * 4 > kMaxBufferBytes)
            {
                session.failure = "the scene's triangles or textures exceed a GPU buffer (2 GiB)";
                return;
            }
            auto &rhiDevice = *device;
            session.vertices = ImmutableBuffer(rhiDevice, Bytes(scene.vertices), rhi::BufferUsage::VertexStorage, "GPU bake vertices");
            std::vector<std::uint32_t> identity(std::size_t(largestBucket) * 3);
            for (std::uint32_t index = 0; index < identity.size(); ++index)
                identity[index] = index;
            session.indices = ImmutableBuffer(rhiDevice, Bytes(identity), rhi::BufferUsage::Index, "GPU bake indices");
            session.materials = ImmutableBuffer(rhiDevice, Bytes(scene.materials), rhi::BufferUsage::Storage, "GPU bake materials");
            session.textures = ImmutableBuffer(rhiDevice, Bytes(scene.textures), rhi::BufferUsage::Storage, "GPU bake textures");
            session.pixels = ImmutableBuffer(rhiDevice, Bytes(scene.pixels), rhi::BufferUsage::Storage, "GPU bake pixels");
            session.graphUv2 = ImmutableBuffer(rhiDevice, Bytes(scene.graphUv2), rhi::BufferUsage::Storage, "GPU bake graph UV2");
            session.graphMaterials = ImmutableBuffer(rhiDevice, Bytes(scene.graphMaterials), rhi::BufferUsage::Storage, "GPU bake graph materials");
            session.graphPrograms = ImmutableBuffer(rhiDevice, Bytes(scene.graphPrograms), rhi::BufferUsage::Storage, "GPU bake graph programs");
            session.lights = ImmutableBuffer(rhiDevice, Bytes(scene.lights), rhi::BufferUsage::Storage, "GPU bake lights");
            session.sky = ImmutableBuffer(rhiDevice, Bytes(scene.sky), rhi::BufferUsage::Storage, "GPU bake sky");

            std::vector<rhi::AccelerationStructureInstance> instances;
            std::uint32_t first = 0;
            for (std::uint32_t bucket = 0; bucket < GpuBakeBucketCount; ++bucket)
            {
                const std::uint32_t count = scene.bucketTriangles[bucket];
                if (count > 0)
                {
                    rhi::BottomLevelAccelerationStructureDescriptor descriptor;
                    descriptor.debugName = "GPU bake bucket";
                    descriptor.geometries.push_back({.vertices = session.vertices.Get(),
                                                     .vertexOffset = std::size_t(first) * 3 * sizeof(GpuBakeVertex),
                                                     .vertexStride = sizeof(GpuBakeVertex),
                                                     .vertexCount = count * 3,
                                                     .indices = session.indices.Get(),
                                                     .indexOffset = 0,
                                                     .indexCount = count * 3,
                                                     .opaque = bucket == GpuBakeCastingOpaque || bucket == GpuBakeNonCastingOpaque});
                    const auto handle = rhiDevice.CreateBottomLevelAccelerationStructure(descriptor);
                    if (!handle)
                    {
                        session.failure = "the device could not create a bottom-level acceleration structure";
                        return;
                    }
                    session.bottomLevels.emplace_back(rhiDevice, handle);
                    commands.BuildBottomLevelAccelerationStructure(handle);
                    rhi::AccelerationStructureInstance instance;
                    instance.bottomLevel = handle;
                    instance.customIndex = bucket;
                    // Shadow rays trace mask 2 (LightmapBakeIntegrate.slang): only casting buckets carry it.
                    instance.mask = bucket == GpuBakeCastingOpaque || bucket == GpuBakeCastingMasked ? 0x3 : 0x1;
                    instances.push_back(instance);
                }
                first += count;
            }
            const auto topLevel = rhiDevice.CreateTopLevelAccelerationStructure({GpuBakeBucketCount, "GPU bake scene"});
            if (!topLevel)
            {
                session.failure = "the device could not create a top-level acceleration structure";
                return;
            }
            session.topLevel = rhi::AccelerationStructure(rhiDevice, topLevel);
            commands.BuildTopLevelAccelerationStructure(topLevel, instances);
        }

        // Gives a session's GPU memory back (the device's thread).
        static void ReleaseSession(Session::State &session)
        {
            for (auto *buffer : {&session.vertices, &session.indices, &session.materials, &session.textures,
                                 &session.pixels, &session.graphUv2, &session.graphMaterials, &session.graphPrograms,
                                 &session.lights, &session.sky})
                *buffer = {};
            session.bottomLevels.clear();
            session.topLevel = {};
        }

        static void Complete(GpuBakeJob &job)
        {
            if (job.completed)
                return;
            job.completed = true;
            if (!job.failure.empty())
            {
                const auto error = std::make_exception_ptr(
                    std::runtime_error(std::string(job.probes ? "GPU probe bake: " : "GPU lightmap bake: ") + job.failure));
                job.probes ? job.probePromise.set_exception(error) : job.promise.set_exception(error);
            }
            else if (job.probes)
                job.probePromise.set_value(std::move(job.probeResults));
            else
                job.promise.set_value(std::move(job.results));
        }

        // The dispatch parameters of `job`'s current pass over `slice` items (LightmapBakeIntegrate.slang's accessors).
        void WriteParameters(const GpuBakeJob &job, std::size_t slice)
        {
            const auto &scene = *job.session->scene;
            std::uint32_t bucketFirst[GpuBakeBucketCount]{};
            for (std::uint32_t bucket = 1; bucket < GpuBakeBucketCount; ++bucket)
                bucketFirst[bucket] = bucketFirst[bucket - 1] + scene.bucketTriangles[bucket - 1];
            const auto bits = [](float value)
            {
                std::uint32_t result = 0;
                std::memcpy(&result, &value, sizeof(result));
                return result;
            };
            const std::uint32_t flags = (job.pass == 0 ? 1u : 0u) | (job.pass + 1 == job.passCount ? 2u : 0u);
            std::uint32_t values[24]{};
            values[0] = std::uint32_t(job.chunkDispatched);
            values[1] = std::uint32_t(slice);
            values[2] = std::uint32_t(scene.lights.size());
            values[10] = scene.skyResolution;
            values[11] = scene.skyBilinear ? 1u : 0u;
            for (std::uint32_t bucket = 0; bucket < GpuBakeBucketCount; ++bucket)
                values[12 + bucket] = bucketFirst[bucket];
            values[20] = flags;
            if (job.probes)
            {
                const auto &bake = job.probeBake;
                const auto count = std::uint32_t(bake.directions.size());
                values[3] = bake.sunLight >= 0 ? std::uint32_t(bake.sunLight) : ~0u;
                values[5] = count;
                values[7] = std::uint32_t(std::clamp(bake.sunShadowSamples, 1, 256));
                values[8] = bits(bake.bounceStrength);
                values[9] = bake.liveSky ? 1u : 0u;
                values[16] = PassShare(count, job.pass, job.passCount);
                values[17] = PassShare(count, job.pass + 1, job.passCount) - values[16];
                values[21] = bits(bake.clearance);
                values[22] = bits(bake.maxRay);
                values[23] = std::uint32_t(std::min(bake.environment.size(), bake.directions.size()));
            }
            else
            {
                const auto &integration = job.integration;
                const auto skyCount = std::uint32_t(integration.skyDirections.size());
                const auto sampleCount = std::uint32_t(std::max(integration.indirectSamples, 0));
                values[3] = integration.shadowMaskLight >= 0 ? std::uint32_t(integration.shadowMaskLight) : ~0u;
                values[4] = sampleCount;
                values[5] = skyCount;
                values[6] = std::uint32_t(std::max(integration.bounces, 0));
                values[7] = std::uint32_t(std::max(integration.directShadowSamples, 1));
                values[8] = bits(integration.bounceStrength);
                values[9] = integration.keepDirection ? 1u : 0u;
                values[16] = PassShare(skyCount, job.pass, job.passCount);
                values[17] = PassShare(skyCount, job.pass + 1, job.passCount) - values[16];
                values[18] = PassShare(sampleCount, job.pass, job.passCount);
                values[19] = PassShare(sampleCount, job.pass + 1, job.passCount) - values[18];
            }
            device->UpdateBuffer(parameters.Get(), 0, std::as_bytes(std::span(values)));
        }

        // The job's direction buffer: sky directions, or for probes (direction, environment) pairs, the 64 placement
        // directions first.
        rhi::Buffer MakeDirections(const GpuBakeJob &job)
        {
            if (!job.probes)
                return ImmutableBuffer(*device, Bytes(job.integration.skyDirections), rhi::BufferUsage::Storage,
                                       "GPU bake sky directions");
            const auto &bake = job.probeBake;
            std::vector<glm::vec4> pairs;
            pairs.reserve((kPlacementDirections + bake.directions.size()) * 2);
            for (const auto &direction : bake.placementDirections)
                pairs.insert(pairs.end(), {direction, glm::vec4(0.0f)});
            for (std::size_t index = 0; index < bake.directions.size(); ++index)
                pairs.insert(pairs.end(), {bake.directions[index],
                                           index < bake.environment.size() ? bake.environment[index] : glm::vec4(0.0f)});
            return ImmutableBuffer(*device, Bytes(pairs), rhi::BufferUsage::Storage, "GPU bake probe directions");
        }

        // Records dispatches of `job` within `budget` rays; returns the rays spent.
        double Advance(rhi::ICommandContext &commands, const std::shared_ptr<GpuBakeJob> &jobPointer, double budget)
        {
            auto &job = *jobPointer;
            auto &session = *job.session;
            const std::size_t total = job.ItemCount();
            const std::size_t resultBytes = job.ResultBytes();
            const rhi::Buffer &output = job.probes ? probeResults : results;
            double spent = 0.0;
            bool bound = false;
            while (!job.stopped && spent < budget)
            {
                if (job.cancel && job.cancel->load(std::memory_order_relaxed))
                {
                    job.stopped = true;
                    break;
                }
                if (!job.chunkOpen)
                {
                    if (job.nextItem >= total)
                    {
                        job.stopped = true;
                        break;
                    }
                    job.chunkFirst = job.nextItem;
                    job.chunkCount = std::min(job.ChunkItems(), total - job.nextItem);
                    job.chunkDispatched = 0;
                    job.pass = 0;
                    job.chunkOpen = true;
                    // The previous chunk's dispatches and readback copy are done with both buffers.
                    commands.PipelineBarrier(rhi::BarrierAccess::All, rhi::BarrierAccess::Transfer);
                    device->UpdateBuffer(texels.Get(), 0, job.Inputs(job.chunkFirst, job.chunkCount));
                }
                const auto remaining = job.chunkCount - job.chunkDispatched;
                const double passRays = job.raysPerItem / double(job.passCount);
                const auto affordable = std::size_t(std::max((budget - spent) / passRays, 1.0));
                const auto slice = std::min(remaining, std::max<std::size_t>(affordable, kGroupSize));
                // The last dispatch read the parameters: the rewrite waits for it.
                commands.PipelineBarrier(rhi::BarrierAccess::Compute | rhi::BarrierAccess::Transfer, rhi::BarrierAccess::Transfer);
                WriteParameters(job, slice);
                commands.PipelineBarrier(rhi::BarrierAccess::Transfer, rhi::BarrierAccess::Compute);
                if (!bound)
                {
                    commands.BindPipeline(job.probes ? probePipeline.Get() : pipeline.Get());
                    commands.BindStorageBuffer(Parameters, parameters.Get());
                    commands.BindStorageBuffer(Texels, texels.Get());
                    commands.BindStorageBuffer(Results, output.Get());
                    commands.BindStorageBuffer(Vertices, session.vertices.Get());
                    commands.BindStorageBuffer(Materials, session.materials.Get());
                    commands.BindAccelerationStructure(Scene, session.topLevel.Get());
                    commands.BindStorageBuffer(Textures, session.textures.Get());
                    commands.BindStorageBuffer(Pixels, session.pixels.Get());
                    commands.BindStorageBuffer(GraphUv2, session.graphUv2.Get());
                    commands.BindStorageBuffer(GraphMaterials, session.graphMaterials.Get());
                    commands.BindStorageBuffer(GraphPrograms, session.graphPrograms.Get());
                    commands.BindStorageBuffer(Lights, session.lights.Get());
                    commands.BindStorageBuffer(Sky, session.sky.Get());
                    commands.BindStorageBuffer(SkyDirections, job.directions.Get());
                    bound = true;
                }
                commands.Dispatch(std::uint32_t((slice + kGroupSize - 1) / kGroupSize), 1, 1);
                job.chunkDispatched += slice;
                spent += double(slice) * passRays;
                if (job.chunkDispatched < job.chunkCount)
                    continue;
                if (job.pass + 1 < job.passCount)
                {
                    // The next pass reads the sums this one wrote.
                    ++job.pass;
                    job.chunkDispatched = 0;
                    commands.PipelineBarrier(rhi::BarrierAccess::ComputeShaderWrite, rhi::BarrierAccess::Compute);
                    continue;
                }
                // The chunk is integrated: copy its results back.
                commands.PipelineBarrier(rhi::BarrierAccess::ComputeShaderWrite, rhi::BarrierAccess::TransferRead);
                const std::size_t first = job.chunkFirst, count = job.chunkCount;
                const bool queued = commands.QueueBufferReadback(
                    output.Get(), count * resultBytes,
                    [jobPointer, first, count, resultBytes](std::span<const std::byte> bytes)
                    {
                        auto &owner = *jobPointer;
                        if (bytes.size() >= count * resultBytes)
                            std::memcpy(owner.ResultData(first), bytes.data(), count * resultBytes);
                        else
                            owner.failure = "a readback came back short";
                        if (owner.completedItems)
                            owner.completedItems->fetch_add(count, std::memory_order_relaxed);
                        --owner.readbacksInFlight;
                    });
                if (!queued)
                {
                    job.failure = "the device refused a buffer readback";
                    job.stopped = true;
                    break;
                }
                ++job.readbacksInFlight;
                job.nextItem += count;
                job.chunkOpen = false;
            }
            return spent;
        }
    };

    std::shared_ptr<GpuLightmapBaker> GpuLightmapBaker::Create(rhi::IRenderDevice &device, std::string *reason)
    {
        const auto fail = [&](std::string why) -> std::shared_ptr<GpuLightmapBaker>
        {
            if (reason)
                *reason = std::move(why);
            return nullptr;
        };
        const auto support = device.GetRayTracingSupport();
        if (!support.supported)
            return fail(support.reason.empty() ? "the device has no hardware ray queries" : support.reason);
        // Both entry points of LightmapBakeIntegrate.slang, with the same bindings.
        rhi::ComputePipelineDescriptor descriptors[2];
        const char *modules[2] = {"LightmapBakeIntegrate", "LightmapBakeProbes"};
        for (int index = 0; index < 2; ++index)
        {
            auto &descriptor = descriptors[index];
            try
            {
                descriptor.computeShader = ShaderArtifactLibrary().Load(modules[index], "compute");
            }
            catch (const std::exception &error)
            {
                return fail(error.what());
            }
            if (descriptor.computeShader.spirv.empty())
                return fail(std::string("the shader package has no ") + modules[index] + ".compute.spv");
            descriptor.debugName = index == 0 ? "GPU lightmap bake" : "GPU probe bake";
            for (std::uint32_t binding = 0; binding < BindingCount; ++binding)
                descriptor.resourceBindings.push_back({binding, 0, binding,
                                                       binding == Scene ? rhi::ResourceBindingType::AccelerationStructure
                                                                        : rhi::ResourceBindingType::StorageBuffer,
                                                       rhi::ShaderStageMask::Compute});
        }
        auto impl = std::make_unique<Impl>();
        impl->device = &device;
        impl->pipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptors[0]));
        impl->probePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptors[1]));
        if (!impl->pipeline || !impl->probePipeline)
            return fail("the device could not create the bake pipelines");
        impl->parameters = rhi::Buffer(device, device.CreateBuffer({96, rhi::BufferUsage::Storage, "GPU bake parameters"}));
        impl->texels = rhi::Buffer(device, device.CreateBuffer({kChunkTexels * kTexelBytes, rhi::BufferUsage::Storage, "GPU bake texels"}));
        impl->results = rhi::Buffer(device, device.CreateBuffer({kChunkTexels * kResultBytes, rhi::BufferUsage::Storage, "GPU bake results"}));
        return std::shared_ptr<GpuLightmapBaker>(new GpuLightmapBaker(std::move(impl)));
    }

    GpuLightmapBaker::GpuLightmapBaker(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

    GpuLightmapBaker::~GpuLightmapBaker()
    {
        // Work still queued can never finish: its waiters hear why.
        std::lock_guard lock(m_impl->queue->mutex);
        for (auto &job : m_impl->queue->jobs)
        {
            if (job->failure.empty())
                job->failure = "the baker was destroyed";
            m_impl->Complete(*job);
            job->directions = {};
        }
        m_impl->queue->jobs.clear();
        // The sessions' GPU memory goes now, on the device's thread: a bake thread may hold its session for longer.
        for (auto &session : m_impl->queue->sessions)
        {
            Impl::ReleaseSession(*session);
            session->built = true;
            session->failure = "the baker was destroyed";
        }
        m_impl->queue->sessions.clear();
    }

    std::shared_ptr<GpuLightmapBaker::Session> GpuLightmapBaker::Open(std::shared_ptr<const GpuBakeScene> scene)
    {
        auto state = std::make_shared<Session::State>();
        state->scene = std::move(scene);
        state->queue = m_impl->queue;
        std::lock_guard lock(m_impl->queue->mutex);
        m_impl->queue->sessions.push_back(state);
        return std::shared_ptr<Session>(new Session(state));
    }

    GpuLightmapBaker::Session::Session(std::shared_ptr<State> state) : m_state(std::move(state)) {}

    GpuLightmapBaker::Session::~Session()
    {
        m_state->released.store(true, std::memory_order_release);
    }

    std::future<std::vector<GpuBakeTexelResult>> GpuLightmapBaker::Session::Integrate(
        GpuBakeIntegration integration, std::shared_ptr<std::atomic<bool>> cancel,
        std::shared_ptr<std::atomic<std::size_t>> completedTexels)
    {
        auto job = std::make_shared<GpuBakeJob>();
        job->session = m_state;
        job->raysPerItem = RaysPerTexel(*m_state->scene, integration);
        job->results.resize(integration.texels.size());
        job->integration = std::move(integration);
        job->cancel = std::move(cancel);
        job->completedItems = std::move(completedTexels);
        auto future = job->promise.get_future();
        Queue(std::move(job));
        return future;
    }

    std::future<std::vector<GpuProbeResult>> GpuLightmapBaker::Session::BakeProbes(
        GpuProbeBake bake, std::shared_ptr<std::atomic<bool>> cancel, std::shared_ptr<std::atomic<std::size_t>> completedProbes)
    {
        auto job = std::make_shared<GpuBakeJob>();
        job->probes = true;
        job->session = m_state;
        job->raysPerItem = RaysPerProbe(*m_state->scene, bake);
        job->probeResults.resize(bake.positions.size());
        job->probeBake = std::move(bake);
        job->cancel = std::move(cancel);
        job->completedItems = std::move(completedProbes);
        auto future = job->probePromise.get_future();
        if (job->probeBake.placementDirections.size() != kPlacementDirections)
        {
            job->failure = "a probe bake needs 64 placement directions";
            job->completed = true;
            job->probePromise.set_exception(std::make_exception_ptr(std::runtime_error("GPU probe bake: " + job->failure)));
            return future;
        }
        Queue(std::move(job));
        return future;
    }

    void GpuLightmapBaker::Session::Queue(std::shared_ptr<GpuBakeJob> job)
    {
        // Passes split the shared directions evenly: no more passes than there are to share.
        job->passCount = std::uint32_t(std::clamp(std::ceil(job->raysPerItem / kPassRaysPerTexel), 1.0,
                                                  double(job->ShareableCount())));
        const auto queue = m_state->queue.lock();
        if (!queue)
        {
            job->failure = "the baker is gone";
            Impl::Complete(*job);
            return;
        }
        std::lock_guard lock(queue->mutex);
        queue->jobs.push_back(std::move(job));
    }

    void GpuLightmapBaker::Pump(rhi::ICommandContext &commands)
    {
        auto &impl = *m_impl;
        auto &queue = *impl.queue;
        {
            // Released sessions without work give their memory back.
            std::lock_guard lock(queue.mutex);
            std::erase_if(queue.sessions, [&](const std::shared_ptr<Session::State> &session)
            {
                return session->released.load(std::memory_order_acquire) &&
                       std::ranges::none_of(queue.jobs, [&](const auto &job) { return job->session == session; });
            });
            // So does the probe results buffer once no probe bake is queued (its readbacks are copies, already made).
            if (impl.probeResults && std::ranges::none_of(queue.jobs, [](const auto &job) { return job->probes; }))
                impl.probeResults = {};
        }
        double budget = m_raysPerPump.load(std::memory_order_relaxed);
        while (budget > 0.0)
        {
            std::shared_ptr<GpuBakeJob> job;
            {
                std::lock_guard lock(queue.mutex);
                // Finished jobs leave once their readbacks are in.
                while (!queue.jobs.empty() && queue.jobs.front()->stopped && queue.jobs.front()->readbacksInFlight == 0)
                {
                    impl.Complete(*queue.jobs.front());
                    queue.jobs.pop_front();
                }
                for (const auto &candidate : queue.jobs)
                    if (!candidate->stopped)
                    {
                        job = candidate;
                        break;
                    }
            }
            if (!job)
                return;
            auto &session = *job->session;
            if (!session.built)
            {
                // Out of device memory, for one: the session fails and its bakes integrate on the CPU.
                try
                {
                    impl.BuildSession(commands, session);
                }
                catch (const std::exception &error)
                {
                    impl.ReleaseSession(session);
                    session.failure = std::string("the scene could not be put on the GPU: ") + error.what();
                }
                // Dispatches start next pump, after the builds.
                if (session.failure.empty())
                    return;
            }
            if (!session.failure.empty())
            {
                job->failure = session.failure;
                job->stopped = true;
                continue;
            }
            if (!impl.device->IsPipelineReady(job->probes ? impl.probePipeline.Get() : impl.pipeline.Get()))
                return;
            try
            {
                if (!job->directions)
                    job->directions = impl.MakeDirections(*job);
                if (job->probes && !impl.probeResults)
                    impl.probeResults = rhi::Buffer(*impl.device, impl.device->CreateBuffer(
                        {kChunkProbes * kProbeResultBytes, rhi::BufferUsage::Storage, "GPU bake probe results"}));
                budget -= std::max(impl.Advance(commands, job, budget), 1.0);
            }
            catch (const std::exception &error)
            {
                job->failure = error.what();
                job->stopped = true;
            }
        }
    }

    void GpuLightmapBaker::PumpFrame()
    {
        if (m_frameBudget > 0.0)
        {
            // The time since the last call is the host's frame, GPU waits included (the frame's fence covers the
            // pump of a frame or two ago). Cut quickly when it runs long, grow slowly when there is room; a gap of
            // more than a second is idle time, not a frame.
            const auto now = std::chrono::steady_clock::now();
            const double frame = std::chrono::duration<double>(now - m_lastPumpFrame).count();
            if (m_lastPumpFrame != std::chrono::steady_clock::time_point{} && frame < 1.0)
                m_adaptiveRays = std::clamp(m_adaptiveRays * std::clamp(m_frameBudget / std::max(frame, 1.0e-4), 0.5, 1.2),
                                            kMinAdaptiveRays, DefaultRaysPerPump * 2.0);
            m_lastPumpFrame = now;
            m_raysPerPump.store(m_adaptiveRays, std::memory_order_relaxed);
        }
        auto &commands = m_impl->device->GetImmediateContext();
        commands.BeginFrame("Lightmap bake");
        Pump(commands);
        commands.Submit();
    }

    bool GpuLightmapBaker::Busy() const
    {
        std::lock_guard lock(m_impl->queue->mutex);
        return !m_impl->queue->jobs.empty() ||
               std::ranges::any_of(m_impl->queue->sessions,
                                   [](const auto &session) { return session->released.load(std::memory_order_acquire); });
    }
}
