#pragma once

#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

#include <glm/vec3.hpp>

#include <string>

namespace PlutoGE::render
{
    class Texture;

    // Image-based lens flare (docs/LENS_FLARE.md): the bright parts of the image, each drawn as the aperture's shape
    // (the cookie), reflected between the lens elements as ghosts, plus a halo ring and anamorphic streaks.
    struct LensFlareSettings
    {
        // General
        float intensity = 1.0f;
        float threshold = 3.0f;
        float softKnee = 0.5f;
        glm::vec3 tint{1.0f};
        // Ghosts
        float ghostIntensity = 0.6f;
        float ghostSpacing = 1.0f;
        float ghostChromaticShift = 0.04f;
        float edgeFade = 0.15f;
        // Halo
        float haloIntensity = 0.15f;
        float haloRadius = 0.45f;
        float haloWidth = 0.04f;
        float haloChromaticShift = 0.06f;
        // Streaks
        float streakIntensity = 0.05f;
        float streakLength = 0.5f;
        float streakAngleDegrees = 0.0f;
        glm::vec3 streakTint{0.55f, 0.7f, 1.0f};
        // Cookie: the aperture's shape. Without a cookie texture, a polygon of `apertureBlades` blades.
        std::string cookie;
        float cookieSize = 0.05f;
        float cookieRotationDegrees = 0.0f;
        int apertureBlades = 6;
        float bladeRoundness = 0.1f;
    };

    class LensFlareEffect : public IPostProcessEffect
    {
    public:
        std::string GetTypeName() const override { return "LensFlare"; }
        std::string GetDisplayName() const override { return "Lens Flare"; }
        std::vector<PostProcessParameter> GetParameters() const override;
        std::vector<PostProcessParameterInfo> GetParameterInfo() const override;
        void SetParameters(const std::vector<PostProcessParameter> &parameters) override;
        std::vector<std::string> GetSummary() const override;
        [[nodiscard]] const LensFlareSettings &GetSettings() const noexcept { return m_settings; }

        // The cookie image, loaded through the engine's asset manager the first time it is asked for after the
        // reference changes. Null without a cookie (the default aperture draws) or when it cannot be loaded.
        [[nodiscard]] const Texture *GetCookieTexture() const;
        // Sets the cookie image directly (render-only use and tests), keeping `reference` as its name.
        void SetCookieTexture(std::string reference, const Texture *texture);

    private:
        LensFlareSettings m_settings;
        mutable std::string m_loadedCookie;
        mutable const Texture *m_cookieTexture = nullptr;
        mutable bool m_cookieResolved = true;
    };
}
