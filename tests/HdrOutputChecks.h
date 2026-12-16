#pragma once
// HDR output (docs/HDR_OUTPUT.md): the surface format each display output mode picks and its SDR fallback, the
// headroom tone mapping spreads highlights into (BasicRenderer::SetDisplayHeadroom, GetDisplayHdrTexture), and the
// encode before present (DisplayOutputEncoder: HDR10 PQ, scRGB, UI at paper white).
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/DisplayOutputEncoder.h"
#include "rhi/vulkan/SurfaceFormatSelection.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

inline void CheckHdrSurfaceSelection()
{
    using namespace PlutoGE::render::rhi;
    const auto require = [](bool condition, const char *message)
    { if (!condition) throw std::runtime_error(message); };
    // A Windows HDR display offers 10-bit PQ, linear float and 8-bit sRGB; an SDR one only the last.
    const std::vector<VkSurfaceFormatKHR> hdrDisplay{
        {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT}};
    const std::vector<VkSurfaceFormatKHR> sdrDisplay{
        {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};

    auto choice = vulkan::SelectSurfaceFormat(hdrDisplay, DisplayOutputMode::Hdr10);
    require(choice.mode == DisplayOutputMode::Hdr10 && choice.format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                choice.format.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT,
            "HDR10 did not pick the 10-bit PQ surface format");
    choice = vulkan::SelectSurfaceFormat(hdrDisplay, DisplayOutputMode::ScRgb);
    require(choice.mode == DisplayOutputMode::ScRgb && choice.format.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
                choice.format.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
            "scRGB did not pick the linear float surface format");
    choice = vulkan::SelectSurfaceFormat(hdrDisplay, DisplayOutputMode::Sdr);
    require(choice.mode == DisplayOutputMode::Sdr && choice.format.format == VK_FORMAT_B8G8R8A8_UNORM,
            "SDR did not prefer an 8-bit UNORM format");
    // Without the HDR formats the request falls back to SDR, preferring UNORM over the listed-first sRGB format.
    choice = vulkan::SelectSurfaceFormat(sdrDisplay, DisplayOutputMode::Hdr10);
    require(choice.mode == DisplayOutputMode::Sdr && choice.format.format == VK_FORMAT_B8G8R8A8_UNORM,
            "HDR10 on an SDR display did not fall back to SDR");
    require(!vulkan::FindSurfaceFormat(sdrDisplay, DisplayOutputMode::ScRgb).has_value(),
            "An SDR display reported scRGB");
}

// Tone mapping keeps the SDR image below half of paper white and spreads highlights to the headroom; the HDR twin
// texture exists only when a headroom is set.
template<class ReadPixels>
void CheckHdrHeadroom(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                      ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int size = 64;
    renderer.Resize(size, size);
    constexpr std::array<BasicVertex, 4> vertices{{
        {{{-1, -1, .2f}}, {{0, 0, 1}}, {{0, 0}}}, {{{1, -1, .2f}}, {{0, 0, 1}}, {{1, 0}}},
        {{{-1, 1, .2f}}, {{0, 0, 1}}, {{0, 1}}}, {{{1, 1, .2f}}, {{0, 0, 1}}, {{1, 1}}}}};
    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 2, 1, 3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    // A dim left half and a bright right half.
    std::array<BasicDraw, 2> draws;
    for (int side = 0; side < 2; ++side)
    {
        draws[side].mesh = &mesh;
        draws[side].baseColor = {0, 0, 0, 1};
        draws[side].emission = side == 0 ? glm::vec3(0.08f) : glm::vec3(12.0f);
        draws[side].model = glm::translate(glm::mat4(1.0f), glm::vec3(side == 0 ? -0.5f : 0.5f, 0.0f, 0.0f)) *
                            glm::scale(glm::mat4(1.0f), glm::vec3(0.5f, 1.0f, 1.0f));
    }
    BasicLighting lighting;
    lighting.ambientIntensity = lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    const std::array effects{BasicPostProcessEffect{BasicPostProcessEffectType::ToneMapping}};

    const auto mean = [&](const auto &pixels, int x0, int x1)
    {
        double sum = 0.0;
        for (int y = 8; y < size - 8; ++y)
            for (int x = x0; x < x1; ++x)
                sum += double(static_cast<unsigned char>(pixels[(std::size_t(y) * size + x) * 4 + 1]));
        return sum / double((size - 16) * (x1 - x0));
    };

    renderer.SetDisplayHeadroom(0.0f);
    renderer.Render(glm::mat4(1.0f), lighting, draws, effects);
    if (renderer.GetDisplayHdrTexture())
        throw std::runtime_error("An SDR frame kept an HDR texture");
    const auto sdr = readPixels(renderer.GetColorTexture());
    const double sdrDim = mean(sdr, 4, 28), sdrBright = mean(sdr, 36, 60);

    // The HDR display pass compiles when the device is idle; render until it is ready.
    renderer.SetDisplayHeadroom(5.0f);
    for (int frame = 0; frame < 600 && !renderer.GetDisplayHdrTexture(); ++frame)
        renderer.Render(glm::mat4(1.0f), lighting, draws, effects);
    if (!renderer.GetDisplayHdrTexture())
        throw std::runtime_error("The HDR display pass never became ready");
    const auto hdrDisplay = readPixels(renderer.GetColorTexture());
    const auto hdr = device.ReadTextureRgbaFloat(renderer.GetDisplayHdrTexture());
    if (hdr.size() != std::size_t(size * size * 4))
        throw std::runtime_error("HDR texture readback failed");
    double hdrDim = 0.0, hdrBright = 0.0;
    for (int y = 8; y < size - 8; ++y)
    {
        for (int x = 4; x < 28; ++x) hdrDim += hdr[(std::size_t(y) * size + x) * 4 + 1];
        for (int x = 36; x < 60; ++x) hdrBright += hdr[(std::size_t(y) * size + x) * 4 + 1];
    }
    hdrDim /= double((size - 16) * 24);
    hdrBright /= double((size - 16) * 24);
    const double displayDim = mean(hdrDisplay, 4, 28);
    std::cout << "HDR headroom: SDR dim " << sdrDim << " bright " << sdrBright << "; HDR dim " << hdrDim * 255.0
              << " bright " << hdrBright << " (x paper white), display dim " << displayDim << '\n';
    if (std::abs(displayDim - sdrDim) > 1.5 || std::abs(hdrDim * 255.0 - sdrDim) > 1.5)
        throw std::runtime_error("HDR headroom changed the image below the knee");
    if (!(hdrBright > 1.5 && hdrBright <= 5.01))
        throw std::runtime_error("HDR headroom did not spread highlights above paper white");
    if (!(sdrBright > 200.0 && sdrBright < 256.0))
        throw std::runtime_error("The SDR highlight is not near white");
    renderer.SetDisplayHeadroom(0.0f);
    renderer.Render(glm::mat4(1.0f), lighting, draws, effects);
    if (renderer.GetDisplayHdrTexture())
        throw std::runtime_error("Clearing the headroom kept the HDR texture");
}

// The encoder: scene pixels take the HDR value, pixels the UI drew over show the display target at paper white.
inline void CheckHdrEncoder(PlutoGE::render::rhi::IRenderDevice &device,
                            const PlutoGE::render::rhi::GraphicsPipelineDescriptor::ShaderCode &vertex,
                            const PlutoGE::render::rhi::GraphicsPipelineDescriptor::ShaderCode &fragment)
{
    using namespace PlutoGE::render;
    DisplayOutputEncoder encoder;
    if (!encoder.Initialize(device, vertex, fragment))
        throw std::runtime_error("The display encoder could not be created");
    // Four pixels: white scene, a 3x highlight, a blue UI pixel over white scene, mid grey scene.
    const std::array<std::uint8_t, 16> displayBytes{255, 255, 255, 255, 255, 255, 255, 255,
                                                    0, 0, 255, 255, 128, 128, 128, 255};
    const float grey = 128.0f / 255.0f;
    const std::array<float, 16> hdrValues{1, 1, 1, 1, 3, 3, 3, 1, 1, 1, 1, 1, grey, grey, grey, 1};
    rhi::Texture display(device, device.CreateTexture({4, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled,
                                                        "HDR test display"}, std::as_bytes(std::span(displayBytes))));
    rhi::Texture hdr(device, device.CreateTexture({4, 1, rhi::Format::R32G32B32A32Float, rhi::TextureUsage::Sampled,
                                                    "HDR test highlights"}, std::as_bytes(std::span(hdrValues))));
    const rhi::DisplayOutputLuminance luminance{200.0f, 1000.0f};
    const auto encode = [&](rhi::DisplayOutputMode mode, bool withHdr)
    {
        auto &commands = device.GetImmediateContext();
        commands.BeginFrame("HDR encode test");
        const auto output = encoder.Encode(commands, display.Get(), withHdr ? hdr.Get() : rhi::TextureHandle{}, 4, 1,
                                           mode, luminance);
        commands.Submit();
        auto values = device.ReadTextureRgbaFloat(output);
        if (values.size() != 16)
            throw std::runtime_error("Encoded readback failed");
        return values;
    };
    const auto near = [](float value, float expected, float tolerance) { return std::abs(value - expected) <= tolerance; };
    const auto pq = [](float nits)
    {
        const float y = std::pow(nits / 10000.0f, 0.1593017578125f);
        return std::pow((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
    };

    const auto scRgb = encode(rhi::DisplayOutputMode::ScRgb, true);
    std::cout << "scRGB: white " << scRgb[0] << ", highlight " << scRgb[4] << ", UI " << scRgb[8] << ' ' << scRgb[10]
              << ", grey " << scRgb[12] << '\n';
    if (!near(scRgb[0], 2.5f, 0.02f))
        throw std::runtime_error("scRGB paper white is not 200 nits");
    if (!near(scRgb[4], 12.5f, 0.05f))
        throw std::runtime_error("scRGB highlight is not clamped to the 1000 nit peak");
    if (!near(scRgb[8], 0.0f, 0.01f) || !near(scRgb[10], 2.5f, 0.02f))
        throw std::runtime_error("A UI pixel did not show the display target at paper white");
    if (!near(scRgb[12], std::pow(grey, 2.2f) * 2.5f, 0.02f))
        throw std::runtime_error("scRGB mid grey is wrong");

    const auto hdr10 = encode(rhi::DisplayOutputMode::Hdr10, true);
    std::cout << "HDR10: white " << hdr10[0] << " (expected " << pq(200.0f) << "), highlight " << hdr10[4]
              << " (expected " << pq(1000.0f) << ")\n";
    if (!near(hdr10[0], pq(200.0f), 0.004f) || !near(hdr10[1], pq(200.0f), 0.004f))
        throw std::runtime_error("HDR10 paper white is not PQ 200 nits");
    if (!near(hdr10[4], pq(1000.0f), 0.004f))
        throw std::runtime_error("HDR10 highlight is not PQ 1000 nits");

    // Without an HDR texture (the loading screen) every pixel shows the display target at paper white.
    const auto flat = encode(rhi::DisplayOutputMode::ScRgb, false);
    if (!near(flat[4], 2.5f, 0.02f))
        throw std::runtime_error("Without HDR input a white pixel is not paper white");
    // SDR returns the display target untouched.
    if (encoder.Encode(device.GetImmediateContext(), display.Get(), hdr.Get(), 4, 1, rhi::DisplayOutputMode::Sdr,
                       luminance) != display.Get())
        throw std::runtime_error("SDR encode changed the frame");
    encoder.Shutdown();
}
