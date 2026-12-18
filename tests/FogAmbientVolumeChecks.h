#pragma once
#include "PlutoGE/render/AmbientProbeConfig.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/HeightFog.h"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

// Sky light only, dense enough that almost all of the fog lies within the 40 m Volumetric Distance.
inline PlutoGE::render::BasicPostProcessEffect SkyLitTestFog()
{
    PlutoGE::render::HeightFogSettings settings;
    settings.density = 0.1f;
    settings.heightFalloff = 0.0f;
    settings.scattering = 1.0f;
    settings.anisotropy = 0.0f;
    settings.ambientContribution = 1.0f;
    settings.directionalContribution = 0.0f;
    settings.localLightContribution = 0.0f;
    settings.horizonHaze = 0.0f;
    settings.noiseStrength = 0.0f;
    settings.volumetricDistance = 40.0f;
    return PlutoGE::render::PackHeightFogEffect(settings);
}

// Fog inside baked ambient volumes (FogAmbientVolumes.slang). Fog lit only by the sky fills the view. A volume baked
// with sky visibility that encloses all of it must darken it when its probes see no sky, and change nothing when they
// see the whole sky. A volume baked without sky visibility, or one behind the camera, must change nothing.
template <class ReadPixels>
void CheckFogAmbientVolumes(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                            ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int width = 96, height = 64;
    renderer.Resize(width, height);
    BasicLighting lighting;
    lighting.cameraPosition = {0, 1, 0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0, 1, -1), glm::vec3(0, 1, 0));
    lighting.ambientIntensity = 0.35f;
    lighting.directionalIntensity = 0.0f;
    lighting.shadowsEnabled = false;
    glm::mat4 projection(0);
    projection[1][1] = 1.0f / std::tan(glm::radians(35.0f));
    projection[0][0] = projection[1][1] * float(height) / float(width);
    projection[2][2] = .1f / (2000.f - .1f);
    projection[2][3] = -1;
    projection[3][2] = 2000.f * .1f / (2000.f - .1f);

    const BasicPostProcessEffect fog = SkyLitTestFog();

    // Eight probes (a 2x2x2 grid) whose sky visibility share is skyShare.
    const auto atlasWith = [&](float skyShare)
    {
        constexpr int probes = 8;
        std::vector<float> texels(static_cast<std::size_t>(probes) * PLUTO_AMBIENT_PROBE_ROWS * 4, 0.0f);
        for (int probe = 0; probe < probes; ++probe)
        {
            const auto texel = [&](int row) { return (static_cast<std::size_t>(row) * probes + probe) * 4; };
            texels[texel(0) + 3] = 1.0f; // a valid probe (its position is not read by fog)
            texels[texel(2) + 3] = skyShare;
        }
        std::vector<std::byte> bytes(texels.size() * sizeof(float));
        std::memcpy(bytes.data(), texels.data(), bytes.size());
        return rhi::Texture(device, device.CreateTexture({probes, PLUTO_AMBIENT_PROBE_ROWS, rhi::Format::R32G32B32A32Float,
                                                          rhi::TextureUsage::Sampled, "Fog ambient volume atlas", false},
                                                         bytes));
    };
    const auto useVolume = [&](const rhi::Texture *atlas, glm::vec3 origin, glm::vec3 size, bool hasSkyVisibility)
    {
        lighting.diffuseProbeAtlas = atlas ? atlas->Get() : rhi::TextureHandle{};
        lighting.diffuseProbeAtlasWidth = 8;
        lighting.diffuseProbeVolumeCount = atlas ? 1 : 0;
        lighting.diffuseProbeVolumesPrepared = true;
        auto &volume = lighting.diffuseProbeVolumes[0];
        volume = {};
        volume.origin = glm::vec4(origin, 0.0f);
        volume.size = glm::vec4(size, 0.0f);
        volume.resolutionBase = {2, 2, 2, 0};
        volume.worldToGridRows[2].w = hasSkyVisibility ? 1.0f : 0.0f;
    };
    // Mean red over the view, after the froxel history has converged.
    const auto brightness = [&]
    {
        decltype(readPixels(renderer.GetColorTexture())) pixels;
        for (int frame = 0; frame < 40; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span<const BasicDraw>{}, std::span(&fog, 1));
            pixels = readPixels(renderer.GetColorTexture());
        }
        double sum = 0;
        for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
            sum += static_cast<unsigned char>(pixels[pixel]) / 255.0;
        return sum / (pixels.size() / 4);
    };

    const glm::vec3 aroundOrigin{-3000, -1000, -3000}, aroundSize{6000, 3000, 6000}; // encloses all the fog in view
    const glm::vec3 behindOrigin{-50, -50, 20}, behindSize{100, 100, 100};          // behind the camera
    const auto enclosedAtlas = atlasWith(0.0f);
    const auto openAtlas = atlasWith(1.0f);
    useVolume(nullptr, aroundOrigin, aroundSize, true);
    const double none = brightness();
    useVolume(&enclosedAtlas, aroundOrigin, aroundSize, true);
    const double enclosed = brightness();
    useVolume(&openAtlas, aroundOrigin, aroundSize, true);
    const double openSky = brightness();
    useVolume(&enclosedAtlas, aroundOrigin, aroundSize, false);
    const double unbaked = brightness();
    useVolume(&enclosedAtlas, behindOrigin, behindSize, true);
    const double behind = brightness();
    useVolume(nullptr, aroundOrigin, aroundSize, true);
    std::cout << "Fog in ambient volumes: no volume " << none << ", enclosed " << enclosed << ", open sky " << openSky
              << ", without sky visibility " << unbaked << ", volume behind the camera " << behind << '\n';
    const auto near = [](double a, double b) { return std::abs(a - b) <= 0.005 + 0.03 * std::max(a, b); };
    if (none < 0.05)
        throw std::runtime_error("Fog ambient volume check has too little sky-lit fog to measure");
    if (!(enclosed < none * 0.1))
        throw std::runtime_error("Fog inside a volume whose probes see no sky was not darkened");
    if (!near(openSky, none))
        throw std::runtime_error("Fog where the probes see the whole sky changed");
    if (!near(unbaked, none))
        throw std::runtime_error("A volume baked without sky visibility changed the fog");
    if (!near(behind, none))
        throw std::runtime_error("A volume behind the camera changed the fog in front of it");
    std::cout << "Fog ambient volume checks passed\n";
}

#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include <memory>
#include <string>

// The adaptive probe volume's sky visibility in fog (FogAmbientVolumes.slang fogAdaptiveSkyShare), through the scene
// renderer as a level draws it: fog filling a volume whose probes see no sky goes dark, open-sky probes change nothing,
// and neither does a volume baked without sky visibility.
inline void CheckFogAdaptiveVolume(PlutoGE::render::rhi::IRenderDevice &device, PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    using namespace render;
    constexpr int width = 96, height = 64;
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    if (!renderer.Initialize(device, shaders)) throw std::runtime_error("Cannot initialize the adaptive fog renderer");
    BasicLighting lighting;
    lighting.cameraPosition = {0, 1, 0};
    lighting.ambientIntensity = 0.35f;
    lighting.directionalIntensity = 0.0f;
    lighting.shadowsEnabled = false;
    const CameraData camera{glm::lookAtRH(lighting.cameraPosition, glm::vec3(0, 1, -1), glm::vec3(0, 1, 0)),
                            glm::perspective(glm::radians(70.0f), float(width) / float(height), 2000.0f, .1f), .1f, 2000.0f};
    const BasicPostProcessEffect fog = SkyLitTestFog();

    // A volume around the camera holding all the lit fog, its coarse bricks filling the open air.
    scene::AdaptiveProbeLayoutSettings settings;
    settings.origin = {-60, -59, -60};
    settings.size = {120, 120, 120};
    settings.spacing = 2.5f;
    settings.levels = 3;
    std::string message;
    const auto plan = scene::PlanAdaptiveProbeVolume(settings, std::vector<glm::vec3>{{1, 0, -5}, {2, 0, -5}, {1, 0, -6}}, &message);
    if (!plan) throw std::runtime_error("Cannot plan the adaptive fog volume: " + message);
    const auto index = scene::BuildAdaptiveProbeIndex(*plan);
    for (float z = 0; z > -55; z -= 5)
        if (scene::FindAdaptiveProbeCell(*plan, index, glm::vec3(0, 1, z)).brick < 0)
            throw std::runtime_error("The adaptive fog volume leaves fog in view outside its bricks");
    const auto bake = [&](float share, bool hasSkyVisibility) {
        auto volume = *plan;
        volume.hasSkyVisibility = hasSkyVisibility;
        volume.probeTexels.assign(volume.ProbeCount() * scene::kAdaptiveProbeTexels * 4, 0);
        for (std::size_t probe = 0; probe < volume.ProbeCount(); ++probe)
        {
            scene::AdaptiveProbe value;
            value.valid = true;
            value.distances.fill(100.0f);
            value.skyVisibility = {0, 0, 0, hasSkyVisibility ? share : 0.0f};
            volume.SetProbe(probe, value);
        }
        return volume;
    };

    scene::Scene scene;
    auto entity = std::make_unique<scene::Entity>();
    entity->SetPosition(settings.origin + settings.size * .5f);
    auto *component = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
    component->SetSize(settings.size);
    component->SetBlendDistance(0);
    scene.AddEntity(std::move(entity));
    // Mean red over the view, after the froxel history has converged.
    const auto brightness = [&] {
        std::vector<float> pixels;
        for (int frame = 0; frame < 40; ++frame)
        {
            if (!renderer.Render(width, height, camera, lighting, {}, {}, {}, std::span(&fog, 1), {},
                                 PostProcessDebugView::None, true, &scene, std::nullopt, {}, true))
                throw std::runtime_error("Adaptive fog render failed");
            pixels = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        }
        double sum = 0;
        for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
            sum += std::clamp(pixels[pixel], 0.0f, 1.0f);
        return sum / (pixels.size() / 4);
    };
    component->ClearBake();
    const double none = brightness();
    component->SetBakedVolume(bake(0.0f, true));
    if (scene.GetActiveAdaptiveProbeVolume() != component) throw std::runtime_error("The adaptive fog volume is not usable");
    const double enclosed = brightness();
    component->SetBakedVolume(bake(1.0f, true));
    const double openSky = brightness();
    component->SetBakedVolume(bake(0.0f, false));
    const double unbaked = brightness();
    renderer.Shutdown();
    std::cout << "Fog in the adaptive volume: no volume " << none << ", enclosed " << enclosed << ", open sky " << openSky
              << ", without sky visibility " << unbaked << '\n';
    const auto near = [](double a, double b) { return std::abs(a - b) <= 0.005 + 0.03 * std::max(a, b); };
    if (none < 0.05) throw std::runtime_error("Adaptive fog check has too little sky-lit fog to measure");
    if (!(enclosed < none * 0.1)) throw std::runtime_error("Fog inside an adaptive volume whose probes see no sky was not darkened");
    if (!near(openSky, none)) throw std::runtime_error("Fog where the adaptive probes see the whole sky changed");
    if (!near(unbaked, none)) throw std::runtime_error("An adaptive volume baked without sky visibility changed the fog");
    std::cout << "Fog adaptive volume checks passed\n";
}
