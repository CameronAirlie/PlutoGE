// Stand-in selection (PipelineStandIns.h): which compiled pipeline a draw binds while its own variant compiles.
#include "PlutoGE/render/PipelineStandIns.h"

#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace
{
    using namespace PlutoGE::render;

    class FakeContext final : public rhi::ICommandContext
    {
    public:
        void BeginRendering(const rhi::RenderingInfo &) override {}
        void EndRendering() override {}
        void SetViewport(const rhi::Viewport &) override {}
        void SetScissor(const rhi::Scissor &) override {}
        void BindPipeline(rhi::PipelineHandle) override {}
        void BindVertexBuffer(rhi::BufferHandle, std::size_t) override {}
        void BindIndexBuffer(rhi::BufferHandle, rhi::Format, std::size_t) override {}
        void BindUniformBuffer(std::uint32_t, rhi::BufferHandle) override {}
        void BindTexture(std::uint32_t, rhi::TextureHandle, rhi::SamplerHandle) override {}
        void Draw(std::uint32_t, std::uint32_t) override {}
        void DrawIndexed(std::uint32_t, std::uint32_t, std::int32_t) override {}
    };

    // A device whose pipelines are compiling until the test says otherwise.
    class FakeDevice final : public rhi::IRenderDevice
    {
    public:
        rhi::GraphicsApi GetApi() const noexcept override { return rhi::GraphicsApi::Vulkan; }
        std::unique_ptr<rhi::ISwapchain> CreateSwapchain(const rhi::SwapchainDescriptor &) override { return {}; }
        rhi::BufferHandle CreateBuffer(const rhi::BufferDescriptor &, std::span<const std::byte>) override { return {}; }
        rhi::TextureHandle CreateTexture(const rhi::TextureDescriptor &, std::span<const std::byte>) override { return {}; }
        rhi::SamplerHandle CreateSampler(const rhi::SamplerDescriptor &) override { return {}; }
        rhi::PipelineHandle CreateGraphicsPipeline(const rhi::GraphicsPipelineDescriptor &) override { return {}; }
        void UpdateBuffer(rhi::BufferHandle, std::size_t, std::span<const std::byte>) override {}
        void DestroyBuffer(rhi::BufferHandle) override {}
        void DestroyTexture(rhi::TextureHandle) override {}
        void DestroySampler(rhi::SamplerHandle) override {}
        void DestroyPipeline(rhi::PipelineHandle) override {}
        rhi::ICommandContext &GetImmediateContext() override { return context; }
        bool IsPipelineReady(rhi::PipelineHandle pipeline) const override
        {
            ++readyQueries;
            return !compiling.contains(pipeline.index);
        }

        std::set<std::uint32_t> compiling;
        mutable int readyQueries = 0;
        FakeContext context;
    };

    struct FakePipeline
    {
        rhi::PipelineHandle handle;
        [[nodiscard]] rhi::PipelineHandle Get() const noexcept { return handle; }
    };

    // Keys as the renderer's bindless cache packs them: state in bits 0-7, optimisations in 8-15, features above.
    constexpr std::uint64_t Key(std::uint32_t state, std::uint32_t optimisations, std::uint32_t features)
    {
        return std::uint64_t(state) | (std::uint64_t(optimisations) << 8) | (std::uint64_t(features) << 32);
    }
    PipelineVariantTraits Traits(std::uint64_t key)
    {
        return {.state = key & 0xFFu, .features = key >> 32, .optimisations = static_cast<std::uint32_t>((key >> 8) & 0xFFu)};
    }

    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    rhi::PipelineHandle Handle(std::uint32_t index) { return {index, 1}; }
}

int main()
{
    try
    {
        // The rule itself.
        const PipelineVariantTraits wanted{.state = 1, .structure = 7, .features = 0b0101, .optimisations = 0b10};
        Require(PipelineVariantTraits{.state = 1, .structure = 7, .features = 0b1111}.CanStandInFor(wanted),
                "More features and fewer optimisations stand in");
        Require(!PipelineVariantTraits{.state = 1, .structure = 7, .features = 0b0100}.CanStandInFor(wanted),
                "A missing feature never stands in: its path would be compiled out");
        Require(!PipelineVariantTraits{.state = 1, .structure = 7, .features = 0b0101, .optimisations = 0b11}.CanStandInFor(wanted),
                "An optimisation the frame did not choose never stands in: its pass may not run");
        Require(!PipelineVariantTraits{.state = 2, .structure = 7, .features = 0b1111}.CanStandInFor(wanted),
                "Other pipeline state never stands in");
        Require(!PipelineVariantTraits{.state = 1, .structure = 8, .features = 0b1111}.CanStandInFor(wanted),
                "Another graph structure never stands in");

        FakeDevice device;
        std::map<std::uint64_t, FakePipeline> pipelines;
        PipelineStandIns<std::uint64_t> standIns;
        const auto add = [&](std::uint64_t key, std::uint32_t index, bool compiling)
        {
            pipelines[key] = {Handle(index)};
            standIns.Created(Handle(index));
            if (compiling) device.compiling.insert(index);
        };

        // A frame with every feature, then one wanting fewer: the compiled general pipeline draws until its own is done.
        const std::uint64_t general = Key(1, 0, 0b1111), narrow = Key(1, 0b01, 0b0011);
        add(general, 1, false);
        add(narrow, 2, true);
        Require(standIns.Select(device, pipelines, narrow, Handle(2), Traits) == Handle(1), "The compiled superset stands in");
        Require(standIns.StandInCount() == 1, "The stand-in is remembered for the key");

        // A closer compiled variant is preferred over the general one (fewer extra paths); a compiling one is skipped.
        const std::uint64_t closer = Key(1, 0, 0b0111), closerCompiling = Key(1, 0, 0b0011);
        add(closer, 3, false);
        add(closerCompiling, 4, true);
        PipelineStandIns<std::uint64_t> fresh;
        fresh.Created(Handle(2));
        fresh.Created(Handle(4));
        Require(fresh.Select(device, pipelines, narrow, Handle(2), Traits) == Handle(3),
                "The cheapest compiled stand-in is chosen, never one still compiling");

        // Once its own compile is done the draw binds it, and the stand-in is forgotten.
        device.compiling.erase(2);
        Require(standIns.Select(device, pipelines, narrow, Handle(2), Traits) == Handle(2), "A compiled variant binds itself");
        Require(standIns.StandInCount() == 0, "The stand-in is dropped once the variant compiled");

        // Nothing compiled can stand in (a feature the frame newly needs): the draw binds its own and waits for it.
        const std::uint64_t needsMore = Key(2, 0, 0b1);
        add(needsMore, 5, true);
        Require(standIns.Select(device, pipelines, needsMore, Handle(5), Traits) == Handle(5),
                "Without a stand-in the draw waits for its own pipeline");

        // Steady state: nothing compiling, so selection asks the device nothing.
        device.compiling.clear();
        (void)standIns.Select(device, pipelines, needsMore, Handle(5), Traits);
        device.readyQueries = 0;
        for (int frame = 0; frame < 100; ++frame)
            (void)standIns.Select(device, pipelines, general, Handle(1), Traits);
        Require(device.readyQueries == 0, "Selection costs no device query once every compile is done");

        std::cout << "Pipeline stand-in tests passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
