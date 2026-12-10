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
        constexpr rhi::Format ColorFormat = rhi::Format::R16G16B16A16Float;
        // RayTracedReflections.slang bindings; the traced scene's are RayTracedSceneBinding's (5 and 6).
        constexpr std::uint32_t PassSlot = 0, EnvironmentSlot = 1, ColorImageSlot = 2, EnvironmentImageSlot = 3,
                                LightingSlot = 4, DepthSlot = 7, NormalSlot = 8, MaterialSlot = 9, AlbedoSlot = 10,
                                SceneSlot = 11, EnvironmentSpecularSlot = 12, SkyAtlasSlot = 13;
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
            for (const auto slot : {ColorImageSlot, EnvironmentImageSlot})
                bind(slot, slot, rhi::ResourceBindingType::StorageImage);
            for (const auto slot : {DepthSlot, NormalSlot, MaterialSlot, AlbedoSlot, SceneSlot, EnvironmentSpecularSlot,
                                    SkyAtlasSlot})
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

    const char *RayTracedReflections::SkipReason(const ScreenSpaceView &view, const Settings &settings,
                                                 const RayTracingScene &scene, const Environment &environment,
                                                 const ScreenSpaceLighting &input) const noexcept
    {
        if (!Available()) return "Unavailable: no ray query support or trace shader";
        if (settings.intensity <= 0.0f || settings.maxRoughness <= 0.0f) return "Off: zero intensity or max roughness";
        if (!input.color || !input.environmentSpecular) return "Skipped: no scene colour or environment specular";
        if (!scene.TopLevel() || scene.InstanceCount() == 0) return "Skipped: traced scene is empty";
        if (!environment.ddgi.Valid()) return "Skipped: no DDGI lookup or placeholder";
        if (view.width == 0 || view.height == 0) return "Skipped: empty view";
        return nullptr;
    }

    ScreenSpaceLighting RayTracedReflections::Record(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                                     const Settings &settings, const RayTracingScene &scene,
                                                     const BasicLighting &lighting, const Environment &environment,
                                                     const ScreenSpaceLighting &input)
    {
        if (SkipReason(view, settings, scene, environment, input))
            return input;
        m_passUniforms.BeginFrame();
        m_environmentUniforms.BeginFrame();
        m_lightingUniforms.BeginFrame();
        const rhi::TextureDescriptor descriptor{.width = view.width, .height = view.height, .format = ColorFormat,
            .debugName = "Ray-traced reflections", .sampled = true, .storage = true, .mipLevels = 1};
        m_color.Ensure(*m_device, descriptor);
        m_environmentSpecular.Ensure(*m_device, descriptor);

        // Lanes: RayTracedReflections.slang.
        std::array<glm::vec4, PLUTO_POST_PROCESS_LANES> lanes{};
        lanes[0] = {std::clamp(settings.intensity, 0.0f, 1.0f), std::clamp(settings.maxRoughness, 0.0f, 1.0f),
                    std::max(settings.maxDistance, 0.0f), std::max(settings.fadeWidth, 0.001f)};
        // The vertical angle one pixel spans, from the projection's focal scale.
        const float focal = std::max(std::abs(view.projection[1][1]), 1.e-6f);
        lanes[1].x = 2.0f / (focal * static_cast<float>(view.height));
        const auto parameters = m_passUniforms.Push(MakeScreenSpaceParameters(view, 0, lanes));

        RayTracedReflectionEnvironment packed;
        packed.physicalSkyParameters = environment.skyParameters;
        packed.physicalSkySettings = {environment.physicalSky ? 1.0f : 0.0f, std::max(environment.skyExposure, 0.0f),
                                      1.0f, environment.physicalSky && environment.skyAtlasFilled ? 1.0f : 0.0f};
        packed.ambient = {std::max(environment.ambientIntensity, 0.0f), 0.0f, 0.0f, 0.0f};
        packed.clouds = environment.clouds;
        const auto environmentBuffer = m_environmentUniforms.Push(packed);
        const auto lightingBuffer = m_lightingUniforms.Push(PackRayTracedLighting(lighting));

        commands.BindPipeline(m_pipeline.Get());
        RayTracedSceneBinding::Bind(commands, scene);
        commands.BindUniformBuffer(PassSlot, parameters);
        commands.BindUniformBuffer(EnvironmentSlot, environmentBuffer);
        commands.BindUniformBuffer(LightingSlot, lightingBuffer);
        commands.BindStorageImage(ColorImageSlot, m_color.Get());
        commands.BindStorageImage(EnvironmentImageSlot, m_environmentSpecular.Get());
        commands.BindTexture(DepthSlot, view.depth, view.pointSampler);
        commands.BindTexture(NormalSlot, view.normal, view.pointSampler);
        commands.BindTexture(MaterialSlot, view.material, view.pointSampler);
        commands.BindTexture(AlbedoSlot, view.albedo, view.pointSampler);
        commands.BindTexture(SceneSlot, input.color, view.pointSampler);
        commands.BindTexture(EnvironmentSpecularSlot, input.environmentSpecular, view.pointSampler);
        commands.BindTexture(SkyAtlasSlot, environment.skyAtlas, view.linearSampler);
        const auto &ddgi = environment.ddgi;
        commands.BindUniformBuffer(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, ddgi.parameters);
        commands.BindTexture(PLUTO_DDGI_FORWARD_STATE_BINDING, ddgi.states, ddgi.pointSampler);
        commands.BindTexture(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, ddgi.irradiance, ddgi.linearSampler);
        commands.BindTexture(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, ddgi.distance, ddgi.linearSampler);
        commands.Dispatch((view.width + GroupSize - 1) / GroupSize, (view.height + GroupSize - 1) / GroupSize, 1);
        return {m_color.Get(), input.indirect, m_environmentSpecular.Get()};
    }

    void RayTracedReflections::ReleaseTargets() noexcept
    {
        m_color.Reset();
        m_environmentSpecular.Reset();
    }
}
