#pragma once
// Image-based lens flare (LensFlare.slang, docs/LENS_FLARE.md). A black scene with one small, very bright emissive
// patch off centre: with the flare on, light reaches pixels far from the patch (its ghosts, mirrored through the
// centre). Ghosts take the cookie's shape, so a black cookie removes them and a white one brings them back; without
// a cookie the default aperture draws them.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/postprocess/LensFlareEffect.h"

#include <array>
#include <cstddef>
#include <iostream>
#include <stdexcept>
#include <string>

template <class Reader>
void CheckLensFlare(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device, Reader readTexture)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto quad = [&](float left, float right, float bottom, float top) {
        const std::array<BasicVertex, 4> vertices{{{{{left, bottom, .5f}}, {{0, 0, 1}}, {{0, 0}}},
                                                   {{{right, bottom, .5f}}, {{0, 0, 1}}, {{1, 0}}},
                                                   {{{right, top, .5f}}, {{0, 0, 1}}, {{1, 1}}},
                                                   {{{left, top, .5f}}, {{0, 0, 1}}, {{0, 1}}}}};
        const std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        return renderer.CreateMesh({vertices, indices});
    };
    // The patch sits up and to the left (clip x -0.7..-0.55, y 0.45..0.6); its ghosts fall along the line through
    // the centre, mostly on the opposite side.
    auto backgroundMesh = quad(-1.0f, 1.0f, -1.0f, 1.0f), patchMesh = quad(-0.7f, -0.55f, 0.45f, 0.6f);
    std::array<BasicDraw, 2> draws{};
    draws[0].mesh = &backgroundMesh;
    draws[1].mesh = &patchMesh;
    for (auto &draw : draws)
    {
        draw.twoSided = true;
        draw.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    }
    draws[1].emission = glm::vec3(400.0f);
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0.0f;
    lighting.ambientIntensity = 0.0f;

    // Ghosts only, so the checks see the cookie's effect alone.
    LensFlareEffect effect;
    effect.ApplyParameters({{.name = "Threshold", .type = PostProcessParameterType::Float, .value = "1.0"},
                            {.name = "Halo Intensity", .type = PostProcessParameterType::Float, .value = "0.0"},
                            {.name = "Streak Intensity", .type = PostProcessParameterType::Float, .value = "0.0"},
                            {.name = "Ghost Intensity", .type = PostProcessParameterType::Float, .value = "4.0"},
                            {.name = "Cookie Size", .type = PostProcessParameterType::Float, .value = "0.1"}});
    const auto adapted = AdaptPostProcessEffect(effect);
    require(adapted.has_value(), "Lens flare did not adapt to a renderer effect");

    // Summed red of the pixels on the far side of the centre from the patch (the right half of the image).
    const auto farLight = [&](std::span<const BasicPostProcessEffect> effects) {
        renderer.Render(glm::mat4(1), lighting, draws, effects);
        const auto image = readTexture(renderer.GetColorTexture());
        const auto width = renderer.GetWidth(), height = renderer.GetHeight();
        std::size_t sum = 0;
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = width / 2; x < width; ++x)
                sum += std::to_integer<unsigned char>(image[(std::size_t(y) * width + x) * 4]);
        return sum;
    };
    const auto none = farLight({});
    const auto aperture = farLight(std::span(&*adapted, 1));

    const auto cookieTexture = [&](std::uint8_t value) {
        const std::array<std::uint8_t, 4> texel{value, value, value, 255};
        return rhi::Texture(device, device.CreateTexture({1, 1, rhi::Format::R8G8B8A8Srgb, rhi::TextureUsage::Sampled,
                                                          "Lens flare test cookie"},
                                                         std::as_bytes(std::span(texel))));
    };
    auto black = cookieTexture(0), white = cookieTexture(255);
    auto withCookie = *adapted;
    withCookie.texture = black.Get();
    const auto blackCookie = farLight(std::span(&withCookie, 1));
    withCookie.texture = white.Get();
    const auto whiteCookie = farLight(std::span(&withCookie, 1));

    std::cout << "Lens flare: far-side light " << none << " without the flare, " << aperture << " with the default aperture, "
              << blackCookie << " with a black cookie, " << whiteCookie << " with a white cookie\n";
    require(aperture > none + 200, "The lens flare put no ghosts on the far side of the centre");
    require(blackCookie < none + (aperture - none) / 10, "A black cookie did not remove the ghosts");
    require(whiteCookie > none + (aperture - none) / 2, "A white cookie lost the ghosts the default aperture draws");
    require(farLight({}) <= none + 4, "Turning the flare off left light behind");
}
