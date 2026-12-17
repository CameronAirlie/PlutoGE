#include "PlutoGE/render/postprocess/DDGIEffect.h"
#include "PlutoGE/render/DdgiConfig.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace PlutoGE::render
{
    namespace
    {
        constexpr std::size_t CustomQuality = DdgiQualityNames.size();

        float ParseFloat(const std::string &value, float fallback)
        {
            try { return std::stof(value); }
            catch (...) { return fallback; }
        }

        int ParseInt(const std::string &value, int fallback)
        {
            try { return std::stoi(value); }
            catch (...) { return fallback; }
        }

        bool ParseBool(const std::string &value) { return value == "true" || value == "1"; }
        std::string Bool(bool value) { return value ? "true" : "false"; }

        std::string Grouped(std::uint64_t value)
        {
            auto digits = std::to_string(value);
            for (int position = static_cast<int>(digits.size()) - 3; position > 0; position -= 3)
                digits.insert(static_cast<std::size_t>(position), ",");
            return digits;
        }

        std::string Format(const char *format, double a, double b = 0.0, double c = 0.0)
        {
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), format, a, b, c);
            return buffer;
        }
    }

    std::optional<DdgiQuality> DDGIEffect::GetQuality() const
    {
        for (std::size_t index = 0; index < DdgiQualityNames.size(); ++index)
            if (MatchesDdgiQuality(m_settings, static_cast<DdgiQuality>(index)))
                return static_cast<DdgiQuality>(index);
        return std::nullopt;
    }

    std::vector<PostProcessParameter> DDGIEffect::GetParameters() const
    {
        const auto &s = m_settings;
        const auto quality = GetQuality();
        std::vector<std::string> qualities(DdgiQualityNames.begin(), DdgiQualityNames.end());
        qualities.emplace_back("Custom");
        return {
            {"Quality", PostProcessParameterType::Enum,
             std::to_string(quality ? static_cast<std::size_t>(*quality) : CustomQuality), qualities},
            {"Intensity", PostProcessParameterType::Float, std::to_string(s.intensity)},
            {"Probe Count X", PostProcessParameterType::Int, std::to_string(s.grid.counts.x)},
            {"Probe Count Y", PostProcessParameterType::Int, std::to_string(s.grid.counts.y)},
            {"Probe Count Z", PostProcessParameterType::Int, std::to_string(s.grid.counts.z)},
            {"Probe Spacing", PostProcessParameterType::Float, std::to_string(s.grid.spacing)},
            {"Probe Cascades", PostProcessParameterType::Int, std::to_string(s.grid.cascades)},
            {"Rays Per Probe", PostProcessParameterType::Int, std::to_string(s.grid.blendedRays)},
            {"Probes Per Frame", PostProcessParameterType::Int, std::to_string(s.grid.probesPerFrame)},
            {"Hysteresis", PostProcessParameterType::Float, std::to_string(s.hysteresis)},
            {"Stable Hysteresis", PostProcessParameterType::Float, std::to_string(s.stableHysteresis)},
            {"Normal Bias", PostProcessParameterType::Float, std::to_string(s.normalBias)},
            {"Leak Reduction", PostProcessParameterType::Float, std::to_string(s.leakReduction)},
            {"Probe Relocation", PostProcessParameterType::Bool, Bool(s.relocation)},
            {"Relocate From Thin Surfaces", PostProcessParameterType::Bool, Bool(s.relocateFromThinSurfaces)},
            {"Probe Classification", PostProcessParameterType::Bool, Bool(s.classification)},
            {"Ray Source", PostProcessParameterType::Enum, std::to_string(static_cast<int>(s.raySource)),
             {std::string(DdgiRaySourceNames[0]), std::string(DdgiRaySourceNames[1]), std::string(DdgiRaySourceNames[2])}},
            {"Multiple Bounces", PostProcessParameterType::Bool, Bool(s.multipleBounces)},
            {"Brightness Clamp", PostProcessParameterType::Float, std::to_string(s.brightnessClamp)},
            {"Reflection Occlusion", PostProcessParameterType::Float, std::to_string(s.reflectionOcclusion)},
            {"Glossy Reflections", PostProcessParameterType::Bool, Bool(s.glossyReflections)},
            {"Reflection Trace", PostProcessParameterType::Bool, Bool(s.reflectionTrace)},
            {"Reflection Trace Roughness", PostProcessParameterType::Float, std::to_string(s.reflectionTraceRoughness)},
            {"Fallback Probe Stride", PostProcessParameterType::Int, std::to_string(s.fallbackProbeStride)},
            {"Light Transparent Surfaces", PostProcessParameterType::Bool, Bool(s.transparentSurfaces)},
            {"Voxel Resolution", PostProcessParameterType::Enum, s.voxels.resolution == 128 ? "1" : "0", {"64", "128"}},
            {"Voxel Cascades", PostProcessParameterType::Int, std::to_string(s.voxels.cascades)},
            {"Voxel Volume Size", PostProcessParameterType::Float, std::to_string(s.voxels.volumeSize)},
            {"Voxel Update Speed", PostProcessParameterType::Float, std::to_string(s.voxels.updateSpeed)},
            {"Inject Local Lights", PostProcessParameterType::Bool, Bool(s.voxels.injectLocalLights)},
            {"Local Light Bounce", PostProcessParameterType::Float, std::to_string(s.voxels.localLightBounce)},
            {"Secondary Bounce", PostProcessParameterType::Float, std::to_string(s.voxels.secondaryBounce)},
            {"Voxelization Budget", PostProcessParameterType::Int, std::to_string(s.voxels.commandBudget)},
            {"Surface Cache", PostProcessParameterType::Bool, Bool(s.surfaceCache.enabled)},
            {"Surface Cache Distance", PostProcessParameterType::Float, std::to_string(s.surfaceCache.distance)},
            {"Surface Cache Minimum Radius", PostProcessParameterType::Float, std::to_string(s.surfaceCache.minimumRadius)},
            {"Debug View", PostProcessParameterType::Enum, std::to_string(s.debugView),
             {"None", "Irradiance", "Indirect Lighting", "Probes", "Sky Visibility", "Reflections", "Surface Cache Atlas",
              "Surface Cache Coverage", "Surface Cache Radiance"}},
            {"Probe Debug Radius", PostProcessParameterType::Float, std::to_string(s.probeRadius)},
        };
    }

    void DDGIEffect::SetParameters(const std::vector<PostProcessParameter> &parameters)
    {
        const auto previousQuality = GetQuality();
        std::optional<DdgiQuality> requestedQuality;
        auto s = m_settings;
        std::optional<float> legacyViewBias;
        bool normalBiasGiven = false;
        for (const auto &p : parameters)
        {
            if (p.name == "Quality")
            {
                // A list carries every parameter; only a changed quality applies its level over the others.
                const auto index = static_cast<std::size_t>(std::max(ParseInt(p.value, 0), 0));
                if (index < CustomQuality && (!previousQuality || static_cast<std::size_t>(*previousQuality) != index))
                    requestedQuality = static_cast<DdgiQuality>(index);
            }
            else if (p.name == "Intensity") s.intensity = ParseFloat(p.value, s.intensity);
            else if (p.name == "Probe Count X") s.grid.counts.x = ParseInt(p.value, s.grid.counts.x);
            else if (p.name == "Probe Count Y") s.grid.counts.y = ParseInt(p.value, s.grid.counts.y);
            else if (p.name == "Probe Count Z") s.grid.counts.z = ParseInt(p.value, s.grid.counts.z);
            else if (p.name == "Probe Spacing") s.grid.spacing = ParseFloat(p.value, s.grid.spacing);
            else if (p.name == "Probe Cascades") s.grid.cascades = ParseInt(p.value, s.grid.cascades);
            else if (p.name == "Rays Per Probe")
                s.grid.blendedRays = static_cast<std::uint32_t>(std::max(ParseInt(p.value, 96), 0));
            else if (p.name == "Probes Per Frame")
                s.grid.probesPerFrame = static_cast<std::uint32_t>(std::max(ParseInt(p.value, 1152), 0));
            else if (p.name == "Hysteresis") s.hysteresis = ParseFloat(p.value, s.hysteresis);
            else if (p.name == "Stable Hysteresis") s.stableHysteresis = ParseFloat(p.value, s.stableHysteresis);
            else if (p.name == "Normal Bias")
            {
                s.normalBias = ParseFloat(p.value, s.normalBias);
                normalBiasGiven = true;
            }
            // Retired: lookups no longer follow the camera. Half of it moves to Normal Bias (after the loop), which
            // keeps a saved stack's brightness.
            else if (p.name == "View Bias") legacyViewBias = ParseFloat(p.value, 0.0f);
            else if (p.name == "Leak Reduction") s.leakReduction = ParseFloat(p.value, s.leakReduction);
            else if (p.name == "Probe Relocation") s.relocation = ParseBool(p.value);
            else if (p.name == "Relocate From Thin Surfaces") s.relocateFromThinSurfaces = ParseBool(p.value);
            else if (p.name == "Probe Classification") s.classification = ParseBool(p.value);
            else if (p.name == "Multiple Bounces") s.multipleBounces = ParseBool(p.value);
            else if (p.name == "Ray Source")
                s.raySource = static_cast<DdgiRaySource>(std::clamp(ParseInt(p.value, 0), 0, 2));
            else if (p.name == "Brightness Clamp") s.brightnessClamp = ParseFloat(p.value, s.brightnessClamp);
            else if (p.name == "Reflection Occlusion")
                s.reflectionOcclusion = ParseFloat(p.value, s.reflectionOcclusion);
            else if (p.name == "Glossy Reflections") s.glossyReflections = ParseBool(p.value);
            else if (p.name == "Reflection Trace") s.reflectionTrace = ParseBool(p.value);
            else if (p.name == "Reflection Trace Roughness")
                s.reflectionTraceRoughness = ParseFloat(p.value, s.reflectionTraceRoughness);
            else if (p.name == "Fallback Probe Stride")
                s.fallbackProbeStride = ParseInt(p.value, s.fallbackProbeStride);
            else if (p.name == "Light Transparent Surfaces") s.transparentSurfaces = ParseBool(p.value);
            else if (p.name == "Voxel Resolution") s.voxels.resolution = ParseInt(p.value, 0) == 1 ? 128 : 64;
            else if (p.name == "Voxel Cascades") s.voxels.cascades = ParseInt(p.value, s.voxels.cascades);
            else if (p.name == "Voxel Volume Size") s.voxels.volumeSize = ParseFloat(p.value, s.voxels.volumeSize);
            else if (p.name == "Voxel Update Speed") s.voxels.updateSpeed = ParseFloat(p.value, s.voxels.updateSpeed);
            else if (p.name == "Inject Local Lights") s.voxels.injectLocalLights = ParseBool(p.value);
            else if (p.name == "Local Light Bounce")
                s.voxels.localLightBounce = ParseFloat(p.value, s.voxels.localLightBounce);
            else if (p.name == "Secondary Bounce") s.voxels.secondaryBounce = ParseFloat(p.value, s.voxels.secondaryBounce);
            else if (p.name == "Voxelization Budget") s.voxels.commandBudget = ParseInt(p.value, s.voxels.commandBudget);
            else if (p.name == "Surface Cache") s.surfaceCache.enabled = ParseBool(p.value);
            else if (p.name == "Surface Cache Distance") s.surfaceCache.distance = ParseFloat(p.value, s.surfaceCache.distance);
            else if (p.name == "Surface Cache Minimum Radius")
                s.surfaceCache.minimumRadius = ParseFloat(p.value, s.surfaceCache.minimumRadius);
            else if (p.name == "Debug View") s.debugView = ParseInt(p.value, 0);
            else if (p.name == "Probe Debug Radius") s.probeRadius = ParseFloat(p.value, s.probeRadius);
        }
        // A stack saved with View Bias: its Normal Bias (the former default, 0.2, when absent) gains half of it.
        if (legacyViewBias)
            s.normalBias = (normalBiasGiven ? s.normalBias : 0.2f) + DdgiLegacyViewBiasShare * *legacyViewBias;
        if (requestedQuality)
            s = ApplyDdgiQuality(s, *requestedQuality);
        m_settings = s.Sanitized();
    }

    std::vector<std::string> DDGIEffect::GetSummary() const
    {
        const auto &grid = m_settings.grid;
        const auto finest = grid.Extent(0), widest = grid.Extent(grid.cascades - 1);
        std::string refresh;
        for (int cascade = 0; cascade < grid.cascades; ++cascade)
            refresh += (cascade ? ", " : "") + std::to_string(grid.FramesPerSweep(cascade));
        return {
            Grouped(grid.TotalProbes()) + " probes in " + std::to_string(grid.cascades) +
                Format(" cascades: %.0f x %.0f x %.0f units around the camera", finest.x, finest.y, finest.z) +
                (grid.cascades > 1 ? Format(", reaching %.0f x %.0f x %.0f", widest.x, widest.y, widest.z) : ""),
            Grouped(grid.FrameBudget()) + " probes per frame at " + std::to_string(grid.blendedRays) + " rays (+" +
                std::to_string(PLUTO_DDGI_FIXED_RAYS) + " for classification); cascades refresh every " + refresh +
                " frames",
            Format("Probe data %.1f MiB on the GPU", static_cast<double>(grid.MemoryBytes() +
                (m_settings.glossyReflections ? grid.RadianceAtlasBytes() : 0u)) / (1024.0 * 1024.0)),
            "Rays march the voxel scene, which the Voxel settings below configure.",
            m_settings.transparentSurfaces
                ? "Relights lit surfaces, transparent ones in their own shader; unlit ones keep their ambient light."
                : "Relights opaque lit surfaces; transparent and unlit ones keep their ambient light (Light Transparent "
                  "Surfaces is off).",
            m_settings.fallbackProbeStride > 0 && m_settings.classification
                ? Format("Fallback probes %.0f cells apart stay active in open space, so objects far from surfaces keep "
                         "probe light.", static_cast<double>(m_settings.fallbackProbeStride))
                : "No fallback probes: objects far from every surface take the geometry pass's ambient light.",
            m_settings.reflectionOcclusion <= 0.0f
                ? "Reflection Occlusion is off: surfaces reflect the sky wherever SSR finds no hit."
                : m_settings.glossyReflections
                ? "Sky reflections fade where the probes see no sky, replaced by the radiance of what their rays hit in "
                  "that direction, so interiors reflect their surroundings."
                : "Sky reflections fade where the probes see no sky, replaced by their blurred irradiance (Glossy "
                  "Reflections is off).",
            !m_settings.reflectionTrace
                ? "Reflection Trace is off: glossy surfaces reflect the probes' light where SSR misses."
                : m_settings.reflectionOcclusion <= 0.0f
                ? "Reflection Trace does nothing while Reflection Occlusion is 0."
                : Format("Reflection Trace: surfaces up to roughness %.2f march the voxel scene along their reflection at "
                         "half resolution and reflect what they meet (surface cache detail where it is on). Needs the "
                         "voxel ray source; skipped with Hardware rays. Quality tiers below High turn it off.",
                         static_cast<double>(m_settings.reflectionTraceRoughness)),
        };
    }
}
