#pragma once

#include "RayTracingScene.h"
#include "../gi/DdgiVolume.h"
#include "../screenspace/ReflectionRaySource.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/PhysicalSkyLayout.h"

#include <glm/glm.hpp>

#include <array>

namespace PlutoGE::render
{
    struct BasicLighting;

    // Hardware ray-traced reflections (RayTracedReflections.slang, docs/REFLECTIONS.md): the ray source of stochastic
    // screen-space reflections (IReflectionRaySource). Each half-resolution pixel's GGX ray is traced against
    // RayTracingScene instead of the depth buffer and its hit shaded, so off-screen geometry reflects; SSR's ray
    // reuse, temporal accumulation and upsample then integrate the lobe, so reflections blur with roughness and fade
    // out at SSR's maximum roughness rather than switching from mirror to environment.
    //
    // Independent of DDGI: it traces whichever scene the renderer prepared (Prepare), and reads the DDGI volume only
    // for indirect light at hits. Needs hardware ray tracing.
    class RayTracedReflections final : public IReflectionRaySource
    {
    public:
        struct Shaders
        {
            ScreenSpaceShaderCode trace;
            // The PLUTO_RT_TEXTURED_HITS build, used where the device supports textured hits. Optional.
            ScreenSpaceShaderCode texturedTrace;
        };
        struct Settings
        {
            // World units a ray travels; 0 is unlimited (and lets rays that leave the scene see the sky).
            float maxDistance = 0.0f;
            bool operator==(const Settings &) const = default;
        };
        // What rays leaving the scene, and hits' indirect light, see: the geometry pass's sky and clouds, and the DDGI
        // volume when one ran this frame.
        struct Environment
        {
            bool physicalSky = false;
            float skyExposure = 1.0f;
            std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> skyParameters{};
            // The sky lighting atlas (sky quadrature and cloud shadow map) and whether its sky rows are filled.
            rhi::TextureHandle skyAtlas;
            bool skyAtlasFilled = false;
            float ambientIntensity = 0.0f;
            CloudOcclusionParameters clouds{};
            // The DDGI volume as forward-shaded surfaces read it; without a volume this frame, placeholders and a zero
            // parameter block (no cascades), and hits take the sky's light.
            DdgiForwardResources ddgi;
        };

        // False without hardware ray tracing or the trace shader.
        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders);
        [[nodiscard]] bool Available() const noexcept { return m_device && m_pipeline; }
        // Whether hits sample textures: the scene's records must then name them (RayTracingScene::Settings::texturedHits).
        [[nodiscard]] bool TexturedHits() const noexcept { return m_textured; }

        // Why Trace would refuse with this scene and environment, or nullptr when it can trace. Static strings, for
        // frame stats.
        [[nodiscard]] const char *SkipReason(const RayTracingScene &scene, const Environment &environment) const noexcept;
        // What the next Trace traces against and lights hits with; `scene` and `lighting` must outlive it (the
        // environment is copied). `lighting` supplies the lights hits are shaded by, with the sun's intensity before
        // clouds (hits take the clouds over them).
        void Prepare(const Settings &settings, const RayTracingScene &scene, const BasicLighting &lighting,
                     const Environment &environment) noexcept;
        bool Trace(rhi::ICommandContext &commands, const ScreenSpaceView &view, const ReflectionRayTrace &trace) override;

    private:
        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipeline m_pipeline;
        bool m_textured = false;
        ScreenSpaceUniforms m_passUniforms, m_environmentUniforms, m_lightingUniforms;
        Settings m_settings;
        const RayTracingScene *m_scene = nullptr;
        const BasicLighting *m_lighting = nullptr;
        Environment m_environment;
    };
}
