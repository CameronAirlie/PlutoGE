#pragma once
// GPU cost of reflection captures in an interior: a corridor of eight rooms with rough walls, a glossy floor and metal
// pillars, drawn with no captures, four, one per room quadrant (32), and 32 overlapping soft-edged captures that all
// cover every pixel (the per-pixel loop's worst case). Run with editors closed (docs/dev/static-lighting-plan.md).
#include "BenchmarkCorridor.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RenderCommand.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/scene/Scene.h"
#include <glm/gtc/matrix_transform.hpp>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

inline void BenchmarkReflectionCaptures(PlutoGE::render::rhi::IRenderDevice &device,
                                        PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const char *message) { if (!ok) throw std::runtime_error(message); };
    constexpr std::uint32_t width = 1920, height = 1080;

    BenchmarkCorridor corridor;
    constexpr int rooms = BenchmarkCorridor::rooms;
    constexpr float roomSize = BenchmarkCorridor::roomSize, roomHeight = BenchmarkCorridor::roomHeight;
    const float length = rooms * roomSize;
    const auto &commands = corridor.commands;

    // Distinct captures at the default 256 texels a face, so the blend cannot fold them together.
    std::vector<std::unique_ptr<Texture>> textures;
    for (int i = 0; i < 32; ++i)
    {
        std::vector<float> pixels(256 * 256 * 24);
        for (std::size_t p = 0; p < pixels.size(); p += 4)
        {
            const auto face = p / (256 * 256 * 4);
            pixels[p] = .2f + .05f * float(i % 4) + .1f * float(face % 2);
            pixels[p + 1] = .2f + .05f * float(i / 4 % 4);
            pixels[p + 2] = .3f + .1f * float(face % 3);
            pixels[p + 3] = 1;
        }
        textures.emplace_back(Texture::CpuColorCubemap(256, pixels));
    }

    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize the capture benchmark renderer");
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.ambientIntensity = .3f;
    lighting.directionalIntensity = 0;
    CameraData camera{glm::lookAt(glm::vec3(0, 1.6f, -1), glm::vec3(0, 1.4f, -20), glm::vec3(0, 1, 0)),
                      glm::perspective(glm::radians(70.0f), float(width) / float(height), 200.0f, .1f), .1f, 200.0f};

    struct Setup { const char *name; std::vector<scene::IblCaptureVolume> captures; };
    const auto capture = [&](int texture, glm::vec3 low, glm::vec3 high, float blend) {
        scene::IblCaptureVolume volume;
        volume.environmentMapTexture = textures[texture].get();
        volume.origin = low; volume.size = high - low; volume.blendDistance = blend;
        return volume;
    };
    std::vector<Setup> setups{{"none", {}}, {"4 captures (two rooms each)", {}}, {"32 captures (room quadrants)", {}},
                              {"32 overlapping (all cover, 3 m blend)", {}}};
    for (int i = 0; i < 4; ++i)
        setups[1].captures.push_back(capture(i, {-roomSize / 2, -.5f, -(i + 1) * 2 * roomSize}, {roomSize / 2, roomHeight + .5f, -i * 2 * roomSize}, 1));
    for (int room = 0; room < rooms; ++room)
        for (int quadrant = 0; quadrant < 4; ++quadrant)
        {
            const float x = quadrant % 2 ? 0.0f : -roomSize / 2, z = -room * roomSize - (quadrant / 2 ? roomSize : roomSize / 2);
            setups[2].captures.push_back(capture(room * 4 + quadrant, {x, -.5f, z}, {x + roomSize / 2, roomHeight + .5f, z + roomSize / 2}, .5f));
        }
    for (int i = 0; i < 32; ++i)
        setups[3].captures.push_back(capture(i, {-roomSize / 2 - 1 - .05f * i, -1.0f, -length - 1}, {roomSize / 2 + 1 + .05f * i, roomHeight + 1, 1.0f + .05f * i}, 3));

    for (int repeat = 0; repeat < 2; ++repeat)
        for (const auto &setup : setups)
        {
            scene::Scene scene;
            for (const auto &volume : setup.captures) scene.AddIblCaptureVolume(volume);
            std::map<std::string, double> scopes;
            int samples = 0;
            double firstFrameMs = 0.0;
            for (int frame = 0; frame < 64 + 160; ++frame)
            {
                const auto start = std::chrono::steady_clock::now();
                require(renderer.Render(width, height, camera, lighting, commands, {}, {}, {}, {},
                    PostProcessDebugView::None, true, &scene, std::nullopt, {}, true), "Capture benchmark render failed");
                if (frame == 0)
                {
                    // CPU time of the frame that builds the captures' atlases (prefilters and SH).
                    (void)device.ReadTextureRgbaFloat(renderer.GetColorTexture()); // waits for the GPU
                    firstFrameMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                }
                const auto timing = device.GetTimingStats("Scene");
                if (frame < 64 || !timing.hasGpuResult) continue;
                for (const auto &scope : timing.gpuScopes) scopes[scope.name] += scope.milliseconds;
                ++samples;
            }
            require(samples > 0, "Capture benchmark has no GPU timings");
            std::cout << "Reflection captures, " << setup.name << " (" << width << " x " << height << ", " << samples
                      << " frames, first frame " << firstFrameMs << " ms):";
            for (const auto &[name, total] : scopes)
                if (total / samples >= .05) std::cout << "\n  " << name << ": " << total / samples << " ms";
            std::cout << "\n";
        }
}
