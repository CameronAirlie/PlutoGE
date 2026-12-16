#pragma once
// The graphics quality settings table: one entry per GraphicsQuality ceiling, the single source of truth for its stable
// id, label, range, tier defaults and how it is shown. Validation, the presets, the project manifest, the scripting
// bridge and the editor's Quality Settings panel are all driven by it (docs/GraphicsPresets.md). To add a setting:
// add the member to GraphicsQuality (its default is "no cap"), add an entry here, and apply it where the renderer
// reads its subsystem's settings.

#include "PlutoGE/render/GraphicsQuality.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace PlutoGE::render
{
    inline constexpr std::size_t GraphicsPresetCount = 4;

    // Rows of the Quality Settings panel and of games' settings menus, in display order.
    enum class GraphicsQualityGroup
    {
        Textures,
        Geometry,
        Shadows,
        Lighting,
        Fog,
        Effects,
        PostProcessing,
        Vegetation,
    };
    inline constexpr std::size_t GraphicsQualityGroupCount = 8;

    [[nodiscard]] constexpr std::string_view GraphicsQualityGroupName(GraphicsQualityGroup group) noexcept
    {
        switch (group)
        {
        case GraphicsQualityGroup::Textures: return "Textures";
        case GraphicsQualityGroup::Geometry: return "Geometry";
        case GraphicsQualityGroup::Shadows: return "Shadows";
        case GraphicsQualityGroup::Lighting: return "Lighting";
        case GraphicsQualityGroup::Fog: return "Fog";
        case GraphicsQualityGroup::Effects: return "Effects";
        case GraphicsQualityGroup::PostProcessing: return "Post-processing";
        case GraphicsQualityGroup::Vegetation: return "Vegetation";
        }
        return "Other";
    }

    enum class GraphicsQualityKind
    {
        Toggle,     // allow/skip; stored as 0 or 1
        Count,      // small whole number
        Resolution, // power of two
        Distance,   // world units, edited logarithmically
        Scale,      // share of authored values, shown as a percentage
        Choice,     // one of the named levels in GraphicsQualitySetting::choices, stored as its index
    };

    [[nodiscard]] constexpr std::string_view GraphicsQualityKindName(GraphicsQualityKind kind) noexcept
    {
        switch (kind)
        {
        case GraphicsQualityKind::Toggle: return "Toggle";
        case GraphicsQualityKind::Count: return "Count";
        case GraphicsQualityKind::Resolution: return "Resolution";
        case GraphicsQualityKind::Distance: return "Distance";
        case GraphicsQualityKind::Scale: return "Scale";
        case GraphicsQualityKind::Choice: return "Choice";
        }
        return "Count";
    }

    // Which way a setting's value moves its GPU cost, so tiers can be checked for order: a lower tier should never
    // cost more than a higher one.
    enum class GraphicsQualityCost
    {
        RisesWithValue,
        FallsWithValue,
    };

    struct GraphicsQualitySetting
    {
        using Quality = GraphicsQuality;
        using BoolMember = bool Quality::*;
        using CountMember = std::uint32_t Quality::*;
        using FloatMember = float Quality::*;
        using Member = std::variant<BoolMember, CountMember, FloatMember>;

        std::string_view id; // stable: manifests, the scripting bridge, UI ids and tests. Never rename one.
        std::string_view label;
        std::string_view description;
        GraphicsQualityGroup group;
        GraphicsQualityKind kind;
        Member member;
        double min = 0.0;
        double max = 1.0;
        // The value each built-in tier (Low, Medium, High, Ultra) takes (GraphicsQuality::FromPreset).
        std::array<double, GraphicsPresetCount> tiers{};
        GraphicsQualityCost cost = GraphicsQualityCost::RisesWithValue;
        // Shown after Count and Resolution values ("x" for anisotropy).
        std::string_view unit = {};
        // A Choice's level names, from index 0 (min) to max.
        std::span<const std::string_view> choices = {};

        [[nodiscard]] double Get(const GraphicsQuality &quality) const
        {
            return std::visit([&](auto pointer) { return static_cast<double>(quality.*pointer); }, member);
        }
        // Clamped to [min, max]; resolutions round to a power of two and counts to whole numbers. Non-finite values are
        // ignored.
        void Set(GraphicsQuality &quality, double value) const
        {
            if (!std::isfinite(value)) return;
            value = std::clamp(value, min, max);
            if (kind == GraphicsQualityKind::Resolution)
                value = std::clamp(std::exp2(std::round(std::log2(value))), min, max);
            Assign(quality, value);
        }
        // `value` exactly, converted to the member's type: no clamping (parsing, tier defaults).
        void Assign(GraphicsQuality &quality, double value) const
        {
            std::visit([&](auto pointer) {
                using Value = std::remove_cvref_t<decltype(quality.*pointer)>;
                if constexpr (std::is_same_v<Value, bool>) quality.*pointer = value >= 0.5;
                else if constexpr (std::is_integral_v<Value>) quality.*pointer = static_cast<Value>(std::llround(value));
                else quality.*pointer = static_cast<Value>(value);
            }, member);
        }
        [[nodiscard]] bool Equal(const GraphicsQuality &a, const GraphicsQuality &b) const
        {
            return std::visit([&](auto pointer) { return a.*pointer == b.*pointer; }, member);
        }
        // Within the accepted range and finite.
        [[nodiscard]] bool IsValid(const GraphicsQuality &quality) const
        {
            const double value = Get(quality);
            return std::isfinite(value) && value >= min && value <= max;
        }
        // The value as shown to the user ("On", "2048", "16x", "150 m", "75%").
        [[nodiscard]] std::string Format(double value) const
        {
            const bool forcing = cost == GraphicsQualityCost::FallsWithValue;
            char text[48];
            switch (kind)
            {
            case GraphicsQualityKind::Toggle:
                return value >= 0.5 ? (forcing ? "Forced" : "On") : (forcing ? "Authored" : "Off");
            case GraphicsQualityKind::Count:
            case GraphicsQualityKind::Resolution:
                std::snprintf(text, sizeof(text), "%.0f%.*s", value, static_cast<int>(unit.size()), unit.data());
                break;
            case GraphicsQualityKind::Distance:
                std::snprintf(text, sizeof(text), value < 10.0 ? "%.1f m" : "%.0f m", value);
                break;
            case GraphicsQualityKind::Scale:
                std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
                break;
            case GraphicsQualityKind::Choice:
            {
                const auto index = static_cast<std::size_t>(std::llround((std::max)(value, 0.0)));
                if (index < choices.size()) return std::string(choices[index]);
                std::snprintf(text, sizeof(text), "%.0f", value);
                break;
            }
            }
            return text;
        }
        // Value scaled so a larger number always costs more.
        [[nodiscard]] double Cost(const GraphicsQuality &quality) const
        {
            return cost == GraphicsQualityCost::RisesWithValue ? Get(quality) : -Get(quality);
        }
    };

    namespace detail
    {
        using Q = GraphicsQuality;
        using Tiers = std::array<double, GraphicsPresetCount>;
        using enum GraphicsQualityGroup;
        using enum GraphicsQualityKind;

        // A switch allowing (on) or skipping (off) a feature.
        inline GraphicsQualitySetting Allow(std::string_view id, std::string_view label, std::string_view description,
                                            GraphicsQualityGroup group, bool Q::*member, Tiers tiers,
                                            GraphicsQualityCost cost = GraphicsQualityCost::RisesWithValue)
        {
            return {id, label, description, group, Toggle, member, 0.0, 1.0, tiers, cost};
        }

        // A setting picking one of named levels, stored as the level's index.
        inline GraphicsQualitySetting Choose(std::string_view id, std::string_view label, std::string_view description,
                                             GraphicsQualityGroup group, std::uint32_t Q::*member,
                                             std::span<const std::string_view> choices, Tiers tiers)
        {
            GraphicsQualitySetting setting{id, label, description, group, Choice, member, 0.0,
                                           static_cast<double>(choices.size() - 1), tiers};
            setting.choices = choices;
            return setting;
        }

        // DepthOfFieldQuality and MotionBlurQuality.
        inline constexpr std::array<std::string_view, 3> EffectQualityLevels{"Balanced", "High", "Cinematic"};

        inline const auto &SettingsTable()
        {
            static const std::array table{
                // Textures
                GraphicsQualitySetting{"textureDetail", "Texture detail",
                    "Share of material textures' resolution uploaded: 50% drops each texture's largest level, using a "
                    "quarter of the GPU memory, 25% the next level too. Textures under 256 texels keep full "
                    "resolution. A change uploads every material texture again.",
                    Textures, Scale, &Q::textureDetail, Q::MinTextureDetail, 1.0, {0.5, 1.0, 1.0, 1.0}},
                GraphicsQualitySetting{"anisotropicFiltering", "Anisotropic filtering",
                    "Caps material textures' anisotropic filtering, which keeps surfaces at glancing angles (floors, "
                    "roads) sharp. 1x is plain trilinear filtering.",
                    Textures, Resolution, &Q::anisotropicFiltering, double(Q::MinAnisotropy), double(Q::MaxAnisotropy),
                    {2, 4, 8, 16}, GraphicsQualityCost::RisesWithValue, "x"},
                // Geometry
                GraphicsQualitySetting{"meshDetail", "Mesh detail",
                    "Scales the screen size at which meshes and terrain switch to coarser levels of detail: at 50% they "
                    "switch at twice the size, so from nearer. Meshes without LODs are unaffected; instanced foliage "
                    "follows Foliage detail.",
                    Geometry, Scale, &Q::meshDetail, Q::MinMeshDetail, 1.0, {0.5, 0.75, 1.0, 1.0}},
                GraphicsQualitySetting{"drawDistance", "Draw distance",
                    "Share of each draw's authored draw distance (foliage, scattered props and other distance-culled "
                    "draws). Draws without a draw distance are unaffected.",
                    Geometry, Scale, &Q::drawDistance, Q::MinDrawDistance, 1.0, {0.6, 0.8, 1.0, 1.0}},
                GraphicsQualitySetting{"decalDistance", "Decal distance",
                    "Decals farther from the camera than this are not drawn. The maximum draws them at any distance.",
                    Geometry, Distance, &Q::decalDistance, Q::MinDecalDistance, Q::MaxDecalDistance,
                    {40, 80, Q::MaxDecalDistance, Q::MaxDecalDistance}},
                // Shadows
                GraphicsQualitySetting{"shadowResolution", "Resolution ceiling",
                    "Caps cascaded directional shadow-map resolution. Virtual-shadow budgets and local shadows are "
                    "unchanged.",
                    Shadows, Resolution, &Q::shadowResolution, double(Q::MinShadowResolution),
                    double(Q::MaxShadowResolution), {512, 1024, 2048, 4096}},
                GraphicsQualitySetting{"shadowCascades", "Cascade ceiling", "Caps the authored cascade count.",
                    Shadows, Count, &Q::shadowCascades, double(Q::MinShadowCascades), double(Q::MaxShadowCascades),
                    {1, 2, 4, 4}},
                GraphicsQualitySetting{"shadowDistance", "Distance ceiling",
                    "Caps directional shadow distance and any authored positive caster-distance limit, in world units.",
                    Shadows, Distance, &Q::shadowDistance, Q::MinShadowDistance, Q::MaxShadowDistance,
                    {40, 80, 150, 300}},
                Allow("cascadedShadows", "Force cascaded shadows",
                    "On: selects cascaded directional shadows, usually cheaper than virtual shadow maps. Off: keeps the "
                    "scene's authored shadow method.",
                    Shadows, &Q::cascadedShadows, {1, 1, 0, 0}, GraphicsQualityCost::FallsWithValue),
                GraphicsQualitySetting{"spotShadowResolution", "Spot light shadows",
                    "Caps the resolution of spot lights' virtual shadow maps. Lower is blurrier and renders fewer "
                    "shadow pages. Point light shadows are unchanged.",
                    Shadows, Resolution, &Q::spotShadowResolution, double(Q::MinSpotShadowResolution),
                    double(Q::MaxSpotShadowResolution), {512, 1024, 2048, 2048}},
                GraphicsQualitySetting{"pointShadowResolution", "Point light shadows",
                    "Caps the size of each face of a point light's shadow cube. Lower is blurrier and renders and "
                    "stores less; a change rebuilds the point shadow atlas.",
                    Shadows, Resolution, &Q::pointShadowResolution, double(Q::MinPointShadowResolution),
                    double(Q::MaxPointShadowResolution), {256, 512, 512, 512}},
                GraphicsQualitySetting{"localShadowMaps", "Shadowed local lights",
                    "Caps how many point and spot lights get a shadow map in the shared local shadow atlas, most "
                    "important first (spots with a virtual shadow map do not count). Lights past it shine through "
                    "walls unless traced shadows stop them. More lights share the atlas at lower resolution.",
                    Shadows, Count, &Q::localShadowMaps, double(Q::MinLocalShadowMaps), double(Q::MaxLocalShadowMaps),
                    {4, 8, 16, 32}},
                Allow("contactShadows", "Contact shadows",
                    "Allows screen-space contact shadows from the sun and local lights.", Shadows, &Q::contactShadows,
                    {0, 1, 1, 1}),
                Allow("contactHardeningShadows", "Contact-hardening shadows",
                    "Allows the sun's shadows to sharpen where objects touch and soften with height, from a search "
                    "of the shadow map around each pixel (the sun's Source Angle). About a dozen extra texel reads per "
                    "pixel; off, shadows keep one width.", Shadows, &Q::contactHardeningShadows, {0, 0, 1, 1}),
                Allow("distantShadows", "Distant shadows",
                    "Allows terrain and forest canopies to shadow the landscape past the shadow distance, from coarse "
                    "maps rebuilt only when the terrain, foliage or sun changes. A few texel reads per pixel.", Shadows,
                    &Q::distantShadows, {1, 1, 1, 1}),
                Allow("tracedShadows", "Traced shadows",
                    "Allows local lights without a shadow map to be traced against the world, so their light stops at "
                    "walls, floors and terrain.", Shadows, &Q::tracedShadows, {0, 1, 1, 1}),
                Allow("foliageShadowSway", "Foliage shadow sway",
                    "Lets swaying foliage sway in the sun's virtual shadow maps. Off, those shadows hold the rest pose "
                    "and stay cached, which is much cheaper under a dense canopy; the plants still sway.", Shadows,
                    &Q::foliageShadowSway, {0, 1, 1, 1}),
                // Lighting
                Allow("ambientOcclusion", "Ambient occlusion", "Allows SSAO.", Lighting, &Q::ambientOcclusion,
                    {0, 1, 1, 1}),
                GraphicsQualitySetting{"ambientOcclusionSamples", "Ambient occlusion samples",
                    "Caps SSAO's samples per pixel. Fewer are cheaper and noisier; its temporal filter hides some of it.",
                    Lighting, Count, &Q::ambientOcclusionSamples, double(Q::MinAmbientOcclusionSamples),
                    double(Q::MaxAmbientOcclusionSamples), {8, 16, 32, 32}},
                Allow("globalIllumination", "Global illumination",
                    "Allows SSGI, DDGI probes and voxel cone tracing GI. Baked ambient volumes stay on.", Lighting,
                    &Q::globalIllumination, {0, 0, 1, 1}),
                GraphicsQualitySetting{"giRays", "GI rays per probe",
                    "Caps the rays each DDGI probe traces per update. Fewer converge more slowly and flicker more under "
                    "moving light. A change restarts the probes.",
                    Lighting, Count, &Q::giRays, double(Q::MinGiRays), double(Q::MaxGiRays), {64, 96, 256, 256}},
                GraphicsQualitySetting{"ssgiSteps", "Screen-space GI steps",
                    "Caps the steps each screen-space GI ray marches; fewer miss thin and distant bounce light.",
                    Lighting, Count, &Q::ssgiSteps, double(Q::MinSsgiSteps), double(Q::MaxSsgiSteps), {8, 12, 32, 32}},
                GraphicsQualitySetting{"ssgiRays", "Screen-space GI rays",
                    "Caps screen-space GI's rays per pixel; fewer are noisier before its temporal filter settles.",
                    Lighting, Count, &Q::ssgiRays, double(Q::MinSsgiRays), double(Q::MaxSsgiRays), {1, 1, 4, 4}},
                GraphicsQualitySetting{"vctCones", "Voxel GI cones",
                    "Caps the cones voxel cone tracing GI traces per pixel; fewer give blotchier indirect light.",
                    Lighting, Count, &Q::vctCones, double(Q::MinVctCones), double(Q::MaxVctCones), {3, 4, 6, 6}},
                GraphicsQualitySetting{"vctTraceResolution", "Voxel GI resolution",
                    "Caps the share of the view voxel cone tracing GI is traced at (rounded to a whole divisor).",
                    Lighting, Scale, &Q::vctTraceResolution, Q::MinVctTraceResolution, 1.0, {0.25, 0.25, 1.0, 1.0}},
                Allow("reflections", "Screen-space reflections",
                    "Allows SSR; material environment reflections and reflection captures remain.", Lighting,
                    &Q::reflections, {0, 0, 1, 1}),
                GraphicsQualitySetting{"reflectionSteps", "Reflection steps",
                    "Caps the steps each screen-space reflection ray marches; fewer miss thin and distant objects.",
                    Lighting, Count, &Q::reflectionSteps, double(Q::MinReflectionSteps), double(Q::MaxReflectionSteps),
                    {16, 32, 128, 128}},
                Allow("physicallyBasedSky", "Physically based sky",
                    "Lets a Physical Sky use its Physically Based atmosphere: multiple scattering, altitude and aerial "
                    "perspective. Off, it draws with the Analytic model, about 0.3 ms cheaper on an integrated GPU.",
                    Lighting, &Q::physicallyBasedSky, {0, 1, 1, 1}),
                Allow("volumetrics", "Volumetric clouds",
                    "Allows volumetric clouds. Fog is never skipped: the Fog rows make it cheaper instead.", Lighting,
                    &Q::volumetrics, {0, 0, 1, 1}),
                GraphicsQualitySetting{"cloudSteps", "Cloud steps",
                    "Caps the steps each volumetric cloud ray marches; fewer show coarser, noisier cloud shapes.",
                    Lighting, Count, &Q::cloudSteps, double(Q::MinCloudSteps), double(Q::MaxCloudSteps),
                    {16, 24, 128, 128}},
                GraphicsQualitySetting{"cloudResolution", "Cloud resolution",
                    "Caps the share of the view volumetric clouds are traced at (rounded to a whole divisor). Clouds "
                    "traced at half resolution, the default, keep that on High.",
                    Lighting, Scale, &Q::cloudResolution, Q::MinCloudResolution, 1.0, {0.25, 0.5, 1.0, 1.0}},
                // Fog
                GraphicsQualitySetting{"fogSteps", "March steps",
                    "Caps the steps each pixel of the volumetric fog marches. Fewer steps follow shafts and fog volumes "
                    "more coarsely along the view.",
                    Fog, Count, &Q::fogSteps, double(Q::MinFogSteps), double(Q::MaxFogSteps), {8, 12, 64, 64}},
                GraphicsQualitySetting{"fogResolution", "Trace resolution",
                    "Caps the share of the view's resolution the volumetric fog is traced at: 100% full, 50% half, 25% "
                    "a quarter (rounded to a whole divisor). Scenes that trace it at half resolution already keep that.",
                    Fog, Scale, &Q::fogResolution, Q::MinFogResolution, 1.0, {0.25, 0.5, 1.0, 1.0}},
                GraphicsQualitySetting{"fogFroxelDetail", "Froxel detail",
                    "Caps the resolution of the fog's lighting grid along each axis: at 50% it lights an eighth of the "
                    "cells, so shafts and light glow soften.",
                    Fog, Scale, &Q::fogFroxelDetail, Q::MinFogFroxelDetail, 1.0, {0.5, 0.5, 1.0, 1.0}},
                // Effects
                GraphicsQualitySetting{"particleDensity", "Particle density",
                    "Share of each particle system's emission, over time and in bursts (at least one particle per "
                    "burst): fewer particles to simulate and to fill. Lifetimes and motion stay as authored.",
                    Effects, Scale, &Q::particleDensity, Q::MinParticleDensity, 1.0, {0.5, 0.75, 1.0, 1.0}},
                // Post-processing
                GraphicsQualitySetting{"renderScale", "Render scale",
                    "Share of the output resolution that views with TAA render at; TAA upsamples each frame to the "
                    "output, gathering detail over several frames. 75% shades about half the pixels. Views without TAA, "
                    "and views using DLSS or FSR2 (which have their own quality modes), render at full resolution.",
                    PostProcessing, Scale, &Q::renderScale, Q::MinRenderScale, 1.0, {0.75, 1.0, 1.0, 1.0}},
                Allow("bloom", "Bloom and lens flare", "Allows bloom and lens flare.", PostProcessing, &Q::bloom,
                    {0, 1, 1, 1}),
                GraphicsQualitySetting{"bloomPasses", "Bloom passes",
                    "Caps bloom's downsample passes. Fewer give a tighter, cheaper glow.",
                    PostProcessing, Count, &Q::bloomPasses, double(Q::MinBloomPasses), double(Q::MaxBloomPasses),
                    {3, 4, 8, 8}},
                Allow("depthOfField", "Depth of field", "Allows the depth-of-field effect.", PostProcessing,
                    &Q::depthOfField, {0, 0, 0, 1}),
                Choose("depthOfFieldQuality", "Depth of field quality",
                    "Caps the depth-of-field effect's quality level (its sample pattern).", PostProcessing,
                    &Q::depthOfFieldQuality, EffectQualityLevels, {0, 0, 1, 2}),
                Allow("motionBlur", "Motion blur", "Allows the motion-blur effect.", PostProcessing, &Q::motionBlur,
                    {0, 0, 0, 1}),
                Choose("motionBlurQuality", "Motion blur quality",
                    "Caps the motion-blur effect's quality level (its samples along the motion).", PostProcessing,
                    &Q::motionBlurQuality, EffectQualityLevels, {0, 0, 1, 2}),
                // Vegetation
                Allow("terrainAntiTiling", "Terrain anti-tiling",
                    "Lets terrain layers tile stochastically, which hides repeats but fetches each layer map twice. Off, "
                    "they tile plainly.", Vegetation, &Q::terrainAntiTiling, {0, 1, 1, 1}),
                GraphicsQualitySetting{"foliageDetail", "Foliage detail",
                    "Caps instanced foliage detail. Below 100%, plants switch to coarser LODs, and trees to their "
                    "impostors, from nearer: 50% does so at twice the screen size.",
                    Vegetation, Scale, &Q::foliageDetail, MinFoliageDetail, MaxFoliageDetail, {0.6, 0.75, 1.0, 1.0}},
                GraphicsQualitySetting{"grassDensity", "Grass density",
                    "Share of each detail grass layer's authored clumps per square metre.",
                    Vegetation, Scale, &Q::grassDensity, Q::MinGrassDensity, 1.0, {0.4, 0.7, 1.0, 1.0}},
                GraphicsQualitySetting{"grassDistance", "Grass distance",
                    "Share of each detail grass layer's authored draw, full-density and LOD distances.",
                    Vegetation, Scale, &Q::grassDistance, Q::MinGrassDistance, 1.0, {0.5, 0.75, 1.0, 1.0}},
            };
            return table;
        }
    }

    // Every setting, in display order within its group.
    [[nodiscard]] inline std::span<const GraphicsQualitySetting> GetGraphicsQualitySettings()
    {
        return detail::SettingsTable();
    }

    [[nodiscard]] inline const GraphicsQualitySetting *FindGraphicsQualitySetting(std::string_view id)
    {
        for (const auto &setting : GetGraphicsQualitySettings())
            if (setting.id == id) return &setting;
        return nullptr;
    }

    inline bool GraphicsQuality::IsValid() const noexcept
    {
        for (const auto &setting : GetGraphicsQualitySettings())
            if (!setting.IsValid(*this)) return false;
        return true;
    }

    inline GraphicsQuality GraphicsQuality::FromPreset(GraphicsPreset preset)
    {
        const auto tier = static_cast<std::size_t>(preset);
        if (tier >= GraphicsPresetCount) throw std::invalid_argument("Unknown graphics preset");
        GraphicsQuality result;
        result.enabled = true;
        for (const auto &setting : GetGraphicsQualitySettings())
            setting.Assign(result, setting.tiers[tier]);
        return result;
    }

    // ---- Keyed text form ------------------------------------------------------------------------------------------
    // "enabled=1<sep>shadowResolution=2048<sep>..." with every setting by id. It is the project manifest's
    // QUALITY_TIER record and the scripting bridge's wire format, so neither depends on the settings' order or count:
    // a setting added later takes its default where a record predates it.

    inline constexpr std::string_view GraphicsQualityEnabledKey = "enabled";

    [[nodiscard]] inline std::string FormatGraphicsQuality(const GraphicsQuality &quality, char separator = '\t')
    {
        std::string text;
        text.reserve(1024);
        text.append(GraphicsQualityEnabledKey).append(quality.enabled ? "=1" : "=0");
        for (const auto &setting : GetGraphicsQualitySettings())
        {
            text.push_back(separator);
            text.append(setting.id).push_back('=');
            std::visit([&](auto pointer) {
                using Value = std::remove_cvref_t<decltype(quality.*pointer)>;
                if constexpr (std::is_same_v<Value, bool>) text.push_back(quality.*pointer ? '1' : '0');
                else
                {
                    char buffer[32];
                    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), quality.*pointer);
                    text.append(buffer, result.ptr);
                }
            }, setting.member);
        }
        return text;
    }

    enum class UnknownGraphicsQualityKeys
    {
        Reject, // the scripting bridge: both sides are built together, so an unknown key is a bug
        Ignore, // manifests: a setting since removed must not stop a project loading
    };

    // Applies the "id=value" entries in `text` (separated by spaces, tabs, newlines or ';') onto `quality`; settings
    // without an entry keep their value. Values must parse exactly: 0 or 1 for switches, whole numbers for counts. Ranges
    // are not checked here (GraphicsQuality::IsValid).
    inline bool ParseGraphicsQuality(std::string_view text, GraphicsQuality &quality, UnknownGraphicsQualityKeys unknown,
                                     std::string *error = nullptr)
    {
        const auto fail = [&](std::string message)
        {
            if (error) *error = std::move(message);
            return false;
        };
        const auto isSeparator = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';'; };
        std::size_t position = 0;
        while (position < text.size())
        {
            while (position < text.size() && isSeparator(text[position])) ++position;
            std::size_t end = position;
            while (end < text.size() && !isSeparator(text[end])) ++end;
            if (end == position) break;
            const auto entry = text.substr(position, end - position);
            position = end;
            const auto equals = entry.find('=');
            if (equals == std::string_view::npos || equals == 0 || equals + 1 == entry.size())
                return fail("Malformed quality entry '" + std::string(entry) + "'");
            const auto key = entry.substr(0, equals), value = entry.substr(equals + 1);
            const auto parseExactly = [&](auto &target)
            {
                const auto result = std::from_chars(value.data(), value.data() + value.size(), target);
                return result.ec == std::errc{} && result.ptr == value.data() + value.size();
            };
            if (key == GraphicsQualityEnabledKey)
            {
                int flag = -1;
                if (!parseExactly(flag) || (flag != 0 && flag != 1)) return fail("Invalid quality value '" + std::string(entry) + "'");
                quality.enabled = flag == 1;
                continue;
            }
            const auto *setting = FindGraphicsQualitySetting(key);
            if (!setting)
            {
                if (unknown == UnknownGraphicsQualityKeys::Ignore) continue;
                return fail("Unknown quality setting '" + std::string(key) + "'");
            }
            bool parsed = false;
            std::visit([&](auto pointer) {
                using Value = std::remove_cvref_t<decltype(quality.*pointer)>;
                if constexpr (std::is_same_v<Value, bool>)
                {
                    int flag = -1;
                    parsed = parseExactly(flag) && (flag == 0 || flag == 1);
                    if (parsed) quality.*pointer = flag == 1;
                }
                else
                {
                    Value parsedValue{};
                    parsed = parseExactly(parsedValue);
                    if (parsed) quality.*pointer = parsedValue;
                }
            }, setting->member);
            if (!parsed) return fail("Invalid quality value '" + std::string(entry) + "'");
        }
        return true;
    }

    // One line per setting, tab-separated: id, label, group, kind, min, max, Low, Medium, High, Ultra, cost
    // ("rises"/"falls"), unit, description, and a Choice's level names joined by '|'. Games build settings menus from
    // it through the scripting bridge.
    [[nodiscard]] inline std::string DescribeGraphicsQualitySettings()
    {
        std::string text;
        const auto number = [&](double value)
        {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            text.append(buffer, result.ptr);
        };
        for (const auto &setting : GetGraphicsQualitySettings())
        {
            text.append(setting.id).push_back('\t');
            text.append(setting.label).push_back('\t');
            text.append(GraphicsQualityGroupName(setting.group)).push_back('\t');
            text.append(GraphicsQualityKindName(setting.kind)).push_back('\t');
            number(setting.min); text.push_back('\t');
            number(setting.max);
            for (const double tier : setting.tiers) { text.push_back('\t'); number(tier); }
            text.append(setting.cost == GraphicsQualityCost::RisesWithValue ? "\trises\t" : "\tfalls\t");
            text.append(setting.unit).push_back('\t');
            text.append(setting.description).push_back('\t');
            for (std::size_t choice = 0; choice < setting.choices.size(); ++choice)
            {
                if (choice) text.push_back('|');
                text.append(setting.choices[choice]);
            }
            text.push_back('\n');
        }
        return text;
    }
}
