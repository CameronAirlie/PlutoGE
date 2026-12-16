#include "AtmosphereLuts.h"

#include "../PostProcessParameterBlock.h"
#include "PlutoGE/render/AtmosphereConfig.h"

namespace PlutoGE::render
{
    namespace
    {
        constexpr std::array<const char *, AtmosphereLuts::PassCount> kNames{
            "Atmosphere transmittance", "Atmosphere multiple scattering", "Atmosphere sky view",
            "Atmosphere aerial perspective"};

        struct TableSize
        {
            std::uint32_t width, height;
        };
        constexpr std::array<TableSize, AtmosphereLuts::PassCount> kSizes{{
            {PLUTO_ATMOSPHERE_TRANSMITTANCE_WIDTH, PLUTO_ATMOSPHERE_TRANSMITTANCE_HEIGHT},
            {PLUTO_ATMOSPHERE_MULTI_SCATTERING_SIZE, PLUTO_ATMOSPHERE_MULTI_SCATTERING_SIZE},
            {PLUTO_ATMOSPHERE_SKY_VIEW_WIDTH, PLUTO_ATMOSPHERE_SKY_VIEW_HEIGHT},
            {PLUTO_ATMOSPHERE_AP_SIZE * PLUTO_ATMOSPHERE_AP_SLICES, PLUTO_ATMOSPHERE_AP_SIZE},
        }};
        constexpr auto kFormat = rhi::Format::R16G16B16A16Float;
    }

    bool AtmosphereLuts::Initialize(rhi::IRenderDevice &device, const ShaderCode &vertex,
                                    std::span<const ShaderCode, PassCount> fragments)
    {
        if (vertex.spirv.empty())
            return false;
        for (const auto &fragment : fragments)
            if (fragment.spirv.empty())
                return false;
        for (std::size_t pass = 0; pass < PassCount; ++pass)
        {
            rhi::GraphicsPipelineDescriptor descriptor;
            descriptor.vertexShader = vertex;
            descriptor.fragmentShader = fragments[pass];
            descriptor.colorFormats = {kFormat};
            descriptor.depthFormat = rhi::Format::Undefined;
            descriptor.depthTest = descriptor.depthWrite = false;
            descriptor.cullMode = rhi::CullMode::None;
            descriptor.resourceBindings = {{0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment}};
            // Every pass after the first reads the transmittance and multiple-scattering tables.
            if (pass != Transmittance)
                for (const std::uint32_t slot : {PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT, PLUTO_ATMOSPHERE_MULTI_SCATTERING_SLOT})
                    descriptor.resourceBindings.push_back(
                        {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
            descriptor.debugName = kNames[pass];
            m_pipelines[pass] = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(descriptor));
            m_tables[pass] = rhi::Texture(device, device.CreateTexture(
                {kSizes[pass].width, kSizes[pass].height, kFormat, rhi::TextureUsage::ColorAttachment, kNames[pass], true}));
            if (!m_pipelines[pass] || !m_tables[pass])
            {
                Shutdown();
                return false;
            }
        }
        m_parameters = rhi::Buffer(device, device.CreateBuffer(
            {sizeof(BasicPostProcessParameters), rhi::BufferUsage::Uniform, "Atmosphere LUT parameters"}));
        if (!m_parameters)
        {
            Shutdown();
            return false;
        }
        m_device = &device;
        m_mediumValid = false;
        return true;
    }

    void AtmosphereLuts::Record(rhi::ICommandContext &commands, std::span<const std::byte> block,
                                const std::array<glm::vec4, 4> &medium, rhi::SamplerHandle sampler,
                                rhi::TextureHandle fallback)
    {
        if (!m_device)
            return;
        m_device->UpdateBuffer(m_parameters.Get(), 0, block);
        const auto draw = [&](Pass pass)
        {
            rhi::RenderingInfo info;
            info.colorAttachments = {m_tables[pass].Get()};
            info.width = kSizes[pass].width;
            info.height = kSizes[pass].height;
            info.clearDepth = false;
            commands.BeginRendering(info);
            commands.BindPipeline(m_pipelines[pass].Get());
            commands.BindUniformBuffer(0, m_parameters.Get());
            if (pass != Transmittance)
            {
                commands.BindTexture(PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT, m_tables[Transmittance].Get(), sampler);
                commands.BindTexture(PLUTO_ATMOSPHERE_MULTI_SCATTERING_SLOT,
                                     pass == MultipleScattering ? fallback : m_tables[MultipleScattering].Get(), sampler);
            }
            commands.Draw(3);
            commands.EndRendering();
        };
        if (!m_mediumValid || medium != m_medium)
        {
            draw(Transmittance);
            draw(MultipleScattering);
            m_medium = medium;
            m_mediumValid = true;
        }
        draw(SkyView);
        draw(AerialPerspective);
    }

    void AtmosphereLuts::Shutdown()
    {
        for (auto &pipeline : m_pipelines)
            pipeline.Reset();
        for (auto &table : m_tables)
            table.Reset();
        m_parameters.Reset();
        m_device = nullptr;
        m_mediumValid = false;
    }
}
