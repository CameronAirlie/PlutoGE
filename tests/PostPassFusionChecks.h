#pragma once
// Step 12 of docs/dev/renderer-parity-plan.md: a Bloom composite and an Auto Exposure application directly ahead of
// tone and color effects run inside the fused tone and color pass. The image must match the separate passes (up to
// the half-float rounding of the intermediates they no longer write), and an effect in between keeps them separate.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/postprocess/AutoExposureEffect.h"
#include "PlutoGE/render/postprocess/BloomEffect.h"
#include "PlutoGE/render/postprocess/ChromaticAberrationEffect.h"
#include "PlutoGE/render/postprocess/ColorGradingEffect.h"
#include "PlutoGE/render/postprocess/ToneMappingEffect.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

template <class Reader>
void CheckPostPassFusion(PlutoGE::render::BasicRenderer &renderer, Reader readTexture)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto quad = [&](float left, float right) {
        const std::array<BasicVertex, 4> vertices{{{{{left, -1, .5f}}, {{0, 0, 1}}, {{0, 0}}},
                                                   {{{right, -1, .5f}}, {{0, 0, 1}}, {{1, 0}}},
                                                   {{{right, 1, .5f}}, {{0, 0, 1}}, {{1, 1}}},
                                                   {{{left, 1, .5f}}, {{0, 0, 1}}, {{0, 1}}}}};
        const std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        return renderer.CreateMesh({vertices, indices});
    };
    // A grey field with a bright emissive strip, which blooms into the grey and drives the exposure meter.
    auto greyMesh = quad(-1.0f, 0.3f), stripMesh = quad(0.3f, 0.5f), rightMesh = quad(0.5f, 1.0f);
    std::array<BasicDraw, 3> draws{};
    draws[0].mesh = &greyMesh;
    draws[1].mesh = &stripMesh;
    draws[2].mesh = &rightMesh;
    for (auto &draw : draws)
    {
        draw.twoSided = true;
        draw.baseColor = {0.5f, 0.45f, 0.4f, 1.0f};
    }
    draws[1].emission = glm::vec3(40.0f);
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0.0f;
    lighting.ambientIntensity = 0.5f;

    const auto adapt = [](const auto &effect) {
        const auto adapted = AdaptPostProcessEffect(effect);
        if (!adapted) throw std::runtime_error("A post-process effect did not adapt to a renderer effect");
        return *adapted;
    };
    AutoExposureSettings exposureSettings;
    exposureSettings.keyValue = 0.3f;
    exposureSettings.adaptationSpeedUp = 1.0f;
    exposureSettings.adaptationSpeedDown = 1.0f;
    const auto bloom = adapt(BloomEffect()), exposure = adapt(AutoExposureEffect(exposureSettings)),
               tone = adapt(ToneMappingEffect()), grading = adapt(ColorGradingEffect(0.05f, 1.1f, 1.2f, 0.1f)),
               aberration = adapt(ChromaticAberrationEffect());

    struct Result
    {
        std::vector<std::byte> image;
        std::uint32_t fused = 0;
    };
    const auto render = [&](const std::vector<BasicPostProcessEffect> &effects, bool fusion) {
        renderer.SetPostPassFusionEnabled(fusion);
        Result result;
        // The meter adapts fully each frame: the second frame's exposure is the first's target.
        for (int frame = 0; frame < 3; ++frame)
        {
            renderer.Render(glm::mat4(1), lighting, draws, effects);
            result.fused = renderer.GetFrameStats().fusedPostPasses;
        }
        result.image = readTexture(renderer.GetColorTexture());
        return result;
    };
    struct Difference
    {
        int worst = 0;
        double mean = 0.0;
    };
    const auto compare = [](const std::vector<std::byte> &a, const std::vector<std::byte> &b) {
        Difference difference;
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (i % 4 == 3) continue;
            const int delta = std::abs(int(std::to_integer<unsigned char>(a[i])) - int(std::to_integer<unsigned char>(b[i])));
            difference.worst = std::max(difference.worst, delta);
            difference.mean += delta;
        }
        difference.mean /= double(a.size() / 4 * 3);
        return difference;
    };

    const auto check = [&](const char *name, const std::vector<BasicPostProcessEffect> &effects, std::uint32_t expected) {
        const auto separate = render(effects, false);
        const auto fused = render(effects, true);
        require(separate.image.size() == fused.image.size() && !fused.image.empty(), "Post pass fusion readback failed");
        const auto difference = compare(separate.image, fused.image);
        std::cout << "Post pass fusion (" << name << "): " << fused.fused << " passes folded, worst channel difference "
                  << difference.worst << ", mean " << difference.mean << '\n';
        require(separate.fused == 0, std::string(name) + ": fusion ran while switched off");
        require(fused.fused == expected, std::string(name) + ": folded " + std::to_string(fused.fused) +
                                             " passes, expected " + std::to_string(expected));
        require(difference.worst <= 2 && difference.mean < 0.25,
                std::string(name) + ": the fused passes changed the image");
        return fused.image;
    };
    check("bloom, tone", {bloom, tone}, 1);
    check("exposure, tone, grading", {exposure, tone, grading}, 1);
    check("bloom, aberration, tone", {bloom, aberration, tone}, 0);
    check("bloom, exposure, aberration, tone", {bloom, exposure, aberration, tone}, 0);
    const auto full = check("bloom, exposure, tone, grading", {bloom, exposure, tone, grading}, 2);
    // Histogram metering also measures the glow the fused pass composites.
    exposureSettings.metering = AutoExposureMetering::Histogram;
    exposureSettings.ignoreBrightPercent = 5.0f;
    check("bloom, histogram exposure, tone", {bloom, adapt(AutoExposureEffect(exposureSettings)), tone}, 2);

    // The comparison can see bloom and exposure: dropping them moves the image.
    const auto plain = render({tone, grading}, true);
    const auto moved = compare(plain.image, full);
    std::cout << "Post pass fusion control: without bloom and exposure the mean moves " << moved.mean << '\n';
    require(moved.mean > 4.0, "Bloom and exposure made no visible difference to the check's scene");
    renderer.SetPostPassFusionEnabled(true);
}
