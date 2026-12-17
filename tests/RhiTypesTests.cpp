#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "rhi/HandleRegistry.h"

#include <atomic>
#include <cassert>
#include <thread>
#include <type_traits>
#include <stdexcept>
#include <vector>

namespace
{
    class FakeContext final : public PlutoGE::render::rhi::ICommandContext
    {
    public:
        void BeginRendering(const PlutoGE::render::rhi::RenderingInfo &) override {}
        void EndRendering() override {}
        void SetViewport(const PlutoGE::render::rhi::Viewport &) override {}
        void SetScissor(const PlutoGE::render::rhi::Scissor &) override {}
        void BindPipeline(PlutoGE::render::rhi::PipelineHandle) override {}
        void BindVertexBuffer(PlutoGE::render::rhi::BufferHandle, std::size_t) override {}
        void BindIndexBuffer(PlutoGE::render::rhi::BufferHandle, PlutoGE::render::rhi::Format, std::size_t) override {}
        void BindUniformBuffer(std::uint32_t, PlutoGE::render::rhi::BufferHandle) override {}
        void BindTexture(std::uint32_t, PlutoGE::render::rhi::TextureHandle, PlutoGE::render::rhi::SamplerHandle) override {}
        void Draw(std::uint32_t, std::uint32_t) override {}
        void DrawIndexed(std::uint32_t, std::uint32_t, std::int32_t) override {}
    };

    class FakeDevice final : public PlutoGE::render::rhi::IRenderDevice
    {
    public:
        PlutoGE::render::rhi::GraphicsApi GetApi() const noexcept override { return PlutoGE::render::rhi::GraphicsApi::Vulkan; }
        std::unique_ptr<PlutoGE::render::rhi::ISwapchain> CreateSwapchain(const PlutoGE::render::rhi::SwapchainDescriptor &) override { return {}; }
        PlutoGE::render::rhi::BufferHandle CreateBuffer(const PlutoGE::render::rhi::BufferDescriptor &, std::span<const std::byte>) override { return {0, 1}; }
        PlutoGE::render::rhi::TextureHandle CreateTexture(const PlutoGE::render::rhi::TextureDescriptor &, std::span<const std::byte>) override { return {0, 1}; }
        PlutoGE::render::rhi::SamplerHandle CreateSampler(const PlutoGE::render::rhi::SamplerDescriptor &) override { return {0, 1}; }
        PlutoGE::render::rhi::PipelineHandle CreateGraphicsPipeline(const PlutoGE::render::rhi::GraphicsPipelineDescriptor &) override { return {0, 1}; }
        void UpdateBuffer(PlutoGE::render::rhi::BufferHandle, std::size_t, std::span<const std::byte>) override {}
        void DestroyBuffer(PlutoGE::render::rhi::BufferHandle) override { ++destroyedBuffers; }
        void DestroyTexture(PlutoGE::render::rhi::TextureHandle) override {}
        void DestroySampler(PlutoGE::render::rhi::SamplerHandle) override {}
        void DestroyPipeline(PlutoGE::render::rhi::PipelineHandle) override {}
        PlutoGE::render::rhi::ICommandContext &GetImmediateContext() override { return context; }
        int destroyedBuffers = 0;
        FakeContext context;
    };
}

int main()
{
    using namespace PlutoGE::render::rhi;
    static_assert(std::is_trivially_copyable_v<BufferHandle>);
    static_assert(!std::is_convertible_v<BufferHandle, std::uint32_t>);

    BufferHandle first{3, 1};
    BufferHandle replacement{3, 2};
    assert(first.IsValid());
    assert(first != replacement);
    assert(!BufferHandle{}.IsValid());

    detail::HandleRegistry<BufferHandle, int> registry;
    // Recorded commands cache pointers, not only handles. Growth must preserve
    // resource addresses independently of generation/reuse checks below.
    const auto stableHandle = registry.Insert(123);
    const auto *stablePointer = registry.Get(stableHandle);
    for (int i = 0; i < 4096; ++i) (void)registry.Insert(i);
    if (registry.Get(stableHandle) != stablePointer || *stablePointer != 123)
        throw std::runtime_error("Resource registry growth invalidated a bound resource");
    const auto oldHandle = registry.Insert(42);
    assert(registry.Get(oldHandle) && *registry.Get(oldHandle) == 42);
    assert(registry.Remove(oldHandle) == 42);
    assert(!registry.IsAlive(oldHandle));
    const auto newHandle = registry.Insert(7);
    assert(newHandle.index == oldHandle.index);
    assert(newHandle.generation != oldHandle.generation);
    assert(registry.Get(oldHandle) == nullptr);

    {
        // Parallel recording reads resources while caches create others on another thread.
        detail::HandleRegistry<BufferHandle, int> shared;
        std::vector<BufferHandle> seeded;
        for (int i = 0; i < 1000; ++i) seeded.push_back(shared.Insert(i));
        std::atomic<bool> done{false}, failed{false};
        std::vector<std::thread> readers;
        for (int reader = 0; reader < 2; ++reader)
            readers.emplace_back([&]
            {
                while (!done.load())
                    for (int i = 0; i < 1000; ++i)
                        if (const auto *value = shared.Get(seeded[static_cast<std::size_t>(i)]); !value || *value != i)
                            failed.store(true);
            });
        for (int i = 0; i < 200000; ++i) (void)shared.Insert(i);
        done.store(true);
        for (auto &reader : readers) reader.join();
        if (failed.load())
            throw std::runtime_error("Resource lookups failed while another thread inserted");
        if (shared.Size() != 201000)
            throw std::runtime_error("Concurrent registry lost an insertion");
    }

    FakeDevice device;
    {
        Buffer buffer(device, {4, 2});
        Buffer moved(std::move(buffer));
        assert(!buffer && moved);
    }
    assert(device.destroyedBuffers == 1);

    GraphicsPipelineDescriptor pipeline;
    assert(pipeline.depthCompare == CompareOperation::GreaterOrEqual);
    assert(pipeline.depthTest && pipeline.depthWrite);
    assert(TemporalUpscalerOptions{}.sharpness == 0.25f);
    assert(SamplerDescriptor{}.mipLodBias == 0.0f);
    const auto fallbackSupport = device.GetTemporalUpscalerSupport(TemporalUpscaler::Dlss);
    assert(!fallbackSupport.supported && !fallbackSupport.reason.empty());
    const auto fsrFallbackSupport = device.GetTemporalUpscalerSupport(TemporalUpscaler::Fsr2);
    assert(!fsrFallbackSupport.supported && !fsrFallbackSupport.reason.empty());
    const auto fsr3FallbackSupport = device.GetTemporalUpscalerSupport(TemporalUpscaler::Fsr3);
    assert(!fsr3FallbackSupport.supported && !fsr3FallbackSupport.reason.empty());
    const Extent2D outputSize{1920, 1080};
    assert(device.GetOptimalRenderSize({.technology = TemporalUpscaler::Dlss}, outputSize) == outputSize);
    assert(device.GetOptimalRenderSize({.technology = TemporalUpscaler::Fsr2}, outputSize) == outputSize);
    assert(device.GetOptimalRenderSize({.technology = TemporalUpscaler::Fsr3}, outputSize) == outputSize);
    return 0;
}
