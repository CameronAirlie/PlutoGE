#pragma once
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RenderCommand.h"
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

template<class Reader>
void CheckSourceTextureRefreshRendering(PlutoGE::render::rhi::IRenderDevice &device,
    PlutoGE::render::BasicRendererShaderPackage shaders, Reader read)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const char *message) { if (!value) throw std::runtime_error(message); };
    const auto parent = std::filesystem::temp_directory_path();
    const auto path = parent / ("PlutoGE-texture-render-refresh-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".ppm");
    struct Cleanup
    {
        std::filesystem::path path, parent;
        ~Cleanup() { if (path.parent_path() == parent && path.filename().string().starts_with("PlutoGE-texture-render-refresh-"))
            { std::error_code error; std::filesystem::remove(path, error); } }
    } cleanup{path,parent};
    const auto write = [&](std::array<unsigned char,3> color)
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "P6\n1 1\n255\n";
        output.write(reinterpret_cast<const char *>(color.data()), color.size()); output.close();
        require(bool(output), "Cannot write source texture render fixture");
    };
    write({255,0,0});
    TextureManager textures(true); // CPU source pixels; each RHI owns its upload.
    auto *texture = textures.LoadTextureFromFile(path.string().c_str(), TextureColorSpace::SRGB);
    require(texture != nullptr, "Cannot decode source texture render fixture");
    Material material({.albedoTexture=texture, .castsShadow=false, .twoSided=true});
    MeshConfig config;
    config.data.vertices = {{{-1,-1,.5f},{0,0,1},{0,0},{1,0,0,1}},
        {{3,-1,.5f},{0,0,1},{0,0},{1,0,0,1}}, {{-1,3,.5f},{0,0,1},{0,0},{1,0,0,1}}};
    config.data.indices = {0,1,2};
    Mesh mesh(config);
    RenderCommand command;
    command.mesh=&mesh; command.material=&material; command.castsShadow=false;
    command.worldBounds = command.previousWorldBounds = mesh.GetBounds();
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize source texture scene renderer");
    BasicLighting lighting; lighting.shadowsEnabled=false;
    CameraData camera{glm::mat4(1),glm::mat4(1)};
    const auto pixels = [](const Texture &source)
    {
        const auto bytes = std::as_bytes(source.GetRgba8Pixels());
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    const auto frame = [&](unsigned red, unsigned blue)
    {
        require(renderer.Render(32,32,camera,lighting,std::span(&command,1),{},{},{},pixels,PostProcessDebugView::Albedo),
            "Source texture scene render failed");
        const auto image = read(renderer.GetColorTexture(),32u,32u);
        require(image.size() == 32u*32u*4u, "Source texture readback size differs");
        const auto center = (16u*32u+16u)*4u;
        require(std::abs(int(std::to_integer<unsigned char>(image[center]))-int(red)) <= 3 &&
            std::abs(int(std::to_integer<unsigned char>(image[center+2]))-int(blue)) <= 3,
            "Production renderer retained stale source texture pixels");
    };
    frame(255,0);
    require(renderer.GetTimingStats().textureUploadCount > 0, "Initial source texture was not uploaded");
    frame(255,0);
    require(renderer.GetTimingStats().textureUploadCount == 0, "Stable source texture was uploaded again");
    const auto identity = texture->GetIdentity();
    write({0,0,255});
    std::string error;
    require(textures.ReloadFileTexture(path.string(), &error), error.c_str());
    require(texture->GetIdentity() == identity && material.ReadConfig().albedoTexture == texture, "Refresh replaced a source texture borrower");
    frame(0,255);
    require(renderer.GetTimingStats().textureUploadCount > 0, "Content revision did not invalidate the RHI source upload");
    frame(0,255);
    require(renderer.GetTimingStats().textureUploadCount == 0, "Refreshed source texture did not settle in the cache");
    { std::ofstream invalid(path, std::ios::binary | std::ios::trunc); invalid << "invalid"; }
    require(!textures.ReloadFileTexture(path.string(), &error), "Invalid image replaced the RHI source texture");
    frame(0,255);
    require(renderer.GetTimingStats().textureUploadCount == 0, "Failed image refresh invalidated the RHI upload");
    renderer.Shutdown();
}

// Material texture resolution (GraphicsQuality::textureDetail, TextureResolution.h): a 512x512 checker of single red and
// blue texels, magnified so each texel covers 16 pixels. At full resolution the pixels show the texels; with the largest
// level dropped they show its 2x2 average, purple. A quality change uploads the texture again, and full detail
// returns the texels.
template<class Reader>
void CheckTextureResolutionRendering(PlutoGE::render::rhi::IRenderDevice &device,
    PlutoGE::render::BasicRendererShaderPackage shaders, Reader read)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const std::string &message) { if (!value) throw std::runtime_error(message); };
    const auto parent = std::filesystem::temp_directory_path();
    const auto path = parent / ("PlutoGE-texture-resolution-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".ppm");
    struct Cleanup
    {
        std::filesystem::path path, parent;
        ~Cleanup() { if (path.parent_path() == parent && path.filename().string().starts_with("PlutoGE-texture-resolution-"))
            { std::error_code error; std::filesystem::remove(path, error); } }
    } cleanup{path, parent};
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
        require(bool(output), "Cannot write texture resolution fixture");
    }
    TextureManager textures(true);
    auto *texture = textures.LoadTextureFromFile(path.string().c_str(), TextureColorSpace::SRGB);
    require(texture != nullptr, "Cannot decode texture resolution fixture");
    Material material({.albedoTexture = texture, .castsShadow = false, .twoSided = true});
    // A screen-covering triangle mapping two texels across the 32-pixel view.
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
    require(renderer.Initialize(device, shaders), "Cannot initialize texture resolution scene renderer");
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
                "Texture resolution scene render failed");
        const auto image = read(renderer.GetColorTexture(), 32u, 32u);
        require(image.size() == 32u * 32u * 4u, "Texture resolution readback size differs");
        const auto at = (8u * 32u + 8u) * 4u;
        return std::abs(int(std::to_integer<unsigned char>(image[at])) - int(std::to_integer<unsigned char>(image[at + 2])));
    };
    require(contrast() > 150, "Full-resolution texels did not reach the screen");
    auto quality = GraphicsQuality::FromPreset(GraphicsPreset::Ultra);
    quality.textureDetail = 0.5f;
    require(renderer.SetGraphicsQuality(quality), "Texture detail was rejected");
    const int reduced = contrast();
    // Uploaded again: from its pixels, or as its finished or cached compressed chain (counted separately).
    require(renderer.GetTimingStats().textureUploadCount + renderer.GetTimingStats().compressedTextureUploads > 0,
            "A texture detail change did not upload the texture again");
    require(reduced < 40, "Half texture detail kept the full-resolution level (contrast " + std::to_string(reduced) + ")");
    quality.textureDetail = 1.0f;
    require(renderer.SetGraphicsQuality(quality), "Texture detail was rejected");
    require(contrast() > 150, "Full texture detail did not restore the full-resolution level");
    renderer.Shutdown();
}
