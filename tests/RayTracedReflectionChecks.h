#pragma once
#include "GlobalIlluminationRenderingChecks.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/postprocess/SSREffect.h"

#include <iostream>

// Ray-traced reflections (SSR's Ray Traced option, RayTracedReflections.h): a mirror floor under a red emitter above and
// behind the camera, off screen, so screen-space rays cannot find it. With hardware rays the floor must reflect it; a
// rough floor (above the traced roughness) must not change, and neither may pixels where the option is off. Devices
// without hardware ray tracing skip it.
inline void CheckRayTracedReflections(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "Ray-traced reflection viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, -2}, {4, 0, 0}, {0, 0, -6});
    auto emitterMesh = MakeQuad(renderer, {0, 5, -4}, {6, 0, 0}, {0, 0, 8}); // faces down
    BasicDraw floor{.mesh = &floorMesh, .preparationRevision = 0x7101};
    floor.baseColor = {1, 1, 1, 1};
    floor.metallic = 1;
    floor.roughness = 0.05f;
    BasicDraw emitter{.mesh = &emitterMesh, .preparationRevision = 0x7102};
    emitter.baseColor = {0, 0, 0, 1};
    emitter.emission = {4.0f, 0.0f, 0.0f};
    std::array draws{floor, emitter};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 0.05f;
    scene.Look({0, 2, 1}, {0, 0, -0.5f});

    BasicPostProcessEffect ssr{BasicPostProcessEffectType::SSR};
    ssr.quality = 48;
    ssr.parameters[0] = {1, 20, 0.2f, 0.02f};
    ssr.parameters[1] = {0.02f, 5, 1, 8};
    ssr.parameters[2] = {0.6f, 16, 0, 0};
    ssr.parameters[3].y = 1.0f; // reference technique: deterministic in one frame
    // The option's lanes as the adapter packs them, with the clip planes RhiSceneRenderer writes into 5.zw of every
    // depth-reading effect (which once overwrote the maximum distance, capping rays at the near plane).
    PlutoGE::render::SSREffect option;
    option.SetParameters({{.name = "Ray Traced", .value = "true"}});
    const auto adapted = PlutoGE::render::AdaptPostProcessEffect(option);
    if (!adapted) throw std::runtime_error("SSR effect did not adapt");
    auto traced = ssr;
    for (std::size_t lane = 4; lane < traced.parameters.size(); ++lane) traced.parameters[lane] = adapted->parameters[lane];
    traced.parameters[5].z = 0.1f;
    traced.parameters[5].w = 1000.0f;
    ssr.parameters[5].z = traced.parameters[5].z;
    ssr.parameters[5].w = traced.parameters[5].w;

    const auto centreRed = [&](const std::vector<float> &image)
    {
        const std::size_t width = renderer.GetWidth(), height = renderer.GetHeight();
        double red = 0.0, green = 0.0;
        for (std::size_t y = height / 2 - 4; y < height / 2 + 4; ++y)
            for (std::size_t x = width / 2 - 4; x < width / 2 + 4; ++x)
            {
                red += image[(y * width + x) * 4];
                green += image[(y * width + x) * 4 + 1];
            }
        return std::pair{red / 64.0, green / 64.0};
    };
    const auto [plainRed, plainGreen] = centreRed(scene.Render(draws, std::span(&ssr, 1), 2));
    const auto [tracedRed, tracedGreen] = centreRed(scene.Render(draws, std::span(&traced, 1), 2));
    if (renderer.GetFrameStats().rayTracedInstances == 0)
    {
        std::cout << "Ray-traced reflections skipped: no hardware ray tracing\n";
        return;
    }
    std::cout << "Ray-traced reflections: centre red " << plainRed << " -> " << tracedRed << ", green " << plainGreen
              << " -> " << tracedGreen << "\n";
    Require(tracedRed > plainRed + 1.0 && tracedRed > 4.0 * tracedGreen,
            "A mirror floor did not reflect the off-screen emitter through hardware rays");

    // Above the traced roughness the environment reflection stands.
    draws[0].roughness = 0.7f;
    const double roughRed = centreRed(scene.Render(draws, std::span(&ssr, 1), 2)).first;
    const double roughTracedRed = centreRed(scene.Render(draws, std::span(&traced, 1), 2)).first;
    Require(std::abs(roughTracedRed - roughRed) <= 0.02 * std::max(roughRed, 0.05),
            "Ray-traced reflections changed a surface rougher than their cutoff");
    std::cout << "Ray-traced reflections: off-screen emitter reflected, rough surfaces left alone\n";
}
