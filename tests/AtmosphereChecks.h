#pragma once
// The Physically Based atmosphere (AtmosphereConfig.h, PhysicalSkySettings::atmosphereModel): a blue day sky, a red
// sunset horizon, a sky that darkens as the camera climbs, aerial perspective over distant surfaces, and surface
// lighting that follows the look-up tables through the sky lighting atlas.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/PhysicalSkyModel.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

// `timing` returns the device's latest timing stats (rhi::RenderDeviceTimingStats), for the cost report.
template<class ReadPixels, class Timing>
void CheckAtmosphere(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels, Timing timing)
{
    using namespace PlutoGE::render;
    constexpr int size = 128;
    renderer.Resize(size, size);

    const auto elevated = [](float elevation, float azimuth)
    {
        const float e = glm::radians(elevation), a = glm::radians(azimuth);
        return glm::vec3(std::cos(e) * std::sin(a), std::sin(e), -std::cos(e) * std::cos(a));
    };

    // A dark wall 1 km ahead filling the lower half of the view, for aerial perspective, and a white panel facing
    // the camera close by, for surface lighting. Either can be left out.
    std::vector<BasicVertex> vertices(4);
    vertices[0].position = {-1, -1, 0}; vertices[1].position = {1, -1, 0};
    vertices[2].position = {1, 1, 0}; vertices[3].position = {-1, 1, 0};
    for (auto &vertex : vertices) vertex.normal = {0, 0, 1};
    const std::vector<std::uint32_t> indices{0, 1, 2, 0, 2, 3};
    auto mesh = renderer.CreateMesh({vertices, indices});

    struct View
    {
        AtmosphereModel model = AtmosphereModel::PhysicallyBased;
        glm::vec3 sun{0.0f, 1.0f, 0.0f};
        glm::vec3 forward{0.0f, 0.0f, -1.0f};
        float height = 2.0f;
        float aerialScale = 0.0f;
        bool wall = false, panel = false;
        int frames = 0; // > 0: also report the GPU cost over this many frames
    };
    const auto render = [&](const View &view)
    {
        PhysicalSkySettings sky;
        sky.atmosphereModel = view.model;
        sky.aerialPerspectiveScale = view.aerialScale;
        sky.starIntensity = 0.0f;
        sky.starTwinkle = 0.0f;
        sky.milkyWayIntensity = 0.0f;
        sky.exposure = 0.6f;
        const auto celestial = ResolveCelestialState(sky, view.sun);
        BasicPostProcessEffect effect{BasicPostProcessEffectType::PhysicalSky};
        effect.exposure = sky.exposure;
        effect.parameters = PackPhysicalSkyParameters(sky, celestial);
        effect.worldToLocal = glm::mat4(celestial.worldToCelestial);
        if (view.model == AtmosphereModel::PhysicallyBased)
            effect.atmosphere = {1.0f, view.aerialScale * 0.001f, 0.0f, 0.0f};
        BasicLighting lighting;
        lighting.directionalIntensity = 0.0f;
        lighting.shadowsEnabled = false;
        lighting.ambientIntensity = 0.0f;
        lighting.physicalSkyEnabled = true;
        lighting.physicalSkyExposure = effect.exposure;
        lighting.physicalSkyParameters = effect.parameters;
        lighting.physicalSkyAtmosphere = effect.atmosphere;
        const glm::vec3 camera(0.0f, view.height, 0.0f);
        lighting.cameraPosition = camera;
        lighting.view = glm::lookAtRH(camera, camera + view.forward, glm::vec3(0.0f, 1.0f, 0.0f));
        const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 50000.0f, 0.1f);
        std::vector<BasicDraw> draws;
        if (view.wall)
        {
            BasicDraw wall;
            wall.mesh = &mesh;
            wall.castsShadow = false;
            wall.baseColor = {0.02f, 0.02f, 0.02f, 1.0f};
            wall.roughness = 1.0f;
            wall.model = glm::translate(glm::mat4(1.0f), camera + glm::vec3(0.0f, -600.0f, -1000.0f)) *
                         glm::scale(glm::mat4(1.0f), glm::vec3(3000.0f, 600.0f, 1.0f));
            draws.push_back(wall);
        }
        if (view.panel)
        {
            BasicDraw panel;
            panel.mesh = &mesh;
            panel.castsShadow = false;
            panel.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
            panel.roughness = 1.0f;
            panel.model = glm::translate(glm::mat4(1.0f), camera + glm::vec3(0.0f, 0.0f, -3.0f));
            draws.push_back(panel);
        }
        if (view.frames > 0)
        {
            // Cost report at 1280 x 720: the scopes' mean over the frames after warm-up.
            renderer.Resize(1280, 720);
            double luts = 0.0, sky = 0.0;
            int samples = 0;
            for (int frame = 0; frame < view.frames + 20; ++frame)
            {
                renderer.Render(projection * lighting.view, lighting, draws, std::span(&effect, 1));
                const auto stats = timing();
                if (frame < 20 || !stats.hasGpuResult) continue;
                for (const auto &scope : stats.gpuScopes)
                {
                    if (scope.name == "RHI Atmosphere LUTs") luts += scope.milliseconds;
                    if (scope.name == "RHI Physical Sky") sky += scope.milliseconds;
                }
                ++samples;
            }
            std::cout << (view.model == AtmosphereModel::Analytic ? "Analytic" : "Physically Based")
                      << " sky GPU at 1280x720: tables " << (samples ? luts / samples : 0.0) << " ms, sky pass "
                      << (samples ? sky / samples : 0.0) << " ms (" << samples << " frames)\n";
            renderer.Resize(size, size);
        }
        renderer.Render(projection * lighting.view, lighting, draws, std::span(&effect, 1));
        auto pixels = readPixels(renderer.GetColorTexture());
        if (pixels.size() != std::size_t(size * size * 4))
            throw std::runtime_error("Atmosphere readback failed");
        if (const char *dump = std::getenv("PLUTO_ATMOSPHERE_DUMP"))
        {
            static int frame = 0;
            std::ofstream file(std::string(dump) + "/atmosphere" + std::to_string(frame++) + ".ppm", std::ios::binary);
            file << "P6 " << size << ' ' << size << " 255\n";
            for (std::size_t index = 0; index < pixels.size(); index += 4)
                for (int channel = 0; channel < 3; ++channel)
                    file.put(static_cast<char>(static_cast<unsigned char>(pixels[index + channel])));
        }
        return pixels;
    };
    struct Color
    {
        double r = 0, g = 0, b = 0;
        double Sum() const { return r + g + b; }
    };
    // Mean colour of a box of rows and columns (row 0 is the top of the view).
    const auto region = [&](const auto &pixels, int x0, int y0, int x1, int y1)
    {
        Color color;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
            {
                // Readback rows run bottom-up.
                const auto index = (std::size_t(size - 1 - y) * size + x) * 4;
                color.r += double(static_cast<unsigned char>(pixels[index])); color.g += double(static_cast<unsigned char>(pixels[index + 1])); color.b += double(static_cast<unsigned char>(pixels[index + 2]));
            }
        const double count = double((x1 - x0) * (y1 - y0));
        color.r /= count; color.g /= count; color.b /= count;
        return color;
    };
    const auto print = [](const char *label, const Color &color)
    { std::cout << label << ' ' << color.r << ' ' << color.g << ' ' << color.b << '\n'; };

    // Daytime: a blue zenith, and a paler horizon brighter than it.
    const glm::vec3 daySun = elevated(40.0f, 90.0f);
    const auto upward = render({.sun = daySun, .forward = elevated(60.0f, 0.0f)});
    const auto zenith = region(upward, 48, 0, 80, 16);
    const auto level = render({.sun = daySun, .forward = elevated(10.0f, 0.0f)});
    const auto lower = region(level, 48, 70, 80, 80);
    print("day zenith", zenith);
    print("day horizon", lower);
    if (!(zenith.b > zenith.r * 1.3) || zenith.Sum() < 20.0)
        throw std::runtime_error("The Physically Based day sky is not blue");
    if (!(lower.Sum() > zenith.Sum()) || !(lower.r / lower.b > zenith.r / zenith.b))
        throw std::runtime_error("The Physically Based sky does not brighten and pale toward the horizon");
    const auto analytic = render({.model = AtmosphereModel::Analytic, .sun = daySun, .forward = elevated(60.0f, 0.0f)});
    const auto analyticZenith = region(analytic, 48, 0, 80, 16);
    print("analytic zenith", analyticZenith);
    // PLUTO_ATMOSPHERE_LUMINANCE_SCALE keeps the two models' zeniths alike, so switching keeps exposure.
    if (!(zenith.Sum() > analyticZenith.Sum() * 0.7 && zenith.Sum() < analyticZenith.Sum() * 1.4))
        throw std::runtime_error("The atmosphere models' zenith brightness differs");

    // Sunset, looking at the sun on the horizon: the light through the long air path is red.
    const auto sunset = render({.sun = elevated(1.0f, 0.0f), .forward = elevated(5.0f, 0.0f)});
    const auto horizon = region(sunset, 24, 64, 104, 80);
    print("sunset horizon", horizon);
    if (!(horizon.r > horizon.b * 1.5))
        throw std::runtime_error("The Physically Based sunset horizon is not red");

    // Climbing to 25 km leaves most of the air below: the zenith darkens.
    const auto high = render({.sun = daySun, .forward = elevated(60.0f, 0.0f), .height = 25000.0f});
    const auto highZenith = region(high, 48, 0, 80, 16);
    print("high zenith", highZenith);
    if (!(highZenith.Sum() < zenith.Sum() * 0.5))
        throw std::runtime_error("The Physically Based sky does not darken with altitude");

    // Aerial perspective: a dark wall 1 km away, scaled to 10 km, takes on the haze of the air before it.
    const auto clear = render({.sun = daySun, .wall = true});
    const auto hazy = render({.sun = daySun, .aerialScale = 10.0f, .wall = true});
    const auto clearWall = region(clear, 40, 100, 88, 124);
    const auto hazyWall = region(hazy, 40, 100, 88, 124);
    print("wall clear", clearWall);
    print("wall hazy", hazyWall);
    if (!(hazyWall.Sum() > clearWall.Sum() + 15.0) || !(hazyWall.b > hazyWall.r))
        throw std::runtime_error("Aerial perspective did not haze a distant surface blue");
    const auto scaled = render({.sun = daySun, .aerialScale = 1.0f, .wall = true});
    const auto scaledWall = region(scaled, 40, 100, 88, 124);
    print("wall near", scaledWall);
    if (!(scaledWall.Sum() > clearWall.Sum() && scaledWall.Sum() < hazyWall.Sum()))
        throw std::runtime_error("Aerial perspective does not grow with distance");

    // Surface lighting reads the tables through the sky lighting atlas: a panel lit only by the sky dims at altitude.
    const auto groundPanel = region(render({.sun = daySun, .panel = true}), 56, 56, 72, 72);
    const auto highPanel = region(render({.sun = daySun, .height = 25000.0f, .panel = true}), 56, 56, 72, 72);
    print("panel ground", groundPanel);
    print("panel high", highPanel);
    if (!(groundPanel.Sum() > 10.0) || !(highPanel.Sum() < groundPanel.Sum() * 0.8))
        throw std::runtime_error("Surface sky lighting does not follow the Physically Based atmosphere");
    (void)render({.model = AtmosphereModel::Analytic, .sun = daySun, .wall = true, .frames = 60});
    (void)render({.sun = daySun, .aerialScale = 1.0f, .wall = true, .frames = 60});
    std::cout << "Atmosphere checks passed\n";
}
