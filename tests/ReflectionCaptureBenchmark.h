#pragma once
// GPU cost of reflection captures in an interior: a corridor of eight rooms with rough walls, a glossy floor and metal
// pillars, drawn with no captures, four, one per room quadrant (32), and 32 overlapping soft-edged captures that all
// cover every pixel (the per-pixel loop's worst case). Run with editors closed (docs/dev/static-lighting-plan.md).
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
    constexpr int rooms = 8;
    constexpr float roomSize = 6.0f, roomHeight = 3.5f;

    // A unit cube with outward faces; walls are thin scaled cubes, so both sides shade.
    MeshConfig cubeConfig;
    const glm::vec3 normals[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    for (const auto &n : normals)
    {
        const glm::vec3 u = std::abs(n.y) > .5f ? glm::vec3(1,0,0) : glm::vec3(0,1,0);
        const glm::vec3 v = glm::cross(n, u);
        const auto base = static_cast<std::uint32_t>(cubeConfig.data.vertices.size());
        for (const auto &[a, b] : {std::pair{-1.0f,-1.0f}, std::pair{1.0f,-1.0f}, std::pair{1.0f,1.0f}, std::pair{-1.0f,1.0f}})
        {
            const glm::vec3 position = .5f * (n + a * u + b * v) + .5f;
            MeshVertexData vertex{};
            vertex.position = {position.x, position.y, position.z};
            vertex.normal = {n.x, n.y, n.z};
            vertex.uv = {a * .5f + .5f, b * .5f + .5f};
            vertex.tangent = {u.x, u.y, u.z, 1};
            cubeConfig.data.vertices.push_back(vertex);
        }
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u})
            cubeConfig.data.indices.push_back(base + i); // u x v = n: counter-clockwise seen from outside
    }
    Mesh cube(cubeConfig);
    Material floor({.castsShadow = false}), wall({.castsShadow = false}), pillar({.castsShadow = false});
    floor.SetRoughness(.25f); floor.SetColor({.5f, .5f, .5f, 1});
    wall.SetRoughness(.7f); wall.SetColor({.8f, .75f, .7f, 1});
    pillar.SetMetallic(1); pillar.SetRoughness(.15f); pillar.SetColor({.9f, .9f, .9f, 1});
    std::vector<RenderCommand> commands;
    const auto box = [&](Material &material, glm::vec3 low, glm::vec3 high) {
        RenderCommand command;
        command.mesh = &cube; command.material = &material; command.castsShadow = false;
        command.model = command.previousModel = glm::scale(glm::translate(glm::mat4(1), low), high - low);
        command.worldBounds = command.previousWorldBounds = MeshBounds{(low + high) * .5f, glm::length(high - low) * .5f};
        commands.push_back(command);
    };
    const float length = rooms * roomSize;
    box(floor, {-roomSize / 2, -.2f, -length}, {roomSize / 2, 0, 0});
    box(wall, {-roomSize / 2, roomHeight, -length}, {roomSize / 2, roomHeight + .2f, 0});
    box(wall, {-roomSize / 2 - .2f, 0, -length}, {-roomSize / 2, roomHeight, 0});
    box(wall, {roomSize / 2, 0, -length}, {roomSize / 2 + .2f, roomHeight, 0});
    for (int room = 0; room < rooms; ++room)
    {
        const float z = -room * roomSize;
        // Door frames between rooms, and a metal pillar either side of each room.
        box(wall, {-roomSize / 2, 0, z - roomSize - .1f}, {-1, roomHeight, z - roomSize + .1f});
        box(wall, {1, 0, z - roomSize - .1f}, {roomSize / 2, roomHeight, z - roomSize + .1f});
        box(pillar, {-2.2f, 0, z - 3.3f}, {-1.6f, roomHeight, z - 2.7f});
        box(pillar, {1.6f, 0, z - 3.3f}, {2.2f, roomHeight, z - 2.7f});
    }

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
                      glm::perspective(glm::radians(70.0f), float(width) / float(height), .1f, 200.0f)};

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
