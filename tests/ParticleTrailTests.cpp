// A fast world-space emitter (a jet's exhaust, a rocket) leaves a continuous trail: rate emission spreads along the
// path the emitter moved each frame instead of clumping at its position once per frame. A teleport draws no trail.
#include "PlutoGE/assets/ParticleSystemAsset.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace PlutoGE;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    std::vector<float> LiveAlongX(const scene::ParticleSystemComponent &system)
    {
        std::vector<float> along;
        for (const auto &particle : system.GetCpuParticles())
            if (particle.active && particle.age < particle.lifetime)
                along.push_back(particle.position.x);
        std::sort(along.begin(), along.end());
        return along;
    }
}

int main()
try
{
    scene::Scene scene;
    auto *entity = scene.AddEntity(std::make_unique<scene::Entity>());
    entity->SetPosition({0.0f, 100.0f, 0.0f});
    auto *system = entity->CreateComponent<scene::ParticleSystemComponent>();
    assets::ParticleSystemAsset asset;
    asset.simulationSpace = assets::ParticleSimulationSpace::World;
    asset.looping = true;
    asset.duration = 10.0f;
    asset.maxParticles = 4000;
    asset.emissionRateOverTime = 600.0f;
    asset.startLifetime = 8.0f;
    asset.lifetimeVariation = 0.0f;
    asset.startSpeed = 0.0f;
    asset.shape = assets::ParticleShape::Point;
    asset.trailsEnabled = true; // CPU simulation without a render device, as with one
    system->ApplyParticleSystemAsset(asset);
    system->Play();

    constexpr float frame = 1.0f / 30.0f;
    system->Update(frame);
    for (int step = 0; step < 10; ++step) // 240 m/s: 8 m a frame, 20 particles a frame
    {
        entity->SetPosition(entity->GetPosition() + glm::vec3(8.0f, 0.0f, 0.0f));
        system->Update(frame);
    }
    const auto along = LiveAlongX(*system);
    float widest = 0.0f;
    for (std::size_t i = 1; i < along.size(); ++i)
        widest = std::max(widest, along[i] - along[i - 1]);
    Require(along.size() > 150 && along.back() > 79.0f,
            "The fast emitter emitted along its whole path (" + std::to_string(along.size()) + " particles)");
    Require(widest < 1.0f, "A fast emitter's trail is continuous (widest gap " + std::to_string(widest) + " m)");

    // A respawn 5 km away: the next particles start there, with none strung out across the gap.
    entity->SetPosition(entity->GetPosition() + glm::vec3(5000.0f, 0.0f, 0.0f));
    system->Update(frame);
    int between = 0;
    for (const float x : LiveAlongX(*system))
        between += x > 100.0f && x < 5000.0f ? 1 : 0;
    Require(between == 0, "A teleport draws no trail (" + std::to_string(between) + " particles in the gap)");

    std::cout << "ParticleTrailTests passed\n";
    return 0;
}
catch (const std::exception &exception)
{
    std::cerr << "ParticleTrailTests failed: " << exception.what() << '\n';
    return 1;
}
