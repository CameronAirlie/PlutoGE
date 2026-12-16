#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/VctRelighting.h"
#include "PlutoGE/render/VctSceneSelection.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/DirectionalShadowLighting.h"
#include "PlutoGE/render/postprocess/VoxelConeTracingEffect.h"
#include "PlutoGE/render/postprocess/ColorGradingEffect.h"
#include "PlutoGE/render/postprocess/ChromaticAberrationEffect.h"
#include "PlutoGE/render/postprocess/BloomEffect.h"
#include "PlutoGE/render/postprocess/DepthOfFieldEffect.h"
#include "PlutoGE/render/postprocess/AutoExposureEffect.h"
#include "PlutoGE/render/postprocess/PostProcessEffectFactory.h"
#include "PlutoGE/render/postprocess/FXAAEffect.h"
#include "PlutoGE/render/postprocess/GammaCorrectionEffect.h"
#include "PlutoGE/render/postprocess/ToneMappingEffect.h"
#include "PlutoGE/render/postprocess/TAAEffect.h"
#include "PlutoGE/render/postprocess/SSAOEffect.h"
#include "PlutoGE/render/postprocess/LSAOEffect.h"
#include "PlutoGE/render/postprocess/SSGIEffect.h"
#include "PlutoGE/render/postprocess/SSREffect.h"
#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/postprocess/SceneCompositeEffect.h"
#include "../engine/render/src/TemporalSampling.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <span>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace
{
    bool Near(float lhs, float rhs) { return std::abs(lhs - rhs) < 0.0001f; }
}

int main()
{
    using namespace PlutoGE::render;

    // Disposable rigid effects must not enter an authored static GI cache.
    RenderCommand fixed, transient;
    fixed.mesh = reinterpret_cast<decltype(fixed.mesh)>(1);
    fixed.material = reinterpret_cast<decltype(fixed.material)>(1);
    fixed.isStatic = true;
    transient = fixed; transient.isStatic = false;
    std::vector<RenderCommand> source{fixed, transient}, selected;
    SelectVctScene(source, selected);
    if (selected.size() != 1 || !selected.front().isStatic) return 120;
    source.erase(source.begin()+1);
    SelectVctScene(source, selected);
    if (selected.size() != 1 || !selected.front().isStatic) return 121;
    source = {transient}; SelectVctScene(source, selected);
    if (selected.size() != 1) return 122; // Preserve unclassified imported scenes.
    source.clear(); SelectVctScene(source, selected);
    if (!selected.empty()) return 123;

    // Physical units and derived bounds, independent of a graphics context.
    PlutoGE::scene::LightComponent physicalLight;
    physicalLight.SetIntensity(1);
    const float radius = physicalLight.GetLight().GetRange();
    if (!Near(radius, 10) || !Near(LocalLightAttenuation(1, radius), 1) ||
        !Near(LocalLightAttenuation(2, radius), .25f) ||
        LocalLightAttenuation(radius, radius) != 0 || !std::isfinite(LocalLightAttenuation(0, radius))) return 101;
    // 1 cd gives 1 lux at 1 m; a quarter of the illuminance doubles the radius.
    if (!Near(LocalLightRadiusAtIlluminance(1, glm::vec3(1), 1), 1) ||
        !Near(LocalLightRadiusAtIlluminance(4, glm::vec3(1), 1), 2) ||
        !Near(LocalLightRadiusAtIlluminance(1, glm::vec3(1), .01f), radius) ||
        LocalLightRadiusAtIlluminance(1, glm::vec3(1), 0) != 0) return 124;
    physicalLight.ClearDirty();
    physicalLight.SetIntensity(4);
    if (!physicalLight.IsDirty() || !Near(physicalLight.GetLight().GetRange(), radius * 2)) return 102;
    physicalLight.ClearDirty();
    physicalLight.SetColor({.25f, .25f, .25f});
    if (!physicalLight.IsDirty() || !Near(physicalLight.GetLight().GetRange(), radius)) return 103;
    physicalLight.Deserialize({{.name = "Range", .type = PlutoGE::scene::PropertyType::Float, .value = "999"}});
    if (!Near(physicalLight.GetLight().GetRange(), radius)) return 104;
    const auto lightProperties = physicalLight.Serialize();
    if (std::any_of(lightProperties.begin(), lightProperties.end(), [](const auto &p) { return p.name == "Range"; })) return 105;
    physicalLight.SetIntensity(-1);
    if (physicalLight.GetLight().GetRange() != 0) return 106;

    physicalLight.SetLightType(PlutoGE::scene::LightType::Spot);
    physicalLight.SetSpotCone(30, 80);
    if (!physicalLight.IsDirty()) return 107;
    PlutoGE::scene::LightComponent restoredSpot;
    restoredSpot.Deserialize(physicalLight.Serialize());
    if (!Near(restoredSpot.GetLight().spotCone.innerAngle, 30) || !Near(restoredSpot.GetLight().spotCone.outerAngle, 80)) return 108;
    restoredSpot.Deserialize({{"Outer Cone Angle (degrees)", PlutoGE::scene::PropertyType::Float, "10"}});
    if (!Near(restoredSpot.GetLight().spotCone.innerAngle, 10) || !Near(restoredSpot.GetLight().spotCone.outerAngle, 10)) return 109;
    restoredSpot.SetSpotCone(-20, 300);
    if (!Near(restoredSpot.GetLight().spotCone.innerAngle, 0) || !Near(restoredSpot.GetLight().spotCone.outerAngle, 179)) return 110;
    const auto defaults = SpotCone{}.Cosines();
    if (!Near(defaults.x, .9f) || !Near(defaults.y, .975f)) return 111;

    PlutoGE::scene::LightComponent configuredSun;
    configuredSun.SetLightType(PlutoGE::scene::LightType::Directional);
    using PlutoGE::scene::PropertyType;
    configuredSun.Deserialize({{"VSM Pool Pages", PropertyType::Int, "576"},
        {"VSM Spotlight Resolution", PropertyType::Int, "1024"}, {"VSM Maximum Page Age", PropertyType::Int, "12"},
        {"VSM Allow Oversized Pages", PropertyType::Bool, "false"}, {"VSM Coarse Minimum Caster Texels", PropertyType::Float, "1.25"},
        {"VSM Page Updates per Frame", PropertyType::Int, "500"}});
    PlutoGE::scene::LightComponent restoredSun;
    restoredSun.Deserialize(configuredSun.Serialize());
    BasicLighting shadowSettings;
    PlutoGE::scene::ApplyDirectionalShadowSettings(shadowSettings, restoredSun.GetLight().directionalShadowSettings);
    if (shadowSettings.virtualShadowPoolPages != 576 || shadowSettings.virtualShadowSpotResolution != 1024 ||
        shadowSettings.virtualShadowMaxPageAge != 12 || shadowSettings.virtualShadowAllowOversizedPages ||
        !Near(shadowSettings.virtualShadowCoarseMinCasterTexels, 1.25f) || shadowSettings.virtualShadowPageBudget != 500) return 112;

    VoxelConeTracingEffect vct;
    std::array<VctLocalLight, 1> oldLight{{{{2,2,2,1}, {1,1,1,1}, {}, {}}}};
    auto movedLight = oldLight;
    movedLight[0].positionRange.x = 6;
    const auto region = VctChangedLightRegion(oldLight, movedLight, glm::vec3(0), 8, 32, false);
    if (region.origin != glm::uvec4(4,4,4,0) || region.extent != glm::uvec4(24,8,8,0)) return 130;
    if (VctChangedLightRegion(oldLight, oldLight, glm::vec3(0), 8, 32, false).VoxelCount() != 0) return 131;
    if (VctChangedLightRegion(oldLight, {}, glm::vec3(0), 8, 32, false).VoxelCount() != 512) return 132;
    if (VctChangedLightRegion({}, {}, glm::vec3(0), 8, 32, true).VoxelCount() != 32768) return 133;
    // Half-open dirty bounds must include opacity neighbours and every affected
    // parent, including odd coordinates and the last voxel of a cascade.
    const auto edge = VctResolveRegion({{31,0,15,0}, {1,1,2,0}}, 32);
    if (edge.origin != glm::uvec4(30,0,14,0) || edge.extent != glm::uvec4(2,2,4,0)) return 140;
    const auto mip = VctNextMipRegion({{3,5,31,0},{2,2,1,0}});
    if (mip.origin != glm::uvec4(1,2,15,0) || mip.extent != glm::uvec4(2,2,1,0)) return 141;
    if (VctResolveRegion({},32).VoxelCount() || VctNextMipRegion({}).VoxelCount()) return 142;
    const auto united = VctUnionRegion({{2,4,6,0},{2,2,2,0}}, {{7,1,6,0},{1,1,1,0}});
    if (united.origin != glm::uvec4(2,1,6,0) || united.extent != glm::uvec4(6,5,2,0)) return 143;
    VctProbeSchedule priority;
    priority.Prioritize({2,3,4}, {4,4,5});
    unsigned updated = 0;
    const auto update = [&](unsigned first, unsigned count) {
        if (first != 2 + 3 * 16 + 4 * 256 || count != 2) throw std::runtime_error("Incorrect priority probe region");
        updated += count;
    };
    if (priority.UpdatePriority(8, update) != 2 || updated != 2 || priority.UpdatePriority(8, update) != 0) return 134;
    if (!Near(vct.GetSettings().updateSpeed, 1.0f)) return 112;
    vct.ApplyParameters({{"Update Interval", PostProcessParameterType::Int, "8"}});
    if(vct.GetSettings().updateInterval!=8 || VctUpdateInterval(8,4)!=2) return 118;
    vct.ApplyParameters({{"Refresh Interval (frames)", PostProcessParameterType::Int, "1"}});
    if(vct.GetSettings().updateInterval!=1 || VctUpdateInterval(1,4)!=1 ||
       !Near(VctHistoryWeight(.92f,4),std::pow(.92f,4))) return 119;

    vct.ApplyParameters({{"Update Speed", PostProcessParameterType::Float, "4"}});
    VoxelConeTracingEffect savedSpeed;
    savedSpeed.ApplyParameters(vct.GetParameters());
    if (!Near(savedSpeed.GetSettings().updateSpeed, 4) ||
        !Near(AdaptPostProcessEffect(savedSpeed, .1f, 1000)->parameters[5].z, 3)) return 113;
    if (VctUpdateBudget(65536, 4) != 262144 || VctUpdateBudget(8, .25f) != 2 ||
        VctBounceSlices(128, 4) != 16 || VctUpdateInterval(8, 4) != 2) return 114;
    VctProbeSchedule slowSchedule, fastSchedule;
    slowSchedule.Refresh(); fastSchedule.Refresh();
    for (int frame = 0; frame < 16; ++frame)
    {
        slowSchedule.Advance(slowSchedule.Budget(64, .25f), .25f);
        fastSchedule.Advance(fastSchedule.Budget(64, 4), 4);
    }
    if (slowSchedule.initialized != 256 || fastSchedule.initialized != 4096) return 115;
    vct.ApplyParameters({{"Update Speed", PostProcessParameterType::Float, "nan"}});
    if (!Near(vct.GetSettings().updateSpeed, 1)) return 116;
    vct.ApplyParameters({{"Update Speed", PostProcessParameterType::Float, "1000"}});
    if (!Near(vct.GetSettings().updateSpeed, 16)) return 117;
    vct.ApplyParameters({{"Update Speed", PostProcessParameterType::Float, "1"}});

    for (const bool enabled : {false, true})
    {
        vct.ApplyParameters({{.name = "Inject Local Lights", .type = PostProcessParameterType::Bool,
                              .value = enabled ? "true" : "false"}});
        const auto packet = AdaptPostProcessEffect(vct);
        if (!packet || !Near(packet->parameters[4].w, enabled ? 1.0f : 0.0f) ||
            !Near(packet->parameters[2].z, float(vct.GetSettings().traceResolutionDivisor)))
            return 99;
    }

    vct.ApplyParameters({{.name = "Local Light Bounce", .type = PostProcessParameterType::Float, .value = "3"}});
    if (!Near(AdaptPostProcessEffect(vct)->parameters[5].x, 2.0f) ||
        !Near(vct.GetSettings().localLightBounce, 3.0f)) return 100;

    for (const float gain : {0.0f, 0.5f, 1.0f})
    {
        vct.ApplyParameters({{.name = "Secondary Bounce", .type = PostProcessParameterType::Float,
                              .value = std::to_string(gain)}});
        if (!Near(AdaptPostProcessEffect(vct)->parameters[5].y, gain) ||
            !Near(vct.GetSettings().secondaryBounce, gain)) return 107;
        // Exercise the camera decoration actually used by RhiSceneRenderer.
        // It previously replaced these gains with near/far clipping distances,
        // silently forcing secondary GI on even when its control was zero.
        for (const float farPlane : {100.0f, 5000.0f})
        {
            const auto scenePacket = AdaptPostProcessEffect(vct, 0.1f, farPlane);
            if (!scenePacket || !Near(scenePacket->parameters[5].y, gain) ||
                !Near(scenePacket->parameters[5].x, 2.0f))
            {
                std::cerr << "Scene camera parameters overwrote VCT bounce controls\n";
                return 108;
            }
        }
    }

    SSAOEffect cameraAo;
    const auto cameraAoPacket = AdaptPostProcessEffect(cameraAo, 0.1f, 5000.0f);
    if (!cameraAoPacket || !Near(cameraAoPacket->parameters[5].x, 0.1f) ||
        !Near(cameraAoPacket->parameters[5].y, 5000.0f)) return 109;
    DepthOfFieldEffect cameraDof;
    const auto cameraDofPacket = AdaptPostProcessEffect(cameraDof, 0.1f, 5000.0f);
    if (!cameraDofPacket || !Near(cameraDofPacket->parameters[2].x, 0.1f) ||
        !Near(cameraDofPacket->parameters[2].y, 5000.0f)) return 110;

    ToneMappingEffect toneMapping(1.7f, 2.0f);
    const auto tonePacket = AdaptPostProcessEffect(toneMapping);
    if (!tonePacket || tonePacket->type != BasicPostProcessEffectType::ToneMapping ||
        !Near(tonePacket->exposure, 1.7f) || !Near(tonePacket->gamma, 2.0f))
        return 1;
    // The curve reaches lane 0.x; presets without it keep ACES, and out-of-range values clamp.
    if (!Near(tonePacket->parameters[0].x, 0.0f))
        return 154;
    toneMapping.SetParameters({PostProcessParameter{.name = "Curve", .value = "1"}});
    if (toneMapping.GetCurve() != ToneMappingCurve::AgX || !Near(AdaptPostProcessEffect(toneMapping)->parameters[0].x, 1.0f))
        return 155;
    toneMapping.SetParameters({PostProcessParameter{.name = "Curve", .value = "9"}});
    if (toneMapping.GetCurve() != ToneMappingCurve::PbrNeutral)
        return 156;

    GammaCorrectionEffect gammaCorrection(1.8f);
    const auto gammaPacket = AdaptPostProcessEffect(gammaCorrection);
    if (!gammaPacket || gammaPacket->type != BasicPostProcessEffectType::GammaCorrection ||
        !Near(gammaPacket->gamma, 1.8f))
        return 2;

    FXAAEffect fxaa(FXAAQualityPreset::X4);
    const auto fxaaPacket = AdaptPostProcessEffect(fxaa);
    if (!fxaaPacket || fxaaPacket->type != BasicPostProcessEffectType::FXAA || fxaaPacket->quality != 1)
        return 3;

    ColorGradingEffect colorGrading(0.1f, 1.2f, 0.8f, -0.2f);
    colorGrading.ApplyParameters({
        {.name = "Tint", .type = PostProcessParameterType::Float, .value = "0.15"},
        {.name = "Vibrance", .type = PostProcessParameterType::Float, .value = "0.25"},
        {.name = "Lift", .type = PostProcessParameterType::Float, .value = "0.05"},
        {.name = "Gamma", .type = PostProcessParameterType::Float, .value = "1.1"},
        {.name = "Gain", .type = PostProcessParameterType::Float, .value = "1.3"},
        {.name = "Vignette", .type = PostProcessParameterType::Float, .value = "0.4"},
    });
    const auto colorPacket = AdaptPostProcessEffect(colorGrading);
    if (!colorPacket || colorPacket->type != BasicPostProcessEffectType::ColorGrading ||
        !Near(colorPacket->parameters[0].x, 0.1f) || !Near(colorPacket->parameters[0].y, 1.2f) ||
        !Near(colorPacket->parameters[1].x, 0.15f) || !Near(colorPacket->parameters[1].w, 1.1f) ||
        !Near(colorPacket->parameters[2].x, 1.3f) || !Near(colorPacket->parameters[2].z, 0.4f))
        return 4;

    ChromaticAberrationEffect chromaticAberration(0.012f);
    const auto chromaticPacket = AdaptPostProcessEffect(chromaticAberration);
    if (!chromaticPacket || chromaticPacket->type != BasicPostProcessEffectType::ChromaticAberration ||
        !Near(chromaticPacket->parameters[0].x, 0.012f))
        return 5;

    const auto &registeredTypes = GetRegisteredPostProcessEffectTypes();
    if (std::find(registeredTypes.begin(), registeredTypes.end(), "ChromaticAberration") == registeredTypes.end() ||
        !CreatePostProcessEffect("ChromaticAberration"))
        return 6;

    BloomEffect bloom;
    bloom.ApplyParameters({{.name = "Intensity", .type = PostProcessParameterType::Float, .value = "1.25"},
                           {.name = "Iterations", .type = PostProcessParameterType::Int, .value = "4"}});
    const auto bloomPacket = AdaptPostProcessEffect(bloom);
    if (!bloomPacket || bloomPacket->type != BasicPostProcessEffectType::Bloom ||
        !Near(bloomPacket->parameters[0].x, 1.25f) || bloomPacket->quality != 4)
        return 7;

    if (!IsRhiPostProcessEffectSupported("FXAA") ||
        !IsRhiPostProcessEffectSupported("ColorGrading") ||
        !IsRhiPostProcessEffectSupported("ChromaticAberration") ||
        !IsRhiPostProcessEffectSupported("Bloom"))
        return 8;

    DepthOfFieldEffect depthOfField;
    depthOfField.ApplyParameters({{.name = "Auto Focus", .type = PostProcessParameterType::Bool, .value = "false"},
                                  {.name = "Focus Distance", .type = PostProcessParameterType::Float, .value = "12.5"},
                                  {.name = "F-Stop", .type = PostProcessParameterType::Float, .value = "1.8"},
                                  {.name = "Max Blur Radius", .type = PostProcessParameterType::Float, .value = "7.0"}});
    const auto depthOfFieldPacket = AdaptPostProcessEffect(depthOfField);
    if (!depthOfFieldPacket || depthOfFieldPacket->type != BasicPostProcessEffectType::DepthOfField ||
        !Near(depthOfFieldPacket->parameters[0].x, 12.5f) ||
        !Near(depthOfFieldPacket->parameters[0].z, 1.8f) ||
        !Near(depthOfFieldPacket->parameters[1].x, 7.0f) ||
        depthOfFieldPacket->parameters[1].w != 0.0f ||
        !IsRhiPostProcessEffectSupported("DepthOfField"))
        return 9;

    AutoExposureEffect autoExposure;
    autoExposure.ApplyParameters({{.name = "Key Value", .type = PostProcessParameterType::Float, .value = "0.22"},
                                  {.name = "Max Exposure", .type = PostProcessParameterType::Float, .value = "3.5"}});
    const auto exposurePacket = AdaptPostProcessEffect(autoExposure);
    if (!exposurePacket || exposurePacket->type != BasicPostProcessEffectType::AutoExposure ||
        !Near(exposurePacket->parameters[0].x, 0.22f) ||
        !Near(exposurePacket->parameters[0].z, 3.5f))
        return 10;

    // Low-light compensation: off by default, so every scene adapts fully toward Key Value.
    {
        const AutoExposureEffect::Settings defaults;
        if (!Near(defaults.lowLightDarkening, 0.0f) ||
            !Near(AutoExposureEffect::ComputeTargetExposure(defaults, 0.4f), 0.5f) ||
            !Near(AutoExposureEffect::Ev100ToLuminance(AutoExposureEffect::LuminanceToEv100(0.03f)), 0.03f) ||
            !Near(AutoExposureEffect::Ev100ToLuminance(0.0f), 0.125f))
            return 160;

        // One configuration covering a sunlit scene (needs ~32x) and a night scene four stops darker.
        AutoExposureEffect lowLight;
        lowLight.ApplyParameters({{.name = "Key Value", .type = PostProcessParameterType::Float, .value = "0.18"},
                                  {.name = "Max Exposure", .type = PostProcessParameterType::Float, .value = "64"},
                                  {.name = "Low Light EV", .type = PostProcessParameterType::Float,
                                   .value = std::to_string(AutoExposureEffect::LuminanceToEv100(0.18f / 32.0f))},
                                  {.name = "Low Light Darkening", .type = PostProcessParameterType::Float, .value = "1.5"}});
        const auto &settings = lowLight.GetSettings();
        const float day = AutoExposureEffect::ComputeTargetExposure(settings, 0.18f / 32.0f);
        const float night = AutoExposureEffect::ComputeTargetExposure(settings, 0.18f / 32.0f / 16.0f);
        const float brighter = AutoExposureEffect::ComputeTargetExposure(settings, 0.18f);
        if (std::abs(day - 32.0f) > 0.01f || std::abs(night - 8.0f) > 0.01f || !Near(brighter, 1.0f))
            return 161;

        // Darkening 1 holds exposure at the low-light level; darkening is clamped to [0, 4].
        lowLight.ApplyParameters({{.name = "Low Light Darkening", .type = PostProcessParameterType::Float, .value = "1"}});
        if (std::abs(AutoExposureEffect::ComputeTargetExposure(lowLight.GetSettings(), 0.0001f) - 32.0f) > 0.01f)
            return 162;
        lowLight.ApplyParameters({{.name = "Low Light Darkening", .type = PostProcessParameterType::Float, .value = "9"}});
        if (!Near(lowLight.GetSettings().lowLightDarkening, 4.0f))
            return 163;

        // Settings round-trip through the parameter list and reach the shader lanes.
        AutoExposureEffect restored;
        restored.SetParameters(lowLight.GetParameters());
        const auto packet = AdaptPostProcessEffect(restored);
        if (!Near(restored.GetSettings().lowLightEv, settings.lowLightEv) || !packet ||
            std::abs(packet->parameters[1].y - 0.18f / 32.0f) > 1e-5f || !Near(packet->parameters[1].z, 4.0f) ||
            restored.GetSummary().empty())
            return 164;
    }

    TAAEffect taa({.historyWeight = 0.88f, .sharpening = 0.2f, .quality = 1,
                   .jitterDebug = true});
    const auto taaPacket = AdaptPostProcessEffect(taa);
    if (!taaPacket || taaPacket->type != BasicPostProcessEffectType::TAA ||
        !Near(taaPacket->parameters[0].x, 0.88f) ||
        !Near(taaPacket->parameters[0].w, 0.2f) || taaPacket->quality != 1 ||
        !Near(taaPacket->parameters[3].x, 1.0f) ||
        !IsRhiPostProcessEffectSupported("AutoExposure") ||
        !IsRhiPostProcessEffectSupported("TAA"))
        return 11;

    // Temporal sampling policy (TemporalSampling.h).
    if (!Near(UpscalerMipLodBias(1920, 1920), -1.0f) ||
        !Near(UpscalerMipLodBias(1280, 1920), std::log2(1280.0f / 1920.0f) - 1.0f) ||
        UpscalerMipLodBias(0, 1920) != 0.0f)
        return 165;
    // Native TAA sharpens textures by half a level at full jitter; none without jitter.
    if (!Near(NativeTaaMipLodBias(1.0f), -0.5f) || !Near(NativeTaaMipLodBias(2.0f), -0.5f) ||
        NativeTaaMipLodBias(0.0f) != 0.0f)
        return 166;
    // Without jitter every frame counts equally; with it, centred samples count more.
    if (!Near(TaaCurrentSampleWeight(glm::vec2(0.0f), 0.0f), 1.0f) ||
        !(TaaCurrentSampleWeight(glm::vec2(0.0f), 1.0f) > 1.0f) ||
        !(TaaCurrentSampleWeight(glm::vec2(0.5f), 1.0f) < 1.0f))
        return 167;
    // Mean one over the jitter distribution, so convergence speed is unchanged on average.
    for (const float strength : {0.5f, 1.0f, 2.0f})
    {
        constexpr int steps = 64;
        double mean = 0.0;
        for (int y = 0; y < steps; ++y)
            for (int x = 0; x < steps; ++x)
                mean += TaaCurrentSampleWeight(
                    (glm::vec2(x, y) + 0.5f) / float(steps) * strength - 0.5f * strength, strength);
        mean /= steps * steps;
        if (std::abs(mean - 1.0) > 0.002)
        {
            std::cerr << "TAA sample weight mean " << mean << " at jitter strength " << strength << std::endl;
            return 168;
        }
    }

    SSAOEffect ssao;
    // Thickness (visibility bitmask) reaches lane 3.z: 0.5 m for new effects, 1.5 m for LSAO, 0 for full lists saved
    // before it existed, and clamps.
    {
        SSAOEffect fresh;
        if (!Near(AdaptPostProcessEffect(fresh)->parameters[3].z, 0.5f))
            return 170;
        if (!Near(AdaptPostProcessEffect(LSAOEffect())->parameters[3].z, 1.5f))
            return 171;
        auto saved = fresh.GetParameters();
        std::erase_if(saved, [](const PostProcessParameter &parameter) { return parameter.name == "Thickness"; });
        SSAOEffect legacy;
        legacy.SetParameters(saved);
        if (!Near(AdaptPostProcessEffect(legacy)->parameters[3].z, 0.0f))
            return 172;
        SSAOEffect roundTrip;
        fresh.SetParameters({PostProcessParameter{.name = "Thickness", .value = "0.2"}});
        roundTrip.SetParameters(fresh.GetParameters());
        if (!Near(AdaptPostProcessEffect(roundTrip)->parameters[3].z, 0.2f))
            return 173;
        fresh.SetParameters({PostProcessParameter{.name = "Thickness", .value = "99"}});
        if (!Near(AdaptPostProcessEffect(fresh)->parameters[3].z, 10.0f))
            return 174;
    }
    // Specular occlusion reaches lane 2.z, is on by default and clamps; off, SSAO keeps the narrower layout.
    {
        SSAOEffect specular;
        auto packet = AdaptPostProcessEffect(specular);
        if (!packet || !Near(packet->parameters[2].z, 1.0f) ||
            !HasInput(GeometryInputsFor(*packet), BasicPostProcessInput::EnvironmentSpecular))
            return 157;
        specular.SetParameters({PostProcessParameter{.name = "Specular Occlusion", .value = "3"}});
        if (!Near(AdaptPostProcessEffect(specular)->parameters[2].z, 1.0f))
            return 158;
        specular.SetParameters({PostProcessParameter{.name = "Specular Occlusion", .value = "0"}});
        packet = AdaptPostProcessEffect(specular);
        if (HasInput(GeometryInputsFor(*packet), BasicPostProcessInput::EnvironmentSpecular) ||
            HasInput(GeometryInputsFor(*packet), BasicPostProcessInput::Material) ||
            !HasInput(GeometryInputsFor(*packet), BasicPostProcessInput::Indirect))
            return 159;
    }
    SSGIEffect ssgi;
    SSREffect ssr;
    // Height fog saved as the old VolumetricFog post-process effect reads as that effect did: the older Max Distance is
    // the volumetric distance, it packs without local light scattering (lane 6.y), and Half Resolution reaches the
    // trace divisor. The effect itself is gone from the factory: fog is a scene component now.
    if (CreatePostProcessEffect(LegacyHeightFogEffectType) || GetPostProcessEffectDefaults(LegacyHeightFogEffectType))
        return 162;
    const auto legacyFog = [](std::vector<PostProcessParameter> parameters)
    { return PackHeightFogEffect(LegacyHeightFog(parameters)); };
    {
        const PostProcessParameter maxDistance{.name = "Max Distance", .value = "37"};
        if (!Near(LegacyHeightFog({&maxDistance, 1}).volumetricDistance, 37.f))
            return 12;
        const auto legacy = legacyFog({});
        if (legacy.parameters[6].y != 0.0f || legacy.volumetricResolutionDivisor != 2u)
            return 160;
        if (legacyFog({PostProcessParameter{.name = "Half Resolution", .value = "false"}}).volumetricResolutionDivisor != 1u)
            return 161;
    }
    const auto fogPacket = legacyFog({PostProcessParameter{.name = "Shadow Detail Distance", .value = "24"}});
    // Lane 3.zw: the haze layer's height and distance, from the legacy effect's default band (4 degrees, 2000 m).
    const auto legacyHaze = ConvertLegacyHaze(4.0f, 2000.0f);
    SceneCompositeEffect composite;
    const auto ssaoPacket = AdaptPostProcessEffect(ssao);
    const auto ssgiPacket = AdaptPostProcessEffect(ssgi);
    const auto ssrPacket = AdaptPostProcessEffect(ssr);
    // SSR's roughness cutoff is shader-visible in parameters[2].x and clamped.
    SSREffect ssrCutoff;
    ssrCutoff.SetParameters({PostProcessParameter{.name = "Max Roughness", .value = "0.05"}});
    const auto ssrCutoffPacket = AdaptPostProcessEffect(ssrCutoff);
    if (!ssrCutoffPacket || !Near(ssrCutoffPacket->parameters[2].x, 0.15f))
        return 144;
    // Ray count reaches lane 2.y, defaults to the original 16 and is clamped.
    SSREffect ssrRays;
    if (!Near(AdaptPostProcessEffect(ssrRays)->parameters[2].y, 16.0f))
        return 145;
    ssrRays.SetParameters({PostProcessParameter{.name = "Rays per Pixel", .value = "4"}});
    if (!Near(AdaptPostProcessEffect(ssrRays)->parameters[2].y, 4.0f))
        return 146;
    ssrRays.SetParameters({PostProcessParameter{.name = "Rays per Pixel", .value = "99"}});
    if (ssrRays.GetSettings().rayCount != 16)
        return 147;
    const auto compositePacket = AdaptPostProcessEffect(composite);
    if (!ssaoPacket || !ssgiPacket || !ssrPacket || !compositePacket ||
        ssaoPacket->type != BasicPostProcessEffectType::SSAO ||
        !Near(ssaoPacket->parameters[1].z, 0.9f) ||
        !Near(ssaoPacket->parameters[1].w, 1.0f) ||
        !Near(ssaoPacket->parameters[2].x, 0.02f) ||
        !Near(ssaoPacket->parameters[2].y, 0.85f) ||
        ssgiPacket->type != BasicPostProcessEffectType::SSGI ||
        ssrPacket->type != BasicPostProcessEffectType::SSR ||
        !Near(ssrPacket->parameters[2].x, 0.6f) ||
        fogPacket.type != BasicPostProcessEffectType::VolumetricFog ||
        !Near(fogPacket.parameters[3].x, 2.0f) ||
        !Near(fogPacket.parameters[3].y, 1.0f) ||
        !Near(fogPacket.parameters[3].z, legacyHaze.height) ||
        !Near(fogPacket.parameters[3].w, legacyHaze.distance) ||
        !Near(fogPacket.parameters[1].z, 24.0f) ||
        !Near(fogPacket.parameters[2].w, 1.0f) ||
        compositePacket->type != BasicPostProcessEffectType::SceneComposite)
        return 12;

    // Fog density noise: strength and frequency in lane 4, wind velocity in lane 6.
    const auto noisyFog = legacyFog({PostProcessParameter{.name = "Noise Strength", .value = "0.25"},
                                     PostProcessParameter{.name = "Noise Scale", .value = "50"},
                                     PostProcessParameter{.name = "Noise Wind X", .value = "3"},
                                     PostProcessParameter{.name = "Noise Wind Z", .value = "-2"}});
    if (!Near(noisyFog.parameters[4].y, 0.25f) || !Near(noisyFog.parameters[4].z, 0.02f) ||
        !Near(noisyFog.parameters[6].x, 3.0f) || !Near(noisyFog.parameters[6].z, -2.0f))
        return 150;

    // The CPU mean of VolumetricCloudDensity.slang's density over a volume: more cover and taller clouds fill more of
    // it, erosion takes some away, and the mean stays within a fraction of the coverage.
    {
        const CloudDensityShape defaults{.coverage = 0.55f, .erosion = 0.32f, .detailScaleRatio = 0.035f / 0.006f,
                                         .controls = {.cloudHeight = 0.6f, .weatherVariation = 0.5f}};
        auto sparse = defaults, overcast = defaults, flat = defaults, smooth = defaults, uniform = defaults;
        sparse.coverage = 0.2f;
        overcast.coverage = 1.0f;
        flat.controls.cloudHeight = 0.0f;
        smooth.erosion = 0.0f;
        uniform.controls.weatherVariation = 0.0f;
        const float mean = EstimateMeanCloudDensity(defaults);
        if (!(mean > 0.03f && mean < 0.3f) || !(EstimateMeanCloudDensity(sparse) < mean) ||
            !(EstimateMeanCloudDensity(overcast) > mean) || !(EstimateMeanCloudDensity(flat) < mean) ||
            !(EstimateMeanCloudDensity(smooth) > mean) || !(EstimateMeanCloudDensity(uniform) > 0.0f) ||
            EstimateMeanCloudDensity(defaults) != mean)
            return 151;
        // Shape controls survive the packet's quality bits.
        const auto controls = UnpackCloudShapeControls(PackCloudShapeControls({0.6f, 0.5f}) | 24u | (3u << 8u));
        if (std::abs(controls.cloudHeight - 0.6f) > 0.003f || std::abs(controls.weatherVariation - 0.5f) > 0.003f)
            return 154;
    }
    {
        // Cloud occlusion keeps the nearest volumes, which come last.
        BasicPostProcessEffect cloud{BasicPostProcessEffectType::VolumetricCloud};
        cloud.parameters[0] = {1, 1, 1, 0.55f};
        cloud.parameters[1].w = 0.42f;
        cloud.parameters[2] = {0, 1, 0, 0.012f};
        cloud.parameters[4] = {0.9f, 0.65f, 0.22f, 0.006f};
        cloud.parameters[5] = {0.035f, 0.32f, 0.22f, 0};
        cloud.parameters[6].w = 0.22f; // RGB ambient: lanes 4.z, 5.z, 6.w
        std::vector<BasicPostProcessEffect> effects(PLUTO_CLOUD_OCCLUSION_VOLUMES + 1, cloud);
        for (std::size_t index = 0; index < effects.size(); ++index)
            effects[index].worldToLocal = glm::translate(glm::mat4(1.0f), glm::vec3(float(index), 0, 0));
        effects.push_back(BasicPostProcessEffect{BasicPostProcessEffectType::VolumetricFog});
        const auto occlusion = BuildCloudOcclusion(effects);
        const float expected = EstimateMeanCloudDensity({.coverage = 0.55f, .erosion = 0.32f,
                                                         .detailScaleRatio = 0.035f / 0.006f}) * 0.42f * 0.012f;
        if (!Near(occlusion.volumes[0].w * 1.0e4f, expected * 1.0e4f) ||
            !Near(occlusion.volumeWorldToLocal[0][3].x, float(PLUTO_CLOUD_OCCLUSION_VOLUMES)) ||
            !Near(occlusion.volumeWorldToLocal[PLUTO_CLOUD_OCCLUSION_VOLUMES - 1][3].x, 1.0f) ||
            !(occlusion.volumes[0].x > 0.0f))
            return 152;
        if (BuildCloudOcclusion(std::span(effects).last(1)).volumes[0].w != 0.0f)
            return 153;
    }

    if (StageFor(BasicPostProcessEffectType::SceneComposite) != BasicPostProcessStage::LightingComposite ||
        StageFor(BasicPostProcessEffectType::SSAO) != BasicPostProcessStage::AmbientOcclusion ||
        StageFor(BasicPostProcessEffectType::PhysicalSky) != BasicPostProcessStage::ScreenSpaceAtmosphere ||
        StageFor(BasicPostProcessEffectType::VolumetricCloud) != BasicPostProcessStage::CloudComposite ||
        !(StageFor(BasicPostProcessEffectType::Ocean) < StageFor(BasicPostProcessEffectType::VolumetricCloud) &&
          StageFor(BasicPostProcessEffectType::VolumetricCloud) < StageFor(BasicPostProcessEffectType::VolumetricFog)) ||
        StageFor(BasicPostProcessEffectType::TAA) != BasicPostProcessStage::TemporalResolve ||
        StageFor(BasicPostProcessEffectType::ToneMapping) != BasicPostProcessStage::ToneAndColor ||
        !(StageFor(BasicPostProcessEffectType::SceneComposite) < StageFor(BasicPostProcessEffectType::SSAO) &&
          StageFor(BasicPostProcessEffectType::SSAO) < StageFor(BasicPostProcessEffectType::TAA) &&
          StageFor(BasicPostProcessEffectType::TAA) < StageFor(BasicPostProcessEffectType::ToneMapping)) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::SSR), BasicPostProcessInput::Material) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::SSR), BasicPostProcessInput::Albedo) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::SSR), BasicPostProcessInput::EnvironmentSpecular) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::PhysicalSky), BasicPostProcessInput::Depth) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::VolumetricCloud), BasicPostProcessInput::Depth) ||
        !HasInput(InputsFor(BasicPostProcessEffectType::TAA), BasicPostProcessInput::History))
        return 13;

    // The RHI renderer is the only renderer, so every registered effect needs an adapter.
    for (const auto &descriptor : GetPostProcessEffectDescriptors())
        if (!IsRhiPostProcessEffectSupported(descriptor.typeName))
            return 14;

    // Editors group effects by the registry's stage; it must order effects exactly as the renderer does.
    std::vector<std::pair<PostProcessStage, BasicPostProcessStage>> stages;
    for (const auto &descriptor : GetPostProcessEffectDescriptors())
    {
        const auto effect = CreatePostProcessEffect(descriptor.typeName);
        if (const auto packet = effect ? AdaptPostProcessEffect(*effect) : std::nullopt)
            stages.emplace_back(descriptor.stage, StageFor(packet->type));
    }
    for (const auto &[registryA, rendererA] : stages)
        for (const auto &[registryB, rendererB] : stages)
            if ((registryA < registryB) != (rendererA < rendererB) || (registryA == registryB) != (rendererA == rendererB))
                return 15;

    std::cout << "RHI post-process adapters preserve typed effect parameters\n";
    return 0;
}
