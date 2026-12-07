#pragma once
// Distant shadows on surfaces (docs/DISTANT_SHADOWS.md, SurfaceSunOcclusion.slang): a forest canopy layer dims the sky
// light of what lies under it near the camera, inside its trees' own shadow reach, by the light's Canopy Sky Occlusion.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/SunOcclusion.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

template <class ReadPixels>
void CheckDistantCanopySky(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    constexpr int size = 33;
    renderer.Resize(size, size);
    // Ambient light only: the sun shines along the wall, so it lights nothing, but it is on and casts shadows, which
    // distant shadows continue.
    BasicLighting lighting;
    lighting.view = glm::mat4(1); // at the origin, looking down -Z
    lighting.cameraPosition = {0, 0, 0};
    lighting.ambientIntensity = 1.0f;
    lighting.directionalIntensity = 1.0f;
    lighting.directionalColor = {1, 1, 1};
    lighting.directionalDirection = {1, 0, 0};
    lighting.shadowsEnabled = true;
    lighting.shadowResolution = 64;
    lighting.shadowCascadeCount = 1;
    lighting.shadowCascadeSplits = glm::vec4(100.0f);
    lighting.shadowDistance = 1000.0f;
    glm::mat4 projection(0);
    projection[0][0] = projection[1][1] = 1;
    projection[2][2] = .1f / (2000.f - .1f);
    projection[2][3] = -1;
    projection[3][2] = 2000.f * .1f / (2000.f - .1f);

    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-1,-1,0}}, {{0,0,1}}, {{0,0}}},
        {{{1,-1,0}}, {{0,0,1}}, {{1,0}}},
        {{{1,1,0}}, {{0,0,1}}, {{1,1}}},
        {{{-1,1,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    // A grey wall 10 m away filling the view, facing the camera.
    BasicDraw wall;
    wall.mesh = &mesh;
    wall.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
    wall.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, -10)) * glm::scale(glm::mat4(1), glm::vec3(20, 20, 1));

    // A canopy 50 m up of extinction 0.02 per metre: optical depth 1 down to the wall's centre (y = 0).
    auto canopy = std::make_shared<CanopySunOcclusion>();
    canopy->grid = {{-500.0f, -500.0f}, 1000.0f, 4};
    canopy->texels.assign(16, glm::vec2(50.0f, 0.02f));
    canopy->revision = 1;
    SunOcclusionLayers layers;
    layers.canopy = canopy;
    // The trees' shadows reach 1 km, so the wall lies well inside it: only the near sky occlusion applies.
    layers.canopyShadowReach = 1000.0f;

    const auto sample = [&](bool withCanopy, float occlusion)
    {
        lighting.distantShadows.canopySkyOcclusion = occlusion;
        renderer.SetSunOcclusion(withCanopy ? layers : SunOcclusionLayers{});
        renderer.Render(projection * lighting.view, lighting, std::span(&wall, 1), {});
        const auto pixels = readPixels(renderer.GetColorTexture());
        return static_cast<int>(pixels[(16 * size + 16) * 4]) / 255.0f;
    };
    const auto expect = [](float actual, float expected, float tolerance, const std::string &message)
    {
        if (std::abs(actual - expected) > tolerance)
        {
            std::cerr << message << ": " << actual << " expected " << expected << '\n';
            throw std::runtime_error(message);
        }
    };
    const float open = sample(false, 1.0f);
    if (!(open > 0.1f && open < 0.95f))
    {
        std::cerr << "Open-sky wall: " << open << '\n';
        throw std::runtime_error("The ambient-lit wall must be neither black nor saturated");
    }
    // Sky occlusion is ambient occlusion, which surfaces brighten by their interreflection (AmbientOcclusion.slang
    // multiBounceOcclusion); the wall's albedo is 0.5.
    const auto multiBounce = [](float ao)
    {
        constexpr float albedo = 0.5f;
        const float a = 2.0404f * albedo - 0.3324f, b = -4.7951f * albedo + 0.6417f, c = 2.7552f * albedo + 0.6903f;
        return std::max(ao, ((ao * a + b) * ao + c) * ao);
    };
    const float covered = multiBounce(std::exp(-1.0f));
    expect(sample(true, 1.0f), open * covered, 0.03f, "A canopy must dim the sky under it near the camera");
    expect(sample(true, 0.5f), open * multiBounce(0.5f + 0.5f * std::exp(-1.0f)), 0.03f,
           "Canopy Sky Occlusion must scale the near dimming");
    expect(sample(true, 0.0f), open, 0.02f, "Canopy Sky Occlusion 0 must leave the near sky alone");
    renderer.SetSunOcclusion({});
    std::cout << "Distant canopy sky: open " << open << ", covered " << open * covered << '\n';
}
