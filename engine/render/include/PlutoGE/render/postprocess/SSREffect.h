#pragma once

#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

namespace PlutoGE::render
{
    class SSREffect : public IPostProcessEffect
    {
    public:
        std::string GetTypeName() const override { return "SSR"; }
        std::string GetDisplayName() const override { return "Screen Space Reflections"; }
        std::vector<PostProcessParameter> GetParameters() const override;
        void SetParameters(const std::vector<PostProcessParameter> &parameters) override;
        struct Settings
        {
            float intensity, maxRayDistance, thickness, startOffset, edgeFade;
            float fresnelPower, metallicBoost, maxRoughness;
            int stepCount, binarySearchSteps;
            // GGX rays traced per pixel per frame (1-16). Fewer than 16 rotate
            // the sample pattern every frame for a temporal resolve to integrate.
            int rayCount;
            // Trace fewer rays where the GGX lobe is narrower than the pixels its rays reach (see SSR.slang).
            bool adaptiveRays;
            // The multi-ray reference technique instead of stochastic rays with reuse and temporal accumulation
            // (see ScreenSpaceReflections.h). Ray count and adaptive rays apply to the reference technique only.
            bool reference;
            // Before the screen-space trace, a hardware ray per smooth pixel (RayTracedReflections.h) replaces the
            // environment reflection, so off-screen geometry reflects too. Needs a ray tracing GPU; ignored without.
            bool rayTraced;
            // Reflection-trace roughness above which pixels are not ray traced, and how far rays travel (0 unlimited).
            float rayTracedMaxRoughness, rayTracedMaxDistance;
        };
        [[nodiscard]] Settings GetSettings() const noexcept
        {
            return {m_intensity, m_maxRayDistance, m_thickness, m_startOffset,
                    m_edgeFade, m_fresnelPower, m_metallicBoost, m_maxRoughness,
                    m_stepCount, m_binarySearchSteps, m_rayCount, m_adaptiveRays, m_reference,
                    m_rayTraced, m_rayTracedMaxRoughness, m_rayTracedMaxDistance};
        }

    private:
        float m_intensity = 0.8f;
        float m_maxRayDistance = 30.0f;
        float m_thickness = 0.35f;
        float m_startOffset = 0.08f;
        float m_edgeFade = 0.12f;
        float m_fresnelPower = 5.0f;
        float m_metallicBoost = 0.75f;
        // Screen tracing is skipped above this roughness; rough reflections
        // come from the environment capture. 1 traces every surface.
        float m_maxRoughness = 0.6f;
        int m_stepCount = 48;
        int m_binarySearchSteps = 5;
        int m_rayCount = 16;
        bool m_adaptiveRays = true;
        bool m_reference = false;
        bool m_rayTraced = false;
        float m_rayTracedMaxRoughness = 0.3f;
        float m_rayTracedMaxDistance = 0.0f;
    };
}
