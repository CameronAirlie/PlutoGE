#include "RayTracedReflections.h"
#include "RayTracedLighting.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/DdgiConfig.h"

#include <algorithm>
#include <cmath>

namespace PlutoGE::render
{
    namespace
    {
        // RayTracedReflections.slang bindings; the traced scene's are RayTracedSceneBinding's (5 and 6).
        constexpr std::uint32_t PassSlot = 0, EnvironmentSlot = 1, RayImageSlot = 2, RadianceImageSlot = 3,
                                LightingSlot = 4, GuideSlot = 7, DepthSlot = 8, SkyAtlasSlot = 13;
        // traceMain's group size.
        constexpr std::uint32_t GroupSize = 8;

        // Mirrors RayTracedReflectionEnvironment in RayTracedReflections.slang.
        struct alignas(16) RayTracedReflectionEnvironment
        {
            std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> physicalSkyParameters{};
            glm::vec4 physicalSkySettings{0.0f};
            glm::vec4 ambient{0.0f};
            CloudOcclusionParameters clouds{};
        };
    }

    bool RayTracedReflections::Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
    {
        m_textured = false;
        m_pipeline.Reset();
        if (!HasShader(shaders.trace) || !device.GetRayTracingSupport().supported)
            return false;
        const auto describe = [](const ScreenSpaceShaderCode &shader, const char *name)
        {
            rhi::ComputePipelineDescriptor descriptor;
            descriptor.computeShader = shader;
            descriptor.debugName = name;
            const auto bind = [&](std::uint32_t slot, std::uint32_t binding, rhi::ResourceBindingType type)
            { descriptor.resourceBindings.push_back({slot, 0, binding, type, rhi::ShaderStageMask::Compute}); };
            for (const auto slot : {PassSlot, EnvironmentSlot, LightingSlot})
                bind(slot, slot, rhi::ResourceBindingType::UniformBuffer);
            for (const auto slot : {RayImageSlot, RadianceImageSlot})
                bind(slot, slot, rhi::ResourceBindingType::StorageImage);
            for (const auto slot : {GuideSlot, DepthSlot, SkyAtlasSlot})
                bind(slot, slot, rhi::ResourceBindingType::SampledTexture);
            // The DDGI volume, at DDGIForward.slang's bindings.
            bind(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, PLUTO_DDGI_FORWARD_PARAMETERS_BINDING,
                 rhi::ResourceBindingType::UniformBuffer);
            bind(PLUTO_DDGI_FORWARD_STATE_BINDING, PLUTO_DDGI_FORWARD_STATE_BINDING, rhi::ResourceBindingType::SampledTexture);
            bind(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING,
                 rhi::ResourceBindingType::SampledTexture);
            bind(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, PLUTO_DDGI_FORWARD_DISTANCE_BINDING,
                 rhi::ResourceBindingType::SampledTexture);
            RayTracedSceneBinding::Describe(descriptor);
            return descriptor;
        };
        // The textured trace where the device can run it; the plain one when it cannot, or its pipeline fails.
        if (HasShader(shaders.texturedTrace) && device.GetRayTracingSupport().texturedHits)
        {
            auto descriptor = describe(shaders.texturedTrace, "Ray-traced reflections (textured hits)");
            descriptor.bindlessTextures = true;
            m_pipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptor));
            m_textured = static_cast<bool>(m_pipeline);
        }
        if (!m_pipeline)
            m_pipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(describe(shaders.trace,
                                                                                             "Ray-traced reflections")));
        m_passUniforms.Initialize(device, "Ray-traced reflection parameters");
        m_environmentUniforms.Initialize(device, "Ray-traced reflection environment");
        m_lightingUniforms.Initialize(device, "Ray-traced reflection lighting");
        m_device = &device;
        return Available();
    }

    const char *RayTracedReflections::SkipReason(const RayTracingScene &scene,
                                                 const Environment &environment) const noexcept
    {
        if (!Available()) return "Unavailable: no ray query support or trace shader";
        if (!scene.TopLevel() || scene.InstanceCount() == 0) return "Skipped: traced scene is empty";
        if (!environment.ddgi.Valid()) return "Skipped: no DDGI lookup or placeholder";
        return nullptr;
    }

    void RayTracedReflections::Prepare(const Settings &settings, const RayTracingScene &scene,
                                       const BasicLighting &lighting, const Environment &environment) noexcept
    {
        m_settings = settings;
        m_scene = &scene;
        m_lighting = &lighting;
        m_environment = environment;
    }

    bool RayTracedReflections::Trace(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                     const ReflectionRayTrace &trace)
    {
        if (!m_scene || !m_lighting || SkipReason(*m_scene, m_environment) || !trace.guide ||
            !trace.rays || !trace.radiance || trace.width == 0 || trace.height == 0 || view.height == 0)
            return false;
        const auto &environment = m_environment;
        m_passUniforms.BeginFrame();
        m_environmentUniforms.BeginFrame();
        m_lightingUniforms.BeginFrame();

        // Lanes: SSRStochastic.slang's, and 7 (RayTracedReflections.slang).
        auto parameters = trace.parameters;
        // The vertical angle one full-resolution pixel spans, from the projection's focal scale.
        const float focal = std::max(std::abs(view.projection[1][1]), 1.e-6f);
        parameters.parameters[7] = {std::max(m_settings.maxDistance, 0.0f),
                                    2.0f / (focal * static_cast<float>(view.height)), 0.0f, 0.0f};
        const auto passBuffer = m_passUniforms.Push(parameters);

        RayTracedReflectionEnvironment packed;
        packed.physicalSkyParameters = environment.skyParameters;
        packed.physicalSkySettings = {environment.physicalSky ? 1.0f : 0.0f, std::max(environment.skyExposure, 0.0f),
                                      1.0f, environment.physicalSky && environment.skyAtlasFilled ? 1.0f : 0.0f};
        packed.ambient = {std::max(environment.ambientIntensity, 0.0f), 0.0f, 0.0f, 0.0f};
        packed.clouds = environment.clouds;
        const auto environmentBuffer = m_environmentUniforms.Push(packed);
        const auto lightingBuffer = m_lightingUniforms.Push(PackRayTracedLighting(*m_lighting));

        commands.BindPipeline(m_pipeline.Get());
        RayTracedSceneBinding::Bind(commands, *m_scene);
        commands.BindUniformBuffer(PassSlot, passBuffer);
        commands.BindUniformBuffer(EnvironmentSlot, environmentBuffer);
        commands.BindUniformBuffer(LightingSlot, lightingBuffer);
        commands.BindStorageImage(RayImageSlot, trace.rays);
        commands.BindStorageImage(RadianceImageSlot, trace.radiance);
        commands.BindTexture(GuideSlot, trace.guide, view.pointSampler);
        commands.BindTexture(DepthSlot, view.depth, view.pointSampler);
        commands.BindTexture(SkyAtlasSlot, environment.skyAtlas, view.linearSampler);
        const auto &ddgi = environment.ddgi;
        commands.BindUniformBuffer(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, ddgi.parameters);
        commands.BindTexture(PLUTO_DDGI_FORWARD_STATE_BINDING, ddgi.states, ddgi.pointSampler);
        commands.BindTexture(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, ddgi.irradiance, ddgi.linearSampler);
        commands.BindTexture(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, ddgi.distance, ddgi.linearSampler);
        commands.Dispatch((trace.width + GroupSize - 1) / GroupSize, (trace.height + GroupSize - 1) / GroupSize, 1);
        return true;
    }
}
