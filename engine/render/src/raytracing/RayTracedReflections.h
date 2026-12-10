#pragma once

#include "RayTracingScene.h"
#include "../gi/DdgiVolume.h"
#include "../screenspace/ScreenSpacePass.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/PhysicalSkyLayout.h"

#include <glm/glm.hpp>

#include <array>

namespace PlutoGE::render
{
    struct BasicLighting;

    // Ray-traced reflections for smooth surfaces (RayTracedReflections.slang, docs/REFLECTIONS.md): a mirror ray per
    // pixel whose reflection-trace roughness (ReflectionLobes.slang: a clear coat's, over a rougher base) is below a
    // cutoff, against RayTracingScene, replacing the environment reflection the geometry pass and DDGI left there. Rays
    // see off-screen geometry that screen-space reflections cannot; screen-space reflections run afterwards and refine
    // it where the screen holds the reflected surface. Follows the environment-specular replacement contract
    // (ScreenSpaceLighting), so it composes with DDGI, SSAO and SSR.
    //
    // Independent of DDGI: it uses whichever scene the renderer last updated (a caller with no current scene updates
    // one), and reads the DDGI volume only for indirect light at hits. Needs hardware ray tracing.
    class RayTracedReflections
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
            // Share of the traced lobe a ray replaces (0 disables the pass).
            float intensity = 1.0f;
            // Reflection-trace roughness above which pixels keep their environment reflection, and the width of the
            // fade below it. Mirror rays stand for narrow lobes only.
            float maxRoughness = 0.3f;
            float fadeWidth = 0.1f;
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

        // Why Record would return its input unchanged, or nullptr when it can trace. Static strings, for frame stats.
        [[nodiscard]] const char *SkipReason(const ScreenSpaceView &view, const Settings &settings,
                                             const RayTracingScene &scene, const Environment &environment,
                                             const ScreenSpaceLighting &input) const noexcept;

        // Records the trace outside rendering and returns the scene colour and environment specular with traced
        // reflections, owned by this pass until the next Record; `input` unchanged when the pass cannot run (disabled,
        // no scene, or no environment specular to replace). `lighting` supplies the lights hits are shaded by, with the
        // sun's intensity before clouds (hits take the clouds over them).
        [[nodiscard]] ScreenSpaceLighting Record(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                                 const Settings &settings, const RayTracingScene &scene,
                                                 const BasicLighting &lighting, const Environment &environment,
                                                 const ScreenSpaceLighting &input);
        void ReleaseTargets() noexcept;

    private:
        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipeline m_pipeline;
        bool m_textured = false;
        ScreenSpaceUniforms m_passUniforms, m_environmentUniforms, m_lightingUniforms;
        ScreenSpaceTarget m_color, m_environmentSpecular;
    };
}
