#pragma once

#include "PlutoGE/render/rhi/FormatInfo.h"
#include "PlutoGE/render/rhi/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace PlutoGE::render::rhi
{
    // Device-local memory across the device's device-local heaps: what the driver lets this process use now (it changes
    // with other processes' use) and what the process uses.
    struct DeviceMemoryBudget
    {
        std::uint64_t budgetBytes = 0;
        std::uint64_t usageBytes = 0;
    };

    struct RenderDeviceTimingStats
    {
        struct GpuScope
        {
            std::string name;
            float milliseconds = 0.0f;
            float cpuMilliseconds = 0.0f;
        };
        float frameGpuMs = 0.0f;
        float frameFenceWaitMs = 0.0f;
        std::uint64_t descriptorAllocationCalls = 0;
        std::uint64_t descriptorSetsAllocated = 0;
        std::uint64_t descriptorWrites = 0;
        std::uint64_t descriptorBindCalls = 0;
        std::uint64_t drawCalls = 0;
        std::uint64_t indexedDrawCalls = 0;
        std::uint64_t dispatchCalls = 0;
        std::uint64_t uniformBytesUploaded = 0;
        // Recorded buffer updates, and the batches (one barrier pair each) they were recorded in.
        std::uint64_t bufferUploads = 0;
        std::uint64_t bufferUploadBatches = 0;
        std::uint64_t persistentUniformBytesUploaded = 0;
        // Descriptor set preparation for draws with changed bindings; clean draws are untimed.
        float descriptorCpuMs = 0.0f;
        float uniformUploadCpuMs = 0.0f;
        float presentFenceWaitMs = 0.0f;
        float presentAcquireMs = 0.0f;
        float presentRecordMs = 0.0f;
        float presentSubmitMs = 0.0f;
        float presentQueueMs = 0.0f;
        float presentTotalMs = 0.0f;
        std::vector<GpuScope> gpuScopes;
        bool hasGpuResult = false;
        // Identity of the completed submission that produced the GPU values.
        // Zero means no provenance; repeated observations retain the same ID.
        std::uint64_t gpuObservationId = 0;
    };

    struct RenderingInfo
    {
        std::vector<TextureHandle> colorAttachments;
        TextureHandle depthAttachment;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        bool clearColor = true;
        bool clearDepth = true;
        float clearColorValue[4] = {0, 0, 0, 1};
        // Optional values indexed by color attachment. When omitted, the
        // legacy clearColorValue is applied to every attachment.
        std::vector<std::array<float, 4>> clearColorValues;
        float clearDepthValue = 0.0f;
        // Allows raster work that writes only storage resources from shaders.
        bool attachmentless = false;
    };

    class ICommandContext
    {
    public:
        virtual ~ICommandContext() = default;
        // A device can receive more than one submission per application frame
        // (for example, the scene followed by runtime UI). The stable label
        // keeps timing results associated with the work that produced them.
        virtual void BeginFrame(std::string_view submissionLabel = {}) { (void)submissionLabel; }
        // Changes apply to the next submission, preserving active scope pairs.
        virtual void SetGpuProfilingEnabled(bool enabled) { (void)enabled; }
        virtual void BeginGpuScope(std::string_view) {}
        virtual void EndGpuScope() {}
        virtual void BeginRendering(const RenderingInfo &info) = 0;
        virtual void EndRendering() = 0;
        virtual void SetViewport(const Viewport &viewport) = 0;
        virtual void SetScissor(const Scissor &scissor) = 0;
        // The cull mode of the following draws until the next BindPipeline, for pipelines created with
        // GraphicsPipelineDescriptor::dynamicCullMode; ignored by others and by contexts that cannot (see
        // SupportsDynamicCullMode).
        virtual void SetCullMode(CullMode mode) { (void)mode; }
        [[nodiscard]] virtual bool SupportsDynamicCullMode() const noexcept { return false; }
        [[nodiscard]] virtual bool SupportsDepthRegionClear() const noexcept { return false; }
        // Requires an active depth attachment. Clears only the given rectangle;
        // used by cached atlases without discarding neighbouring tiles.
        virtual void ClearDepthRegion(const Scissor &, float)
        { throw std::logic_error("Depth region clear is unsupported"); }
        [[nodiscard]] virtual bool SupportsColorRegionClear() const noexcept { return false; }
        // Clears one active color attachment, preserving every neighbouring tile.
        virtual void ClearColorRegion(const Scissor &, std::uint32_t, const std::array<float, 4> &)
        { throw std::logic_error("Color region clear is unsupported"); }
        virtual void BindPipeline(PipelineHandle pipeline) = 0;
        virtual void BindVertexBuffer(BufferHandle buffer, std::size_t offset = 0) = 0;
        virtual void BindIndexBuffer(BufferHandle buffer, Format indexFormat = Format::R32Uint, std::size_t offset = 0) = 0;
        virtual void BindUniformBuffer(std::uint32_t slot, BufferHandle buffer) = 0;
        virtual void BindTexture(std::uint32_t slot, TextureHandle texture, SamplerHandle sampler) = 0;
        virtual void BindStorageImage(std::uint32_t, TextureHandle, std::uint32_t mipLevel = 0) {}
        [[nodiscard]] virtual bool SupportsGpuOcclusionCulling() const noexcept { return false; }
        [[nodiscard]] virtual bool SupportsGpuDrivenShadows() const noexcept { return false; }
        virtual void BindStorageBuffer(std::uint32_t, BufferHandle)
        { throw std::logic_error("Storage buffers are unsupported"); }
        // Five 32-bit words: indexCount, instanceCount, firstIndex, signed
        // vertexOffset, firstInstance. Byte offset must be four-byte aligned.
        virtual void DrawIndexedIndirect(BufferHandle, std::size_t)
        { throw std::logic_error("Indexed indirect drawing is unsupported"); }
        // Nonzero only when multi-draw and nonzero indirect firstInstance are
        // supported, with the latter included in the shader instance index.
        [[nodiscard]] virtual std::uint32_t MaxIndexedIndirectBatchSize() const noexcept { return 0; }
        virtual void DrawIndexedIndirectBatch(BufferHandle buffer, std::size_t offset, std::uint32_t count)
        {
            for (std::uint32_t index = 0; index < count; ++index)
                DrawIndexedIndirect(buffer, offset + index * 20);
        }
        // True when the draw count of a multi-draw can come from a buffer (Vulkan 1.2 drawIndirectCount). Implies a
        // nonzero MaxIndexedIndirectBatchSize.
        [[nodiscard]] virtual bool SupportsIndirectCount() const noexcept { return false; }
        // Draws min(the 32-bit count at `countOffset` in `countBuffer`, maxCount) consecutive five-word commands
        // from `offset`. maxCount is at most MaxIndexedIndirectBatchSize; both offsets are four-byte aligned.
        virtual void DrawIndexedIndirectCount(BufferHandle, std::size_t, BufferHandle, std::size_t, std::uint32_t)
        { throw std::logic_error("Indirect-count drawing is unsupported"); }
        // Diagnostic snapshots only. Delivery occurs at a later completed frame;
        // this must never add a fence wait or participate in rendering decisions.
        using BufferReadbackCallback = std::function<void(std::span<const std::byte>)>;
        virtual bool QueueBufferReadback(BufferHandle, std::size_t, BufferReadbackCallback) { return false; }
        virtual void Draw(std::uint32_t vertexCount, std::uint32_t firstVertex = 0) = 0;
        virtual void DrawIndexed(std::uint32_t indexCount, std::uint32_t firstIndex = 0, std::int32_t vertexOffset = 0) = 0;
        // firstInstance offsets the instance index shaders see (nonzero requires SupportsFirstInstance).
        virtual void DrawIndexedInstanced(std::uint32_t indexCount, std::uint32_t instanceCount,
                                          std::uint32_t firstIndex = 0, std::int32_t vertexOffset = 0,
                                          std::uint32_t firstInstance = 0)
        {
            if (instanceCount != 1 || firstInstance != 0)
                throw std::logic_error("Instanced indexed drawing is unsupported by this command context");
            DrawIndexed(indexCount, firstIndex, vertexOffset);
        }
        [[nodiscard]] virtual bool SupportsFirstInstance() const noexcept { return false; }
        virtual void Dispatch(std::uint32_t, std::uint32_t, std::uint32_t) {}
        // Makes prior shader writes visible to subsequent shader reads/writes, ordering all work on both sides.
        virtual void ShaderMemoryBarrier() {}
        // Orders `before` work recorded so far against `after` work recorded later and makes the former's writes
        // visible to the latter (buffers, and images that keep their layout). Narrower than ShaderMemoryBarrier,
        // which backends without scoped barriers use instead.
        virtual void PipelineBarrier(BarrierAccess before, BarrierAccess after)
        {
            (void)before;
            (void)after;
            ShaderMemoryBarrier();
        }
        // Publish compute image writes to subsequent compute/fragment accesses.
        // Images retain their layout; independent destinations can be batched.
        // Backends without resource-scoped barriers may use the broad fallback.
        virtual void ComputeImageBarrier(std::span<const TextureHandle>) { ShaderMemoryBarrier(); }
        virtual void ClearStorageImageUint(TextureHandle, std::uint32_t = 0) {}
        // Copies the base level of a 2D texture into the top-left corner of one layer of a texture array, converting
        // the format (RGBA32F or RGBA16F into RGBA16F, say), outside rendering. Later reads in this frame see it.
        // Returns false when the backend cannot (reflection captures then keep their previous contents).
        [[nodiscard]] virtual bool SupportsTextureLayerCopy() const noexcept { return false; }
        virtual void CopyTextureToLayer(TextureHandle /*source*/, TextureHandle /*destination*/, std::uint32_t /*layer*/) {}
        // Hardware ray tracing (IRenderDevice::GetRayTracingSupport). Builds outside rendering, from the geometry the
        // buffers hold when the build executes; later builds and shader reads in this context see the result. A
        // top-level build takes at most its descriptor's maxInstances instances, whose bottom levels are built.
        virtual void BuildBottomLevelAccelerationStructure(AccelerationStructureHandle)
        { throw std::logic_error("Acceleration structures are unsupported"); }
        virtual void BuildTopLevelAccelerationStructure(AccelerationStructureHandle, std::span<const AccelerationStructureInstance>)
        { throw std::logic_error("Acceleration structures are unsupported"); }
        virtual void BindAccelerationStructure(std::uint32_t, AccelerationStructureHandle)
        { throw std::logic_error("Acceleration structures are unsupported"); }
        // Parallel recording. BeginParallelRecording returns `count` contexts (at most
        // MaxParallelRecordingContexts) whose commands execute in that order, after
        // everything recorded on this context so far and before anything it records
        // once EndParallelRecording returns. Each returned context may be recorded on
        // its own thread; this context must not record in between. Rendering begins and
        // ends within one context, and resource state left by an earlier context
        // (texture layouts, writes) is visible to later ones. Zero means the backend
        // records serially: callers record the same work on this context, in order.
        [[nodiscard]] virtual std::uint32_t MaxParallelRecordingContexts() const noexcept { return 0; }
        virtual std::span<ICommandContext *const> BeginParallelRecording(std::uint32_t count)
        {
            (void)count;
            throw std::logic_error("Parallel recording is unsupported by this command context");
        }
        virtual void EndParallelRecording() {}
        // Async compute. With a compute queue beside graphics, BeginAsyncCompute returns a context whose work runs
        // on it: after everything recorded here before the call, concurrently with what is recorded here until
        // EndAsyncCompute, and before the `consumers` stages of everything recorded here after that. The async
        // context records compute dispatches with buffer bindings and barriers only, and must not touch buffers
        // this context uses while it is open. Without such a queue BeginAsyncCompute returns this context, so the
        // same commands run inline and EndAsyncCompute is a barrier.
        [[nodiscard]] virtual bool SupportsAsyncCompute() const noexcept { return false; }
        virtual ICommandContext &BeginAsyncCompute() { return *this; }
        virtual void EndAsyncCompute(BarrierAccess consumers) { PipelineBarrier(BarrierAccess::Compute, consumers); }
        // Device calls made on the calling thread that record commands (buffer
        // uploads) go into this context until it is unbound. Parallel contexts need
        // this; a context recorded on the device's own thread does not.
        virtual void BindToCurrentThread() {}
        virtual void UnbindFromCurrentThread() {}
        // Submit all rendering recorded since the previous call. Explicit APIs
        // use this as the frame boundary; immediate APIs may make it a no-op.
        virtual void Submit() {}
        // Complete valid commands recorded before a recoverable host-side error.
        // Backends must leave the context ready for the next BeginFrame.
        virtual void RecoverInterruptedFrame() {}
    };

    struct SwapchainDescriptor
    {
        void *nativeWindow = nullptr;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        bool vSync = true;
        DisplayOutputMode outputMode = DisplayOutputMode::Sdr;
        DisplayOutputLuminance luminance;
    };

    class ISwapchain
    {
    public:
        using OverlayRecorder = std::function<void(void *nativeCommandContext)>;

        virtual ~ISwapchain() = default;
        [[nodiscard]] virtual Format GetFormat() const noexcept = 0;
        [[nodiscard]] virtual std::uint32_t GetWidth() const noexcept = 0;
        [[nodiscard]] virtual std::uint32_t GetHeight() const noexcept = 0;
        [[nodiscard]] virtual bool IsVSyncEnabled() const noexcept = 0;
        virtual bool SetVSyncEnabled(bool enabled) = 0;
        virtual bool Resize(std::uint32_t width, std::uint32_t height) = 0;
        virtual void SetOverlayPreparation(OverlayRecorder recorder) { (void)recorder; }
        virtual void SetOverlayRecorder(OverlayRecorder recorder) { (void)recorder; }
        // Flip the source vertically when presenting bottom-up scene output on Vulkan. In an HDR mode the source
        // must already be encoded for it (DisplayOutputEncoder.h).
        virtual bool Present(TextureHandle source, bool flipY = false) = 0;

        // The mode frames are presented in: the requested one, or Sdr when the display cannot show it.
        [[nodiscard]] virtual DisplayOutputMode GetOutputMode() const noexcept { return DisplayOutputMode::Sdr; }
        // Whether the display, driver and OS currently offer `mode`.
        [[nodiscard]] virtual bool SupportsOutputMode(DisplayOutputMode mode) const { return mode == DisplayOutputMode::Sdr; }
        // Requests `mode`. False when it is not offered; the swapchain then presents in Sdr.
        virtual bool SetOutputMode(DisplayOutputMode mode) { return mode == DisplayOutputMode::Sdr; }
        [[nodiscard]] virtual DisplayOutputLuminance GetOutputLuminance() const noexcept { return {}; }
        virtual void SetOutputLuminance(const DisplayOutputLuminance &luminance) { (void)luminance; }
    };

    class IRenderDevice
    {
    public:
        virtual ~IRenderDevice() = default;
        [[nodiscard]] virtual GraphicsApi GetApi() const noexcept = 0;
        // Whether CreateTexture accepts `format` for a filtered, sampled 2D texture. Devices that do not override
        // this accept only uncompressed formats.
        [[nodiscard]] virtual bool SupportsSampledFormat(Format format) const noexcept { return !IsBlockCompressed(format); }
        // True when clip-space Z is interpreted as [0, 1] (always, on Vulkan).
        [[nodiscard]] virtual bool UsesZeroToOneClipDepth() const noexcept { return false; }
        [[nodiscard]] virtual TemporalUpscalerSupport GetTemporalUpscalerSupport(TemporalUpscaler) const
        {
            return {false, "Temporal upscaling is not implemented by this render device"};
        }
        [[nodiscard]] virtual std::string GetTemporalUpscalerFailureReason(TemporalUpscaler) const
        {
            return {};
        }
        [[nodiscard]] virtual Extent2D GetOptimalRenderSize(const TemporalUpscalerOptions &,
                                                            Extent2D outputSize) const
        {
            return outputSize;
        }
        [[nodiscard]] virtual std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDescriptor &descriptor) = 0;
        [[nodiscard]] virtual BufferHandle CreateBuffer(const BufferDescriptor &descriptor, std::span<const std::byte> initialData = {}) = 0;
        [[nodiscard]] virtual TextureHandle CreateTexture(const TextureDescriptor &descriptor, std::span<const std::byte> initialData = {}) = 0;
        [[nodiscard]] virtual SamplerHandle CreateSampler(const SamplerDescriptor &descriptor) = 0;
        [[nodiscard]] virtual PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDescriptor &descriptor) = 0;
        [[nodiscard]] virtual PipelineHandle CreateComputePipeline(const ComputePipelineDescriptor &) { return {}; }
        // Whether binding the pipeline now would not wait for its compile (or compile it then). Backends that compile
        // at creation are always ready. Lets a renderer draw with a pipeline it already has while a variant compiles.
        [[nodiscard]] virtual bool IsPipelineReady(PipelineHandle) const { return true; }
        virtual void UpdateBuffer(BufferHandle buffer, std::size_t offset, std::span<const std::byte> data) = 0;
        // Replaces a rectangle of a sampled RGBA8 texture's base level with tightly packed texels and regenerates its
        // mips, without re-creating it. Returns false when the backend cannot (callers then re-create the texture).
        virtual bool UpdateTexture(TextureHandle, const TextureRegion &, std::span<const std::byte>) { return false; }
        // Replaces whole rows [firstRow, firstRow + rowCount) of a sampled single-level texture (RGBA8, R32, RG32 or
        // RGBA16/32 float) with tightly packed texels, without waiting for the GPU: frames already submitted read the
        // old rows, later ones the new. Lets a large texture be refreshed a band of rows per frame (a back texture,
        // swapped in once complete) instead of re-created in one frame. Returns false when the backend cannot.
        virtual bool WriteTextureRows(TextureHandle, std::uint32_t /*firstRow*/, std::uint32_t /*rowCount*/,
                                      std::span<const std::byte> /*rows*/) { return false; }
        // WriteTextureRows into one layer of a single-level texture array (RGBA8 or RGBA16F): lightmap slots stream in
        // a band per frame without re-creating the array or waiting for the GPU.
        virtual bool WriteTextureLayerRows(TextureHandle, std::uint32_t /*layer*/, std::uint32_t /*firstRow*/,
                                           std::uint32_t /*rowCount*/, std::span<const std::byte> /*rows*/) { return false; }
        virtual void DestroyBuffer(BufferHandle buffer) = 0;
        virtual void DestroyTexture(TextureHandle texture) = 0;
        // Synchronous offline HDR capture. Returns linear RGBA, preserving values above one.
        [[nodiscard]] virtual std::vector<float> ReadTextureRgbaFloat(TextureHandle) { return {}; }
        virtual void DestroySampler(SamplerHandle sampler) = 0;
        virtual void DestroyPipeline(PipelineHandle pipeline) = 0;
        [[nodiscard]] virtual ICommandContext &GetImmediateContext() = 0;
        virtual bool EvaluateTemporalUpscaler(const TemporalUpscalerOptions &,
                                              const TemporalUpscalerFrame &)
        {
            return false;
        }
        virtual void ReleaseTemporalUpscalerContext(std::uint64_t) {}
        // Hardware ray tracing. Unsupported devices return invalid handles from the creation calls.
        [[nodiscard]] virtual RayTracingSupport GetRayTracingSupport() const
        {
            return {false, "Hardware ray tracing is not implemented by this render device"};
        }
        [[nodiscard]] virtual AccelerationStructureHandle CreateBottomLevelAccelerationStructure(
            const BottomLevelAccelerationStructureDescriptor &) { return {}; }
        [[nodiscard]] virtual AccelerationStructureHandle CreateTopLevelAccelerationStructure(
            const TopLevelAccelerationStructureDescriptor &) { return {}; }
        // Deferred until work submitted while it existed completes, like buffers.
        virtual void DestroyAccelerationStructure(AccelerationStructureHandle) {}
        // A geometry buffer's GPU address, for shaders that read vertices or indices at ray-traced hits (Slang
        // vk::RawBufferLoad). Non-zero only on a device with ray tracing, for Vertex, Index and VertexStorage buffers.
        [[nodiscard]] virtual std::uint64_t GetBufferDeviceAddress(BufferHandle) const { return 0; }
        // Bindless textures. Zero capacity means the device has no table and pipelines must bind textures to
        // slots. A registration takes one table slot and returns its index (InvalidBindlessIndex when the table is
        // full or the texture is not an initialized, sampled-only texture). Release every slot before destroying its
        // texture; the device reuses a released slot only after work submitted while it was registered completes.
        // The device's memory budget, or nullopt when the device cannot report it.
        [[nodiscard]] virtual std::optional<DeviceMemoryBudget> GetMemoryBudget() const { return std::nullopt; }
        [[nodiscard]] virtual std::uint32_t BindlessTextureCapacity() const noexcept { return 0; }
        [[nodiscard]] virtual std::uint32_t RegisterBindlessTexture(TextureHandle, SamplerHandle) { return InvalidBindlessIndex; }
        virtual void ReleaseBindlessTexture(std::uint32_t) {}
        // Render threads. A device that supports one lets a single thread record, submit and present frames while
        // others keep using it: SetRecordingThread names that thread (an empty id clears it). Meanwhile buffer and
        // texture updates and resource destruction requested from other threads wait, and the next frame to begin
        // applies them in request order, before anything it records. Resource creation stays immediate.
        [[nodiscard]] virtual bool SupportsRecordingThread() const noexcept { return false; }
        // Submission serials, for reusing memory the GPU may still read. Work that was submitted, or is being
        // recorded, when PendingSubmission() returned n has finished once CompletedSubmission() reaches n. Devices whose
        // updates are implicitly ordered with earlier GPU reads report 0 for both.
        [[nodiscard]] virtual std::uint64_t PendingSubmission() const noexcept { return 0; }
        [[nodiscard]] virtual std::uint64_t CompletedSubmission() const noexcept { return 0; }
        virtual void SetRecordingThread(std::thread::id) {}
        [[nodiscard]] virtual RenderDeviceTimingStats GetTimingStats(std::string_view submissionLabel = {}) const
        {
            (void)submissionLabel;
            return {};
        }
    };

    class IShaderCompiler
    {
    public:
        virtual ~IShaderCompiler() = default;
    };
}
