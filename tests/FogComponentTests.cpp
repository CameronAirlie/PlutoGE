// The scene's fog components (docs/FOG.md): serialization, and how the renderer finds them in a scene. The renderer's
// own fog policy (packing, precedence, fog volumes) is checked render-only in FogMediaTests.
#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/LegacyFogMigration.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/CameraComponent.h"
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
        settings.skyOcclusion = 0.4f;
        settings.shadowSkyOcclusion = 0.7f;
        settings.baseHeight = 99.0f; // the entity carries the base height
        fog.SetAuthoredSettings(settings);
        Check(fog.GetAuthoredSettings().baseHeight == 0.0f, "The component keeps no base height of its own");

        scene::HeightFogComponent restored;
        restored.Deserialize(fog.Serialize());
        const auto &r = restored.GetAuthoredSettings();
        Check(Near(r.density, 0.08f) && Near(r.color.g, 0.7f) && Near(r.noiseWind.x, 4.0f) && r.stepCount == 32 &&
                  !r.halfResolution, "Height fog survives serialization");
        Check(Near(r.skyOcclusion, 0.4f) && Near(r.shadowSkyOcclusion, 0.7f), "Sky occlusion survives serialization");

        restored.Deserialize({{"Density", scene::PropertyType::Float, "thick"}, {"Color", scene::PropertyType::Color, "x"},
                              {"Step Count", scene::PropertyType::Int, "2"}});
        Check(Near(restored.GetAuthoredSettings().density, 0.08f) && Near(restored.GetAuthoredSettings().color.g, 0.7f),
              "Malformed text keeps the current value");
        Check(restored.GetAuthoredSettings().stepCount == render::HeightFogSettings::kMinStepCount, "Step count is clamped");
        restored.Deserialize({{"Volumetric Distance", scene::PropertyType::Float, "0.01"}});
        Check(restored.GetAuthoredSettings().volumetricDistance >= render::HeightFogSettings::kMinVolumetricDistance,
              "Volumetric distance has a floor");

        // The haze layer survives serialization; a scene saved with the old band's Haze Width converts its width and
        // onset distance together, as seen from the base.
        auto hazy = settings;
        hazy.hazeHeight = 350.0f;
        hazy.hazeDistance = 9000.0f;
        fog.SetAuthoredSettings(hazy);
        restored.Deserialize(fog.Serialize());
        Check(Near(restored.GetAuthoredSettings().hazeHeight, 350.0f) &&
                  Near(restored.GetAuthoredSettings().hazeDistance, 9000.0f),
              "The haze's height and distance survive serialization");
        scene::HeightFogComponent old;
        old.Deserialize({{"Haze Distance", scene::PropertyType::Float, "40000"},
                         {"Haze Width", scene::PropertyType::Float, "2"}});
        const auto converted = render::ConvertLegacyHaze(2.0f, 40000.0f);
        Check(Near(old.GetAuthoredSettings().hazeHeight, converted.height) &&
                  Near(old.GetAuthoredSettings().hazeDistance, converted.distance),
              "A scene's old Haze Width converts with its Haze Distance");
        Check(std::abs(converted.distance - 15000.0f) < 1.0f && std::abs(converted.height - 821.9f) < 1.0f,
              "The old band converts to the layer that matches it from the base");
        // From the base, the layer's sky reaches the old band's half strength (4 x strength) where the band did, and
        // the ground half way to the old onset distance.
        const auto layer = [&](float strength, float elevationDegrees)
        {
            render::HeightFogSettings h;
            h.horizonHaze = strength;
            h.hazeHeight = converted.height;
            h.hazeDistance = converted.distance;
            return render::HazeExtinction(h) * converted.height / std::sin(glm::radians(elevationDegrees));
        };
        const float halfStrengthElevation = glm::degrees(std::asin(1.17741f * std::sin(glm::radians(2.0f))));
        Check(std::abs(layer(1.0f, halfStrengthElevation) - 4.0f) < 0.01f, "The sky matches the old band's height");
        render::HeightFogSettings atBase;
        atBase.hazeDistance = converted.distance;
        Check(std::abs(render::HazeExtinction(atBase) * 20000.0f - 4.0f) < 0.01f,
              "The ground matches the old band half way to its onset distance");
        old.Deserialize({{"Haze Width", scene::PropertyType::Float, "2"}, {"Haze Height", scene::PropertyType::Float, "300"}});
        Check(Near(old.GetAuthoredSettings().hazeHeight, 300.0f), "A Haze Height wins over a stray Haze Width");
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

    // A camera saved with the old Volumetric Fog post-process effect: its fog draws while the scene has no Height Fog,
    // and the migration moves it onto one.
    void LegacyCameraFog()
    {
        scene::Scene scene;
        auto *cameraEntity = scene.AddEntity(std::make_unique<scene::Entity>());
        auto *camera = cameraEntity->CreateComponent<scene::CameraComponent>();
        camera->SetMainCamera(true);
        camera->Deserialize({{"PostProcessEffects.0.Type", scene::PropertyType::String, "VolumetricFog"},
                             {"PostProcessEffects.0.Enabled", scene::PropertyType::Bool, "true"},
                             {"PostProcessEffects.0.Params.Density", scene::PropertyType::Float, "0.07"},
                             {"PostProcessEffects.0.Params.Height Offset", scene::PropertyType::Float, "-4"}});
        Check(camera->GetPostProcessEffects().empty(), "The old effect is not a post-process effect any more");
        Check(camera->GetLegacyHeightFog() && Near(camera->GetLegacyHeightFog()->density, 0.07f),
              "The camera keeps its old fog's settings");

        const auto legacy = render::BuildSceneHeightFog(&scene);
        Check(legacy && Near(legacy->density, 0.07f) && Near(legacy->baseHeight, -4.0f) &&
                  legacy->localLightContribution == 0.0f,
              "An unmigrated scene draws its camera's old fog, without light glow");
        const auto defaultBand = render::ConvertLegacyHaze(4.0f, 2000.0f);
        Check(Near(legacy->hazeHeight, defaultBand.height) && Near(legacy->hazeDistance, defaultBand.distance),
              "The old effect's haze is its default band, converted");

        auto *migrated = scene::MigrateLegacyCameraFog(scene);
        Check(migrated && Near(migrated->GetWorldPosition().y, -4.0f), "The migration adds a Height Fog at the old base");
        const auto moved = render::BuildSceneHeightFog(&scene);
        Check(moved && Near(moved->density, 0.07f) && Near(moved->baseHeight, -4.0f), "The migrated fog looks the same");
        Check(!scene::MigrateLegacyCameraFog(scene), "A scene with a Height Fog is not migrated again");

        migrated->GetComponent<scene::HeightFogComponent>()->SetAuthoredSettings(render::HeightFogSettings::MediaOnly());
        Check(Near(render::BuildSceneHeightFog(&scene)->density, 0.0f), "The scene's Height Fog wins over the camera's");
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
    LegacyCameraFog();
    std::cout << "FogComponentTests passed\n";
    return 0;
}
catch (const std::exception &exception)
{
    std::cerr << "FogComponentTests failed: " << exception.what() << '\n';
    return 1;
}
