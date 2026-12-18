#pragma once
// The ambient probe debug view (render/AmbientProbeDebug.h, the editor's probe spheres), through the forward path and
// the deferred probe resolve: spheres for a grid volume's probes and the adaptive volume's, each showing its own probe's
// stored light, rejected probes red, and hidden behind geometry in front of them.
#include "PlutoGE/render/AmbientProbeDebug.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

inline void CheckProbeDebugSpheres(PlutoGE::render::rhi::IRenderDevice &device, PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); };
    constexpr int Width = 640, Height = 360;
    // Each probe's light is green alone (band 0), so a sphere shows the same light whichever way its surface faces.
    const auto unitLight = [](float green) { return glm::vec3(0, green, 0) * 3.14159265f / .282095f; };

    // A 2 x 2 x 2 grid right of the view's centre, its probes at x 2 and 4, y -1 and 1, z -7 and -5.
    scene::BakedProbeVolume grid;
    grid.origin = {1, -2, -8};
    grid.size = glm::vec3(4);
    grid.resolution = {2, 2, 2};
    grid.irradiance.assign(8, glm::vec3(0));
    grid.positions.resize(8);
    grid.sphericalHarmonics.resize(8);
    grid.visibility.resize(8);
    // Light and validity go by position, so a sphere showing another probe's light is told apart.
    const auto gridGreen = [](glm::vec3 position) {
        return .2f + (position.x > 3 ? .1f : 0.0f) + (position.y > 0 ? .2f : 0.0f) + (position.z > -6 ? .4f : 0.0f);
    };
    for (int i = 0; i < 8; ++i)
    {
        grid.positions[i] = glm::vec4(2 + 2 * (i % 2), -1 + 2 * (i / 2 % 2), -7 + 2 * (i / 4), 1);
        grid.sphericalHarmonics[i].fill(glm::vec3(0));
        grid.sphericalHarmonics[i][0] = unitLight(gridGreen(glm::vec3(grid.positions[i])));
        grid.visibility[i].fill(10);
    }
    // An adaptive volume left of it, refined toward a small triangle; every seventh probe rejected.
    scene::AdaptiveProbeLayoutSettings settings;
    settings.origin = {-5, -2, -8};
    settings.size = glm::vec3(4);
    settings.spacing = .5f;
    settings.levels = 2;
    std::string message;
    auto adaptive = scene::PlanAdaptiveProbeVolume(settings, std::vector<glm::vec3>{{-2.5f, -.5f, -6}, {-2, -.5f, -6}, {-2.5f, 0, -6}}, &message);
    require(adaptive.has_value(), "Cannot plan the probe debug adaptive volume: " + message);
    const auto adaptiveGreen = [](glm::vec3 position) { return .3f + .08f * (position.x + 5) + .05f * (position.y + 2); };
    const auto adaptiveValid = [&](glm::vec3 position) {
        const glm::ivec3 lattice = glm::round((position - settings.origin) / settings.spacing);
        return (lattice.x + 2 * lattice.y + 3 * lattice.z) % 7 != 3;
    };
    adaptive->probeTexels.assign(adaptive->ProbeCount() * scene::kAdaptiveProbeTexels * 4, 0);
    for (std::size_t index = 0; index < adaptive->ProbeCount(); ++index)
    {
        scene::AdaptiveProbe probe;
        const glm::vec3 position = adaptive->LatticePosition(adaptive->probeLattice[index]);
        probe.valid = adaptiveValid(position);
        probe.distances.fill(100.0f);
        probe.sh[0] = unitLight(adaptiveGreen(position));
        adaptive->SetProbe(index, probe);
    }

    scene::Scene scene;
    scene.SetBakedProbeVolume(grid);
    auto entity = std::make_unique<scene::Entity>();
    entity->SetPosition(settings.origin + settings.size * .5f);
    auto *component = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
    component->SetSize(settings.size);
    component->SetBakedVolume(*adaptive);
    scene.AddEntity(std::move(entity));
    require(scene.GetActiveAdaptiveProbeVolume() == component, "The probe debug adaptive volume is not usable");

    // A wall at z = -2 over x -2.5 to -1, y -2 to 2, in front of part of the adaptive volume, lit by the flat ambient.
    std::unique_ptr<Mesh> quad(Mesh::Quad());
    Material wallMaterial({.castsShadow = false, .twoSided = true});
    wallMaterial.SetRoughness(1);
    RenderCommand wall;
    wall.mesh = quad.get();
    wall.material = &wallMaterial;
    wall.castsShadow = false;
    wall.model = wall.previousModel = glm::translate(glm::mat4(1), glm::vec3(-1.75f, 0, -2)) * glm::scale(glm::mat4(1), glm::vec3(1.5f, 4, 1));
    wall.worldBounds = wall.previousWorldBounds = MeshBounds{glm::vec3(-1.75f, 0, -2), 2.2f};

    // Reverse depth, as Camera::GetCameraDataForTransform builds it.
    const CameraData camera{glm::mat4(1), glm::perspective(glm::radians(60.0f), float(Width) / float(Height), 100.0f, .1f), .1f, 100.0f};
    AmbientProbeDebug debug;
    std::vector<RenderCommand> spheres;
    constexpr float Radius = .1f;
    debug.Append(scene, camera.view, {.diffuse = true, .rejected = true, .diffuseRadius = Radius, .maxDiffuseSpheres = 2048}, spheres);
    const auto count = [&](float mode) { return std::ranges::count_if(spheres, [&](const RenderCommand &c) { return c.probeDebug.x == mode; }); };
    require(count(1) == 8, "The debug view does not show every grid probe");
    require(count(4) + count(3) == static_cast<std::ptrdiff_t>(adaptive->ProbeCount()) && count(3) > 0,
            "The debug view does not show every adaptive probe");

    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize the probe debug renderer");
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0;
    lighting.ambientIntensity = .5f;
    const auto render = [&](const std::vector<RenderCommand> &commands) {
        for (int frame = 0; frame < 4; ++frame)
            require(renderer.Render(Width, Height, camera, lighting, commands, {}, {}, {}, {}, PostProcessDebugView::None, true,
                                    &scene, std::nullopt, {}, true), "Probe debug render failed");
        return device.ReadTextureRgbaFloat(renderer.GetColorTexture());
    };
    // Where a sphere's centre lands and how far its silhouette reaches, in pixels. Texture rows run top to bottom.
    struct Projected { glm::vec2 pixel; float radius; float distance; };
    const float focal = Height * .5f / std::tan(glm::radians(30.0f));
    std::vector<Projected> projected;
    for (const auto &sphere : spheres)
    {
        const glm::vec3 centre(sphere.model[3]);
        const glm::vec4 clip = camera.projection * glm::vec4(centre, 1);
        projected.push_back({{(clip.x / clip.w * .5f + .5f) * Width, (.5f - clip.y / clip.w * .5f) * Height},
                             focal * Radius / -centre.z, -centre.z});
    }

    for (const auto inputs : {BasicPostProcessInput::None, BasicPostProcessInput::Indirect | BasicPostProcessInput::Albedo})
    {
        const std::string path = inputs == BasicPostProcessInput::None ? " (forward)" : " (deferred)";
        lighting.requiredGeometryInputs = inputs;
        const auto plain = render({wall});
        std::vector<RenderCommand> commands{wall};
        commands.insert(commands.end(), spheres.begin(), spheres.end());
        const auto image = render(commands);
        const auto at = [&](const std::vector<float> &pixels, glm::vec2 pixel) {
            const auto offset = (static_cast<std::size_t>(pixel.y) * Width + static_cast<std::size_t>(pixel.x)) * 4;
            return glm::vec3(pixels[offset], pixels[offset + 1], pixels[offset + 2]);
        };
        // What a sphere shows over the light its probe holds is the same for every sphere (the view's exposure).
        std::vector<float> scales;
        int hidden = 0, red = 0;
        for (std::size_t s = 0; s < spheres.size(); ++s)
        {
            const auto &p = projected[s];
            if (p.pixel.x < 2 || p.pixel.y < 2 || p.pixel.x > Width - 3 || p.pixel.y > Height - 3) continue;
            // Another sphere in front covers this one's centre.
            if (std::ranges::any_of(projected, [&](const Projected &q) {
                    return q.distance < p.distance - 1e-3f && glm::distance(q.pixel, p.pixel) < q.radius + 2.0f;
                }))
                continue;
            const glm::vec3 centre(spheres[s].model[3]);
            const glm::vec3 shown = at(image, p.pixel);
            // Where the view ray through the centre crosses the wall's plane.
            const glm::vec2 onWall = glm::vec2(centre) * (2.0f / -centre.z);
            const bool behindWall = onWall.x > -2.4f && onWall.x < -1.1f && std::abs(onWall.y) < 1.9f;
            if (!behindWall && onWall.x < -.9f && onWall.x > -2.6f && std::abs(onWall.y) < 2.1f) continue; // at its edge
            if (behindWall)
            {
                const glm::vec3 wallOnly = at(plain, p.pixel);
                require(glm::length(wallOnly) > .01f, "The wall is unlit" + path);
                if (glm::length(shown - wallOnly) > .03f * glm::length(wallOnly) + .002f)
                    throw std::runtime_error("A probe sphere behind the wall shows through it" + path);
                ++hidden;
                continue;
            }
            const int mode = static_cast<int>(spheres[s].probeDebug.x);
            const auto probe = static_cast<std::size_t>(spheres[s].probeDebug.y);
            const bool inAdaptive = centre.x < 0.0f; // the grid is at x >= 2; adaptive top cells may reach past its box
            require((mode == 3) == (inAdaptive && !adaptiveValid(centre)), "A probe sphere is red when its probe is valid, or not when rejected");
            if (mode == 3)
            {
                require(shown.r > 4 * shown.g && shown.r > .1f, "A rejected probe's sphere is not red" + path);
                ++red;
                continue;
            }
            require(mode == (inAdaptive ? 4 : 1), "A probe sphere shows the wrong kind of probe" + path);
            const float expected = inAdaptive ? adaptiveGreen(centre) : gridGreen(centre);
            if (shown.r > .02f * shown.g + .002f)
                throw std::runtime_error("A probe sphere shows light its probe does not hold" + path + ": mode " + std::to_string(mode) +
                                         " probe " + std::to_string(probe) + " at " + std::to_string(p.pixel.x) + "," +
                                         std::to_string(p.pixel.y) + " shows " + std::to_string(shown.r) + "," +
                                         std::to_string(shown.g) + "," + std::to_string(shown.b) + " for " + std::to_string(expected));
            scales.push_back(shown.g / expected);
        }
        require(hidden >= 4 && red >= 2 && scales.size() >= 20,
                "Too few probe spheres are checked" + path + ": " + std::to_string(hidden) + " hidden, " + std::to_string(red) +
                    " rejected, " + std::to_string(scales.size()) + " lit");
        std::ranges::sort(scales);
        const float median = scales[scales.size() / 2];
        require(median > .05f, "Probe spheres are unlit" + path);
        if (scales.front() < median * .98f || scales.back() > median * 1.02f)
            throw std::runtime_error("Probe spheres show other probes' light: " + std::to_string(scales.front() / median) +
                                     " to " + std::to_string(scales.back() / median) + " of the median" + path);
    }
    renderer.Shutdown();
}
