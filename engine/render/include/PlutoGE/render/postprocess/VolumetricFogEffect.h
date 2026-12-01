#pragma once

#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

namespace PlutoGE::render
{
    // Height fog authored on a camera's post-process preset. Deprecated in favour of the scene's HeightFogComponent
    // (docs/FOG.md), which takes precedence over it; kept so existing presets render unchanged. Local lights do not
    // light this fog (its Local Light Contribution is 0), as before the component existed.
    class VolumetricFogEffect : public IPostProcessEffect
    {
    public:
        VolumetricFogEffect() { m_settings.localLightContribution = 0.0f; }

        std::string GetTypeName() const override { return "VolumetricFog"; }
        std::string GetDisplayName() const override { return "Volumetric Fog"; }
        std::vector<PostProcessParameter> GetParameters() const override;
        void SetParameters(const std::vector<PostProcessParameter> &parameters) override;
        std::vector<PostProcessParameterInfo> GetParameterInfo() const override;

        // Height Offset is the settings' base height.
        [[nodiscard]] const HeightFogSettings &GetSettings() const noexcept { return m_settings; }

    private:
        HeightFogSettings m_settings;
    };
}
