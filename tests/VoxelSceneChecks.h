#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/DdgiPacket.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

// The voxel scene DDGI's rays march, configured by a DDGI packet (it was Voxel Cone Traced GI's until renderer
// parity step 17 retired that effect).
inline PlutoGE::render::BasicPostProcessEffect VoxelSceneDdgi(const void *owner, float volumeSize, int cascades,
                                                              int commandBudget, float secondaryBounce = 1.0f)
{
    using namespace PlutoGE::render;
    DdgiSettings settings;
    settings.voxels.resolution = 64;
    settings.voxels.cascades = cascades;
    settings.voxels.volumeSize = volumeSize;
    settings.voxels.commandBudget = commandBudget;
    settings.voxels.injectLocalLights = true;
    settings.voxels.secondaryBounce = secondaryBounce;
    // DDGI's own bounces would replace the voxel scene's secondary bounce.
    settings.multipleBounces = false;
    return EncodeDdgiPacket(settings, owner);
}

// Incremental publication must publish fewer voxels than full publication and render the same frames, through light
// moves, removal and colour changes, emitter edits, a relocated field and a removed draw. DDGI's probe rays differ
// between two runs of the same frames, so a second full run measures that noise, and incremental publication must
// stay within it.
template<class ReadPixels>
void CheckVctIncrementalPublication(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto width = renderer.GetWidth(), height = renderer.GetHeight();
    renderer.Resize(128, 96);
    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-6,-6,0}}, {{0,0,1}}, {{0,0}}}, {{{6,-6,0}}, {{0,0,1}}, {{1,0}}},
        {{{6,6,0}}, {{0,0,1}}, {{1,1}}}, {{{-6,6,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t,6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices,indices});
    std::array<int,3> owners{};
    using Pixels = decltype(readPixels(renderer.GetColorTexture()));
    std::vector<Pixels> reference;
    std::array<std::uint64_t,3> published{};
    std::uint64_t energy = 0;
    // Against the first full run: the second full run (noise), then the incremental run.
    std::array<int,3> maximumDifference{};
    std::array<std::uint64_t,3> totalDifference{};
    for (unsigned mode = 0; mode < 3; ++mode)
    {
        renderer.SetIncrementalVctPublicationEnabled(mode == 2);
        BasicDraw receiver; receiver.mesh = &mesh; receiver.baseColor = {.8f,.6f,.4f,1};
        BasicDraw emitter = receiver;
        emitter.model = glm::translate(glm::mat4(1),glm::vec3(0,0,4)) *
            glm::rotate(glm::mat4(1),glm::radians(180.0f),glm::vec3(1,0,0));
        emitter.emission = {.2f,.1f,0};
        std::vector<BasicDraw> draws{receiver,emitter};
        BasicLighting lighting;
        lighting.ambientIntensity = lighting.directionalIntensity = 0;
        lighting.cameraPosition = {0,0,2};
        lighting.view = glm::lookAtRH(lighting.cameraPosition,glm::vec3(0),glm::vec3(0,1,0));
        auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f),128.0f/96.0f,100.0f,.1f);
        lighting.pointLights = {{{-2,0,1},3,{1,.2f,.1f},12}};
        auto effect = VoxelSceneDdgi(&owners[mode], 16, 2, 8);
        for (unsigned frame = 0; frame < 128; ++frame)
        {
            if (frame >= 24 && frame < 56) lighting.pointLights[0].position.x += .125f;
            if (frame == 56) lighting.pointLights.clear();
            if (frame == 64) lighting.pointLights = {{{1,1,1},2,{.1f,1,.2f},16}};
            if (frame == 72) effect = VoxelSceneDdgi(&owners[mode], 16, 2, 8, .5f);
            if (frame == 80) draws[1].emission *= 2;
            if (frame == 88) draws[1].model[3].z -= .5f;
            if (frame == 96) lighting.cameraPosition.x += 4; // Relocate the field, retain the view.
            if (frame == 112) draws.pop_back();
            renderer.Render(projection * lighting.view,lighting,draws,std::span(&effect,1));
            published[mode] += renderer.GetFrameStats().vctPublishedVoxels;
            auto pixels = readPixels(renderer.GetColorTexture());
            if (mode == 0) reference.push_back(std::move(pixels));
            else
            {
                if (pixels.size() != reference[frame].size()) throw std::runtime_error("Voxel scene reference size mismatch");
                for (std::size_t at = 0; at < pixels.size(); ++at)
                {
                    const int difference = std::abs(int(pixels[at])-int(reference[frame][at]));
                    maximumDifference[mode] = std::max(maximumDifference[mode], difference);
                    totalDifference[mode] += difference;
                    if (mode == 2 && at % 4 != 3) energy += int(pixels[at]);
                }
            }
        }
    }
    renderer.SetIncrementalVctPublicationEnabled(true);
    renderer.Resize(width,height);
    std::cout << "Voxel scene full/incremental publication (DDGI): max byte difference " << maximumDifference[2]
              << " (full run noise " << maximumDifference[1] << "), total " << totalDifference[2] << " (noise "
              << totalDifference[1] << "), voxels=" << published[0] << '/' << published[2] << '\n';
    if (maximumDifference[2] > maximumDifference[1] + 1 || totalDifference[2] > totalDifference[1] * 3 / 2 + 4096 ||
        energy == 0 || published[2] >= published[0])
        throw std::runtime_error("Incremental voxel scene publication differs from the full reference beyond DDGI's run "
                                 "noise or did not reduce work");
}

// Meshes removed or replaced while a progressive voxelization job still holds them must not be read.
inline void CheckVctRemovedCharacter(PlutoGE::render::BasicRenderer &renderer)
{
    using namespace PlutoGE::render;
    constexpr std::array<BasicVertex, 3> vertices = {{
        {{{-1,0,0}}, {{0,0,1}}, {{0,0}}},
        {{{1,0,0}}, {{0,0,1}}, {{1,0}}},
        {{{0,1,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 3> indices{0,1,2};
    auto mesh = renderer.CreateMesh({vertices, indices});
    auto character = std::make_unique<BasicMesh>(renderer.CreateMesh({vertices, indices}));
    std::vector<BasicDraw> draws(4);
    for (auto &draw : draws) draw.mesh = &mesh;
    draws.back().mesh = character.get();
    draws.back().contributesToGi = false;
    BasicLighting lighting;
    lighting.shadowsEnabled = true;
    lighting.directionalIntensity = 1;
    lighting.cameraPosition = {0,1,5};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0), glm::vec3(0,1,0));
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.5f, 100.0f, .1f);
    int owner = 0;
    // One draw a frame leaves the character queued behind rigid casters.
    const auto effect = VoxelSceneDdgi(&owner, 16, 1, 1);
    const auto render = [&] {
        renderer.Render(projection * lighting.view, lighting, draws, std::span(&effect,1), {},
            PostProcessDebugView::None, nullptr, nullptr, true, draws);
    };
    render();
    draws.pop_back();
    character.reset();
    for (int frame = 0; frame < 16; ++frame) render();
    std::cout << "Voxel scene removed character: passed\n";

    // Play-mode teardown also removes rigid meshes eligible for GI. Keep the
    // history owner unchanged so the progressive job survives the transition.
    auto rigid = std::make_unique<BasicMesh>(renderer.CreateMesh({vertices, indices}));
    BasicDraw rigidDraw;
    rigidDraw.mesh = rigid.get();
    draws.push_back(rigidDraw);
    render();
    draws.pop_back();
    rigid.reset();
    for (int frame = 0; frame < 16; ++frame) render();
    std::cout << "Voxel scene removed rigid mesh: passed\n";

    // Reusing the same BasicMesh object for different GPU buffers must also
    // invalidate a queued job, even though its pointer is unchanged.
    draws.push_back(BasicDraw{});
    draws.back().mesh = &mesh;
    render();
    mesh = renderer.CreateMesh({vertices, indices});
    for (int frame = 0; frame < 16; ++frame) render();
    std::cout << "Voxel scene replaced rigid mesh: passed\n";
}
