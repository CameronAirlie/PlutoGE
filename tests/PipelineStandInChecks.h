#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <glm/gtc/matrix_transform.hpp>

// Switching a light off changes every draw's surface variant at once (SurfaceFeatures.h). With stand-ins
// (PipelineStandIns.h) the frame draws with the light-on variants while the new ones compile, instead of waiting: that
// frame must be the image the exact variants draw.
template<class ReadPixels>
void CheckPipelineStandIns(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto width = renderer.GetWidth(), height = renderer.GetHeight();
    renderer.Resize(128, 96);
    constexpr std::array<BasicVertex, 8> vertices = {{
        {{{-.5f,-.5f,-.5f}},{{0,0,-1}},{{0,0}}}, {{{.5f,-.5f,-.5f}},{{0,0,-1}},{{1,0}}},
        {{{.5f,.5f,-.5f}},{{0,0,-1}},{{1,1}}}, {{{-.5f,.5f,-.5f}},{{0,0,-1}},{{0,1}}},
        {{{-.5f,-.5f,.5f}},{{0,0,1}},{{0,0}}}, {{{.5f,-.5f,.5f}},{{0,0,1}},{{1,0}}},
        {{{.5f,.5f,.5f}},{{0,0,1}},{{1,1}}}, {{{-.5f,.5f,.5f}},{{0,0,1}},{{0,1}}}}};
    constexpr std::array<std::uint32_t, 36> indices{
        0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4, 3,6,2, 3,7,6, 0,4,7, 0,7,3, 1,2,6, 1,6,5};
    auto cube = renderer.CreateMesh({vertices, indices});
    std::vector<BasicDraw> draws;
    for (int i = 0; i < 4; ++i)
    {
        BasicDraw draw;
        draw.mesh = &cube;
        draw.model = glm::translate(glm::mat4(1), glm::vec3(float(i) * 1.3f - 2.0f, -.5f, -2.5f));
        draw.baseColor = {.3f + .15f * float(i), .45f, .35f, 1};
        draw.roughness = .4f;
        if (i == 1) { draw.clearCoat = 1.0f; draw.clearCoatRoughness = .1f; }
        draws.push_back(draw);
    }
    BasicLighting lit;
    lit.directionalDirection = glm::normalize(glm::vec3(-.4f, -1, -.3f));
    lit.directionalIntensity = 3.0f;
    lit.shadowsEnabled = false;
    lit.cameraPosition = {0, 2, 4};
    lit.view = glm::lookAtRH(lit.cameraPosition, glm::vec3(0, -.5f, -2.5f), glm::vec3(0, 1, 0));
    BasicPointLight point;
    point.position = {0, .8f, -1.5f};
    point.color = {1, .6f, .3f};
    point.intensity = 6;
    point.range = 6;
    lit.pointLights.push_back(point);
    auto dark = lit;
    dark.pointLights.clear();
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 128.0f / 96.0f, 100.0f, 0.1f);

    // Deferred local lights compile their light-on variants with an optimisation the light-off frame does not choose,
    // so they could not stand in; this check is about the forward variants.
    renderer.SetDeferredLocalLights({.enabled = false});
    renderer.SetPipelineStandIns(true);
    // The light-on variants, compiled (a first frame with nothing to stand in waits for them).
    for (int frame = 0; frame < 3; ++frame)
        renderer.Render(projection * lit.view, lit, draws);
    require(renderer.PipelineStandInsInUse() == 0, "Settled frames still drew with stand-ins");
    // The light switched off: new variants, drawn with stand-ins while they compile.
    renderer.Render(projection * dark.view, dark, draws);
    const auto standInsUsed = renderer.PipelineStandInsInUse();
    const auto withStandIns = readPixels(renderer.GetColorTexture());
    renderer.SetPipelineStandIns(false);
    renderer.Render(projection * dark.view, dark, draws);
    const auto exact = readPixels(renderer.GetColorTexture());
    require(withStandIns == exact, "A frame drawn with stand-in pipelines differs from its exact variants");
    // The variants compiled in the background usually take longer than one frame's recording; a driver that compiled
    // them before their first bind leaves nothing to stand in, which this check cannot force.
    require(standInsUsed > 0, "Switching the light off drew no draw with a stand-in (variants compiled within the frame?)");
    renderer.SetDeferredLocalLights({});
    renderer.Resize(width, height);
    std::cout << "Pipeline stand-ins: " << standInsUsed << " variant(s) drawn with a stand-in, image unchanged" << std::endl;
}
