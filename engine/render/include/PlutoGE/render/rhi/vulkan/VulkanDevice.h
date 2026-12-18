#pragma once

#include "PlutoGE/render/rhi/RenderDevice.h"

#include <volk.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace PlutoGE::render::rhi::vulkan
{
    struct VulkanEditorContext
    {
        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        std::uint32_t queueFamily = 0;
        VkQueue queue = VK_NULL_HANDLE;
        VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;
        std::uint32_t imageCount = 0;
    };

    // A swapchain presented together with a host swapchain (detached editor
    // windows). Presenting several windowed swapchains in separate calls makes
    // drivers serialise each present against vblank; one submission and one
    // vkQueuePresentKHR for every window does not.
    struct VulkanJoinedPresentation
    {
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        std::uint32_t imageIndex = 0;
        VkSemaphore acquired = VK_NULL_HANDLE; // Waited at colour attachment output.
        VkSemaphore rendered = VK_NULL_HANDLE; // Signalled by the host submission, waited by present.
        VkResult result = VK_SUCCESS;          // This swapchain's present result.
    };

    struct VulkanJoinedPresenter
    {
        // Records joined images into the host presentation command buffer after
        // its overlay, appending one entry per acquired image.
        std::function<void(VkCommandBuffer, std::vector<VulkanJoinedPresentation> &)> record;
        // Receives the recorded entries with their results after presentation.
        std::function<void(const std::vector<VulkanJoinedPresentation> &)> presented;
    };

    class VulkanRecorder;
    class VulkanCommandContext;
    class VulkanSegmentContext;
    class VulkanAsyncComputeContext;
    class VulkanSwapchain;

    // Initial off-screen Vulkan implementation. Submission is deliberately
    // synchronous until the swapchain/frame-in-flight layer is introduced.
    class VulkanDevice final : public IRenderDevice
    {
    public:
        VulkanDevice();
        explicit VulkanDevice(const SwapchainDescriptor &presentation);
        ~VulkanDevice() override;
        VulkanDevice(const VulkanDevice &) = delete;
        VulkanDevice &operator=(const VulkanDevice &) = delete;

        [[nodiscard]] GraphicsApi GetApi() const noexcept override { return GraphicsApi::Vulkan; }
        [[nodiscard]] bool SupportsSampledFormat(Format format) const noexcept override;
        [[nodiscard]] bool UsesZeroToOneClipDepth() const noexcept override { return true; }
        [[nodiscard]] TemporalUpscalerSupport GetTemporalUpscalerSupport(TemporalUpscaler) const override;
        [[nodiscard]] std::string GetTemporalUpscalerFailureReason(TemporalUpscaler) const override;
        [[nodiscard]] Extent2D GetOptimalRenderSize(const TemporalUpscalerOptions &options,
                                                    Extent2D outputSize) const override;
        [[nodiscard]] std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDescriptor &descriptor) override;
        [[nodiscard]] BufferHandle CreateBuffer(const BufferDescriptor &, std::span<const std::byte> = {}) override;
        [[nodiscard]] TextureHandle CreateTexture(const TextureDescriptor &, std::span<const std::byte> = {}) override;
        bool UpdateTexture(TextureHandle texture, const TextureRegion &region, std::span<const std::byte> data) override;
        bool WriteTextureRows(TextureHandle texture, std::uint32_t firstRow, std::uint32_t rowCount,
                              std::span<const std::byte> rows) override;
        bool WriteTextureLayerRows(TextureHandle texture, std::uint32_t layer, std::uint32_t firstRow, std::uint32_t rowCount,
                                   std::span<const std::byte> rows) override;
        [[nodiscard]] SamplerHandle CreateSampler(const SamplerDescriptor &) override;
        [[nodiscard]] PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDescriptor &) override;
        [[nodiscard]] bool IsPipelineReady(PipelineHandle) const override;
        [[nodiscard]] PipelineHandle CreateComputePipeline(const ComputePipelineDescriptor &) override;
        void UpdateBuffer(BufferHandle, std::size_t, std::span<const std::byte>) override;
        void DestroyBuffer(BufferHandle) override;
        void DestroyTexture(TextureHandle) override;
        [[nodiscard]] std::vector<float> ReadTextureRgbaFloat(TextureHandle texture) override;
        void DestroySampler(SamplerHandle) override;
        void DestroyPipeline(PipelineHandle) override;
        [[nodiscard]] ICommandContext &GetImmediateContext() override;
        bool EvaluateTemporalUpscaler(const TemporalUpscalerOptions &options,
                                      const TemporalUpscalerFrame &frame) override;
        void ReleaseTemporalUpscalerContext(std::uint64_t contextId) override;
        [[nodiscard]] RenderDeviceTimingStats GetTimingStats(std::string_view submissionLabel = {}) const override;
        [[nodiscard]] bool SupportsRecordingThread() const noexcept override;
        void SetRecordingThread(std::thread::id thread) override;
        [[nodiscard]] std::uint64_t PendingSubmission() const noexcept override;
        [[nodiscard]] std::uint64_t CompletedSubmission() const noexcept override;
        [[nodiscard]] std::uint32_t BindlessTextureCapacity() const noexcept override;
        [[nodiscard]] std::uint32_t RegisterBindlessTexture(TextureHandle texture, SamplerHandle sampler) override;
        void ReleaseBindlessTexture(std::uint32_t index) override;
        [[nodiscard]] RayTracingSupport GetRayTracingSupport() const override;
        [[nodiscard]] std::uint64_t GetBufferDeviceAddress(BufferHandle buffer) const override;
        [[nodiscard]] std::optional<DeviceMemoryBudget> GetMemoryBudget() const override;
        [[nodiscard]] AccelerationStructureHandle CreateBottomLevelAccelerationStructure(
            const BottomLevelAccelerationStructureDescriptor &descriptor) override;
        [[nodiscard]] AccelerationStructureHandle CreateTopLevelAccelerationStructure(
            const TopLevelAccelerationStructureDescriptor &descriptor) override;
        void DestroyAccelerationStructure(AccelerationStructureHandle structure) override;

        // Test/editor migration bridge. Pixels are returned in RGBA8 order.
        [[nodiscard]] std::vector<std::byte> ReadTextureRgba8(TextureHandle texture);
        // Enqueues a readback without waiting and returns the newest completed
        // previous readback, if one is available. Intended for buffered editor
        // presentation where retaining the previous frame is acceptable.
        [[nodiscard]] std::optional<std::vector<std::byte>> ReadTextureRgba8Buffered(TextureHandle texture);
        [[nodiscard]] const std::string &GetDeviceName() const noexcept;
        [[nodiscard]] std::optional<VulkanEditorContext> GetEditorContext(const ISwapchain &swapchain) const noexcept;
        // The instance, device and queue for presenting another window (no swapchain fields). Empty when the device
        // was created without a window, because the instance then lacks surface extensions.
        [[nodiscard]] std::optional<VulkanEditorContext> GetPresentationContext() const noexcept;
        // Code outside the device that submits or presents on the shared queue, or waits for the device to idle,
        // must hold this lock. Uploads and the async-compute queue take it from other threads.
        [[nodiscard]] std::unique_lock<std::recursive_mutex> LockQueue() const;
        [[nodiscard]] VkImageView GetTextureImageView(TextureHandle texture) const noexcept;
        void PrepareTextureForEditorSampling(void *nativeCommandContext, TextureHandle texture);
        // Returns false when the swapchain does not belong to this device.
        bool SetJoinedPresenter(ISwapchain &swapchain, VulkanJoinedPresenter presenter);

    private:
        TextureHandle CreateTextureArray(const TextureDescriptor &descriptor, std::span<const std::byte> data);
        [[nodiscard]] bool DefersToRecordingThread() const;
        void Defer(std::function<void()> work);

        friend class VulkanRecorder;
        friend class VulkanCommandContext;
        friend class VulkanSegmentContext;
        friend class VulkanAsyncComputeContext;
        friend class VulkanSwapchain;
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
