#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/CloudShadowMap.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <span>
#include <utility>
#include <vector>
#include <glm/gtc/matrix_transform.hpp>

// The froxel lighting volume (FogFroxels.h) against fog that evaluates its lighting at every step: cascade-shadowed
// sunlight under a roof over the left half of the view must give the same shafts once the volume has converged.
template <class ReadPixels>
void CheckFogFroxels(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int width = 96, height = 64;
    renderer.Resize(width, height);
    BasicLighting lighting;
    lighting.cameraPosition = {0, 1, 0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0, 1, -1), glm::vec3(0, 1, 0));
    lighting.ambientIntensity = 0;
    lighting.directionalIntensity = 4;
    lighting.directionalColor = {1, 1, 1};
    lighting.directionalDirection = {0, -1, 0};
    lighting.shadowsEnabled = true;
    lighting.shadowResolution = 512;
    lighting.shadowCascadeCount = 1;
    lighting.shadowCascadeSplits = glm::vec4(80.0f);
    // Reverse depth, as CheckFogRendering builds it, with a 70 degree vertical field of view.
    glm::mat4 projection(0);
    projection[1][1] = 1.0f / std::tan(glm::radians(35.0f));
    projection[0][0] = projection[1][1] * float(height) / float(width);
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
    BasicDraw roof;
    roof.mesh = &mesh;
    roof.baseColor = {0, 0, 0, 1};
    roof.model = glm::translate(glm::mat4(1), glm::vec3(-25, 6, -30)) *
                 glm::rotate(glm::mat4(1), glm::radians(-90.f), glm::vec3(1, 0, 0)) * glm::scale(glm::mat4(1), glm::vec3(25, 30, 1));
    BasicPostProcessEffect fog{BasicPostProcessEffectType::VolumetricFog};
    fog.quality = 32;
    fog.parameters[0] = {1, 1, 1, .06f};
    // A height falloff lets sunlight in from above (an infinite homogeneous medium extinguishes it).
    fog.parameters[1] = {.1f, 0, 40, 1};
    fog.parameters[2] = {0, 0, 1, 1};
    fog.parameters[3] = {1, 0, 0, 0};
    // Mean red left (under the roof) and right of the centre column.
    const auto halves = [&](const auto &pixels)
    {
        double left = 0, right = 0;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                (x < width / 2 ? left : right) += static_cast<int>(pixels[(y * width + x) * 4]) / 255.0;
        const double count = height * (width / 2);
        return std::pair{left / count, right / count};
    };
    const auto render = [&](int frames)
    {
        decltype(readPixels(renderer.GetColorTexture())) pixels;
        for (int frame = 0; frame < frames; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span(&roof, 1), std::span(&fog, 1));
            pixels = readPixels(renderer.GetColorTexture());
        }
        return pixels;
    };
    // Froxels as fine in angle as the default 16-pixel tiles are at 1080p (this view is 64 pixels high).
    const auto defaults = renderer.GetFogFroxels();
    auto settings = defaults;
    settings.tilePixels = 2;
    for (const unsigned divisor : {1u, 2u})
    {
        fog.volumetricResolutionDivisor = divisor;
        renderer.SetFogFroxels({.enabled = false});
        const auto reference = render(8);
        renderer.SetFogFroxels(settings);
        const auto froxels = render(24);
        double difference = 0;
        for (std::size_t pixel = 0; pixel < reference.size(); pixel += 4)
            difference += std::abs(int(reference[pixel]) - int(froxels[pixel])) / 255.0;
        difference /= reference.size() / 4;
        const auto [referenceLeft, referenceRight] = halves(reference);
        const auto [froxelLeft, froxelRight] = halves(froxels);
        std::cout << "Fog froxels (divisor " << divisor << "): mean difference " << difference << ", shaft contrast "
                  << referenceRight - referenceLeft << " reference, " << froxelRight - froxelLeft << " froxels\n";
        if (referenceRight - referenceLeft < .05)
            throw std::runtime_error("Fog froxel check must render a shadowed and a lit half");
        if (difference > .02 || std::abs((froxelRight - froxelLeft) - (referenceRight - referenceLeft)) > .02)
            throw std::runtime_error("Fog froxels must reproduce per-step fog lighting and its shafts");
    }
    renderer.SetFogFroxels(defaults);
    std::cout << "Fog froxel checks passed\n";
}

// The fog's scattering volume (FogScattering.slang): a transparent surface reads its camera-to-surface fog from the
// froxel volume integrated front to back. In the shafted view CheckFogFroxels uses, a black pane that transmits nothing
// shows exactly that fog. It must match the pane's per-pixel march (the volume off), and the fog in front of an opaque
// black wall at the same depth, both within the volume's range and past it, where the analytic tail takes over.
template <class ReadPixels>
void CheckFogScattering(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int width = 96, height = 64;
    renderer.Resize(width, height);
    BasicLighting lighting;
    lighting.cameraPosition = {0, 1, 0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0, 1, -1), glm::vec3(0, 1, 0));
    lighting.ambientIntensity = 0;
    lighting.directionalIntensity = 4;
    lighting.directionalColor = {1, 1, 1};
    // Straight down: the vertical pane and wall receive no direct light, so they show only the fog in front of them.
    lighting.directionalDirection = {0, -1, 0};
    lighting.shadowsEnabled = true;
    lighting.shadowResolution = 512;
    lighting.shadowCascadeCount = 1;
    lighting.shadowCascadeSplits = glm::vec4(80.0f);
    glm::mat4 projection(0);
    projection[1][1] = 1.0f / std::tan(glm::radians(35.0f));
    projection[0][0] = projection[1][1] * float(height) / float(width);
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
    // A roof over the left half shadows the fog beneath it.
    BasicDraw roof;
    roof.mesh = &mesh;
    roof.baseColor = {0, 0, 0, 1};
    roof.model = glm::translate(glm::mat4(1), glm::vec3(-25, 6, -30)) *
                 glm::rotate(glm::mat4(1), glm::radians(-90.f), glm::vec3(1, 0, 0)) * glm::scale(glm::mat4(1), glm::vec3(25, 30, 1));
    BasicDraw wall;
    wall.mesh = &mesh;
    wall.baseColor = {0, 0, 0, 1};
    wall.twoSided = true;
    wall.castsShadow = false;
    // Glass that transmits and reflects nothing (index of refraction 1): its colour is the fog in front of it.
    BasicDraw pane = wall;
    pane.surfaceType = 1;
    pane.transmission = 0;
    pane.ior = 1;
    BasicPostProcessEffect fog{BasicPostProcessEffectType::VolumetricFog};
    fog.quality = 32;
    fog.parameters[0] = {1, 1, 1, .06f};
    fog.parameters[1] = {.1f, 0, 40, 1};
    fog.parameters[2] = {0, 0, 1, 1};
    fog.parameters[3] = {1, 0, 0, 0};
    const auto halves = [&](const auto &pixels)
    {
        double left = 0, right = 0;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                (x < width / 2 ? left : right) += static_cast<int>(pixels[(y * width + x) * 4]) / 255.0;
        const double count = height * (width / 2);
        return std::pair{left / count, right / count};
    };
    const auto meanDifference = [](const auto &a, const auto &b)
    {
        double difference = 0;
        for (std::size_t pixel = 0; pixel < a.size(); pixel += 4)
            difference += std::abs(int(a[pixel]) - int(b[pixel])) / 255.0;
        return difference / double(a.size() / 4);
    };
    const auto defaults = renderer.GetFogFroxels();
    auto settings = defaults;
    settings.tilePixels = 2; // as fine in angle as the default tiles at 1080p (CheckFogFroxels)
    // Renders until the froxel volume converges; returns the image and whether glass read the scattering volume.
    const auto render = [&](const BasicDraw &surface, bool scatteringVolume)
    {
        settings.scatteringVolume = scatteringVolume;
        renderer.SetFogFroxels(settings);
        const std::array draws{roof, surface};
        decltype(readPixels(renderer.GetColorTexture())) pixels;
        for (int frame = 0; frame < 24; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span(draws), std::span(&fog, 1));
            pixels = readPixels(renderer.GetColorTexture());
        }
        return std::pair{pixels, renderer.GetFrameStats().fogScatteringVolume};
    };
    for (const float distance : {20.0f, 60.0f})
    {
        // Covers the view at this distance (70 degrees vertically, 3:2).
        const auto model = glm::translate(glm::mat4(1), glm::vec3(0, 1, -distance)) *
                           glm::scale(glm::mat4(1), glm::vec3(2.0f * distance, 2.0f * distance, 1));
        wall.model = pane.model = model;
        const auto [marched, marchUsedVolume] = render(pane, false);
        const auto [volume, volumeUsed] = render(pane, true);
        const auto [opaque, opaqueUsedVolume] = render(wall, true);
        if (marchUsedVolume || !volumeUsed || opaqueUsedVolume)
            throw std::runtime_error("Transparent fog must read the scattering volume exactly when it is enabled and "
                                     "the frame draws transparent surfaces");
        const auto [marchLeft, marchRight] = halves(marched);
        const auto [volumeLeft, volumeRight] = halves(volume);
        const auto [opaqueLeft, opaqueRight] = halves(opaque);
        const double toMarch = meanDifference(marched, volume), toOpaque = meanDifference(opaque, volume);
        std::cout << "Fog scattering volume (pane at " << distance << " m): mean difference " << toMarch
                  << " to the march, " << toOpaque << " to opaque fog; shaft contrast " << marchRight - marchLeft
                  << " march, " << volumeRight - volumeLeft << " volume, " << opaqueRight - opaqueLeft << " opaque\n";
        if (marchRight - marchLeft < .05)
            throw std::runtime_error("Fog scattering check must render a shadowed and a lit half");
        if (toMarch > .02 || std::abs((volumeRight - volumeLeft) - (marchRight - marchLeft)) > .02)
            throw std::runtime_error("Transparent fog from the scattering volume must match the per-pixel march");
        if (toOpaque > .02 || std::abs((volumeRight - volumeLeft) - (opaqueRight - opaqueLeft)) > .02)
            throw std::runtime_error("Transparent fog from the scattering volume must match the fog on opaque surfaces");
    }
    renderer.SetFogFroxels(defaults);
    std::cout << "Fog scattering volume checks passed\n";
}

template <class ReadPixels>
void CheckFogRendering(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels, unsigned divisor = 1)
{
    using namespace PlutoGE::render;
    renderer.Resize(33, 33);
    BasicLighting lighting;
    lighting.view = glm::mat4(1);
    lighting.cameraPosition = {0, 0, 0};
    lighting.ambientIntensity = 0;
    lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    glm::mat4 projection(0);
    projection[0][0] = projection[1][1] = 1;
    projection[2][2] = .1f / (2000.f - .1f);
    projection[2][3] = -1;
    projection[3][2] = 2000.f * .1f / (2000.f - .1f);
    BasicPostProcessEffect fog{BasicPostProcessEffectType::VolumetricFog};
    fog.volumetricResolutionDivisor = divisor;
    fog.quality = 16;
    fog.parameters[0] = {1, 1, 1, .05f};
    fog.parameters[1] = {0, 0, 1000, 0};
    fog.parameters[2] = {0, 1, 1, 1};
    fog.parameters[3].x = 1;
    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-1,-1,0}}, {{0,0,1}}, {{0,0}}},
        {{{1,-1,0}}, {{0,0,1}}, {{1,0}}},
        {{{1,1,0}}, {{0,0,1}}, {{1,1}}},
        {{{-1,1,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    BasicDraw draw;
    draw.mesh = &mesh;
    draw.emission = {1, 1, 1};
    const auto sample = [&](bool surface)
    {
        renderer.Render(projection * lighting.view, lighting,
            surface ? std::span(&draw, 1) : std::span<BasicDraw>{}, std::span(&fog, 1));
        const auto pixels = readPixels(renderer.GetColorTexture());
        return static_cast<int>(pixels[(16 * 33 + 16) * 4]) / 255.0f;
    };
    const auto expect = [](float actual, float expected, const char *message)
    {
        if (std::abs(actual - expected) > .015f)
        {
            std::cerr << message << ": " << actual << " expected " << expected << '\n';
            throw std::runtime_error(message);
        }
    };
    draw.model = glm::translate(glm::mat4(1), glm::vec3(0,0,-2));
    expect(sample(true), std::exp(-.1f), "Near fog extinction");
    fog.parameters[3] = {1,1,500,2000};
    expect(sample(true), std::exp(-.1f), "Horizon haze must preserve nearby surfaces");
    fog.parameters[0].w = 0;
    lighting.ambientIntensity = 1;
    expect(sample(false), .65f, "Horizon haze must work independently of height-fog density");
    // The fog's Color tints the haze as well as the height fog. (Max Opacity deliberately leaves the haze alone;
    // RhiOceanTests checks the haze still hides the height fog's horizon seam under a capped opacity.)
    fog.parameters[0] = {.5f, 1, 1, 0};
    expect(sample(false), .325f, "Fog Color must tint the horizon haze");
    fog.parameters[0] = {1, 1, 1, 0};
    fog.parameters[0].w = .05f;
    lighting.ambientIntensity = 0;
    fog.parameters[3] = {1,0,0,0};
    draw.model = glm::translate(glm::mat4(1), glm::vec3(0,0,-20));
    expect(sample(true), std::exp(-1.f), "Distant fog extinction");
    {
        // Particles composite after fog. An opaque black billboard 20 units
        // into the medium must show only the fog in front of it.
        auto particleFog = fog;
        particleFog.parameters[1].w = 1;
        auto particleLighting = lighting;
        particleLighting.ambientIntensity = 1;
        BasicParticleDraw particle;
        particle.parameters.viewProjection = projection * particleLighting.view;
        particle.parameters.inverseProjection = glm::inverse(projection);
        particle.parameters.view = particleLighting.view;
        particle.parameters.values[0] = glm::vec4(1);
        particle.parameters.values[2].x = 1;
        particle.parameters.values[3] = {1, 1, 0, 0};
        BasicParticleInstance instance;
        instance.centerRotation = {0, 0, -20, 0};
        instance.color = {0, 0, 0, 1};
        instance.ageDensityRandomSize = {0, 1, 0, 100};
        particle.instances.push_back(instance);
        renderer.Render(projection * particleLighting.view, particleLighting, {}, std::span(&particleFog, 1), {},
                        PostProcessDebugView::None, nullptr, nullptr, true, {}, std::span(&particle, 1));
        const auto pixels = readPixels(renderer.GetColorTexture());
        expect(static_cast<int>(pixels[(16 * 33 + 16) * 4]) / 255.0f, 1.f - std::exp(-1.f),
               "Particles must receive the fog between them and the camera");
    }
    for (float detailDistance : {.25f, 2.f, 10.f, 40.f})
    {
        fog.parameters[1].z = detailDistance;
        expect(sample(true), std::exp(-1.f), "Surface extinction must continue past shadow detail distance");
    }
    lighting.view = glm::lookAtRH(glm::vec3(0), glm::vec3(0,1,0), glm::vec3(0,0,1));
    fog.parameters[1] = {1, -100, 1000, 1};
    fog.parameters[0].w = 1;
    lighting.ambientIntensity = 1;
    expect(sample(false), .04f, "Sky above the fog layer must stay clear");
    fog.parameters[1].y = 0;
    fog.parameters[0].w = .1f;
    lighting.view = glm::lookAtRH(glm::vec3(0), glm::vec3(0,1,0), glm::vec3(0,0,1));
    const float thinLayer = 1.f - .96f * std::exp(-.1f);
    expect(sample(false), thinLayer, "Long upward ray must integrate thin ground fog");
    fog.quality = 64;
    expect(sample(false), thinLayer, "Fog extinction must not depend on step count");
    for (float detailDistance : {.1f, 1.f, 10.f})
    {
        fog.parameters[1].z = detailDistance;
        expect(sample(false), thinLayer, "Infinite upward integral must not depend on its split");
    }
    lighting.view = glm::mat4(1);
    fog.parameters[1].x = 0;
    fog.parameters[0].w = .00001f;
    expect(sample(false), 1.f, "Infinite horizontal fog must reach full opacity");
    fog.parameters[0].w = 0;
    expect(sample(false), .04f, "Zero density must remain clear even at infinity");
    fog.parameters[0].w = .1f;
    lighting.ambientIntensity = 0;
    expect(sample(false), 0, "Unlit fog must not emit ambient light");
    lighting.directionalIntensity = 1;
    lighting.directionalColor = {1,1,1};
    lighting.directionalDirection = {0,-1,0};
    expect(sample(false), 0, "An infinite homogeneous medium must extinguish sunlight");
    // With falloff 1 the medium above the horizontal ray has optical depth
    // density / falloff = .1 toward an overhead sun.
    fog.parameters[1].x = 1;
    const float sunThroughFog = std::exp(-.1f) / (4.f * 3.14159265f);
    expect(sample(false), sunThroughFog, "Directional fog phase must be normalized");
    lighting.shadowsEnabled = true;
    lighting.shadowResolution = 64;
    lighting.shadowCascadeCount = 1;
    for (float shadowDistance : {1.f, 4.f, 20.f})
    {
        lighting.shadowCascadeSplits = glm::vec4(shadowDistance);
        expect(sample(false), sunThroughFog, "Missing cascade coverage must not darken distant fog");
    }
    lighting.shadowsEnabled = false;
    {
        // Terrain between the fog and the sun (SunOcclusion.h's terrain layer): fog below the occluder height loses its
        // sunlight, near and in the distant tail alike, beyond any shadow map; fog above it keeps it.
        const auto terrainShadow = [](float height)
        {
            auto layer = std::make_shared<TerrainSunOcclusion>();
            layer->grid = {{-5000.f, -5000.f}, 10000.f, 4};
            layer->texels.assign(16, glm::vec4(height, -1000.f, 0.0f, 0.0f));
            layer->revision = static_cast<std::uint64_t>(height + 1e5f);
            return SunOcclusionLayers{.terrain = std::move(layer)};
        };
        // Turning the terrain shadow on or off discards the froxel history; changes while it is on converge.
        renderer.SetSunOcclusion(terrainShadow(1000.f));
        expect(sample(false), 0, "Fog in a terrain's shadow must not scatter sunlight");
        renderer.SetSunOcclusion({});
        expect(sample(false), sunThroughFog, "Fog without a terrain shadow must keep its sunlight");
        renderer.SetSunOcclusion(terrainShadow(-1000.f));
        expect(sample(false), sunThroughFog, "Fog above a terrain's shadow must keep its sunlight");
        renderer.SetSunOcclusion({});
    }
    {
        // A cloud slab overhead dims the sun by its mean extinction. The
        // horizontal view ray never enters the slab, so only fog lighting changes.
        BasicPostProcessEffect cloud{BasicPostProcessEffectType::VolumetricCloud};
        cloud.parameters[0] = {1, 1, 1, 1};
        cloud.parameters[1] = {0, 0, 0, 1};
        cloud.parameters[2] = {0, 1, 0, .3f};
        cloud.parameters[3] = {1, 1, 1, 1};
        cloud.parameters[4] = {.9f, .5f, 0, .01f};
        cloud.parameters[5] = {.05f, 0, 0, 0};
        // Towers through the whole slab, with no weather: an even deck.
        cloud.quality = PackCloudShapeControls({1.0f, 0.0f});
        cloud.worldToLocal = glm::inverse(glm::translate(glm::mat4(1), glm::vec3(0, 15, 0)) *
                                          glm::scale(glm::mat4(1), glm::vec3(10000, 10, 10000)));
        fog.parameters[2].y = 0; // Isolate sunlight from the clouds' overcast fill.
        const std::array clouded{cloud, fog};
        const auto occlusion = BuildCloudOcclusion(clouded);
        const float cloudTransmittance = std::exp(-occlusion.volumes[0].w * 10.f);
        lighting.directionalIntensity = 8;
        renderer.Render(projection * lighting.view, lighting, {}, std::span(&clouded[0], 2));
        const auto pixels = readPixels(renderer.GetColorTexture());
        expect(static_cast<int>(pixels[(16 * 33 + 16) * 4]) / 255.0f, 8.f * sunThroughFog * cloudTransmittance,
               "Clouds overhead must dim fog sunlight by their mean extinction");
        if (cloudTransmittance > .6f || cloudTransmittance < .1f)
            throw std::runtime_error("Cloud occlusion check must exercise a partially opaque slab");
        // Without sky or sun, the only fog light is the cloud base radiance
        // that replaces the blocked fraction of the sky.
        fog.parameters[2].y = 1;
        cloud.parameters[3].w = 6; // Keeps the base radiance (multiple-scattering octaves) within RGBA8.
        const std::array overcast{cloud, fog};
        const auto overcastOcclusion = BuildCloudOcclusion(overcast);
        const float skyVisibility = std::exp(-1.66f * overcastOcclusion.volumes[0].w * 10.f);
        lighting.directionalIntensity = 0;
        renderer.Render(projection * lighting.view, lighting, {}, std::span(&overcast[0], 2));
        const auto overcastPixels = readPixels(renderer.GetColorTexture());
        expect(static_cast<int>(overcastPixels[(16 * 33 + 16) * 4]) / 255.0f,
               overcastOcclusion.volumes[0].r * (1.f - skyVisibility),
               "Clouds must replace blocked sky light with their base radiance");

        // A broken deck casting shadows lights the fog through its gaps: columns of fog under gaps
        // and under clouds differ (light shafts), where the deck estimate alone lights them evenly.
        auto broken = cloud;
        broken.parameters[0].w = .45f;
        broken.parameters[3].w = 1;
        broken.parameters[4].w = .08f; // Cloud cells of a few metres, inside the fog's view depth.
        broken.parameters[CloudShadowLane] = {1, 250, 1, 0};
        fog.parameters[2].y = 0;
        lighting.directionalIntensity = 8;
        const auto columnSpread = [&](const BasicPostProcessEffect &deck)
        {
            const std::array effects{deck, fog};
            renderer.Render(projection * lighting.view, lighting, {}, std::span(&effects[0], 2));
            const auto columns = readPixels(renderer.GetColorTexture());
            int lowest = 255, highest = 0;
            for (int x = 0; x < 33; ++x)
            {
                const int value = static_cast<int>(columns[(16 * 33 + x) * 4]);
                lowest = std::min(lowest, value);
                highest = std::max(highest, value);
            }
            return (highest - lowest) / 255.0f;
        };
        const float shafts = columnSpread(broken);
        broken.parameters[CloudShadowLane].x = 0;
        const float uniform = columnSpread(broken);
        if (shafts < .05f || uniform > .02f)
        {
            std::cerr << "Fog column spread with cloud shadows " << shafts << ", without " << uniform << '\n';
            throw std::runtime_error("Cloud gaps must cast light shafts through fog");
        }
        fog.parameters[2].y = 1;
        lighting.directionalIntensity = 0;
    }
    fog.parameters[1].x = 0;
    lighting.directionalIntensity = 0;
    lighting.ambientIntensity = 1;
    {
        // Haze accumulates with distance; opaque fog scattering within metres must hide it.
        auto hazed = fog;
        hazed.parameters[0] = {.5f, .5f, .5f, .1f};
        hazed.parameters[3] = {1, 1, 500, 2000};
        renderer.Render(projection * lighting.view, lighting, {}, std::span(&hazed, 1));
        const auto pixels = readPixels(renderer.GetColorTexture());
        expect(static_cast<int>(pixels[(16 * 33 + 16) * 4]) / 255.0f, .5f,
               "Nearby opaque height fog must hide distant haze");
    }
    fog.parameters[2].w = .25f;
    expect(sample(false), .04f * .75f + .25f, "Sky must respect maximum fog opacity");
    fog.parameters[2].w = 1;
    lighting.ambientIntensity = 0;
    lighting.physicalSkyEnabled = true;
    lighting.physicalSkyParameters[0] = {0, 1, 0, 1};
    lighting.physicalSkyParameters[1] = {1, 1, 1, .1f};
    lighting.physicalSkyParameters[2] = {0, 0, 0, .2f};
    lighting.physicalSkyParameters[3] = {.1f, .1f, .1f, 1};
    lighting.physicalSkyParameters[4] = {10, .5f, 0, 0};
    if (sample(false) <= .01f)
        throw std::runtime_error("Physical sky must provide ambient fog lighting without an artificial floor");
    // A grazing plane has large depth changes between neighboring rows, but
    // no silhouette there. Reduced-resolution fog must not drop whole rows.
    renderer.Resize(129, 97);
    lighting.physicalSkyEnabled = false;
    lighting.ambientIntensity = 1;
    lighting.cameraPosition = {0, 1, 0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0,1,-1), glm::vec3(0,1,0));
    draw.model = glm::translate(glm::mat4(1), glm::vec3(0,0,-500)) *
        glm::rotate(glm::mat4(1), glm::radians(-90.f), glm::vec3(1,0,0)) *
        glm::scale(glm::mat4(1), glm::vec3(1000));
    draw.baseColor = {0,0,0,1};
    draw.emission = {0,0,0};
    fog.parameters[0] = {1,1,1,.5f};
    fog.parameters[1] = {0,0,20,1};
    fog.parameters[2] = {0,1,0,1};
    fog.volumetricResolutionDivisor = 1;
    renderer.Render(projection * lighting.view, lighting, std::span(&draw,1), std::span(&fog,1));
    const auto reference = readPixels(renderer.GetColorTexture());
    fog.volumetricResolutionDivisor = 2;
    renderer.Render(projection * lighting.view, lighting, std::span(&draw,1), std::span(&fog,1));
    const auto reduced = readPixels(renderer.GetColorTexture());
    int worstDrop = 0;
    int worstX = 0, worstY = 0;
    for (int y = 3; y < 94; ++y)
        for (int x = 32; x < 97; ++x)
        {
            const auto pixel = (y * 129 + x) * 4;
            const int drop = int(reference[pixel]) - int(reduced[pixel]);
            if (drop > worstDrop) { worstDrop = drop; worstX = x; worstY = y; }
        }
    std::cout << "Grazing fog maximum reconstruction drop: " << worstDrop << " at " << worstX << "," << worstY << '\n';
    if (worstDrop > 15)
        throw std::runtime_error("Reduced fog rejects rows on a continuous grazing surface");
    auto foreground = draw;
    foreground.model = glm::translate(glm::mat4(1), glm::vec3(0,1,-.2f)) *
        glm::scale(glm::mat4(1), glm::vec3(.002f,.1f,1));
    const std::array layeredDraws{draw, foreground};
    fog.volumetricResolutionDivisor = 1;
    renderer.Render(projection * lighting.view, lighting, layeredDraws, std::span(&fog,1));
    const auto silhouetteReference = readPixels(renderer.GetColorTexture());
    fog.volumetricResolutionDivisor = 2;
    renderer.Render(projection * lighting.view, lighting, layeredDraws, std::span(&fog,1));
    const auto silhouetteReduced = readPixels(renderer.GetColorTexture());
    int foregroundPixels = 0;
    for (std::size_t pixel = 0; pixel < silhouetteReference.size(); pixel += 4)
        if (int(silhouetteReference[pixel]) < 40)
        {
            ++foregroundPixels;
            if (int(silhouetteReduced[pixel]) > int(silhouetteReference[pixel]) + 15)
                throw std::runtime_error("Fog slope correction leaks across a thin foreground silhouette");
        }
    if (foregroundPixels == 0)
        throw std::runtime_error("Fog silhouette regression did not render its foreground");
    std::cout << "Fog distance, height, integration and lighting checks passed\n";
    if (divisor == 1)
    {
        CheckFogRendering(renderer, readPixels, 2);
        CheckFogFroxels(renderer, readPixels);
        CheckFogScattering(renderer, readPixels);
    }
}
