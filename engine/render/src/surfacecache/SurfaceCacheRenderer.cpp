#include "SurfaceCacheRenderer.h"

#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/SurfaceCacheConfig.h"

#include <array>
#include <cstddef>

namespace PlutoGE::render
{
    namespace
    {
        // Mirrors SurfaceCacheDebugParameters in SurfaceCacheDebug.slang.
        struct alignas(16) SurfaceCacheDebugParameters
        {
            glm::mat4 inverseViewProjection{1.0f};
            glm::uvec4 view{0u};  // x the view (PLUTO_DDGI_VIEW_SURFACE_CACHE_*), y flipped Y, z zero-to-one depth
            glm::vec4 lookup{0.0f}; // x threshold, y exposure
        };
        static_assert(sizeof(SurfaceCacheDebugParameters) == 96);

        // The view numbers the shader switches on, in DebugView order.
        constexpr std::array<std::uint32_t, 3> DebugViewCodes{PLUTO_DDGI_VIEW_SURFACE_CACHE_ATLAS,
                                                              PLUTO_DDGI_VIEW_SURFACE_CACHE_COVERAGE,
                                                              PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE};
    }

    bool SurfaceCacheRenderer::Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
    {
        Shutdown();
        if (shaders.scene.captureVertex.spirv.empty() || shaders.scene.captureFragment.spirv.empty() ||
            shaders.lighting.lighting.spirv.empty())
            return false;
        SurfaceCacheLighting::Settings lighting;
        if (!m_scene.Initialize(device, shaders.scene) || !m_lighting.Initialize(device, shaders.lighting, lighting))
        {
            Shutdown();
            return false;
        }
        m_grid.Initialize(device);
        m_uniforms.Initialize(device, "Surface cache lookup");
        m_debugUniforms.Initialize(device, "Surface cache debug view");

        rhi::SamplerDescriptor point;
        point.linearFiltering = false;
        point.repeat = false;
        point.debugName = "Surface cache lookup";
        m_pointSampler = rhi::Sampler(device, device.CreateSampler(point));
        rhi::TextureDescriptor placeholder{1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "Surface cache lookup placeholder"};
        placeholder.mipLevels = 1;
        const std::array<std::uint8_t, 4> black{};
        m_placeholderTexture = rhi::Texture(device, device.CreateTexture(placeholder, std::as_bytes(std::span(black))));
        const std::array<std::uint32_t, 4> empty{};
        m_placeholderBuffer = rhi::Buffer(device, device.CreateBuffer({sizeof(empty), rhi::BufferUsage::Storage,
                                                                       "Surface cache lookup placeholder"},
                                                                      std::as_bytes(std::span(empty))));
        if (!m_pointSampler || !m_placeholderTexture || !m_placeholderBuffer)
        {
            Shutdown();
            return false;
        }

        if (HasShader(shaders.debug))
        {
            rhi::GraphicsPipelineDescriptor descriptor;
            descriptor.vertexShader = shaders.debug.vertex;
            descriptor.fragmentShader = shaders.debug.fragment;
            descriptor.colorFormat = rhi::Format::R16G16B16A16Float;
            descriptor.depthFormat = rhi::Format::Undefined;
            descriptor.cullMode = rhi::CullMode::None;
            descriptor.depthTest = descriptor.depthWrite = false;
            descriptor.debugName = "Surface cache debug view";
            descriptor.resourceBindings.push_back({0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
            for (std::uint32_t slot = 1; slot <= 3; ++slot)
                descriptor.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
            SurfaceCacheBinding::Describe(descriptor.resourceBindings, rhi::ShaderStageMask::Fragment);
            m_debugPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(descriptor));
        }
        m_device = &device;
        return true;
    }

    void SurfaceCacheRenderer::Shutdown()
    {
        m_debugTarget.Reset();
        m_debugPipeline.Reset();
        m_placeholderBuffer.Reset();
        m_placeholderTexture.Reset();
        m_pointSampler.Reset();
        m_uniforms.Reset();
        m_debugUniforms.Reset();
        m_grid.Shutdown();
        m_lighting.Shutdown();
        m_scene.Shutdown();
        m_lookup = {};
        m_stats = {};
        m_device = nullptr;
    }

    void SurfaceCacheRenderer::Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws, glm::vec3 camera,
                                      const Settings &settings, const SurfaceCacheLightingInputs &inputs)
    {
        m_lookup = {};
        if (!m_device)
            return;
        m_uniforms.BeginFrame();
        m_debugUniforms.BeginFrame();
        if (!(m_scene.GetSettings() == settings.scene))
            m_scene.SetSettings(settings.scene);
        m_lighting.SetSettings(settings.lighting);
        commands.BeginGpuScope("RHI Surface Cache / Capture");
        m_scene.Update(commands, draws, camera);
        commands.EndGpuScope();
        commands.BeginGpuScope("RHI Surface Cache / Lighting");
        m_lighting.Update(commands, m_scene, inputs);
        commands.EndGpuScope();
        m_grid.Update(m_scene, camera, settings.grid);
        const auto &contents = m_grid.Contents();
        m_stats.scene = m_scene.FrameStats();
        m_stats.lighting = m_lighting.FrameStats();
        m_stats.gridObjects = contents.objects.size();
        m_stats.busiestChunk = contents.busiestChunk;
        m_lookup.radiance = m_lighting.Radiance();
        m_lookup.depth = m_scene.Depth();
        m_lookup.emission = m_scene.Emission();
        m_lookup.objects = m_grid.Objects();
        m_lookup.grid = m_grid.Data();
        m_lookup.layout = contents.layout;
        m_lookup.objectCount = static_cast<std::uint32_t>(contents.objects.size());
        m_lookup.atlasSize = m_scene.Residency().GetSettings().atlasSize;
        if (m_lookup.objectCount == 0)
            m_lookup = {};
    }

    void SurfaceCacheRenderer::Disable() noexcept
    {
        // Starts the frame as Update does (its uniforms included): call one of the two per frame.
        m_uniforms.BeginFrame();
        m_debugUniforms.BeginFrame();
        m_lookup = {};
        m_stats = {};
    }

    void SurfaceCacheRenderer::BindLookup(rhi::ICommandContext &commands)
    {
        if (!m_device)
            return;
        const auto parameters = SurfaceCacheBinding::Upload(m_uniforms, m_lookup);
        SurfaceCacheBinding::Bind(commands, parameters, m_lookup, m_pointSampler.Get(), m_placeholderTexture.Get(),
                                  m_placeholderBuffer.Get());
    }

    rhi::TextureHandle SurfaceCacheRenderer::DrawDebug(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                                       rhi::TextureHandle scene, DebugView debugView, float threshold,
                                                       float exposure)
    {
        if (!m_device || !m_debugPipeline || !scene || !view.depth || !view.normal || view.width == 0 || view.height == 0)
            return scene;
        // Ensure reports whether it created the target; the target itself says whether it exists.
        m_debugTarget.Ensure(*m_device, {view.width, view.height, rhi::Format::R16G16B16A16Float,
                                         rhi::TextureUsage::ColorAttachment, "Surface cache debug view", true});
        if (!m_debugTarget.Get())
            return scene;
        SurfaceCacheDebugParameters parameters;
        parameters.inverseViewProjection = view.inverseViewProjection;
        parameters.view = {DebugViewCodes[static_cast<std::size_t>(debugView)], view.flipY ? 1u : 0u,
                           view.zeroToOneDepth ? 1u : 0u, 0u};
        parameters.lookup = {threshold, exposure, 0.0f, 0.0f};
        const auto uniforms = m_debugUniforms.Push(parameters);
        const auto lookup = SurfaceCacheBinding::Upload(m_uniforms, m_lookup);
        rhi::RenderingInfo info;
        info.colorAttachments = {m_debugTarget.Get()};
        info.width = view.width;
        info.height = view.height;
        info.clearColor = info.clearDepth = false;
        commands.BeginRendering(info);
        commands.BindPipeline(m_debugPipeline.Get());
        commands.BindUniformBuffer(0, uniforms);
        commands.BindTexture(1, scene, view.pointSampler);
        commands.BindTexture(2, view.depth, view.pointSampler);
        commands.BindTexture(3, view.normal, view.pointSampler);
        SurfaceCacheBinding::Bind(commands, lookup, m_lookup, m_pointSampler.Get(), m_placeholderTexture.Get(),
                                  m_placeholderBuffer.Get());
        commands.Draw(3);
        commands.EndRendering();
        return m_debugTarget.Get();
    }
}
