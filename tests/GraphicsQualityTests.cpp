#include "PlutoGE/render/GraphicsQuality.h"
#include <cmath>
#include <limits>
#include <stdexcept>

using namespace PlutoGE::render;

static void Check(bool condition)
{
    if (!condition) throw std::runtime_error("Graphics quality contract failed");
}

int main()
{
    const GraphicsQuality authored;
    Check(!authored.enabled && authored.Allows(BasicPostProcessEffectType::VCTGI));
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
    Check(!low.Allows(BasicPostProcessEffectType::VCTGI) && !low.Allows(BasicPostProcessEffectType::SSR));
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
        BasicPostProcessEffect bloom{BasicPostProcessEffectType::Bloom};
        bloom.quality = 32;
        low.Apply(bloom);
        Check(bloom.quality == 32);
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
