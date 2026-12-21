// The GPU lightmap integrator (render::GpuLightmapBaker, docs/BAKED_LIGHTING.md "GPU baking") against the CPU
// reference: both integrate the same texels with the same sequences, so their atlases must agree to within the noise
// of paths that part ways after a bounce. Probe volumes (a grid and an adaptive volume) likewise: the GPU runs the CPU's
// BakeProbe probe by probe. Also: a GPU bake cancelled mid-way lets go of the device's work.
// Skipped where the device has no ray queries.
#include "PlutoGE/render/GpuLightmapBaker.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace PlutoGE;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // A 10 m floor under a red 2 m box held 2 m above it, a warm emissive slab beside the box, a sun and a physical
    // sky; with `localLight`, a Baked point light too.
    struct TestScene
    {
        scene::Scene scene;
        std::unique_ptr<render::Mesh> cube{render::Mesh::Cube()};
        render::Material grey, red, glow;

        TestScene(render::LightBakeMode sunMode, bool localLight)
        {
            for (auto *material : {&grey, &red, &glow})
                material->SetCastsShadow(true);
            red.SetColor({0.8f, 0.1f, 0.1f, 1.0f});
            glow.SetColor({0.1f, 0.1f, 0.1f, 1.0f});
            glow.SetEmission({4.0f, 2.0f, 0.5f});
            Add("Floor", {0.0f, 0.0f, 0.0f}, {10.0f, 0.2f, 10.0f}, grey);
            Add("Box", {0.0f, 2.1f, 0.0f}, {2.0f, 2.0f, 2.0f}, red);
            Add("Glow", {3.0f, 0.6f, 0.0f}, {0.4f, 1.0f, 2.0f}, glow);
            auto sunEntity = std::make_unique<scene::Entity>();
            auto *sun = sunEntity->CreateComponent<scene::LightComponent>();
            sun->GetLight().type = scene::LightType::Directional;
            sun->GetLight().intensity = 3.0f;
            sun->GetLight().castsShadows = true;
            sun->SetBakeMode(sunMode);
            sunEntity->SetRotation({-60.0f, 30.0f, 0.0f});
            scene.AddEntity(std::move(sunEntity));
            if (localLight)
            {
                auto lamp = std::make_unique<scene::Entity>();
                lamp->SetPosition({-3.0f, 1.5f, 2.0f});
                auto *light = lamp->CreateComponent<scene::LightComponent>();
                light->GetLight().type = scene::LightType::Point;
                light->GetLight().intensity = 20.0f;
                light->GetLight().castsShadows = true;
                light->SetBakeMode(render::LightBakeMode::Baked);
                scene.AddEntity(std::move(lamp));
            }
            auto sky = std::make_unique<scene::Entity>();
            sky->CreateComponent<scene::PhysicalSkyComponent>();
            scene.AddEntity(std::move(sky));
        }

        void Add(const char *name, glm::vec3 position, glm::vec3 scale, render::Material &material)
        {
            auto entity = std::make_unique<scene::Entity>();
            entity->SetName(name);
            entity->SetPosition(position);
            entity->SetScale(scale);
            entity->AddComponent(new scene::MeshComponent({cube.get(), &material}))->SetStatic(true);
            scene.AddEntity(std::move(entity));
        }
    };

    scene::SceneBakeSettings LightmapOnly(std::shared_ptr<render::GpuLightmapBaker> gpu)
    {
        auto settings = scene::SceneBakeSettings::Final();
        settings.bakeProbeVolume = false;
        settings.bakeLightmaps = true;
        settings.gpuBaker = std::move(gpu);
        return settings;
    }

    // Bakes the scene's lightmaps and returns the atlas, and what the baker logged.
    render::LightmapAtlas Bake(scene::Scene &scene, const scene::SceneBakeSettings &settings, std::string &log)
    {
        std::ostringstream captured;
        auto *previous = std::cout.rdbuf(captured.rdbuf());
        scene::SceneBakeResult result;
        try
        {
            result = scene::SceneBaker().Bake(scene, settings);
        }
        catch (...)
        {
            std::cout.rdbuf(previous);
            throw;
        }
        std::cout.rdbuf(previous);
        log = captured.str();
        Require(result.succeeded, "Bake failed: " + result.message + "\n" + log);
        const auto *baked = scene.GetBakedLighting();
        Require(baked && baked->HasBake() && baked->GetBake().atlas, "The bake left no atlas");
        return *baked->GetBake().atlas;
    }

    // Each channel of a layer: the mean |value| of the reference, the mean |difference|, and the share of values off
    // by more than 10% of max(|value|, the mean).
    void CompareLayer(const render::LightmapAtlas &cpu, const render::LightmapAtlas &gpu, render::LightmapEncoding encoding,
                      const char *label, float meanTolerance, float outlierShare)
    {
        const auto *reference = cpu.Find(encoding);
        const auto *candidate = gpu.Find(encoding);
        Require(reference && candidate, std::string(label) + ": the layer is missing from one bake");
        Require(reference->texels.size() == candidate->texels.size(), std::string(label) + ": the layers differ in size");
        for (int channel = 0; channel < 4; ++channel)
        {
            double sum = 0.0, difference = 0.0;
            std::size_t count = 0;
            for (std::size_t index = std::size_t(channel); index < reference->texels.size(); index += 4)
            {
                const float value = glm::unpackHalf1x16(reference->texels[index]);
                sum += std::abs(value);
                difference += std::abs(value - glm::unpackHalf1x16(candidate->texels[index]));
                ++count;
            }
            const double mean = sum / double(std::max<std::size_t>(count, 1));
            std::size_t outliers = 0;
            for (std::size_t index = std::size_t(channel); index < reference->texels.size(); index += 4)
            {
                const float value = glm::unpackHalf1x16(reference->texels[index]);
                const float delta = std::abs(value - glm::unpackHalf1x16(candidate->texels[index]));
                outliers += delta > 0.1 * std::max<double>(std::abs(value), mean);
            }
            const double meanError = difference / double(std::max<std::size_t>(count, 1)) / std::max(mean, 1.0e-6);
            const double share = double(outliers) / double(std::max<std::size_t>(count, 1));
            std::cout << "  " << label << " channel " << channel << ": mean " << mean << ", mean |d| " << meanError * 100.0
                      << "%, off >10%: " << share * 100.0 << "%\n";
            if (mean < 1.0e-5)
                continue; // an empty channel (no directions where there is no light)
            Require(meanError < meanTolerance, std::string(label) + " channel " + std::to_string(channel) +
                                                   ": the GPU differs from the CPU by " + std::to_string(meanError * 100.0) + "% on average");
            Require(share < outlierShare, std::string(label) + " channel " + std::to_string(channel) + ": " +
                                              std::to_string(share * 100.0) + "% of texels are more than 10% off");
        }
    }

    void CheckParity(const std::shared_ptr<render::GpuLightmapBaker> &gpu, render::LightBakeMode sunMode, bool localLight,
                     const char *label)
    {
        TestScene cpuScene(sunMode, localLight), gpuScene(sunMode, localLight);
        std::string cpuLog, gpuLog;
        const auto start = std::chrono::steady_clock::now();
        const auto cpu = Bake(cpuScene.scene, LightmapOnly(nullptr), cpuLog);
        const auto middle = std::chrono::steady_clock::now();
        const auto onGpu = Bake(gpuScene.scene, LightmapOnly(gpu), gpuLog);
        const auto end = std::chrono::steady_clock::now();
        Require(gpuLog.find("Integrating lightmaps on the GPU") != std::string::npos, std::string(label) + ": the GPU was not used\n" + gpuLog);
        Require(gpuLog.find("on the CPU instead") == std::string::npos, std::string(label) + ": the GPU failed\n" + gpuLog);
        Require(cpu.width == onGpu.width && cpu.height == onGpu.height && cpu.pages == onGpu.pages &&
                    cpu.layers.size() == onGpu.layers.size(),
                std::string(label) + ": the atlases differ in layout");
        std::cout << label << ": CPU " << std::chrono::duration<double>(middle - start).count() << " s, GPU "
                  << std::chrono::duration<double>(end - middle).count() << " s\n";
        CompareLayer(cpu, onGpu, render::LightmapEncoding::IrradianceShadowMask, "irradiance", 0.02f, 0.01f);
        CompareLayer(cpu, onGpu, render::LightmapEncoding::SkyVisibility, "sky visibility", 0.02f, 0.01f);
        if (cpu.Find(render::LightmapEncoding::Directionality))
            CompareLayer(cpu, onGpu, render::LightmapEncoding::Directionality, "directionality", 0.03f, 0.02f);
        std::cout << "PASS " << label << '\n';
    }

    // Probe values compared as the lightmap layers are: the mean |difference| relative to the mean |value|, and the share
    // of values more than 10% off (of max(|value|, the mean)).
    struct ValueComparison
    {
        std::vector<double> reference, candidate;
        void Add(double cpu, double gpu)
        {
            reference.push_back(cpu);
            candidate.push_back(gpu);
        }
        void Check(const std::string &label, double meanTolerance, double outlierShare) const
        {
            double sum = 0.0, difference = 0.0;
            for (std::size_t index = 0; index < reference.size(); ++index)
            {
                sum += std::abs(reference[index]);
                difference += std::abs(reference[index] - candidate[index]);
            }
            const double count = double(std::max<std::size_t>(reference.size(), 1));
            const double mean = sum / count;
            std::size_t outliers = 0;
            for (std::size_t index = 0; index < reference.size(); ++index)
                outliers += std::abs(reference[index] - candidate[index]) > 0.1 * std::max(std::abs(reference[index]), mean);
            const double meanError = difference / count / std::max(mean, 1.0e-6);
            const double share = double(outliers) / count;
            std::cout << "  " << label << ": " << reference.size() << " values, mean " << mean << ", mean |d| "
                      << meanError * 100.0 << "%, off >10%: " << share * 100.0 << "%\n";
            Require(meanError < meanTolerance, label + ": the GPU differs from the CPU by " + std::to_string(meanError * 100.0) +
                                                   "% on average");
            Require(share < outlierShare, label + ": " + std::to_string(share * 100.0) + "% of values are more than 10% off");
        }
    };

    // Bakes a grid and an adaptive probe volume over the test scene (Mixed sun for sun visibility, a Baked point light
    // for probes' direct light, emission) on the CPU and on the GPU, and compares them probe by probe.
    void CheckProbeParity(const std::shared_ptr<render::GpuLightmapBaker> &gpu)
    {
        struct Volumes
        {
            TestScene test{render::LightBakeMode::Mixed, true};
            scene::AmbientLightVolumeComponent *grid = nullptr;
            scene::AdaptiveProbeVolumeComponent *adaptive = nullptr;
            Volumes()
            {
                auto gridEntity = std::make_unique<scene::Entity>();
                // Off the scene's half-metre lattice: a probe starting exactly on a face or edge is a tie that CPU
                // and GPU triangle tests may break differently.
                gridEntity->SetPosition({0.13f, 2.07f, 0.29f});
                grid = gridEntity->CreateComponent<scene::AmbientLightVolumeComponent>();
                grid->SetSize({11.0f, 4.0f, 11.0f});
                grid->Configure(1.0f, 0.02f, 4096, 128);
                test.scene.AddEntity(std::move(gridEntity));
                auto adaptiveEntity = std::make_unique<scene::Entity>();
                adaptiveEntity->SetPosition({0.11f, 2.03f, 0.23f});
                adaptive = adaptiveEntity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
                adaptive->SetSize({12.0f, 4.0f, 12.0f});
                adaptive->Configure(0.5f, 2, scene::AdaptiveProbeVolumeComponent::kDefaultBudget, 64, 0.02f);
                test.scene.AddEntity(std::move(adaptiveEntity));
            }
        };
        const auto bake = [](Volumes &volumes, std::shared_ptr<render::GpuLightmapBaker> baker, std::string &log)
        {
            auto settings = scene::SceneBakeSettings::Final();
            settings.bakeLightmaps = false;
            settings.bakeProbeVolume = true;
            settings.probesOnly = true;
            settings.gpuBaker = std::move(baker);
            std::ostringstream captured;
            auto *previous = std::cout.rdbuf(captured.rdbuf());
            scene::SceneBakeResult result;
            try
            {
                result = scene::SceneBaker().Bake(volumes.test.scene, settings);
            }
            catch (...)
            {
                std::cout.rdbuf(previous);
                throw;
            }
            std::cout.rdbuf(previous);
            log = captured.str();
            Require(result.succeeded, "Probe bake failed: " + result.message + "\n" + log);
            Require(volumes.grid->HasUsableBake() && volumes.adaptive->HasUsableBake(), "A volume has no usable bake\n" + log);
        };
        Volumes cpu, onGpu;
        std::string cpuLog, gpuLog;
        const auto start = std::chrono::steady_clock::now();
        bake(cpu, nullptr, cpuLog);
        const auto middle = std::chrono::steady_clock::now();
        bake(onGpu, gpu, gpuLog);
        const auto end = std::chrono::steady_clock::now();
        Require(gpuLog.find("Probe volume baked on the GPU") != std::string::npos &&
                    gpuLog.find("Adaptive probes (GPU)") != std::string::npos,
                "The probes did not bake on the GPU\n" + gpuLog);
        Require(gpuLog.find("on the CPU instead") == std::string::npos, "The GPU probe bake failed\n" + gpuLog);
        std::cout << "probes: CPU " << std::chrono::duration<double>(middle - start).count() << " s, GPU "
                  << std::chrono::duration<double>(end - middle).count() << " s\n";

        // The grid: validity and relocation exactly (both trace the same rays), the rest within noise.
        const auto &a = cpu.grid->GetBakedVolume();
        const auto &b = onGpu.grid->GetBakedVolume();
        Require(a.resolution == b.resolution && a.positions.size() == b.positions.size(), "The grids differ in layout");
        std::size_t valid = 0, validityMismatches = 0;
        ValueComparison sh, distance, sky, sun, irradiance;
        for (std::size_t probe = 0; probe < a.positions.size(); ++probe)
        {
            const bool cpuValid = a.positions[probe].w > 0.5f, gpuValid = b.positions[probe].w > 0.5f;
            if (cpuValid != gpuValid)
            {
                ++validityMismatches;
                continue;
            }
            if (!cpuValid)
                continue;
            ++valid;
            Require(glm::distance(glm::vec3(a.positions[probe]), glm::vec3(b.positions[probe])) < 1.0e-3f,
                    "A grid probe was relocated differently");
            for (int coefficient = 0; coefficient < 9; ++coefficient)
                for (int channel = 0; channel < 3; ++channel)
                    sh.Add(a.sphericalHarmonics[probe][coefficient][channel], b.sphericalHarmonics[probe][coefficient][channel]);
            for (std::size_t texel = 0; texel < 64; ++texel)
                distance.Add(a.visibility[probe][texel], b.visibility[probe][texel]);
            for (int lane = 0; lane < 4; ++lane)
                sky.Add(a.skyVisibility[probe][lane], b.skyVisibility[probe][lane]);
            sun.Add(a.sunVisibility[probe], b.sunVisibility[probe]);
            for (int channel = 0; channel < 3; ++channel)
                irradiance.Add(a.irradiance[probe][channel], b.irradiance[probe][channel]);
        }
        std::cout << "  grid: " << valid << " valid probes of " << a.positions.size() << ", " << validityMismatches
                  << " validity mismatches\n";
        Require(valid > 100, "The grid has too few valid probes to compare");
        Require(validityMismatches <= a.positions.size() / 100, "Grid probes' validity differs");
        sh.Check("grid SH", 0.02, 0.02);
        distance.Check("grid distances", 0.01, 0.01);
        sky.Check("grid sky visibility", 0.02, 0.02);
        sun.Check("grid sun visibility", 0.02, 0.02);
        irradiance.Check("grid irradiance", 0.02, 0.02);

        // The adaptive volume, as stored (half floats, stitched).
        const auto &c = *cpu.adaptive->GetBakedVolume();
        const auto &d = *onGpu.adaptive->GetBakedVolume();
        Require(c.ProbeCount() == d.ProbeCount() && c.bricks.size() == d.bricks.size(), "The adaptive volumes differ in layout");
        ValueComparison adaptiveSh, adaptiveDistance, adaptiveSky, adaptiveSun;
        std::size_t adaptiveValid = 0, adaptiveMismatches = 0;
        for (std::size_t probe = 0; probe < c.ProbeCount(); ++probe)
        {
            const auto left = c.GetProbe(probe), right = d.GetProbe(probe);
            if (left.valid != right.valid)
            {
                ++adaptiveMismatches;
                continue;
            }
            if (!left.valid)
                continue;
            ++adaptiveValid;
            Require(glm::distance(left.offset, right.offset) < 2.0e-3f, "An adaptive probe was relocated differently");
            for (int coefficient = 0; coefficient < 9; ++coefficient)
                for (int channel = 0; channel < 3; ++channel)
                    adaptiveSh.Add(left.sh[coefficient][channel], right.sh[coefficient][channel]);
            for (std::size_t texel = 0; texel < 64; ++texel)
                adaptiveDistance.Add(left.distances[texel], right.distances[texel]);
            for (int lane = 0; lane < 4; ++lane)
                adaptiveSky.Add(left.skyVisibility[lane], right.skyVisibility[lane]);
            adaptiveSun.Add(left.sunVisibility, right.sunVisibility);
        }
        std::cout << "  adaptive: " << adaptiveValid << " valid probes of " << c.ProbeCount() << ", " << adaptiveMismatches
                  << " validity mismatches\n";
        Require(adaptiveValid > 100, "The adaptive volume has too few valid probes to compare");
        Require(adaptiveMismatches <= c.ProbeCount() / 100, "Adaptive probes' validity differs");
        adaptiveSh.Check("adaptive SH", 0.02, 0.02);
        adaptiveDistance.Check("adaptive distances", 0.01, 0.01);
        adaptiveSky.Check("adaptive sky visibility", 0.02, 0.02);
        adaptiveSun.Check("adaptive sun visibility", 0.02, 0.02);
        std::cout << "PASS probe volumes\n";
    }

    // A cancelled GPU bake ends without the device finishing its work, and pumping on lets go of the session.
    void CheckCancel(const std::shared_ptr<render::GpuLightmapBaker> &gpu)
    {
        TestScene test(render::LightBakeMode::Baked, true);
        const auto settings = LightmapOnly(gpu);
        // Small pumps, so two frames leave most of the work queued.
        gpu->SetRaysPerPump(2.0e5);
        std::ostringstream captured;
        auto *previous = std::cout.rdbuf(captured.rdbuf());
        auto task = scene::SceneBaker().BeginBake(test.scene, settings);
        std::cout.rdbuf(previous);
        Require(task != nullptr, "The bake did not start");
        // Until the GPU has work, then a few frames of it.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!gpu->Busy() && !task->IsFinished() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(gpu->Busy(), "The bake never gave the GPU work");
        for (int frame = 0; frame < 2; ++frame)
            gpu->PumpFrame();
        task->Cancel();
        // Without pumping: the bake thread must not wait for the device.
        while (!task->IsFinished() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(task->IsFinished(), "A cancelled GPU bake did not finish without pumping");
        task.reset();
        for (int frame = 0; frame < 100 && gpu->Busy(); ++frame)
            gpu->PumpFrame();
        Require(!gpu->Busy(), "The baker still has work after a cancelled bake");
        gpu->SetRaysPerPump(render::GpuLightmapBaker::DefaultRaysPerPump);
        std::cout << "PASS cancel\n";
    }
}

int main()
{
    try
    {
        // Declared first: the device outlives the baker.
        render::rhi::vulkan::VulkanDevice device;
        std::string reason;
        auto gpu = render::GpuLightmapBaker::Create(device, &reason);
        if (!gpu)
        {
            std::cout << "SKIP GPU lightmap bake: " << reason << '\n';
            return 0;
        }
        CheckParity(gpu, render::LightBakeMode::Mixed, false, "mixed sun (shadow mask)");
        CheckParity(gpu, render::LightBakeMode::Baked, true, "baked sun, point light and emission");
        CheckProbeParity(gpu);
        CheckCancel(gpu);
        gpu.reset();
        std::cout << "All GPU lightmap bake tests passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
