#include "BakedCapturePrefilter.h"

#include <algorithm>
#include <bit>

namespace PlutoGE::render
{
    namespace
    {
        // ReflectionCapturePrefilter.slang bindings and group size, shared with RealtimeReflectionCaptures.
        constexpr std::uint32_t ParametersSlot = 0, SourceSlot = 1, TargetSlot = 2, GroupSize = 8;
        // IblPrefilter.h BuildIblPrefilterAtlas's GGX sample count.
        constexpr std::uint32_t Samples = 128;

        struct alignas(16) PrefilterParameters
        {
            glm::uvec4 capture{0u}; // x resolution, y level, z max level, w samples
        };
    }

    BakedCapturePrefilter::BakedCapturePrefilter(rhi::IRenderDevice &device,
                                                 const rhi::ComputePipelineDescriptor::ShaderCode &prefilter)
        : m_device(device)
    {
        if (prefilter.spirv.empty())
            return;
        m_prefilter = CreateScreenSpaceComputePipeline(device, prefilter, {.textures = {SourceSlot}, .storageImages = {TargetSlot}},
                                                       "Baked reflection capture prefilter");
        m_sampler = rhi::Sampler(device, device.CreateSampler({false, false, "Baked reflection capture face sampler"}));
        m_uniforms.Initialize(device, "Baked reflection capture parameters");
    }

    rhi::Texture BakedCapturePrefilter::Prefilter(rhi::ICommandContext &commands, std::span<const float> faces,
                                                  std::uint32_t resolution)
    {
        if (!IsValid() || !std::has_single_bit(resolution) ||
            faces.size() != static_cast<std::size_t>(resolution) * resolution * 24)
            return {};
        // The faces only live until the recording executes: the device retires a destroyed texture after the GPU
        // finishes the submissions that use it.
        const rhi::Texture source(m_device, m_device.CreateTexture(
            {.width = resolution, .height = resolution * 6, .format = rhi::Format::R32G32B32A32Float,
             .debugName = "Baked reflection capture faces", .sampled = true, .mipLevels = 1},
            std::as_bytes(faces)));
        rhi::Texture atlas(m_device, m_device.CreateTexture(
            {.width = resolution * 2, .height = resolution * 6, .format = rhi::Format::R16G16B16A16Float,
             .debugName = "Baked reflection capture atlas", .sampled = true, .storage = true, .mipLevels = 1}));
        const auto maxLevel = static_cast<std::uint32_t>(std::bit_width(resolution) - 1);
        commands.BindPipeline(m_prefilter.Get());
        commands.BindTexture(SourceSlot, source.Get(), m_sampler.Get());
        commands.BindStorageImage(TargetSlot, atlas.Get());
        for (std::uint32_t level = 0; level <= maxLevel; ++level)
        {
            const std::uint32_t size = std::max(resolution >> level, 1u);
            commands.BindUniformBuffer(ParametersSlot, m_uniforms.Push(PrefilterParameters{{resolution, level, maxLevel, Samples}}));
            commands.Dispatch((size + GroupSize - 1) / GroupSize, (size * 6 + GroupSize - 1) / GroupSize, 1);
        }
        return atlas;
    }
}
