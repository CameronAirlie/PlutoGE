#pragma once
#include "GlobalIlluminationRenderingChecks.h"
#include "PlutoGE/render/HeightFog.h"
#include <cstdlib>
#include <fstream>

// Fog lit by the DDGI probes (FogProbeLighting.slang, docs/FOG.md "Sky occlusion"). Sky-lit fog fills a sealed room
// and a view over open ground. With Sky Occlusion the probes' light replaces the open sky's: in the sealed room they see
// no sky and nothing lit, so the fog there must go dark; over open ground they see the sky above and the lit ground
// below, so the fog must keep about the open sky's brightness. Without a DDGI volume Sky Occlusion must change nothing.
// The horizon haze near the camera takes the same share of the sky's light (VolumetricFog.slang fogHazeSkyShare): haze
// alone, thick enough to fill the room, must go dark there too and stay about as bright over open ground.
inline void CheckFogSkyOcclusion(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(128, 80), "Fog sky occlusion viewport resize failed");
    auto cube = MakeCube(renderer);
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0.0f;
    scene.lighting.ambientIntensity = 1.0f;

    auto ddgiSettings = ApplyDdgiQuality(DdgiSettings{}, DdgiQuality::Medium);
    // The voxel source on every GPU, converging quickly (as CheckDdgiLeakage).
    ddgiSettings.raySource = DdgiRaySource::Voxels;
    ddgiSettings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    ddgiSettings.voxels.updateSpeed = 4.0f;
    ddgiSettings.voxels.commandBudget = 256;

    // Sky light only, dense enough to fill each view within the Volumetric Distance.
    HeightFogSettings fogSettings;
    fogSettings.density = 0.25f;
    fogSettings.heightFalloff = 0.0f;
    fogSettings.scattering = 1.0f;
    fogSettings.anisotropy = 0.0f;
    fogSettings.ambientContribution = 1.0f;
    fogSettings.directionalContribution = 0.0f;
    fogSettings.localLightContribution = 0.0f;
    fogSettings.horizonHaze = 0.0f;
    fogSettings.noiseStrength = 0.0f;
    fogSettings.volumetricDistance = 40.0f;

    // Mean linear colour over the view after the probes and the fog's history have converged.
    const auto brightness = [&](std::span<const BasicDraw> draws, bool ddgi, float skyOcclusion)
    {
        fogSettings.skyOcclusion = skyOcclusion;
        const auto fog = PackHeightFogEffect(fogSettings);
        // A frame under another owner discards the probes' history, so each measurement starts from scratch.
        const auto discard = EncodeDdgiPacket(ddgiSettings, &scene);
        (void)scene.Render(draws, std::span(&discard, 1), 1);
        std::vector<BasicPostProcessEffect> effects;
        if (ddgi) effects.push_back(EncodeDdgiPacket(ddgiSettings, &ddgiSettings));
        effects.push_back(fog);
        const auto image = scene.Render(draws, effects, 96);
        // PLUTO_FOG_SKY_OCCLUSION_IMAGES=<directory> saves each view (clamped, vertically flipped) for inspection.
        if (const char *directory = std::getenv("PLUTO_FOG_SKY_OCCLUSION_IMAGES"))
        {
            static int index = 0;
            std::ofstream file(std::string(directory) + "/fog_sky_occlusion_" + std::to_string(index++) + ".ppm",
                               std::ios::binary);
            file << "P6\n" << renderer.GetWidth() << ' ' << renderer.GetHeight() << "\n255\n";
            for (std::size_t texel = 0; texel < image.size(); texel += 4)
                for (int channel = 0; channel < 3; ++channel)
                    file.put(static_cast<char>(std::clamp(image[texel + channel], 0.0f, 1.0f) * 255.0f + 0.5f));
        }
        double sum = 0.0;
        for (std::size_t texel = 0; texel < image.size(); texel += 4)
            sum += (image[texel] + image[texel + 1] + image[texel + 2]) / 3.0;
        return sum / static_cast<double>(image.size() / 4);
    };

    constexpr float Thickness = 0.3f;
    const glm::vec3 inner(4.0f, 3.6f, 4.0f);
    const std::array room{
        Box(cube, {-30, -Thickness, -30}, {30, 0, 30}), // ground and floor
        Box(cube, {-inner.x - Thickness, 0, -inner.z - Thickness}, {-inner.x, inner.y, inner.z + Thickness}),
        Box(cube, {inner.x, 0, -inner.z - Thickness}, {inner.x + Thickness, inner.y, inner.z + Thickness}),
        Box(cube, {-inner.x, 0, -inner.z - Thickness}, {inner.x, inner.y, -inner.z}),
        Box(cube, {-inner.x, 0, inner.z}, {inner.x, inner.y, inner.z + Thickness}),
        Box(cube, {-inner.x - Thickness, inner.y, -inner.z - Thickness},
            {inner.x + Thickness, inner.y + Thickness, inner.z + Thickness})}; // roof
    scene.Look({-0.75f * inner.x, 0.45f * inner.y, 0.75f * inner.z}, {0.75f * inner.x, 0.35f * inner.y, -0.75f * inner.z});
    const double roomOpenSky = brightness(room, true, 0.0f);
    const double roomOccluded = brightness(room, true, 1.0f);
    const double roomWithoutDdgi = brightness(room, false, 0.0f);
    const double roomWithoutDdgiOccluded = brightness(room, false, 1.0f);

    const std::array ground{Box(cube, {-30, -Thickness, -30}, {30, 0, 30})};
    scene.Look({0.0f, 1.5f, 0.0f}, {0.0f, 1.0f, -10.0f});
    const double groundOpenSky = brightness(ground, true, 0.0f);
    const double groundOccluded = brightness(ground, true, 1.0f);
    // The haze alone: at Strength 1 it hides 95% of what lies 20 m away, so it fills the room as the fog does.
    fogSettings.density = 0.0f;
    fogSettings.horizonHaze = 1.0f;
    fogSettings.hazeDistance = 20.0f;
    const double hazeGroundOpenSky = brightness(ground, true, 0.0f);
    const double hazeGroundOccluded = brightness(ground, true, 1.0f);
    scene.Look({-0.75f * inner.x, 0.45f * inner.y, 0.75f * inner.z}, {0.75f * inner.x, 0.35f * inner.y, -0.75f * inner.z});
    const double hazeRoomOpenSky = brightness(room, true, 0.0f);
    const double hazeRoomOccluded = brightness(room, true, 1.0f);
    // The march without froxels takes the share from its own cells.
    const auto froxels = renderer.GetFogFroxels();
    auto withoutFroxels = froxels;
    withoutFroxels.enabled = false;
    renderer.SetFogFroxels(withoutFroxels);
    const double hazeRoomMarched = brightness(room, true, 1.0f);
    renderer.SetFogFroxels(froxels);

    std::cout << "Fog sky occlusion: sealed room " << roomOccluded << " (open sky " << roomOpenSky << "), without DDGI "
              << roomWithoutDdgiOccluded << " (open sky " << roomWithoutDdgi << "), open ground " << groundOccluded
              << " (open sky " << groundOpenSky << "); haze: sealed room " << hazeRoomOccluded << " (open sky "
              << hazeRoomOpenSky << ", marched without froxels " << hazeRoomMarched << "), open ground " << hazeGroundOccluded << " (open sky " << hazeGroundOpenSky
              << ")\n";
    Require(roomOpenSky > 0.1, "Fog sky occlusion check has too little sky-lit fog to measure");
    Require(roomOccluded < 0.2 * roomOpenSky, "Fog in a sealed room still scatters the open sky with Sky Occlusion");
    Require(std::abs(roomWithoutDdgiOccluded - roomWithoutDdgi) <= 0.01 * roomWithoutDdgi + 0.001,
            "Sky Occlusion changed the fog without a DDGI volume");
    // Over open ground the probes see the sky above and the grey ground (albedo 0.5) below: about 0.75 of the uniform
    // sky's light, which the flat ambient spreads over the whole sphere. Measured 0.67 on the Vega 8.
    Require(groundOccluded > 0.5 * groundOpenSky && groundOccluded < 1.05 * groundOpenSky,
            "Fog over open ground changed too much with Sky Occlusion");
    Require(hazeRoomOpenSky > 0.1, "Fog sky occlusion check has too little haze to measure");
    Require(hazeRoomOccluded < 0.2 * hazeRoomOpenSky, "Haze in a sealed room still scatters the open sky's light");
    Require(hazeRoomMarched < 0.2 * hazeRoomOpenSky,
            "Haze in a sealed room still scatters the open sky's light in the march without froxels");
    Require(hazeGroundOccluded > 0.5 * hazeGroundOpenSky && hazeGroundOccluded < 1.05 * hazeGroundOpenSky,
            "Haze over open ground changed too much with Sky Occlusion");
    std::cout << "Fog sky occlusion checks passed\n";
}

// GPU cost of Sky Occlusion at 1080p (PlutoGEVulkanRhiTests --fog-sky-occlusion-bench): a sunlit yard of boxes under
// default-density fog with Medium DDGI, timed with Sky Occlusion off and on. Prints the whole fog pass and its froxel
// injection, where most lookups happen.
template <class Device>
void BenchmarkFogSkyOcclusion(PlutoGE::render::BasicRenderer &renderer, Device &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(1920, 1080), "Fog sky occlusion benchmark resize failed");
    auto cube = MakeCube(renderer);
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = true;
    scene.lighting.ambientIntensity = 0.5f;
    scene.lighting.directionalIntensity = 3.0f;
    scene.lighting.directionalDirection = glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f));
    std::vector<BasicDraw> draws{Box(cube, {-60, -0.3f, -60}, {60, 0, 60})};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column)
        {
            const glm::vec3 corner(-24.0f + 12.0f * float(column), 0.0f, -8.0f - 12.0f * float(row));
            draws.push_back(Box(cube, corner, corner + glm::vec3(6.0f, 4.0f + 2.0f * float((row + column) % 3), 6.0f)));
        }
    scene.Look({0.0f, 1.7f, 4.0f}, {0.0f, 1.5f, -20.0f});
    auto ddgiSettings = ApplyDdgiQuality(DdgiSettings{}, DdgiQuality::Medium);
    ddgiSettings.raySource = DdgiRaySource::Voxels;
    HeightFogSettings fogSettings;
    const auto measure = [&](float skyOcclusion)
    {
        fogSettings.skyOcclusion = skyOcclusion;
        const std::array effects{EncodeDdgiPacket(ddgiSettings, &ddgiSettings), PackHeightFogEffect(fogSettings)};
        double fogMs = 0.0, froxelMs = 0.0;
        int samples = 0;
        for (int frame = 0; frame < 96 + 160; ++frame)
        {
            renderer.Render(scene.projection * scene.lighting.view, scene.lighting, draws, effects, {},
                            PostProcessDebugView::None, nullptr, nullptr, true, draws);
            const auto timing = device.GetTimingStats("Scene");
            if (frame < 96 || !timing.hasGpuResult) continue;
            for (const auto &scope : timing.gpuScopes)
            {
                if (scope.name == "RHI Volumetric Fog") fogMs += scope.milliseconds;
                if (scope.name == "RHI Volumetric Fog / Froxels") froxelMs += scope.milliseconds;
            }
            ++samples;
        }
        Require(samples > 0, "Fog sky occlusion benchmark has no GPU timings");
        std::cout << "Fog GPU (1920 x 1080), Sky Occlusion " << skyOcclusion << ": " << fogMs / samples
                  << " ms, froxels " << froxelMs / samples << " ms (" << samples << " frames)\n";
    };
    for (int repeat = 0; repeat < 2; ++repeat)
    {
        measure(0.0f);
        measure(1.0f);
    }
}
