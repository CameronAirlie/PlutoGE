#include "PlutoGE/render/postprocess/AutoExposureEffect.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace PlutoGE::render
{
    namespace
    {
        // EV100 is log2(L * 100 / K) with the reflected-light calibration K = 12.5.
        constexpr float kEv100LuminanceScale = 100.0f / 12.5f;
        constexpr float kMinLuminance = 0.0001f; // Matches the shader's luminance floor.
        constexpr float kMaxLowLightDarkening = 4.0f;

        PostProcessParameter FloatParameter(const char *name, float value)
        {
            return {.name = name, .type = PostProcessParameterType::Float, .value = std::to_string(value)};
        }

        std::string Format(const char *format, float value)
        {
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), format, value);
            return buffer;
        }
    }

    AutoExposureEffect::AutoExposureEffect(Settings settings)
        : m_settings(settings)
    {
    }

    float AutoExposureEffect::LuminanceToEv100(float luminance) noexcept
    {
        return std::log2(std::max(luminance, kMinLuminance) * kEv100LuminanceScale);
    }

    float AutoExposureEffect::Ev100ToLuminance(float ev100) noexcept
    {
        return std::exp2(ev100) / kEv100LuminanceScale;
    }

    float AutoExposureEffect::ComputeTargetExposure(const Settings &settings, float averageLuminance) noexcept
    {
        const float luminance = std::max(averageLuminance, kMinLuminance);
        const float stopsBelowLowLight =
            std::max(0.0f, std::log2(Ev100ToLuminance(settings.lowLightEv) / luminance));
        const float exposure = settings.keyValue / luminance *
                               std::exp2(-stopsBelowLowLight * settings.lowLightDarkening);
        return std::clamp(exposure, std::min(settings.minExposure, settings.maxExposure),
                          std::max(settings.minExposure, settings.maxExposure));
    }

    std::vector<PostProcessParameter> AutoExposureEffect::GetParameters() const
    {
        return {
            FloatParameter("Key Value", m_settings.keyValue),
            FloatParameter("Min Exposure", m_settings.minExposure),
            FloatParameter("Max Exposure", m_settings.maxExposure),
            FloatParameter("Adapt Up", m_settings.adaptationSpeedUp),
            FloatParameter("Adapt Down", m_settings.adaptationSpeedDown),
            FloatParameter("Low Light EV", m_settings.lowLightEv),
            FloatParameter("Low Light Darkening", m_settings.lowLightDarkening),
            {.name = "Metering", .type = PostProcessParameterType::Enum,
             .value = std::to_string(static_cast<int>(m_settings.metering)), .enumOptions = {"Average", "Histogram"}},
            FloatParameter("Ignore Darkest %", m_settings.ignoreDarkPercent),
            FloatParameter("Ignore Brightest %", m_settings.ignoreBrightPercent),
            FloatParameter("Centre Weight", m_settings.centreWeight),
        };
    }

    std::vector<PostProcessParameterInfo> AutoExposureEffect::GetParameterInfo() const
    {
        constexpr const char *target = "Target";
        constexpr const char *adaptation = "Adaptation";
        constexpr const char *lowLight = "Low Light";
        constexpr const char *metering = "Metering";
        return {
            {"Key Value", target, "The brightness the metered scene is scaled to: higher makes every scene brighter."},
            {"Min Exposure", target, "The least exposure allowed, which keeps very bright scenes from going too dark."},
            {"Max Exposure", target, "The most exposure allowed, which keeps very dark scenes from being lifted to grey."},
            {"Low Light EV", lowLight, "Scenes metered darker than this EV100 are held back by Low Light Darkening."},
            {"Low Light Darkening", lowLight, "Stops of exposure removed per stop a scene is darker than Low Light EV:\n"
                                            "0 adapts fully, 1 holds exposure, above 1 lets night get darker."},
            {"Adapt Up", adaptation, "How fast exposure rises when the scene gets darker (share per frame)."},
            {"Adapt Down", adaptation, "How fast exposure falls when the scene gets brighter (share per frame)."},
            {"Metering", metering, "Histogram reads the whole image and ignores its extremes, so a bright window or\n"
                                   "a dark corner does not swing exposure. Average reads 256 points (older scenes)."},
            {"Ignore Darkest %", metering, "Histogram only: the share of the image, darkest first, left out of the meter."},
            {"Ignore Brightest %", metering, "Histogram only: the share of the image, brightest first (sky, lamps,\n"
                                             "highlights), left out of the meter."},
            {"Centre Weight", metering, "Histogram only: 0 meters the image evenly; 1 counts the centre four times as\n"
                                        "much as the edges, where the player looks."},
        };
    }

    void AutoExposureEffect::SetParameters(const std::vector<PostProcessParameter> &parameters)
    {
        // A full parameter list saved before metering modes existed keeps the average meter it was tuned with.
        const auto has = [&](std::string_view name)
        { return std::ranges::any_of(parameters, [&](const auto &parameter) { return parameter.name == name; }); };
        if (!has("Metering") && has("Key Value") && has("Low Light Darkening"))
            m_settings.metering = AutoExposureMetering::Average;
        for (const auto &parameter : parameters)
        {
            if (parameter.name == "Key Value")
                m_settings.keyValue = std::max(std::stof(parameter.value), 0.001f);
            else if (parameter.name == "Min Exposure")
                m_settings.minExposure = std::max(std::stof(parameter.value), 0.001f);
            else if (parameter.name == "Max Exposure")
                m_settings.maxExposure = std::stof(parameter.value);
            else if (parameter.name == "Adapt Up")
                m_settings.adaptationSpeedUp = std::clamp(std::stof(parameter.value), 0.0f, 1.0f);
            else if (parameter.name == "Adapt Down")
                m_settings.adaptationSpeedDown = std::clamp(std::stof(parameter.value), 0.0f, 1.0f);
            else if (parameter.name == "Low Light EV")
                m_settings.lowLightEv = std::clamp(std::stof(parameter.value), -16.0f, 24.0f);
            else if (parameter.name == "Low Light Darkening")
                m_settings.lowLightDarkening =
                    std::clamp(std::stof(parameter.value), 0.0f, kMaxLowLightDarkening);
            else if (parameter.name == "Metering")
                m_settings.metering = std::atoi(parameter.value.c_str()) == 0 ? AutoExposureMetering::Average
                                                                              : AutoExposureMetering::Histogram;
            else if (parameter.name == "Ignore Darkest %")
                m_settings.ignoreDarkPercent = std::clamp(std::stof(parameter.value), 0.0f, 90.0f);
            else if (parameter.name == "Ignore Brightest %")
                m_settings.ignoreBrightPercent = std::clamp(std::stof(parameter.value), 0.0f, 90.0f);
            else if (parameter.name == "Centre Weight")
                m_settings.centreWeight = std::clamp(std::stof(parameter.value), 0.0f, 1.0f);
        }
        // Leave at least a tenth of the image to meter.
        if (m_settings.ignoreDarkPercent + m_settings.ignoreBrightPercent > 90.0f)
        {
            const float scale = 90.0f / (m_settings.ignoreDarkPercent + m_settings.ignoreBrightPercent);
            m_settings.ignoreDarkPercent *= scale;
            m_settings.ignoreBrightPercent *= scale;
        }

        m_settings.maxExposure = std::max(m_settings.maxExposure, m_settings.minExposure);
    }

    std::vector<std::string> AutoExposureEffect::GetSummary() const
    {
        if (m_settings.lowLightDarkening <= 0.0f)
            return {"Every scene adapts toward Key Value, within Min/Max Exposure. "
                    "Raise Low Light Darkening to keep night and interiors darker."};
        return {
            Format("Scenes darker than EV %.1f lose ", m_settings.lowLightEv) +
                Format("%.2f stops of exposure per stop darker, ", m_settings.lowLightDarkening) +
                (m_settings.lowLightDarkening > 1.0f ? "so they are given less exposure as they darken."
                 : m_settings.lowLightDarkening == 1.0f ? "so exposure holds at the Low Light EV level."
                                                        : "so they brighten less than full adaptation."),
            "Min/Max Exposure still clamp the result.",
        };
    }
}
