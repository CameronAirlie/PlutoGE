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

// DDGI's Reflection Trace (renderer parity step 18): a mirror-like metal floor below a red emissive wall that hangs
// above the top of the screen. Without SSR only the environment reflection shows. Traced, the floor's middle reflects
// the wall red while its near edge, whose reflection passes over the wall, keeps the grey sky: the probes' 23-degree
// lobe cannot separate the two. A floor rougher than the trace's limit renders exactly as without the trace.
template<class ReadPixels>
void CheckDdgiReflectionTrace(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto width = renderer.GetWidth(), height = renderer.GetHeight();
    constexpr unsigned W = 96, H = 96;
    renderer.Resize(W, H);
    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-6,-6,0}}, {{0,0,1}}, {{0,0}}}, {{{6,-6,0}}, {{0,0,1}}, {{1,0}}},
        {{{6,6,0}}, {{0,0,1}}, {{1,1}}}, {{{-6,6,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t,6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices,indices});
    // Environment reflections, which the trace replaces where they are blocked, come from the physical sky.
    BasicLighting lighting;
    lighting.ambientIntensity = 0;
    lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    lighting.physicalSkyEnabled = true;
    lighting.physicalSkyExposure = 1;
    lighting.physicalSkyParameters[0] = glm::vec4(glm::normalize(glm::vec3(.5f,.6f,.3f)),1);
    lighting.physicalSkyParameters[1] = {1,.98f,.95f,.65f};
    lighting.physicalSkyParameters[2] = {.55f,.65f,.95f,.65f};
    lighting.physicalSkyParameters[3] = {.012f,.015f,.02f,1};
    lighting.physicalSkyParameters[4] = {8,.27f,.035f,0};
    lighting.physicalSkyParameters[5] = {.8f,.26f,0,0};
    lighting.cameraPosition = {0,3,0};
    lighting.view = glm::lookAtRH(lighting.cameraPosition,glm::vec3(0,0,2.5f),glm::vec3(0,1,0));
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f),1.0f,100.0f,.1f);
    const auto render = [&](float roughness, bool trace, const void *owner)
    {
        BasicDraw floor; floor.mesh = &mesh; floor.baseColor = {1,1,1,1}; floor.metallic = 1; floor.roughness = roughness;
        floor.model = glm::translate(glm::mat4(1),glm::vec3(0,0,3)) *
            glm::rotate(glm::mat4(1),glm::radians(-90.0f),glm::vec3(1,0,0));
        BasicDraw wall; wall.mesh = &mesh; wall.baseColor = {0,0,0,1}; wall.emission = {.3f,0,0};
        // Facing the floor's middle, 2-8 units up at z = 6: above the screen's top edge (20 degrees below the horizon).
        wall.model = glm::translate(glm::mat4(1),glm::vec3(0,5,6)) *
            glm::rotate(glm::mat4(1),glm::radians(180.0f),glm::vec3(0,1,0)) * glm::scale(glm::mat4(1),glm::vec3(1,.5f,1));
        const std::array draws{floor,wall};
        DdgiSettings settings;
        settings.voxels.volumeSize = 24;
        settings.voxels.cascades = 2;
        settings.voxels.commandBudget = 64;
        settings.reflectionTrace = trace;
        settings.debugView = PLUTO_DDGI_VIEW_REFLECTIONS;
        const auto effect = EncodeDdgiPacket(settings, owner);
        for (unsigned frame = 0; frame < 64; ++frame)
            renderer.Render(projection * lighting.view,lighting,draws,std::span(&effect,1));
        return readPixels(renderer.GetColorTexture());
    };
    const auto at = [&](const auto &pixels, unsigned x, unsigned y, unsigned channel)
    { return int(std::to_integer<unsigned char>(pixels[(y*W+x)*4+channel])); };
    std::array<int,4> owners{};
    const auto probes = render(.1f, false, &owners[0]);
    const auto traced = render(.1f, true, &owners[1]);
    const auto texels = renderer.GetFrameStats().ddgiReflectionTraceTexels;
    const char *skipped = renderer.GetFrameStats().ddgiReflectionTraceSkipped;
    // Rows from the top: the floor's middle reflects the wall, its near edge the sky over it.
    const unsigned middle = H / 2, nearEdge = H - 4;
    std::cout << "DDGI reflection trace: " << texels << " texels; middle rgb " << at(traced,W/2,middle,0) << ","
              << at(traced,W/2,middle,1) << "," << at(traced,W/2,middle,2) << " (probes " << at(probes,W/2,middle,0) << ","
              << at(probes,W/2,middle,1) << "); near edge rgb " << at(traced,W/2,nearEdge,0) << ","
              << at(traced,W/2,nearEdge,1) << " (probes " << at(probes,W/2,nearEdge,0) << ","
              << at(probes,W/2,nearEdge,1) << ")\n";
    if (skipped)
        throw std::runtime_error(std::string("DDGI reflection trace skipped: ") + skipped);
    if (texels != ((W + 1) / 2) * ((H + 1) / 2))
        throw std::runtime_error("DDGI reflection trace did not cover the half-resolution view");
    if (at(traced,W/2,middle,0) < 2 * std::max(at(traced,W/2,middle,1), 4))
        throw std::runtime_error("Traced floor reflection did not show the off-screen red wall");
    if (at(traced,W/2,nearEdge,0) > at(traced,W/2,nearEdge,1) + 8)
        throw std::runtime_error("Traced reflection passing over the wall turned red");
    // The reflected wall's edges: the largest red step between neighbouring rows down the middle column. The probes'
    // lobe spreads it over many rows.
    const auto sharpestStep = [&](const auto &pixels)
    {
        int step = 0;
        for (unsigned y = 1; y < H; ++y)
            step = std::max(step, std::abs(at(pixels,W/2,y,0) - at(pixels,W/2,y-1,0)));
        return step;
    };
    std::cout << "Sharpest reflected edge step: traced " << sharpestStep(traced) << ", probes " << sharpestStep(probes) << "\n";
    if (sharpestStep(traced) < 2 * std::max(sharpestStep(probes), 4))
        throw std::runtime_error("Traced reflection is no sharper than the probes'");
    // DDGI's rays differ between two runs by up to 7 levels (CheckVctIncrementalPublication measures it), so the
    // rough floor is compared within that noise.
    const auto rough = render(.9f, false, &owners[2]);
    const auto roughTraced = render(.9f, true, &owners[3]);
    if (renderer.GetFrameStats().ddgiReflectionTraceTexels == 0)
        throw std::runtime_error("DDGI reflection trace did not run for the rough floor");
    int roughDifference = 0;
    for (std::size_t index = 0; index < rough.size(); ++index)
        roughDifference = std::max(roughDifference, std::abs(int(std::to_integer<unsigned char>(rough[index])) -
                                                             int(std::to_integer<unsigned char>(roughTraced[index]))));
    std::cout << "Rough floor with and without the trace: max difference " << roughDifference << "\n";
    if (roughDifference > 8)
        throw std::runtime_error("A floor rougher than the trace's limit changed with the trace on");
    renderer.Resize(width, height);
}
