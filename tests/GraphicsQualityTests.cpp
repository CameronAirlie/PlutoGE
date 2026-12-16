#include "PlutoGE/render/GraphicsQuality.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
#include <cmath>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <iostream>

using namespace PlutoGE::render;

static void Check(bool condition, std::source_location where = std::source_location::current())
{
    if (!condition)
        throw std::runtime_error("Graphics quality contract failed at line " + std::to_string(where.line()));
}

static void Run()
{
    const GraphicsQuality authored;
    Check(!authored.enabled && authored.Allows(BasicPostProcessEffectType::DDGI));
    BasicLighting source;
    source.shadowResolution = 256;
    source.shadowCascadeCount = 1;
    source.shadowDistance = 20;
    const auto low = GraphicsQuality::FromPreset(GraphicsPreset::Low);
    auto lighting = source;
    low.Apply(lighting);
    Check(lighting.shadowResolution == 256 && lighting.shadowCascadeCount == 1 && lighting.shadowDistance == 20);
    Check(!lighting.shadowsEnabled && lighting.shadowMethod == ShadowMethod::Cascaded);
    Check(source.shadowMethod == ShadowMethod::Virtual);
    Check(!low.Allows(BasicPostProcessEffectType::DDGI) && !low.Allows(BasicPostProcessEffectType::SSR));
    Check(!low.Allows(BasicPostProcessEffectType::VolumetricCloud));
    Check(low.Allows(BasicPostProcessEffectType::ToneMapping) && low.Allows(BasicPostProcessEffectType::TAA));
    for (auto preset : {GraphicsPreset::Low, GraphicsPreset::Medium, GraphicsPreset::High, GraphicsPreset::Ultra})
        Check(GraphicsQuality::FromPreset(preset).IsValid());
    // Traced shadows: off on Low, allowed above it and whenever no tier is active.
    Check(!low.AllowsTracedShadows() && GraphicsQuality::FromPreset(GraphicsPreset::Medium).AllowsTracedShadows());
    Check(authored.AllowsTracedShadows());
    // Foliage shadow sway: Low freezes it (no caster's sway reaches the minimum on any level); other tiers and disabled
    // tiers keep the authored minimum.
    {
        BasicLighting windy = source;
        windy.wind.shadowSwayMinTexels = 1.0f;
        auto swaying = windy;
        low.Apply(swaying);
        Check(!low.foliageShadowSway && std::isfinite(swaying.wind.shadowSwayMinTexels) && swaying.wind.shadowSwayMinTexels > 1.0e30f);
        swaying = windy;
        GraphicsQuality::FromPreset(GraphicsPreset::Medium).Apply(swaying);
        Check(swaying.wind.shadowSwayMinTexels == 1.0f);
        swaying = windy;
        authored.Apply(swaying);
        Check(swaying.wind.shadowSwayMinTexels == 1.0f);
    }
    // Terrain anti-tiling: off on Low, kept above it and by disabled tiers.
    {
        auto terrain = source;
        low.Apply(terrain);
        Check(!low.terrainAntiTiling && !terrain.terrainAntiTiling);
        terrain = source;
        GraphicsQuality::FromPreset(GraphicsPreset::Medium).Apply(terrain);
        Check(terrain.terrainAntiTiling);
        terrain = source;
        authored.Apply(terrain);
        Check(terrain.terrainAntiTiling);
    }
    // Water reflections: tiers without screen-space reflections trace fewer steps.
    {
        auto water = source;
        low.Apply(water);
        Check(water.waterReflectionSteps == GraphicsQuality::WaterReflectionStepsWithoutReflections);
        water = source;
        GraphicsQuality::FromPreset(GraphicsPreset::High).Apply(water);
        Check(water.waterReflectionSteps == source.waterReflectionSteps);
    }
    // Fog: every tier draws it; Low and Medium cap its steps, trace resolution and froxel grid, and other packets and
    // disabled tiers keep their authored settings.
    {
        Check(low.Allows(BasicPostProcessEffectType::VolumetricFog));
        BasicPostProcessEffect fog{BasicPostProcessEffectType::VolumetricFog};
        fog.quality = 32;
        fog.volumetricResolutionDivisor = 1;
        fog.parameters[1].z = 80.0f;
        auto capped = fog;
        low.Apply(capped);
        Check(capped.quality == 8 && capped.volumetricResolutionDivisor == 4 && capped.parameters[1].z == 80.0f);
        Check(low.FogFroxelDetail() == 0.5f);
        capped = fog;
        GraphicsQuality::FromPreset(GraphicsPreset::Medium).Apply(capped);
        Check(capped.quality == 12 && capped.volumetricResolutionDivisor == 2);
        // A ceiling never raises the authored cost: 16 steps stay under a 64 ceiling, a quarter-resolution trace stays.
        capped = fog;
        capped.quality = 16;
        capped.volumetricResolutionDivisor = 4;
        GraphicsQuality::FromPreset(GraphicsPreset::Medium).Apply(capped);
        Check(capped.quality == 12 && capped.volumetricResolutionDivisor == 4);
        for (auto preset : {GraphicsPreset::High, GraphicsPreset::Ultra})
        {
            capped = fog;
            GraphicsQuality::FromPreset(preset).Apply(capped);
            Check(capped.quality == 32 && capped.volumetricResolutionDivisor == 1);
            Check(GraphicsQuality::FromPreset(preset).FogFroxelDetail() == 1.0f);
        }
        capped = fog;
        authored.Apply(capped);
        Check(capped.quality == 32 && capped.volumetricResolutionDivisor == 1 && authored.FogFroxelDetail() == 1.0f);
        auto disabled = low;
        disabled.enabled = false;
        capped = fog;
        disabled.Apply(capped);
        Check(capped.quality == 32 && disabled.FogFroxelDetail() == 1.0f);
        // Effects without a ceiling keep their quality.
        BasicPostProcessEffect toneMapping{BasicPostProcessEffectType::ToneMapping};
        toneMapping.quality = 32;
        low.Apply(toneMapping);
        Check(toneMapping.quality == 32);
        // A third of the resolution traces at a third.
        auto third = low;
        third.fogResolution = 0.34f;
        capped = fog;
        third.Apply(capped);
        Check(capped.volumetricResolutionDivisor == 3);
        // The froxel grid: half detail is twice the tile width and half the slices.
        const FogFroxelSettings froxels;
        const auto half = ScaleFogFroxelDetail(froxels, 0.5f);
        Check(half.tilePixels == 32 && half.slices == 32 && half.historyWeight == froxels.historyWeight);
        Check(ScaleFogFroxelDetail(froxels, 1.0f).tilePixels == 16 && ScaleFogFroxelDetail(froxels, 0.0f).slices == 64);
        Check(ScaleFogFroxelDetail(froxels, std::numeric_limits<float>::quiet_NaN()).slices == 64);
        for (const auto invalid : {3u, 65u})
        {
            auto steps = low;
            steps.fogSteps = invalid;
            Check(!steps.IsValid());
        }
        auto resolution = low;
        resolution.fogResolution = 0.2f;
        Check(!resolution.IsValid());
        resolution.fogResolution = 1.01f;
        Check(!resolution.IsValid());
        auto froxelDetail = low;
        froxelDetail.fogFroxelDetail = std::numeric_limits<float>::infinity();
        Check(!froxelDetail.IsValid());
    }
    // The settings table: unique ids, a valid range holding the "no cap" default and every tier value, and tiers that
    // reproduce the built-in definitions they replaced.
    {
        const GraphicsQuality uncapped;
        std::vector<std::string_view> ids;
        for (const auto &setting : GetGraphicsQualitySettings())
        {
            Check(std::find(ids.begin(), ids.end(), setting.id) == ids.end());
            ids.push_back(setting.id);
            Check(!setting.label.empty() && !setting.description.empty() && setting.min <= setting.max);
            Check(setting.IsValid(uncapped));
            for (const double tier : setting.tiers) Check(tier >= setting.min && tier <= setting.max);
            Check(FindGraphicsQualitySetting(setting.id) == &setting);
        }
        Check(FindGraphicsQualitySetting("noSuchSetting") == nullptr);
        const auto medium = GraphicsQuality::FromPreset(GraphicsPreset::Medium);
        const auto high = GraphicsQuality::FromPreset(GraphicsPreset::High);
        const auto ultra = GraphicsQuality::FromPreset(GraphicsPreset::Ultra);
        Check(low.enabled && low.shadowResolution == 512 && low.shadowCascades == 1 && low.shadowDistance == 40 &&
              low.cascadedShadows && !low.ambientOcclusion && !low.globalIllumination && !low.reflections &&
              !low.volumetrics && !low.bloom && !low.depthOfField && !low.motionBlur && low.foliageDetail == 0.6f &&
              !low.contactShadows && !low.tracedShadows && !low.foliageShadowSway && !low.terrainAntiTiling &&
              !low.physicallyBasedSky && !low.AllowsPhysicallyBasedSky() &&
              low.grassDensity == 0.4f && low.grassDistance == 0.5f && low.fogSteps == 8);
        Check(medium.shadowResolution == 1024 && medium.shadowCascades == 2 && medium.shadowDistance == 80 &&
              medium.cascadedShadows && medium.ambientOcclusion && !medium.globalIllumination && !medium.reflections &&
              !medium.volumetrics && medium.bloom && !medium.depthOfField && !medium.motionBlur &&
              medium.foliageDetail == 0.75f && medium.contactShadows && medium.grassDistance == 0.75f &&
              medium.physicallyBasedSky);
        Check(high.shadowResolution == 2048 && !high.cascadedShadows && high.globalIllumination && !high.depthOfField &&
              high.foliageDetail == 1.0f && high.fogSteps == 64 && high.anisotropicFiltering == 8);
        Check(ultra.shadowResolution == 4096 && ultra.shadowDistance == 300 && ultra.depthOfField && ultra.motionBlur &&
              ultra.anisotropicFiltering == 16 && ultra.textureDetail == 1.0f);
    }
    // The keyed text form round-trips every setting exactly, ignores or rejects unknown ids, and rejects malformed
    // entries; settings a text lacks keep their value.
    {
        auto odd = GraphicsQuality::FromPreset(GraphicsPreset::Medium);
        odd.shadowDistance = 123.456789f;
        odd.grassDensity = 0.1234567f;
        odd.anisotropicFiltering = 4;
        odd.contactShadows = false;
        const auto text = FormatGraphicsQuality(odd);
        GraphicsQuality parsed;
        Check(ParseGraphicsQuality(text, parsed, UnknownGraphicsQualityKeys::Reject) && parsed == odd);
        GraphicsQuality partial = low;
        Check(ParseGraphicsQuality("shadowDistance=60;bloom=1", partial, UnknownGraphicsQualityKeys::Reject));
        Check(partial.shadowDistance == 60.0f && partial.bloom && partial.shadowResolution == low.shadowResolution);
        std::string error;
        GraphicsQuality scratch;
        Check(!ParseGraphicsQuality("removedSetting=1", scratch, UnknownGraphicsQualityKeys::Reject, &error) &&
              error.find("removedSetting") != std::string::npos);
        Check(ParseGraphicsQuality("removedSetting=1 bloom=0", scratch, UnknownGraphicsQualityKeys::Ignore) && !scratch.bloom);
        for (const char *bad : {"bloom=2", "bloom=yes", "shadowResolution=12.5", "shadowDistance=", "=1", "bloom",
                                "shadowDistance=40m", "enabled=3", "fogSteps=-8"})
        {
            GraphicsQuality target;
            Check(!ParseGraphicsQuality(bad, target, UnknownGraphicsQualityKeys::Ignore));
        }
        // One description line per setting, fourteen fields each; a Choice lists its level names.
        const auto description = DescribeGraphicsQualitySettings();
        Check(static_cast<std::size_t>(std::count(description.begin(), description.end(), '\n')) ==
              GetGraphicsQualitySettings().size());
        const auto firstLine = description.substr(0, description.find('\n'));
        Check(std::count(firstLine.begin(), firstLine.end(), '\t') == 13);
        Check(description.find("\tBalanced|High|Cinematic\n") != std::string::npos);
        const auto *dofQuality = FindGraphicsQualitySetting("depthOfFieldQuality");
        Check(dofQuality && dofQuality->kind == GraphicsQualityKind::Choice && dofQuality->Format(1) == "High" &&
              dofQuality->max == 2.0);
    }
    // Effect ceilings: sample counts and trace resolution cap, never raise, and leave other lanes alone.
    {
        const auto capped = [&](BasicPostProcessEffectType type, std::uint32_t quality, std::uint32_t divisor = 1)
        {
            BasicPostProcessEffect effect{type};
            effect.quality = quality;
            effect.volumetricResolutionDivisor = divisor;
            low.Apply(effect);
            return effect;
        };
        Check(capped(BasicPostProcessEffectType::SSAO, 32).quality == 8 && capped(BasicPostProcessEffectType::SSAO, 4).quality == 4);
        Check(capped(BasicPostProcessEffectType::SSR, 48).quality == 16);
        Check(capped(BasicPostProcessEffectType::DDGI, 96).quality == 64);
        // Below High the Reflection Trace's switch is cleared, its roughness and the other switches kept.
        {
            // Lane 2.y as EncodeDdgiPacket writes it: two other switches, the trace's, and roughness 0.40.
            const auto others = 1u | (1u << 4), roughness = 40u << DdgiReflectionTraceRoughnessShift;
            BasicPostProcessEffect packet{BasicPostProcessEffectType::DDGI};
            packet.parameters[2].y = static_cast<float>(others | DdgiReflectionTraceFlag | roughness);
            auto high = packet;
            low.Apply(packet);
            Check(static_cast<std::uint32_t>(packet.parameters[2].y) == (others | roughness));
            GraphicsQuality::FromPreset(GraphicsPreset::High).Apply(high);
            Check(static_cast<std::uint32_t>(high.parameters[2].y) == (others | DdgiReflectionTraceFlag | roughness));
        }
        // Clouds pack light steps above the primary steps' byte: only the primary steps are capped.
        const auto cloud = capped(BasicPostProcessEffectType::VolumetricCloud, 64u | (6u << 8u), 2);
        Check((cloud.quality & 0xFFu) == 16u && (cloud.quality >> 8u) == 6u && cloud.volumetricResolutionDivisor == 4);
        Check(capped(BasicPostProcessEffectType::TAA, 77).quality == 77);
        // SSGI: steps and rays per pixel (lane 1.x), never finer.
        BasicPostProcessEffect ssgi{BasicPostProcessEffectType::SSGI};
        ssgi.quality = 16;
        ssgi.parameters[1].x = 2;
        low.Apply(ssgi);
        Check(ssgi.quality == 8 && ssgi.parameters[1].x == 1.0f);
        // Bloom passes and the depth-of-field and motion-blur quality levels.
        Check(capped(BasicPostProcessEffectType::Bloom, 6).quality == 3);
        Check(capped(BasicPostProcessEffectType::DepthOfField, 2).quality == 0 &&
              capped(BasicPostProcessEffectType::MotionBlur, 1).quality == 0);
        BasicPostProcessEffect blur{BasicPostProcessEffectType::MotionBlur};
        blur.quality = 2;
        GraphicsQuality::FromPreset(GraphicsPreset::High).Apply(blur);
        Check(blur.quality == 1);
        BasicPostProcessEffect ultraPacket{BasicPostProcessEffectType::SSAO};
        ultraPacket.quality = 32;
        GraphicsQuality::FromPreset(GraphicsPreset::Ultra).Apply(ultraPacket);
        Check(ultraPacket.quality == 32);
    }
    // Spot shadows, instanced draw distance, view detail, material sampling, particles and decals.
    {
        auto lighting = source;
        lighting.virtualShadowSpotResolution = 2048;
        low.Apply(lighting);
        Check(lighting.virtualShadowSpotResolution == 512 && lighting.drawDistanceScale == low.drawDistance);
        lighting = source;
        authored.Apply(lighting);
        Check(lighting.virtualShadowSpotResolution == source.virtualShadowSpotResolution && lighting.drawDistanceScale == 1.0f);

        Check(authored.GetViewDetail() == ViewDetail{} && low.GetViewDetail().lodScale == low.meshDetail &&
              low.GetViewDetail().drawDistanceScale == low.drawDistance);
        Check(authored.GetMaterialSampling() == MaterialSampling{});
        const auto sampling = low.GetMaterialSampling();
        Check(sampling.minLod == 0.0f && sampling.maxAnisotropy == 2.0f);
        Check(authored.GetTextureResolution() == TextureResolutionPolicy{} && low.GetTextureResolution().droppedLevels == 1);
        auto quarter = low;
        quarter.textureDetail = 0.25f;
        Check(quarter.GetTextureResolution().droppedLevels == 2);

        Check(authored.GetSimulationDetail().particleEmission == 1.0f &&
              low.GetSimulationDetail().particleEmission == low.particleDensity);
        lighting = source;
        low.Apply(lighting);
        Check(lighting.pointShadowResolution == 256);
        lighting = source;
        GraphicsQuality::FromPreset(GraphicsPreset::Ultra).Apply(lighting);
        Check(lighting.pointShadowResolution == source.pointShadowResolution);
        Check(!std::isfinite(authored.DecalDistance()) && low.DecalDistance() == 40.0f &&
              !std::isfinite(GraphicsQuality::FromPreset(GraphicsPreset::High).DecalDistance()));
    }
    auto custom = low;
    custom.reflections = true;
    Check(custom.Allows(BasicPostProcessEffectType::SSR));
    custom.shadowDistance = std::numeric_limits<float>::quiet_NaN();
    Check(!custom.IsValid());
    custom = low; custom.shadowCascades = 0;
    Check(!custom.IsValid());
    custom = low; custom.shadowResolution = 8193;
    Check(!custom.IsValid());
    custom = low; custom.enabled = false;
    Check(custom.Allows(BasicPostProcessEffectType::SSR));
    lighting = source; custom.Apply(lighting);
    Check(lighting.shadowMethod == source.shadowMethod);

    // Contact shadows: Low skips them (sun via lighting, local lights via AllowsContactShadows); disabled tiers keep them.
    source.contactShadowLength = 0.3f;
    lighting = source; low.Apply(lighting);
    Check(lighting.contactShadowLength == 0.0f && !low.AllowsContactShadows());
    lighting = source; custom.Apply(lighting);
    Check(lighting.contactShadowLength == 0.3f && custom.AllowsContactShadows());
    const auto ultra = GraphicsQuality::FromPreset(GraphicsPreset::Ultra);
    lighting = source; ultra.Apply(lighting);
    Check(lighting.contactShadowLength == 0.3f && ultra.AllowsContactShadows());

    custom = low; custom.grassDensity = 0.05f;
    Check(!custom.IsValid());
    custom = low; custom.grassDistance = 1.01f;
    Check(!custom.IsValid());
}

int main()
{
    try
    {
        Run();
        std::cout << "Graphics quality tests passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
