#pragma once
// Texture mip streaming end to end (TextureStreaming.h): a block-compressed 512x512 checker of single red and blue
// texels, magnified so each texel covers 16 pixels. Near, the draw wants every level and the pixels show the texels.
// Made "far" (a tiny demand bias) streaming gives levels back and the pixels show their average, purple. Near again,
// it streams the levels back in from the compressed store.
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/render/TextureStreaming.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RenderCommand.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

template<class Reader>
void CheckTextureStreamingRendering(PlutoGE::render::rhi::IRenderDevice &device,
    PlutoGE::render::BasicRendererShaderPackage shaders, Reader read)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const std::string &message) { if (!value) throw std::runtime_error(message); };
    if (!device.SupportsSampledFormat(rhi::Format::BC1RgbaSrgb))
    {
        std::cout << "Texture streaming rendering skipped: BC1 sRGB unsupported\n";
        return;
    }
    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto parent = std::filesystem::temp_directory_path();
    const auto path = parent / ("PlutoGE-texture-streaming-" + stamp + ".ppm");
    const auto cache = parent / ("PlutoGE-texture-streaming-cache-" + stamp);
    struct Cleanup
    {
        std::filesystem::path path, cache;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove(path, error);
            std::filesystem::remove_all(cache, error);
        }
    } cleanup{path, cache};
    {
        constexpr int size = 512;
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "P6\n" << size << ' ' << size << "\n255\n";
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const bool red = ((x + y) & 1) == 0;
                const unsigned char texel[3]{static_cast<unsigned char>(red ? 255 : 0), 0, static_cast<unsigned char>(red ? 0 : 255)};
                output.write(reinterpret_cast<const char *>(texel), 3);
            }
        require(bool(output), "Cannot write texture streaming fixture");
    }
    TextureManager textures(true);
    auto *texture = textures.LoadTextureFromFile(path.string().c_str(), TextureColorSpace::SRGB);
    require(texture != nullptr, "Cannot decode texture streaming fixture");
    Material material({.albedoTexture = texture, .castsShadow = false, .twoSided = true});
    // A screen-covering triangle showing four texels across the 32-pixel view: its UVs span 4/512 of the texture, so
    // it wants the full 512 texels.
    constexpr float u = 4.0f / 512.0f;
    MeshConfig config;
    config.data.vertices = {{{-1, -1, .5f}, {0, 0, 1}, {0, 0}, {1, 0, 0, 1}},
                            {{3, -1, .5f}, {0, 0, 1}, {u, 0}, {1, 0, 0, 1}},
                            {{-1, 3, .5f}, {0, 0, 1}, {0, u}, {1, 0, 0, 1}}};
    config.data.indices = {0, 1, 2};
    Mesh mesh(config);
    RenderCommand command;
    command.mesh = &mesh; command.material = &material; command.castsShadow = false;
    command.worldBounds = command.previousWorldBounds = mesh.GetBounds();
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize texture streaming scene renderer");
    // Streaming reloads levels from the compressed store, so this check gives it one of its own.
    auto compression = TextureCompressionSettings{};
    compression.enabled = true;
    compression.cacheDirectory = cache;
    renderer.SetTextureCompression(compression);
    TextureStreamingSettings streaming;
    streaming.enabled = true;
    streaming.budgetBytes = std::uint64_t{1} << 30; // Demand alone decides.
    streaming.minimumSize = 16;
    streaming.updateSeconds = 0.0f;
    streaming.unseenSeconds = 600.0f;
    renderer.SetTextureStreaming(streaming);

    BasicLighting lighting; lighting.shadowsEnabled = false;
    CameraData camera{glm::mat4(1), glm::mat4(1)};
    const auto pixels = [](const Texture &source)
    {
        const auto bytes = std::as_bytes(source.GetRgba8Pixels());
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    // Red minus blue at the centre of the first texel's 16x16 block.
    const auto contrast = [&]
    {
        require(renderer.Render(32, 32, camera, lighting, std::span(&command, 1), {}, {}, {}, pixels, PostProcessDebugView::Albedo),
                "Texture streaming scene render failed");
        const auto image = read(renderer.GetColorTexture(), 32u, 32u);
        require(image.size() == 32u * 32u * 4u, "Texture streaming readback size differs");
        const auto at = (8u * 32u + 8u) * 4u;
        return std::abs(int(std::to_integer<unsigned char>(image[at])) - int(std::to_integer<unsigned char>(image[at + 2])));
    };
    // Encoding, streaming selection and level loads all run in the background: render until the state settles.
    const auto settle = [&](const std::function<bool(int)> &done, const char *what)
    {
        int value = 0;
        for (int frame = 0; frame < 600; ++frame)
        {
            value = contrast();
            if (done(value) && renderer.GetTimingStats().pendingTextureStreams == 0)
                return value;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error(std::string("Texture streaming never settled: ") + what + " (contrast " +
                                 std::to_string(value) + ", " + std::to_string(renderer.GetTimingStats().streamedTextures) +
                                 " streamed)");
    };

    // Near: compressed, registered for streaming, every level shown.
    settle([&](int value) { return renderer.GetTimingStats().streamedTextures == 1 && value > 150; }, "near");
    const auto fullBytes = renderer.GetTimingStats().streamedTextureBytes;
    require(fullBytes > 0, "The streamed texture reports no resident bytes");

    // Far: the draw wants a handful of texels. Detail is given back, keeping one level spare above the demand.
    streaming.demandBias = 1.0e-4f;
    renderer.SetTextureStreaming(streaming);
    settle([&](int value) { return value < 40; }, "far");
    require(renderer.GetTimingStats().streamedTextures == 1, "Changing the bias lost the registered texture");
    const auto farBytes = renderer.GetTimingStats().streamedTextureBytes;
    require(farBytes * 16 < fullBytes, "Dropping levels did not free their memory (" + std::to_string(farBytes) + " of " +
                                           std::to_string(fullBytes) + " bytes resident)");

    // Near again: the levels stream back in.
    streaming.demandBias = 1.0f;
    renderer.SetTextureStreaming(streaming);
    settle([&](int value) { return value > 150; }, "near again");
    require(renderer.GetTimingStats().streamedTextureBytes == fullBytes, "Streaming back in did not restore every level");
    renderer.Shutdown();
}
