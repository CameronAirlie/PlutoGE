#pragma once
// Local fog media (docs/FOG.md, FogMedia.slang): fog volumes that add or clear fog, and local lights glowing in it,
// through the froxel volume and through the per-step march; beyond the volumetric distance; in glass and particles;
// moving without a trail; and shadowed light glow.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/GraphicsQuality.h"
#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/SunOcclusion.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

template <class ReadPixels>
void CheckFogMedia(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int size = 33;
    renderer.Resize(size, size);
    BasicLighting lighting;
    lighting.view = glm::mat4(1); // at the origin, looking down -Z
    lighting.cameraPosition = {0, 0, 0};
    lighting.ambientIntensity = 0;
    lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    // Reverse depth with a 90 degree field of view, as CheckFogRendering builds it.
    glm::mat4 projection(0);
    projection[0][0] = projection[1][1] = 1;
    projection[2][2] = .1f / (2000.f - .1f);
    projection[2][3] = -1;
    projection[3][2] = 2000.f * .1f / (2000.f - .1f);

    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-1,-1,0}}, {{0,0,1}}, {{0,0}}},
        {{{1,-1,0}}, {{0,0,1}}, {{1,0}}},
        {{{1,1,0}}, {{0,0,1}}, {{1,1}}},
        {{{-1,1,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    // A wall 20 m away filling the view.
    BasicDraw wall;
    wall.mesh = &mesh;
    wall.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, -20)) * glm::scale(glm::mat4(1), glm::vec3(30, 30, 1));

    HeightFogSettings fogSettings = HeightFogSettings::MediaOnly();
    fogSettings.heightFalloff = 0.0f;
    fogSettings.scattering = 1.0f;
    fogSettings.volumetricDistance = 40.0f;
    fogSettings.stepCount = 32;
    fogSettings.halfResolution = false;

    // The mean over the 5 x 5 pixels around (x, y): volumes are point-sampled once per march step with a per-pixel
    // jitter, unbiased over neighbouring pixels (and over frames, which TAA would average).
    const auto pixel = [&](const auto &pixels, int x, int y, int channel = 0)
    {
        float sum = 0.0f;
        int count = 0;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
            {
                const int px = std::clamp(x + dx, 0, size - 1), py = std::clamp(y + dy, 0, size - 1);
                sum += static_cast<int>(pixels[(py * size + px) * 4 + channel]) / 255.0f;
                ++count;
            }
        return sum / static_cast<float>(count);
    };
    const auto render = [&](const HeightFogSettings &settings, int frames)
    {
        auto fog = PackHeightFogEffect(settings);
        decltype(readPixels(renderer.GetColorTexture())) pixels;
        for (int frame = 0; frame < frames; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span(&wall, 1), std::span(&fog, 1));
            pixels = readPixels(renderer.GetColorTexture());
        }
        return pixels;
    };
    const auto expect = [](float actual, float expected, float tolerance, const std::string &message)
    {
        if (std::abs(actual - expected) > tolerance)
        {
            std::cerr << message << ": " << actual << " expected " << expected << '\n';
            throw std::runtime_error(message);
        }
    };
    // A box 4 m wide (x, y) and 4 m deep (z), centred 10 m ahead.
    const glm::mat4 box = glm::translate(glm::mat4(1), glm::vec3(0, 0, -10)) * glm::scale(glm::mat4(1), glm::vec3(4, 4, 4));

    const auto defaults = renderer.GetFogFroxels();
    auto fine = defaults;
    fine.tilePixels = 2; // as fine in angle as default tiles at 1080p (CheckFogFroxels)
    for (const bool froxels : {false, true})
    {
        renderer.SetFogFroxels(froxels ? fine : FogFroxelSettings{.enabled = false});
        const std::string mode = froxels ? " (froxels)" : " (per step)";
        const int frames = froxels ? 16 : 2;

        // An Add volume of black medium: the wall behind it dims by exp(-density * depth); clear air beside it.
        wall.emission = {1, 1, 1};
        wall.baseColor = {0, 0, 0, 1};
        FogVolumeSettings smoke;
        smoke.density = 0.25f;
        smoke.albedo = glm::vec3(0.0f);
        smoke.edgeFade = 0.0f;
        lighting.fogVolumes = {FogVolume::Placed(smoke, box)};
        auto pixels = render(fogSettings, frames);
        expect(pixel(pixels, 16, 16), std::exp(-1.0f), 0.04f, "A fog volume must extinguish light through it" + mode);
        expect(pixel(pixels, 3, 16), 1.0f, 0.02f, "Air beside a fog volume must stay clear" + mode);

        // Glow: a volume of no density that emits red light per metre adds emission times its depth.
        FogVolumeSettings glow;
        glow.density = 0.0f;
        glow.emission = {0.1f, 0.0f, 0.0f};
        glow.edgeFade = 0.0f;
        wall.emission = {0, 0, 0};
        lighting.fogVolumes = {FogVolume::Placed(glow, box)};
        pixels = render(fogSettings, frames);
        expect(pixel(pixels, 16, 16, 0), 0.4f, 0.04f, "A glowing fog volume must add its emission" + mode);
        expect(pixel(pixels, 16, 16, 1), 0.0f, 0.01f, "A red glow must stay red" + mode);

        // Multiply 0 clears the height fog inside it: 10 m of the 20 m to the wall are clear.
        wall.emission = {1, 1, 1};
        auto heightFog = fogSettings;
        heightFog.density = 0.05f;
        heightFog.ambientContribution = 0.0f;
        lighting.fogVolumes.clear();
        pixels = render(heightFog, frames);
        expect(pixel(pixels, 16, 16), std::exp(-1.0f), 0.03f, "Height fog alone must extinguish as before" + mode);
        FogVolumeSettings clearing;
        clearing.blend = FogVolumeBlend::Multiply;
        clearing.density = 0.0f;
        clearing.edgeFade = 0.0f;
        lighting.fogVolumes = {FogVolume::Placed(clearing, glm::translate(glm::mat4(1), glm::vec3(0, 0, -10)) *
                                                               glm::scale(glm::mat4(1), glm::vec3(20, 20, 10)))};
        pixels = render(heightFog, frames);
        expect(pixel(pixels, 16, 16), std::exp(-0.5f), 0.04f, "A Multiply 0 volume must clear the fog inside it" + mode);

        // A point light glows in the height fog only with the Local Light Contribution and its own scattering.
        lighting.fogVolumes.clear();
        wall.emission = {0, 0, 0};
        BasicPointLight lamp;
        lamp.position = {0, 0, -8};
        lamp.range = 6.0f;
        lamp.intensity = 20.0f;
        lighting.pointLights = {lamp};
        auto litFog = heightFog;
        litFog.localLightContribution = 0.0f;
        pixels = render(litFog, frames);
        expect(pixel(pixels, 16, 16), 0.0f, 0.01f, "Without a light contribution the fog must not glow" + mode);
        litFog.localLightContribution = 1.0f;
        pixels = render(litFog, frames);
        const float centre = pixel(pixels, 16, 16);
        const float edge = pixel(pixels, 1, 1);
        std::cout << "Fog light glow" << mode << ": centre " << centre << ", corner " << edge << '\n';
        if (!(centre > 0.05f) || !(centre > edge + 0.03f))
            throw std::runtime_error("A light must glow in the fog around it" + mode);
        lighting.pointLights[0].volumetricScattering = 0.0f;
        pixels = render(litFog, frames);
        expect(pixel(pixels, 16, 16), 0.0f, 0.01f, "A light with no volumetric scattering must not glow" + mode);
        lighting.pointLights.clear();
        lighting.fogVolumes.clear();

        // Beyond the Volumetric Distance (40 m) a volume still draws, analytically: a 4 m smoke box 60 m away in
        // front of a wall at 80 m.
        auto farWall = wall;
        farWall.emission = {1, 1, 1};
        farWall.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, -80)) * glm::scale(glm::mat4(1), glm::vec3(120, 120, 1));
        lighting.fogVolumes = {FogVolume::Placed(smoke, glm::translate(glm::mat4(1), glm::vec3(0, 0, -60)) *
                                                            glm::scale(glm::mat4(1), glm::vec3(16, 16, 4)))};
        {
            auto fog = PackHeightFogEffect(fogSettings);
            decltype(readPixels(renderer.GetColorTexture())) far;
            for (int frame = 0; frame < frames; ++frame)
            {
                renderer.Render(projection * lighting.view, lighting, std::span(&farWall, 1), std::span(&fog, 1));
                far = readPixels(renderer.GetColorTexture());
            }
            expect(pixel(far, 16, 16), std::exp(-1.0f), 0.04f, "A fog volume beyond the volumetric distance must draw" + mode);
        }
        lighting.fogVolumes.clear();

        // Forest haze (ForestHaze.h): under a canopy layer of extinction 0.1 per metre, strength 0.5 adds 0.05 per
        // metre, so the unlit 20 m to the white wall dim it to exp(-1). It thins over `fade` metres below the canopy's
        // top, and air above the canopy, or outside its grid, stays clear.
        {
            const auto canopy = [](float top, glm::vec2 origin)
            {
                auto layer = std::make_shared<CanopySunOcclusion>();
                layer->grid = {origin, 200.0f, 4};
                layer->texels.assign(16, glm::vec2(top, 0.1f));
                layer->revision = static_cast<std::uint64_t>(top + 1000.0f + origin.x);
                return SunOcclusionLayers{.canopy = std::move(layer)};
            };
            wall.emission = {1, 1, 1};
            lighting.forestHaze = {.strength = 0.5f, .fade = 8.0f};
            renderer.SetSunOcclusion(canopy(30.0f, {-100.0f, -100.0f}));
            expect(pixel(render(fogSettings, frames), 16, 16), std::exp(-1.0f), 0.04f,
                   "Forest haze must fill the air under the canopy" + mode);
            renderer.SetSunOcclusion(canopy(4.0f, {-100.0f, -100.0f}));
            expect(pixel(render(fogSettings, frames), 16, 16), std::exp(-0.5f), 0.04f,
                   "Forest haze must thin toward the canopy's top" + mode);
            renderer.SetSunOcclusion(canopy(-10.0f, {-100.0f, -100.0f}));
            expect(pixel(render(fogSettings, frames), 16, 16), 1.0f, 0.02f, "Air above the canopy must stay clear" + mode);
            renderer.SetSunOcclusion(canopy(30.0f, {1000.0f, 1000.0f}));
            expect(pixel(render(fogSettings, frames), 16, 16), 1.0f, 0.02f, "Air outside the canopy layer must stay clear" + mode);
            lighting.forestHaze = {};
            renderer.SetSunOcclusion(canopy(30.0f, {-100.0f, -100.0f}));
            expect(pixel(render(fogSettings, frames), 16, 16), 1.0f, 0.02f, "Forest haze off must leave the air clear" + mode);
            renderer.SetSunOcclusion({});
        }
    }

    // Phase 5: glass and particles take the fog volumes between them and the camera. A glowing red box from 4 to 8 m
    // in front of a black, opaque-looking glass pane at 10 m and of a black particle at 15 m adds 0.4 red to each.
    {
        renderer.SetFogFroxels(defaults);
        FogVolumeSettings glow;
        glow.density = 0.0f;
        glow.emission = {0.1f, 0.0f, 0.0f};
        glow.edgeFade = 0.0f;
        lighting.fogVolumes = {FogVolume::Placed(glow, glm::translate(glm::mat4(1), glm::vec3(0, 0, -6)) *
                                                           glm::scale(glm::mat4(1), glm::vec3(20, 20, 4)))};
        wall.emission = {0, 0, 0};
        wall.baseColor = {0, 0, 0, 1};
        auto fog = PackHeightFogEffect(fogSettings);

        BasicDraw pane;
        pane.mesh = &mesh;
        pane.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, -10)) * glm::scale(glm::mat4(1), glm::vec3(5, 5, 1));
        pane.surfaceType = 1;
        pane.transmission = 0;
        pane.baseColor = {0, 0, 0, 1};
        pane.twoSided = true;
        const std::array glassDraws{pane, wall};
        renderer.Render(projection * lighting.view, lighting, glassDraws, std::span(&fog, 1));
        auto pixels = readPixels(renderer.GetColorTexture());
        expect(pixel(pixels, 16, 16, 0), 0.4f, 0.05f, "Glass must take the fog volumes in front of it");
        expect(pixel(pixels, 16, 16, 1), 0.0f, 0.02f, "Glass fog from a red glow must stay red");

        BasicParticleDraw particle;
        particle.parameters.viewProjection = projection * lighting.view;
        particle.parameters.inverseProjection = glm::inverse(projection);
        particle.parameters.view = lighting.view;
        particle.parameters.values[0] = glm::vec4(1);
        particle.parameters.values[2].x = 1;
        particle.parameters.values[3] = {1, 1, 0, 0};
        BasicParticleInstance instance;
        instance.centerRotation = {0, 0, -15, 0};
        instance.color = {0, 0, 0, 1};
        instance.ageDensityRandomSize = {0, 1, 0, 100};
        particle.instances.push_back(instance);
        renderer.Render(projection * lighting.view, lighting, std::span(&wall, 1), std::span(&fog, 1), {},
                        PostProcessDebugView::None, nullptr, nullptr, true, {}, std::span(&particle, 1));
        pixels = readPixels(renderer.GetColorTexture());
        expect(pixel(pixels, 16, 16, 0), 0.4f, 0.05f, "Particles must take the fog volumes in front of them");
        lighting.fogVolumes.clear();
    }

    // A volume that moves leaves no trail: after converging on the left, it moves right and the left is clear at once.
    {
        renderer.SetFogFroxels(fine);
        wall.emission = {1, 1, 1};
        FogVolumeSettings bank;
        bank.density = 0.25f;
        bank.albedo = glm::vec3(0.0f);
        bank.edgeFade = 0.0f;
        const auto placeAt = [&](float x)
        {
            lighting.fogVolumes = {FogVolume::Placed(bank, glm::translate(glm::mat4(1), glm::vec3(x, 0, -10)) *
                                                               glm::scale(glm::mat4(1), glm::vec3(4, 20, 4)))};
        };
        placeAt(-6.0f);
        render(fogSettings, 16);
        placeAt(6.0f);
        const auto moved = render(fogSettings, 1);
        expect(pixel(moved, 6, 16), 1.0f, 0.03f, "A moved fog volume must not trail where it was");
        expect(pixel(moved, 26, 16), std::exp(-1.0f), 0.06f, "A moved fog volume must draw where it is at once");
        lighting.fogVolumes.clear();
    }

    // A point light's glow is shadowed: a panel at x = 1 beside the light shades the fog on its far side (the right of
    // the view) and not the near side, while an unshadowed light glows evenly on both.
    {
        renderer.SetFogFroxels(fine);
        wall.emission = {0, 0, 0};
        auto heightFog = fogSettings;
        heightFog.density = 0.05f;
        heightFog.ambientContribution = 0.0f;
        heightFog.localLightContribution = 1.0f;
        BasicDraw panel;
        panel.mesh = &mesh;
        panel.baseColor = {0, 0, 0, 1};
        panel.model = glm::translate(glm::mat4(1), glm::vec3(1, 0, -10)) *
                      glm::rotate(glm::mat4(1), glm::radians(90.0f), glm::vec3(0, 1, 0)) * glm::scale(glm::mat4(1), glm::vec3(4, 4, 1));
        const std::array draws{wall, panel};
        BasicPointLight lamp;
        lamp.position = {0, 0, -10};
        lamp.range = 8.0f;
        lamp.intensity = 100.0f;
        // Columns mirrored about the centre (16): their rays pass the light at the same distance on either side.
        const auto sides = [&](bool shadows)
        {
            lamp.castsShadows = shadows;
            lighting.pointLights = {lamp};
            auto fog = PackHeightFogEffect(heightFog);
            decltype(readPixels(renderer.GetColorTexture())) pixels;
            for (int frame = 0; frame < 16; ++frame)
            {
                renderer.Render(projection * lighting.view, lighting, draws, std::span(&fog, 1));
                pixels = readPixels(renderer.GetColorTexture());
            }
            return std::pair{pixel(pixels, 6, 16), pixel(pixels, 26, 16)};
        };
        const auto [openLeft, openRight] = sides(false);
        const auto [shadowLeft, shadowRight] = sides(true);
        std::cout << "Fog light shadow: unshadowed " << openLeft << " / " << openRight << ", shadowed " << shadowLeft
                  << " / " << shadowRight << '\n';
        if (!(openLeft > 0.05f) || std::abs(openLeft - openRight) > 0.3f * openLeft)
            throw std::runtime_error("An unshadowed light must glow alike on both sides");
        if (!(shadowRight < 0.6f * shadowLeft))
            throw std::runtime_error("A shadowed light's glow must be shaded behind the panel");
        lighting.pointLights.clear();
    }
    renderer.SetFogFroxels(defaults);
    std::cout << "Fog media checks passed\n";
}

// GPU cost of the fog pass at 1080p with default froxels (the "Fog" GPU scopes summed), for height fog alone, with
// eight fog volumes in view, and with eight glowing lights too. Prints; not a pass/fail check.
template <class Device>
void BenchmarkFogMedia(PlutoGE::render::BasicRenderer &renderer, Device &device)
{
    using namespace PlutoGE::render;
    renderer.Resize(1920, 1080);
    BasicLighting lighting;
    lighting.cameraPosition = {0, 1.7f, 0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0, 1.5f, -1), glm::vec3(0, 1, 0));
    lighting.ambientIntensity = 0.5f;
    lighting.directionalIntensity = 3.0f;
    lighting.directionalDirection = glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f));
    lighting.shadowsEnabled = true;
    const glm::mat4 projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 2000.0f);
    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-1,0,-1}}, {{0,1,0}}, {{0,0}}}, {{{1,0,-1}}, {{0,1,0}}, {{1,0}}},
        {{{1,0,1}}, {{0,1,0}}, {{1,1}}}, {{{-1,0,1}}, {{0,1,0}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 6> indices{0,2,1,0,3,2};
    auto mesh = renderer.CreateMesh({vertices, indices});
    BasicDraw ground;
    ground.mesh = &mesh;
    ground.baseColor = {0.4f, 0.45f, 0.35f, 1};
    ground.model = glm::scale(glm::mat4(1), glm::vec3(500, 1, 500));

    HeightFogSettings settings;
    settings.density = 0.03f;
    auto fog = PackHeightFogEffect(settings);
    const auto measure = [&](const char *label)
    {
        double total = 0.0;
        std::vector<std::pair<std::string, double>> scopes;
        int samples = 0;
        for (int frame = 0; frame < 80; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span(&ground, 1), std::span(&fog, 1));
            if (frame < 20) continue;
            const auto timing = device.GetTimingStats("Scene");
            if (!timing.hasGpuResult) continue;
            double fogMs = 0.0;
            for (const auto &scope : timing.gpuScopes)
                if (scope.name.find("Fog") != std::string::npos)
                {
                    fogMs += scope.milliseconds;
                    auto found = std::find_if(scopes.begin(), scopes.end(), [&](const auto &entry) { return entry.first == scope.name; });
                    if (found == scopes.end()) scopes.emplace_back(scope.name, scope.milliseconds);
                    else found->second += scope.milliseconds;
                }
            total += fogMs;
            ++samples;
        }
        std::cout << "Fog GPU, " << label << ": " << (samples ? total / samples : 0.0) << " ms (" << samples << " frames)";
        for (const auto &[name, ms] : scopes)
            std::cout << "; " << name << " " << (samples ? ms / samples : 0.0);
        std::cout << '\n';
    };
    measure("height fog");
    FogVolumeSettings bank;
    bank.density = 0.2f;
    bank.noiseStrength = 0.5f;
    for (int index = 0; index < 8; ++index)
        lighting.fogVolumes.push_back(FogVolume::Placed(bank, glm::translate(glm::mat4(1), glm::vec3(-28.0f + 8.0f * index, 2, -30)) *
                                                                  glm::scale(glm::mat4(1), glm::vec3(6, 4, 6))));
    measure("8 fog volumes");
    for (int index = 0; index < 8; ++index)
    {
        BasicPointLight lamp;
        lamp.position = {-21.0f + 6.0f * index, 2.0f, -12.0f};
        lamp.range = 10.0f;
        lamp.intensity = 30.0f;
        lighting.pointLights.push_back(lamp);
    }
    measure("8 fog volumes and 8 glowing lights");
    // The quality tiers' fog ceilings (GraphicsQuality), over the same media.
    const auto authored = fog;
    for (const auto preset : {GraphicsPreset::Low, GraphicsPreset::Medium, GraphicsPreset::High, GraphicsPreset::Ultra})
    {
        const auto quality = GraphicsQuality::FromPreset(preset);
        fog = authored;
        quality.Apply(fog);
        renderer.SetFogFroxelDetail(quality.FogFroxelDetail());
        const char *names[] = {"Low tier", "Medium tier", "High tier", "Ultra tier"};
        measure(names[static_cast<int>(preset)]);
    }
    renderer.SetFogFroxelDetail(1.0f);
    fog = authored;
}
