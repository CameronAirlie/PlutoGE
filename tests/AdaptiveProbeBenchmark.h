#pragma once
// GPU cost of ambient probe volumes in an interior (BenchmarkCorridor.h): no volume, one Ambient Light Volume grid at
// 0.5 m over the corridor, and an Adaptive Probe Volume (0.5 m near the walls, 3 levels) over the same box, through the
// forward path and the deferred probe resolve. Probe data is synthetic: every probe valid and unoccluded, so each
// receiver runs the whole eight-probe loop. Run with editors closed (docs/ADAPTIVE_PROBE_VOLUMES.md).
#include "BenchmarkCorridor.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

inline void BenchmarkAdaptiveProbes(PlutoGE::render::rhi::IRenderDevice &device,
                                    PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); };
    constexpr std::uint32_t width = 1920, height = 1080;
    BenchmarkCorridor corridor;
    const float length = BenchmarkCorridor::rooms * BenchmarkCorridor::roomSize;
    const glm::vec3 boxOrigin(-BenchmarkCorridor::roomSize / 2 - .5f, -.5f, -length - .5f);
    const glm::vec3 boxSize(BenchmarkCorridor::roomSize + 1, BenchmarkCorridor::roomHeight + 1, length + 1);
    // Varied light, so neighbouring probes differ.
    const auto light = [](glm::vec3 position) {
        return glm::vec3(.6f + .3f * std::sin(position.z * .7f), .5f + .2f * std::cos(position.x), .4f + .1f * position.y);
    };

    // The grid: 0.5 m everywhere.
    scene::BakedProbeVolume grid;
    grid.origin = boxOrigin;
    grid.size = boxSize;
    grid.resolution = glm::max(glm::ivec3(glm::round(boxSize / .5f)), glm::ivec3(1));
    const std::size_t gridProbes = static_cast<std::size_t>(grid.resolution.x) * grid.resolution.y * grid.resolution.z;
    grid.irradiance.assign(gridProbes, glm::vec3(0));
    grid.positions.resize(gridProbes);
    grid.sphericalHarmonics.resize(gridProbes);
    grid.visibility.resize(gridProbes);
    for (std::size_t i = 0; i < gridProbes; ++i)
    {
        const glm::ivec3 cell(static_cast<int>(i % grid.resolution.x), static_cast<int>(i / grid.resolution.x % grid.resolution.y),
                              static_cast<int>(i / (grid.resolution.x * grid.resolution.y)));
        const glm::vec3 position = grid.GridToWorld((glm::vec3(cell) + .5f) / glm::vec3(grid.resolution));
        grid.positions[i] = glm::vec4(position, 1);
        grid.sphericalHarmonics[i].fill(glm::vec3(0));
        grid.sphericalHarmonics[i][0] = light(position) / .282095f;
        grid.sphericalHarmonics[i][2] = light(position) * .3f;
        grid.visibility[i].fill(20);
    }

    // The adaptive volume, planned around the corridor's boxes as a bake would.
    std::vector<glm::vec3> corners;
    for (const auto &[low, high] : corridor.boxes)
    {
        const auto corner = [&](int i) { return glm::vec3(i & 1 ? high.x : low.x, i & 2 ? high.y : low.y, i & 4 ? high.z : low.z); };
        for (const auto &[a, b, c] : {std::array{0, 1, 3}, std::array{0, 3, 2}, std::array{4, 5, 7}, std::array{4, 7, 6},
                                      std::array{0, 1, 5}, std::array{0, 5, 4}, std::array{2, 3, 7}, std::array{2, 7, 6},
                                      std::array{0, 2, 6}, std::array{0, 6, 4}, std::array{1, 3, 7}, std::array{1, 7, 5}})
            corners.insert(corners.end(), {corner(a), corner(b), corner(c)});
    }
    scene::AdaptiveProbeLayoutSettings settings;
    settings.origin = boxOrigin;
    settings.size = boxSize;
    settings.spacing = .5f;
    settings.levels = 3;
    std::string message;
    auto adaptive = scene::PlanAdaptiveProbeVolume(settings, corners, &message);
    require(adaptive.has_value(), "Cannot plan the benchmark's adaptive volume: " + message);
    for (std::size_t index = 0; index < adaptive->ProbeCount(); ++index)
    {
        scene::AdaptiveProbe probe;
        probe.valid = true;
        probe.distances.fill(20.0f);
        const glm::vec3 position = adaptive->ProbePosition(index);
        probe.sh[0] = light(position) / .282095f;
        probe.sh[2] = light(position) * .3f;
        adaptive->SetProbe(index, probe);
    }
    std::cout << "Grid: " << gridProbes << " probes (" << grid.resolution.x << " x " << grid.resolution.y << " x "
              << grid.resolution.z << "). Adaptive: " << adaptive->ProbeCount() << " probes in " << adaptive->bricks.size()
              << " bricks, " << double(adaptive->MemoryBytes()) / (1024.0 * 1024.0) << " MB.\n";

    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize the probe benchmark renderer");
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.ambientIntensity = .3f;
    lighting.directionalIntensity = 0;
    CameraData camera{glm::lookAt(glm::vec3(0, 1.6f, -1), glm::vec3(0, 1.4f, -20), glm::vec3(0, 1, 0)),
                      glm::perspective(glm::radians(70.0f), float(width) / float(height), 200.0f, .1f), .1f, 200.0f};

    enum class Setup { None, Grid, Adaptive };
    for (int repeat = 0; repeat < 2; ++repeat)
        for (const auto inputs : {BasicPostProcessInput::None, BasicPostProcessInput::Indirect | BasicPostProcessInput::Albedo})
            for (const auto setup : {Setup::None, Setup::Grid, Setup::Adaptive})
            {
                lighting.requiredGeometryInputs = inputs;
                scene::Scene scene;
                if (setup == Setup::Grid)
                    scene.SetBakedProbeVolume(grid);
                if (setup == Setup::Adaptive)
                {
                    auto entity = std::make_unique<scene::Entity>();
                    entity->SetPosition(boxOrigin + boxSize * .5f);
                    auto *component = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
                    component->SetSize(boxSize);
                    component->SetBakedVolume(*adaptive);
                    scene.AddEntity(std::move(entity));
                    require(scene.GetActiveAdaptiveProbeVolume() != nullptr, "The benchmark's adaptive volume is unusable");
                }
                std::map<std::string, double> scopes;
                int samples = 0;
                for (int frame = 0; frame < 64 + 160; ++frame)
                {
                    require(renderer.Render(width, height, camera, lighting, corridor.commands, {}, {}, {}, {},
                        PostProcessDebugView::None, true, &scene, std::nullopt, {}, true), "Probe benchmark render failed");
                    const auto timing = device.GetTimingStats("Scene");
                    if (frame < 64 || !timing.hasGpuResult) continue;
                    for (const auto &scope : timing.gpuScopes) scopes[scope.name] += scope.milliseconds;
                    ++samples;
                }
                require(samples > 0, "Probe benchmark has no GPU timings");
                std::cout << "Ambient probes, "
                          << (setup == Setup::None ? "none" : setup == Setup::Grid ? "grid" : "adaptive")
                          << (inputs == BasicPostProcessInput::None ? ", forward" : ", deferred resolve") << " (" << width
                          << " x " << height << ", " << samples << " frames):";
                double total = 0.0;
                for (const auto &[name, sum] : scopes)
                {
                    total += sum / samples;
                    if (sum / samples >= .05) std::cout << "\n  " << name << ": " << sum / samples << " ms";
                }
                std::cout << "\n  all scopes: " << total << " ms\n";
            }
}
