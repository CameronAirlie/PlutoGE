// The scene's fog components (docs/FOG.md): serialization, and how the renderer finds them in a scene. The renderer's
// own fog policy (packing, precedence, fog volumes) is checked render-only in FogMediaTests.
#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE;

namespace
{
    void Check(bool value, const std::string &message)
    {
        if (!value)
            throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 1e-4f) { return std::abs(a - b) <= tolerance; }

    std::size_t CountFog(const std::vector<render::BasicPostProcessEffect> &effects)
    {
        return static_cast<std::size_t>(std::count_if(effects.begin(), effects.end(), [](const auto &effect)
                                                      { return effect.type == render::BasicPostProcessEffectType::VolumetricFog; }));
    }

    void HeightFogComponentSerialization()
    {
        scene::HeightFogComponent fog;
        auto settings = fog.GetAuthoredSettings();
        settings.density = 0.08f;
        settings.color = {0.6f, 0.7f, 0.8f};
        settings.noiseWind = {4.0f, 1.0f};
        settings.stepCount = 32;
        settings.halfResolution = false;
        settings.baseHeight = 99.0f; // the entity carries the base height
        fog.SetAuthoredSettings(settings);
        Check(fog.GetAuthoredSettings().baseHeight == 0.0f, "The component keeps no base height of its own");

        scene::HeightFogComponent restored;
        restored.Deserialize(fog.Serialize());
        const auto &r = restored.GetAuthoredSettings();
        Check(Near(r.density, 0.08f) && Near(r.color.g, 0.7f) && Near(r.noiseWind.x, 4.0f) && r.stepCount == 32 &&
                  !r.halfResolution, "Height fog survives serialization");

        restored.Deserialize({{"Density", scene::PropertyType::Float, "thick"}, {"Color", scene::PropertyType::Color, "x"},
                              {"Step Count", scene::PropertyType::Int, "2"}});
        Check(Near(restored.GetAuthoredSettings().density, 0.08f) && Near(restored.GetAuthoredSettings().color.g, 0.7f),
              "Malformed text keeps the current value");
        Check(restored.GetAuthoredSettings().stepCount == render::HeightFogSettings::kMinStepCount, "Step count is clamped");
        restored.Deserialize({{"Volumetric Distance", scene::PropertyType::Float, "0.01"}});
        Check(restored.GetAuthoredSettings().volumetricDistance >= render::HeightFogSettings::kMinVolumetricDistance,
              "Volumetric distance has a floor");
    }

    void SceneHeightFog()
    {
        scene::Scene scene;
        Check(!render::BuildSceneHeightFog(&scene) && !render::BuildSceneHeightFog(nullptr), "A scene without fog has none");
        Check(CountFog(render::BuildSceneAtmosphere(&scene, render::BasicLighting{})) == 0, "No fog packet without fog");

        auto *disabledEntity = scene.AddEntity(std::make_unique<scene::Entity>());
        disabledEntity->CreateComponent<scene::HeightFogComponent>()->SetEnabled(false);
        auto *inactiveEntity = scene.AddEntity(std::make_unique<scene::Entity>());
        inactiveEntity->CreateComponent<scene::HeightFogComponent>();
        inactiveEntity->SetActive(false);
        auto *entity = scene.AddEntity(std::make_unique<scene::Entity>());
        auto *fog = entity->CreateComponent<scene::HeightFogComponent>();
        auto settings = fog->GetAuthoredSettings();
        settings.density = 0.05f;
        fog->SetAuthoredSettings(settings);
        entity->SetPosition({3.0f, 7.5f, -2.0f});

        const auto found = render::BuildSceneHeightFog(&scene);
        Check(found && Near(found->density, 0.05f), "The first enabled fog on an active entity draws");
        Check(found && Near(found->baseHeight, 7.5f), "The entity's world height is the fog's base");

        const auto atmosphere = render::BuildSceneAtmosphere(&scene, render::BasicLighting{});
        Check(CountFog(atmosphere) == 1, "The scene's atmosphere carries its fog packet");
    }

}

namespace
{
    void FogVolumeComponents()
    {
        scene::FogVolumeComponent volume;
        auto settings = volume.GetSettings();
        settings.blend = render::FogVolumeBlend::Multiply;
        settings.shape = render::FogVolumeShape::Ellipsoid;
        settings.density = 0.0f;
        settings.albedo = {0.2f, 0.3f, 0.4f};
        settings.edgeFade = 0.6f;
        volume.SetSettings(settings);
        volume.SetSize({6.0f, 3.0f, -1.0f});
        Check(volume.GetSize().z == scene::FogVolumeComponent::kMinSize, "Sizes are clamped");

        scene::FogVolumeComponent restored;
        restored.Deserialize(volume.Serialize());
        const auto &r = restored.GetSettings();
        Check(r.blend == render::FogVolumeBlend::Multiply && r.shape == render::FogVolumeShape::Ellipsoid &&
                  r.density == 0.0f && Near(r.albedo.z, 0.4f) && Near(r.edgeFade, 0.6f),
              "A fog volume survives serialization");
        Check(Near(restored.GetSize().x, 6.0f), "Its size survives serialization");

        scene::Scene scene;
        Check(render::BuildSceneFogVolumes(&scene).empty(), "No volumes, no fog media");
        auto *entity = scene.AddEntity(std::make_unique<scene::Entity>());
        auto *component = entity->CreateComponent<scene::FogVolumeComponent>();
        component->SetSize({2.0f, 2.0f, 2.0f});
        entity->SetPosition({5.0f, 1.0f, 0.0f});
        auto *clear = scene.AddEntity(std::make_unique<scene::Entity>())->CreateComponent<scene::FogVolumeComponent>();
        auto neutral = clear->GetSettings();
        neutral.blend = render::FogVolumeBlend::Multiply;
        neutral.density = 1.0f; // changes nothing
        clear->SetSettings(neutral);
        auto *disabled = scene.AddEntity(std::make_unique<scene::Entity>())->CreateComponent<scene::FogVolumeComponent>();
        disabled->SetEnabled(false);

        const auto volumes = render::BuildSceneFogVolumes(&scene);
        Check(volumes.size() == 1, "Enabled volumes that draw something reach the renderer");
        Check(Near(volumes[0].Centre().x, 5.0f) && Near(render::FogVolumeShapeWeight(volumes[0], {5.0f, 1.0f, 0.0f}), 1.0f),
              "The entity places the volume");
        const auto lighting = render::BuildSceneLighting(render::CameraData{}, &scene);
        Check(lighting.fogVolumes.size() == 1, "Scene lighting carries the fog volumes to the renderer");
    }
}

int main()
try
{
    FogVolumeComponents();
    HeightFogComponentSerialization();
    SceneHeightFog();
    std::cout << "FogComponentTests passed\n";
    return 0;
}
catch (const std::exception &exception)
{
    std::cerr << "FogComponentTests failed: " << exception.what() << '\n';
    return 1;
}
