#pragma once
// Step 13 of docs/dev/renderer-parity-plan.md: the TAA resolve as a compute pass whose 8x8 groups load their 3x3
// neighbourhoods into shared memory once. Over moving geometry, a moving camera and an image size that is not a
// multiple of the group, it must give the fragment resolve's image.
#include "PlutoGE/render/BasicRenderer.h"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

template <class ReadPixels>
void CheckComputeTaa(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    // Triangles facing different ways, so the normal neighbourhood varies too.
    const std::array<BasicVertex, 3> vertices{{
        {{{-.5f, -.8f, .5f}}, {{0, 0, 1}}, {{0, 0}}},
        {{{.5f, .8f, .5f}}, {{.6f, 0, .8f}}, {{1, 0}}},
        {{{-.5f, .8f, .5f}}, {{0, .6f, .8f}}, {{0, 1}}}}};
    const std::array<std::uint32_t, 3> indices{0, 1, 2};
    auto mesh = renderer.CreateMesh({vertices, indices});
    BasicLighting lighting;
    lighting.ambientIntensity = 0.4f;
    lighting.directionalIntensity = 1.5f;
    lighting.directionalDirection = glm::normalize(glm::vec3(0.3f, -0.4f, -1.0f));
    lighting.shadowsEnabled = false;
    const auto halton = [](unsigned n, unsigned base) {
        float value = 0, fraction = 1;
        for (; n; n /= base) { fraction /= base; value += fraction * float(n % base); }
        return value - .5f;
    };
    constexpr unsigned width = 125, height = 93;

    const auto render = [&](bool compute, unsigned frames, std::uint32_t &resolves) {
        renderer.SetComputeTaaEnabled(compute);
        renderer.Resize(width + 1, height, width + 1, height);
        renderer.Resize(width, height, width, height); // a fresh history
        BasicPostProcessEffect taa{BasicPostProcessEffectType::TAA};
        taa.parameters[0] = {.90f, .94f, .55f, 0};
        taa.parameters[1] = {.0035f, .82f, 80, 1};
        taa.quality = 1;
        resolves = 0;
        for (unsigned frame = 0; frame < frames; ++frame)
        {
            std::vector<BasicDraw> draws;
            for (int i = 0; i < 5; ++i)
            {
                BasicDraw draw;
                draw.mesh = &mesh;
                const auto at = [&](unsigned f) {
                    return glm::translate(glm::mat4(1), glm::vec3(-0.7f + 0.35f * float(i) + 0.01f * float(f % 12) * float(i - 2),
                                                                  0.1f * float(i % 2), 0)) *
                           glm::rotate(glm::mat4(1), 0.6f * float(i), glm::vec3(0, 0, 1)) *
                           glm::scale(glm::mat4(1), glm::vec3(0.4f));
                };
                draw.model = at(frame);
                draw.previousModel = at(frame ? frame - 1 : 0);
                draw.baseColor = {0.3f + 0.15f * float(i), 0.6f, 0.9f - 0.15f * float(i), 1};
                draw.emission = glm::vec3(i == 3 ? 2.0f : 0.0f);
                draws.push_back(draw);
            }
            glm::mat4 camera(1);
            camera[3].x = float(frame % 12) * 0.004f;
            const glm::vec2 jitter(halton(frame % 8 + 1, 2), halton(frame % 8 + 1, 3));
            taa.parameters[2] = {jitter.x / float(width), jitter.y / float(height), 0, 0};
            renderer.Render(camera, lighting, draws, std::span(&taa, 1), {}, PostProcessDebugView::None, nullptr, &camera);
            resolves += renderer.GetFrameStats().computeTaaResolves;
        }
        return readPixels(renderer.GetColorTexture());
    };
    struct Difference
    {
        int worst = 0;
        double mean = 0.0;
        std::size_t lit = 0, outliers = 0; // outliers: pixels with a channel more than 2 apart
    };
    const auto compare = [&](const std::vector<std::byte> &a, const std::vector<std::byte> &b) {
        require(a.size() == b.size() && a.size() == std::size_t(width) * height * 4, "Compute TAA readback failed");
        Difference difference;
        for (std::size_t pixel = 0; pixel < a.size() / 4; ++pixel)
        {
            int pixelWorst = 0;
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                const auto i = pixel * 4 + channel;
                const int x = int(std::to_integer<unsigned char>(a[i])), y = int(std::to_integer<unsigned char>(b[i]));
                pixelWorst = std::max(pixelWorst, std::abs(x - y));
                difference.mean += std::abs(x - y);
                difference.lit += x > 8 ? 1u : 0u;
            }
            difference.worst = std::max(difference.worst, pixelWorst);
            difference.outliers += pixelWorst > 2 ? 1u : 0u;
        }
        difference.mean /= double(a.size() / 4 * 3);
        return difference;
    };
    // One history step: the resolves must agree.
    std::uint32_t fragmentResolves = 0, computeResolves = 0;
    const auto first = compare(render(false, 2, fragmentResolves), render(true, 2, computeResolves));
    std::cout << "Compute TAA, one history step: worst difference " << first.worst << ", mean " << first.mean << '\n';
    require(fragmentResolves == 0, "Compute TAA ran while switched off");
    require(computeResolves == 2, "Compute TAA did not resolve every frame");
    require(first.lit > 1000, "The compute TAA scene is too empty to compare");
    require(first.worst <= 1, "Compute TAA changed the resolve");
    // 24 frames of feedback: sub-ulp sampling differences can tip a rejection threshold at a rare saturated edge pixel.
    const auto converged = compare(render(false, 24, fragmentResolves), render(true, 24, computeResolves));
    std::cout << "Compute TAA, 24 frames: worst difference " << converged.worst << ", mean " << converged.mean << ", "
              << converged.outliers << " of " << width * height << " pixels more than 2 apart\n";
    require(computeResolves == 24, "Compute TAA did not resolve every frame");
    require(converged.mean < 0.05 && converged.outliers * 2000 <= std::size_t(width) * height,
            "Compute TAA drifted from the fragment resolve");
    renderer.SetComputeTaaEnabled(true);
}


// Native TAA upsampling: without an SDK upscaler, a render below the output size resolves into an output-sized history.
// Over a still scene with jitter, the result must converge closer to TAA at the full output resolution than the
// first frame does (which only stretches the render), and later passes must run at the output size.
template <class ReadPixels>
void CheckTaaUpsampling(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    // Thin slanted slivers: detail the smaller render cannot hold in one frame.
    std::vector<BasicVertex> vertices;
    std::vector<std::uint32_t> indices;
    for (int i = 0; i < 14; ++i)
    {
        const float x = -0.9f + 0.13f * float(i), w = 0.012f + 0.004f * float(i % 3);
        const auto base = static_cast<std::uint32_t>(vertices.size());
        vertices.push_back({{{x, -0.8f, .5f}}, {{0, 0, 1}}, {{0, 0}}});
        vertices.push_back({{{x + w, -0.8f, .5f}}, {{0, 0, 1}}, {{1, 0}}});
        vertices.push_back({{{x + w + 0.25f, 0.8f, .5f}}, {{0, 0, 1}}, {{1, 1}}});
        vertices.push_back({{{x + 0.25f, 0.8f, .5f}}, {{0, 0, 1}}, {{0, 1}}});
        for (const std::uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u})
            indices.push_back(base + index);
    }
    auto mesh = renderer.CreateMesh({vertices, indices});
    BasicDraw draw;
    draw.mesh = &mesh;
    draw.twoSided = true;
    draw.emission = {1.5f, 1.2f, 0.8f};
    BasicLighting lighting;
    lighting.ambientIntensity = lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    const auto halton = [](unsigned n, unsigned base) {
        float value = 0, fraction = 1;
        for (; n; n /= base) { fraction /= base; value += fraction * float(n % base); }
        return value - .5f;
    };
    constexpr unsigned outputWidth = 128, outputHeight = 96;
    renderer.SetTemporalUpscalerOptions({.technology = rhi::TemporalUpscaler::None});
    // Returns the first and the last frame, and the upsampled resolves counted.
    const auto render = [&](unsigned width, unsigned height, unsigned frames) {
        renderer.Resize(width + 2, height, outputWidth, outputHeight);
        renderer.Resize(width, height, outputWidth, outputHeight); // a fresh history
        BasicPostProcessEffect taa{BasicPostProcessEffectType::TAA};
        taa.parameters[0] = {.90f, .94f, .55f, 0};
        taa.parameters[1] = {.0035f, .82f, 80, 1};
        taa.quality = 1;
        std::vector<std::byte> first, last;
        std::uint32_t upsampled = 0;
        for (unsigned frame = 0; frame < frames; ++frame)
        {
            const glm::vec2 jitter(halton(frame % 16 + 1, 2), halton(frame % 16 + 1, 3));
            taa.parameters[2] = {jitter.x / float(width), jitter.y / float(height), 0, 0};
            const glm::mat4 projection(1); // the renderer jitters from lane 2
            renderer.Render(projection, lighting, std::span(&draw, 1), std::span(&taa, 1), {}, PostProcessDebugView::None,
                            nullptr, &projection);
            upsampled += renderer.GetFrameStats().taaUpsampledResolves;
            if (frame == 0) first = readPixels(renderer.GetColorTexture());
        }
        last = readPixels(renderer.GetColorTexture());
        return std::tuple{std::move(first), std::move(last), upsampled};
    };
    const auto error = [&](const std::vector<std::byte> &a, const std::vector<std::byte> &b) {
        require(a.size() == b.size() && a.size() == std::size_t(outputWidth) * outputHeight * 4,
                "TAA upsampling output is not the output size");
        double sum = 0.0;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (i % 4 != 3)
                sum += std::abs(int(std::to_integer<unsigned char>(a[i])) - int(std::to_integer<unsigned char>(b[i])));
        return sum / double(a.size() / 4 * 3);
    };
    const auto [nativeFirst, native, nativeUpsampled] = render(outputWidth, outputHeight, 32);
    const auto [stretched, upsampledImage, upsampled] = render(96, 72, 32);
    const double stretchedError = error(stretched, native), upsampledError = error(upsampledImage, native);
    std::cout << "TAA upsampling 96x72 to 128x96: " << upsampled << " upsampled resolves; mean error against native TAA "
              << "first frame " << stretchedError << ", after 32 frames " << upsampledError << '\n';
    require(nativeUpsampled == 0, "TAA upsampled a render at the output size");
    require(upsampled == 32, "TAA did not upsample every frame");
    require(upsampledError < stretchedError * 0.8, "TAA upsampling did not recover detail over the stretched render");
    renderer.Resize(outputWidth, outputHeight, outputWidth, outputHeight);
}
