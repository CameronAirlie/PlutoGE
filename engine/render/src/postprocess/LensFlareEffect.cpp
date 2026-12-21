#include "PlutoGE/render/postprocess/LensFlareEffect.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/Texture.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace PlutoGE::render
{
    namespace
    {
        float ReadFloat(const PostProcessParameter &parameter, float fallback)
        {
            try
            {
                return std::stof(parameter.value);
            }
            catch (...)
            {
                return fallback;
            }
        }

        int ReadInt(const PostProcessParameter &parameter, int fallback)
        {
            try
            {
                return std::stoi(parameter.value);
            }
            catch (...)
            {
                return fallback;
            }
        }

        glm::vec3 ReadColor(const PostProcessParameter &parameter, glm::vec3 fallback)
        {
            float color[4] = {fallback.r, fallback.g, fallback.b, 1.0f};
            if (std::sscanf(parameter.value.c_str(), "%f,%f,%f,%f", &color[0], &color[1], &color[2], &color[3]) < 3)
                return fallback;
            return glm::max(glm::vec3(color[0], color[1], color[2]), glm::vec3(0.0f));
        }

        PostProcessParameter Float(const char *name, float value)
        {
            return {.name = name, .type = PostProcessParameterType::Float, .value = std::to_string(value)};
        }

        PostProcessParameter Color(const char *name, glm::vec3 value)
        {
            return {.name = name, .type = PostProcessParameterType::Color,
                    .value = std::to_string(value.r) + "," + std::to_string(value.g) + "," + std::to_string(value.b) + ",1.000000"};
        }
    }

    std::vector<PostProcessParameter> LensFlareEffect::GetParameters() const
    {
        const auto &s = m_settings;
        return {
            Float("Intensity", s.intensity),
            Float("Threshold", s.threshold),
            Float("Soft Knee", s.softKnee),
            Color("Tint", s.tint),
            Float("Ghost Intensity", s.ghostIntensity),
            Float("Ghost Spacing", s.ghostSpacing),
            Float("Ghost Chromatic Shift", s.ghostChromaticShift),
            Float("Edge Fade", s.edgeFade),
            Float("Halo Intensity", s.haloIntensity),
            Float("Halo Radius", s.haloRadius),
            Float("Halo Width", s.haloWidth),
            Float("Halo Chromatic Shift", s.haloChromaticShift),
            Float("Streak Intensity", s.streakIntensity),
            Float("Streak Length", s.streakLength),
            Float("Streak Angle", s.streakAngleDegrees),
            Color("Streak Tint", s.streakTint),
            {.name = "Cookie", .type = PostProcessParameterType::String, .value = s.cookie},
            Float("Cookie Size", s.cookieSize),
            Float("Cookie Rotation", s.cookieRotationDegrees),
            {.name = "Aperture Blades", .type = PostProcessParameterType::Int, .value = std::to_string(s.apertureBlades)},
            Float("Blade Roundness", s.bladeRoundness),
        };
    }

    std::vector<PostProcessParameterInfo> LensFlareEffect::GetParameterInfo() const
    {
        constexpr const char *general = "General";
        constexpr const char *ghosts = "Ghosts";
        constexpr const char *halo = "Halo";
        constexpr const char *streaks = "Streaks";
        constexpr const char *cookie = "Cookie";
        return {
            {"Intensity", general, "Overall strength of the flare."},
            {"Threshold", general, "Scene brightness (before exposure) a pixel must pass to flare. Raise it so only\n"
                                   "the sun and strong lamps flare."},
            {"Soft Knee", general, "Share of the threshold over which pixels fade in, instead of a hard cut-off."},
            {"Tint", general, "Colour multiplied into the whole flare."},
            {"Ghost Intensity", ghosts, "Strength of the ghosts: aperture-shaped reflections strung along the line\n"
                                        "from the light through the centre of the screen."},
            {"Ghost Spacing", ghosts, "Spreads the ghosts further from (above 1) or closer to (below 1) the centre;\n"
                                      "larger spacing also makes them bigger."},
            {"Ghost Chromatic Shift", ghosts, "Colour fringing of the ghosts, as the lens's dispersion separates red\n"
                                              "and blue."},
            {"Edge Fade", ghosts, "Share of the screen at each edge over which lights fade out of the flare, so it\n"
                                  "does not pop as a light leaves the view."},
            {"Halo Intensity", halo, "Strength of the halo: a ring around the centre of the screen that lights up\n"
                                     "where a bright light crosses it."},
            {"Halo Radius", halo, "Radius of the halo ring, as a share of the screen's height."},
            {"Halo Width", halo, "Thickness of the halo ring, as a share of the screen's height."},
            {"Halo Chromatic Shift", halo, "Rainbow fringing across the halo ring."},
            {"Streak Intensity", streaks, "Strength of the anamorphic streaks: long lines of light through bright\n"
                                          "sources. 0 turns them off and skips their passes."},
            {"Streak Length", streaks, "Length of the streaks, as a share of the screen's width."},
            {"Streak Angle", streaks, "Direction of the streaks in degrees: 0 is horizontal."},
            {"Streak Tint", streaks, "Colour of the streaks."},
            {"Cookie", cookie, "The aperture's shape, which every ghost takes: a texture where white is open and\n"
                               "black blocks light; colours tint the ghosts. Empty uses the default aperture\n"
                               "(a polygon of Aperture Blades blades).",
             /*textureAsset=*/true},
            {"Cookie Size", cookie, "Size of the aperture shape for a small light, as a share of the screen's\n"
                                    "height. Each ghost scales it by its distance from the centre."},
            {"Cookie Rotation", cookie, "Rotation of the aperture shape in degrees."},
            {"Aperture Blades", cookie, "Default aperture only: the number of iris blades (3-16), which sets the\n"
                                        "polygon the ghosts take."},
            {"Blade Roundness", cookie, "Default aperture only: 0 gives straight blade edges, 1 a circle."},
        };
    }

    void LensFlareEffect::SetParameters(const std::vector<PostProcessParameter> &parameters)
    {
        auto &s = m_settings;
        for (const auto &parameter : parameters)
        {
            const auto &name = parameter.name;
            if (name == "Intensity")
                s.intensity = std::max(0.0f, ReadFloat(parameter, s.intensity));
            else if (name == "Threshold")
                s.threshold = std::max(0.0f, ReadFloat(parameter, s.threshold));
            else if (name == "Soft Knee")
                s.softKnee = std::clamp(ReadFloat(parameter, s.softKnee), 0.0f, 1.0f);
            else if (name == "Tint")
                s.tint = ReadColor(parameter, s.tint);
            else if (name == "Ghost Intensity")
                s.ghostIntensity = std::max(0.0f, ReadFloat(parameter, s.ghostIntensity));
            else if (name == "Ghost Spacing")
                s.ghostSpacing = std::clamp(ReadFloat(parameter, s.ghostSpacing), 0.1f, 4.0f);
            else if (name == "Ghost Chromatic Shift")
                s.ghostChromaticShift = std::clamp(ReadFloat(parameter, s.ghostChromaticShift), 0.0f, 0.5f);
            else if (name == "Edge Fade")
                s.edgeFade = std::clamp(ReadFloat(parameter, s.edgeFade), 0.0f, 0.5f);
            else if (name == "Halo Intensity")
                s.haloIntensity = std::max(0.0f, ReadFloat(parameter, s.haloIntensity));
            else if (name == "Halo Radius")
                s.haloRadius = std::clamp(ReadFloat(parameter, s.haloRadius), 0.0f, 2.0f);
            else if (name == "Halo Width")
                s.haloWidth = std::clamp(ReadFloat(parameter, s.haloWidth), 0.001f, 0.5f);
            else if (name == "Halo Chromatic Shift")
                s.haloChromaticShift = std::clamp(ReadFloat(parameter, s.haloChromaticShift), 0.0f, 0.5f);
            else if (name == "Streak Intensity")
                s.streakIntensity = std::max(0.0f, ReadFloat(parameter, s.streakIntensity));
            else if (name == "Streak Length")
                s.streakLength = std::clamp(ReadFloat(parameter, s.streakLength), 0.0f, 2.0f);
            else if (name == "Streak Angle")
                s.streakAngleDegrees = ReadFloat(parameter, s.streakAngleDegrees);
            else if (name == "Streak Tint")
                s.streakTint = ReadColor(parameter, s.streakTint);
            // "Texture Path" was the earlier flare's unused texture setting: an image there becomes the cookie.
            else if (name == "Cookie" || (name == "Texture Path" && !parameter.value.empty()))
                s.cookie = parameter.value;
            else if (name == "Cookie Size")
                s.cookieSize = std::clamp(ReadFloat(parameter, s.cookieSize), 0.002f, 0.5f);
            else if (name == "Cookie Rotation")
                s.cookieRotationDegrees = ReadFloat(parameter, s.cookieRotationDegrees);
            else if (name == "Aperture Blades")
                s.apertureBlades = std::clamp(ReadInt(parameter, s.apertureBlades), 3, 16);
            else if (name == "Blade Roundness")
                s.bladeRoundness = std::clamp(ReadFloat(parameter, s.bladeRoundness), 0.0f, 1.0f);
        }
        if (s.cookie != m_loadedCookie)
            m_cookieResolved = false;
    }

    std::vector<std::string> LensFlareEffect::GetSummary() const
    {
        const auto &s = m_settings;
        std::vector<std::string> summary{
            "Runs at a quarter of the view's resolution: a bright pass, the aperture sprites, ghosts and halo, then "
            "one full-resolution composite."};
        if (s.streakIntensity > 0.0f)
            summary.emplace_back("Streaks add four quarter-resolution blur passes; set Streak Intensity to 0 to skip them.");
        summary.emplace_back(s.cookie.empty() ? "Cookie: the default " + std::to_string(s.apertureBlades) + "-blade aperture."
                                              : "Cookie: " + s.cookie + ".");
        return summary;
    }

    const Texture *LensFlareEffect::GetCookieTexture() const
    {
        if (m_cookieResolved)
            return m_cookieTexture;
        m_cookieResolved = true;
        m_loadedCookie = m_settings.cookie;
        m_cookieTexture = nullptr;
        if (m_loadedCookie.empty())
            return nullptr;
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        const auto path = assets.ResolveAssetPath(m_loadedCookie);
        m_cookieTexture = assets.LoadTexture(path.c_str(), TextureColorSpace::SRGB);
        if (!m_cookieTexture)
            std::fprintf(stderr, "Lens flare: could not load cookie '%s'; using the default aperture\n", m_loadedCookie.c_str());
        return m_cookieTexture;
    }

    void LensFlareEffect::SetCookieTexture(std::string reference, const Texture *texture)
    {
        m_settings.cookie = std::move(reference);
        m_loadedCookie = m_settings.cookie;
        m_cookieTexture = texture;
        m_cookieResolved = true;
    }
}
