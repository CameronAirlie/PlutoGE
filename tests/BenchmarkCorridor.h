#pragma once
// The interior the GPU benchmarks draw (ReflectionCaptureBenchmark.h, AdaptiveProbeBenchmark.h): a corridor of eight
// rooms with rough walls, a glossy floor and metal pillars, from z = 0 to -48, 6 m wide and 3.5 m high.
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RenderCommand.h"
#include <glm/gtc/matrix_transform.hpp>
#include <memory>
#include <utility>
#include <vector>

struct BenchmarkCorridor
{
    static constexpr int rooms = 8;
    static constexpr float roomSize = 6.0f, roomHeight = 3.5f;
    std::unique_ptr<PlutoGE::render::Mesh> cube;
    PlutoGE::render::Material floor{{.castsShadow = false}}, wall{{.castsShadow = false}}, pillar{{.castsShadow = false}};
    std::vector<PlutoGE::render::RenderCommand> commands;
    // Each box's world corners (low, high), for planning probes around them.
    std::vector<std::pair<glm::vec3, glm::vec3>> boxes;

    BenchmarkCorridor()
    {
        using namespace PlutoGE;
        using namespace render;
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
        cube = std::make_unique<Mesh>(cubeConfig);
        floor.SetRoughness(.25f); floor.SetColor({.5f, .5f, .5f, 1});
        wall.SetRoughness(.7f); wall.SetColor({.8f, .75f, .7f, 1});
        pillar.SetMetallic(1); pillar.SetRoughness(.15f); pillar.SetColor({.9f, .9f, .9f, 1});
        const auto box = [&](Material &material, glm::vec3 low, glm::vec3 high) {
            RenderCommand command;
            command.mesh = cube.get(); command.material = &material; command.castsShadow = false;
            command.model = command.previousModel = glm::scale(glm::translate(glm::mat4(1), low), high - low);
            command.worldBounds = command.previousWorldBounds = MeshBounds{(low + high) * .5f, glm::length(high - low) * .5f};
            commands.push_back(command);
            boxes.emplace_back(low, high);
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
    }
};
