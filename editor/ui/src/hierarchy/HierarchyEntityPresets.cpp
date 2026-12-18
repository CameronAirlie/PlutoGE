#include "PlutoGE/ui/hierarchy/HierarchyEntityPresets.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/scene/ComponentRegistry.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/ClothComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/DecalComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/RigidbodyComponent.h"
#include "PlutoGE/scene/components/RiverComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/SoundListenerComponent.h"
#include "PlutoGE/scene/components/SplineComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/TerrainWorldComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/components/WeatherComponent.h"
#include "PlutoGE/scene/components/WindComponent.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/TerrainCreation.h"
#include "PlutoGE/ui/TerrainEditorSections.h"

#include <array>
#include <memory>
#include <string>
#include <string_view>

namespace PlutoGE::ui
{
    namespace
    {
        scene::Entity *AddEntity(scene::Scene &scene, scene::Entity *parent, std::string name,
                                 const glm::vec3 &position = glm::vec3(0.0f))
        {
            auto entity = std::make_unique<scene::Entity>(scene::EntityConfig{.name = std::move(name)});
            entity->SetPosition(position);
            return scene.AddEntity(std::move(entity), parent);
        }

        // Adds `T` with the same authoring defaults as Add Component (so the camera, collider and particle
        // presets match what the inspector would give).
        template <typename T>
        T *AddAuthoredComponent(scene::Entity &entity)
        {
            const auto &registry = scene::ComponentRegistry::Get();
            if (const auto *info = registry.Find<T>())
                if (auto *component = registry.AddToEntity(entity, *info))
                    return static_cast<T *>(component);
            return entity.GetComponent<T>();
        }

        // A fresh entity with `T`; returns the entity either way.
        template <typename T>
        scene::Entity *AddEntityWith(const EntityPresetContext &context, const char *name,
                                     const glm::vec3 &position = glm::vec3(0.0f))
        {
            auto *entity = AddEntity(context.scene, context.parent, name, position);
            if (entity)
                AddAuthoredComponent<T>(*entity);
            return entity;
        }

        void AddMesh(const EntityPresetContext &context, scene::Entity &entity, std::string_view meshReference)
        {
            const std::string mesh(meshReference);
            const std::string material(assets::Project::kBuiltinDefaultShadedMaterialReference);
            if (auto *meshComponent = entity.CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{
                    .mesh = context.assets.LoadMeshAsset(mesh),
                    .material = context.assets.LoadMaterialAsset(material),
                }))
            {
                meshComponent->SetSourceMeshPath(mesh);
                meshComponent->SetMaterialAssetForMaterialSlot(0, material);
            }
        }

        scene::Entity *AddPrimitive(const EntityPresetContext &context, const char *name, std::string_view meshReference)
        {
            auto *entity = AddEntity(context.scene, context.parent, name);
            if (entity)
                AddMesh(context, *entity, meshReference);
            return entity;
        }

        // ---------------------------------------------------------------------
        // General

        scene::Entity *CreateEmpty(const EntityPresetContext &context)
        {
            return AddEntity(context.scene, context.parent, "New Entity");
        }

        scene::Entity *CreateCamera(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Camera", glm::vec3(0.0f, 2.0f, 5.0f));
            if (!entity)
            {
                return nullptr;
            }
            entity->SetRotation(glm::vec3(-15.0f, 0.0f, 0.0f));
            if (auto *cameraComponent = entity->CreateComponent<scene::CameraComponent>(new render::Camera(render::CameraConfig{
                    .fovY = 60.0f,
                    .nearPlane = 0.1f,
                    .farPlane = 100.0f,
                })))
            {
                cameraComponent->SetMainCamera(!context.sceneHasCamera);
            }
            return entity;
        }

        // ---------------------------------------------------------------------
        // 3D objects

        scene::Entity *CreateCube(const EntityPresetContext &c) { return AddPrimitive(c, "Cube", assets::Project::kBuiltinCubeMeshReference); }
        scene::Entity *CreateSphere(const EntityPresetContext &c) { return AddPrimitive(c, "Sphere", assets::Project::kBuiltinSphereMeshReference); }
        scene::Entity *CreateCylinder(const EntityPresetContext &c) { return AddPrimitive(c, "Cylinder", assets::Project::kBuiltinCylinderMeshReference); }
        scene::Entity *CreatePlane(const EntityPresetContext &c) { return AddPrimitive(c, "Plane", assets::Project::kBuiltinPlaneMeshReference); }
        scene::Entity *CreateQuad(const EntityPresetContext &c) { return AddPrimitive(c, "Quad", assets::Project::kBuiltinQuadMeshReference); }

        // A primitive that falls and collides: mesh, matching collider and a dynamic rigidbody.
        scene::Entity *CreatePhysicsPrimitive(const EntityPresetContext &context, const char *name, std::string_view mesh,
                                              scene::ColliderShape shape)
        {
            auto *entity = AddPrimitive(context, name, mesh);
            if (!entity)
                return nullptr;
            entity->CreateComponent<scene::ColliderComponent>(scene::ColliderComponentConfig{.shape = shape});
            AddAuthoredComponent<scene::RigidbodyComponent>(*entity);
            return entity;
        }

        scene::Entity *CreatePhysicsCube(const EntityPresetContext &c)
        {
            return CreatePhysicsPrimitive(c, "Physics Cube", assets::Project::kBuiltinCubeMeshReference, scene::ColliderShape::Box);
        }

        scene::Entity *CreatePhysicsSphere(const EntityPresetContext &c)
        {
            return CreatePhysicsPrimitive(c, "Physics Sphere", assets::Project::kBuiltinSphereMeshReference, scene::ColliderShape::Sphere);
        }

        // A plane with a thin box collider, for something to stand on or drop things onto.
        scene::Entity *CreateGround(const EntityPresetContext &context)
        {
            auto *entity = AddPrimitive(context, "Ground", assets::Project::kBuiltinPlaneMeshReference);
            if (!entity)
                return nullptr;
            entity->SetScale(glm::vec3(10.0f, 1.0f, 10.0f));
            entity->CreateComponent<scene::ColliderComponent>(scene::ColliderComponentConfig{
                .center = glm::vec3(0.0f, -0.05f, 0.0f),
                .size = glm::vec3(1.0f, 0.1f, 1.0f),
            });
            return entity;
        }

        // ---------------------------------------------------------------------
        // Lights

        scene::Entity *CreateDirectionalLight(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Directional Light");
            if (auto *light = entity ? entity->CreateComponent<scene::LightComponent>() : nullptr)
            {
                light->SetLightType(scene::LightType::Directional);
                light->SetIntensity(4.0f);
                light->SetDirection(glm::normalize(glm::vec3(-0.45f, -0.85f, -0.25f)));
                light->SetCastsShadows(true);
            }
            return entity;
        }

        scene::Entity *CreatePointLight(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Point Light", glm::vec3(0.0f, 2.0f, 0.0f));
            if (auto *light = entity ? entity->CreateComponent<scene::LightComponent>() : nullptr)
            {
                light->SetLightType(scene::LightType::Point);
                light->SetIntensity(8.0f);
            }
            return entity;
        }

        scene::Entity *CreateSpotLight(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Spot Light", glm::vec3(0.0f, 3.0f, 0.0f));
            if (auto *light = entity ? entity->CreateComponent<scene::LightComponent>() : nullptr)
            {
                light->SetLightType(scene::LightType::Spot);
                light->SetIntensity(12.0f);
                light->SetDirection(glm::vec3(0.0f, -1.0f, 0.0f));
                light->SetCastsShadows(true);
            }
            return entity;
        }

        scene::Entity *CreateRectLight(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Rect Light", glm::vec3(0.0f, 2.0f, 0.0f));
            if (auto *light = entity ? entity->CreateComponent<scene::LightComponent>() : nullptr)
            {
                light->SetLightType(scene::LightType::Rect);
                light->SetIntensity(20.0f);
                light->SetRectSize(1.0f, 0.5f);
                light->SetDirection(glm::vec3(0.0f, -1.0f, 0.0f));
            }
            return entity;
        }

        // ---------------------------------------------------------------------
        // Environment

        scene::Entity *CreateSky(const EntityPresetContext &context)
        {
            auto *entity = AddEntityWith<scene::PhysicalSkyComponent>(context, "Sky");
            if (entity)
            {
                AddAuthoredComponent<scene::VolumetricCloudComponent>(*entity);
            }
            return entity;
        }

        // A terrain with collision; the Terrain Editor adds the rest (layers, plants, grass, biomes).
        scene::Entity *CreateTerrain(const EntityPresetContext &context)
        {
            return CreateTerrainEntity(context.scene, context.parent, TerrainCreateOptions{});
        }

        // A terrain world of flat tiles, with a tile template for its settings.
        scene::Entity *CreateTerrainWorld(const EntityPresetContext &context)
        {
            auto *entity = CreateTerrainWorldEntity(context.scene, context.parent, TerrainWorldCreateOptions{});
            auto &shell = EditorShell::GetInstance();
            if (auto *world = entity ? entity->GetComponent<scene::TerrainWorldComponent>() : nullptr; world && shell.GetProject())
                WriteFlatTerrainWorld(shell, *entity, *world, 20.0f);
            return entity;
        }

        // A closed loop of road to reshape with the spline tools.
        scene::Entity *CreateRoad(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Road");
            if (!entity)
                return nullptr;
            entity->CreateComponent<scene::SplineComponent>(scene::SplineComponentConfig{
                .points = {{.position = {-20.0f, 0.0f, -20.0f}}, {.position = {20.0f, 0.0f, -20.0f}},
                           {.position = {20.0f, 0.0f, 20.0f}}, {.position = {-20.0f, 0.0f, 20.0f}}},
            });
            return entity;
        }

        // A short straight river; it flows from the first point to the last.
        scene::Entity *CreateRiver(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "River");
            if (!entity)
                return nullptr;
            entity->CreateComponent<scene::SplineComponent>(scene::SplineComponentConfig{
                .points = {{.position = {-30.0f, 0.0f, 0.0f}}, {.position = {-10.0f, 0.0f, 0.0f}},
                           {.position = {10.0f, 0.0f, 0.0f}}, {.position = {30.0f, 0.0f, 0.0f}}},
                .closed = false,
            });
            AddAuthoredComponent<scene::RiverComponent>(*entity);
            return entity;
        }

        // ---------------------------------------------------------------------
        // Physics and AI

        scene::Entity *CreateTriggerVolume(const EntityPresetContext &context)
        {
            auto *entity = AddEntity(context.scene, context.parent, "Trigger Volume");
            if (entity)
                entity->CreateComponent<scene::ColliderComponent>(scene::ColliderComponentConfig{.size = glm::vec3(2.0f), .isTrigger = true});
            return entity;
        }

        // ---------------------------------------------------------------------
        // Templates

        // Sun, sky and height fog under one parent: a complete outdoor lighting setup.
        scene::Entity *CreateOutdoorEnvironment(const EntityPresetContext &context)
        {
            auto *root = AddEntity(context.scene, context.parent, "Environment");
            if (!root)
                return nullptr;
            const EntityPresetContext children{
                .scene = context.scene, .parent = root, .assets = context.assets, .sceneHasCamera = context.sceneHasCamera};
            if (auto *sun = CreateDirectionalLight(children))
                sun->SetName("Sun");
            CreateSky(children);
            AddEntityWith<scene::HeightFogComponent>(children, "Height Fog");
            return root;
        }

        // A lit test area: ground, sun, sky and a camera looking at a cube.
        scene::Entity *CreateBasicScene(const EntityPresetContext &context)
        {
            auto *root = CreateOutdoorEnvironment(context);
            if (!root)
                return nullptr;
            root->SetName("Basic Scene");
            const EntityPresetContext children{
                .scene = context.scene, .parent = root, .assets = context.assets, .sceneHasCamera = context.sceneHasCamera};
            CreateGround(children);
            if (auto *cube = CreateCube(children))
                cube->SetPosition(glm::vec3(0.0f, 0.5f, 0.0f));
            CreateCamera(children);
            return root;
        }

        scene::Entity *CreateCarHierarchy(const EntityPresetContext &context)
        {
            auto *car = AddEntity(context.scene, context.parent, "Car");
            if (!car)
            {
                return nullptr;
            }
            AddEntity(context.scene, car, "Chassis", glm::vec3(0.0f, 0.6f, 0.0f));
            // Match car_scene: forward is -Z and left is +X.
            constexpr std::array anchorNames = {"W_FL", "W_FR", "W_RL", "W_RR"};
            constexpr std::array visualNames = {"WV_FL", "WV_FR", "WV_RL", "WV_RR"};
            const std::array positions = {glm::vec3(1.5f, 0.0f, -2.7f), glm::vec3(-1.5f, 0.0f, -2.7f),
                                          glm::vec3(1.5f, 0.0f, 2.5f), glm::vec3(-1.5f, 0.0f, 2.5f)};
            for (std::size_t i = 0; i < anchorNames.size(); ++i)
            {
                if (auto *anchor = AddEntity(context.scene, car, anchorNames[i], positions[i]))
                {
                    AddEntity(context.scene, anchor, visualNames[i]);
                }
            }
            AddEntity(context.scene, car, "CentreOfMass", glm::vec3(0.0f, -0.35f, -1.25f));
            AddEntity(context.scene, car, "CameraTarget");
            return car;
        }

        using Preset = EntityPresetDefinition;
        constexpr const char *k3D = "3D Object";
        constexpr const char *kLight = "Light";
        constexpr const char *kEnvironment = "Environment";
        constexpr const char *kTerrain = "Terrain & Water";
        constexpr const char *kEffects = "Effects";
        constexpr const char *kPhysics = "Physics & AI";
        constexpr const char *kAudio = "Audio";
        constexpr const char *kTemplates = "Templates";

        // Grouped like Unity's GameObject menu and Unreal's Place Actors categories: the common items at the
        // top, everything else one level down. World-level objects keep their authored position.
        constexpr std::array kPresets{
            Preset{.menuLabel = "Empty Entity", .editLabel = "Create Empty Entity", .separatorBefore = false, .create = &CreateEmpty},
            Preset{.menuLabel = "Camera", .editLabel = "Create Camera", .separatorBefore = false, .create = &CreateCamera,
                   .tooltip = "Becomes the main camera when the scene has none."},

            Preset{.menuLabel = "Cube", .editLabel = "Create Cube", .separatorBefore = false, .create = &CreateCube, .category = k3D},
            Preset{.menuLabel = "Sphere", .editLabel = "Create Sphere", .separatorBefore = false, .create = &CreateSphere, .category = k3D},
            Preset{.menuLabel = "Cylinder", .editLabel = "Create Cylinder", .separatorBefore = false, .create = &CreateCylinder, .category = k3D},
            Preset{.menuLabel = "Plane", .editLabel = "Create Plane", .separatorBefore = false, .create = &CreatePlane, .category = k3D},
            Preset{.menuLabel = "Quad", .editLabel = "Create Quad", .separatorBefore = false, .create = &CreateQuad, .category = k3D},
            Preset{.menuLabel = "Physics Cube", .editLabel = "Create Physics Cube", .separatorBefore = true, .create = &CreatePhysicsCube,
                   .category = k3D, .tooltip = "Cube with a box collider and a dynamic rigidbody."},
            Preset{.menuLabel = "Physics Sphere", .editLabel = "Create Physics Sphere", .separatorBefore = false, .create = &CreatePhysicsSphere,
                   .category = k3D, .tooltip = "Sphere with a sphere collider and a dynamic rigidbody."},
            Preset{.menuLabel = "Ground", .editLabel = "Create Ground", .separatorBefore = false, .create = &CreateGround,
                   .category = k3D, .tooltip = "A 10 x 10 m plane with a static collider."},

            Preset{.menuLabel = "Directional Light", .editLabel = "Create Directional Light", .separatorBefore = false,
                   .create = &CreateDirectionalLight, .placeInView = false, .category = kLight},
            Preset{.menuLabel = "Point Light", .editLabel = "Create Point Light", .separatorBefore = false, .create = &CreatePointLight, .category = kLight},
            Preset{.menuLabel = "Spot Light", .editLabel = "Create Spot Light", .separatorBefore = false, .create = &CreateSpotLight, .category = kLight},
            Preset{.menuLabel = "Rect Light", .editLabel = "Create Rect Light", .separatorBefore = false, .create = &CreateRectLight, .category = kLight},
            Preset{.menuLabel = "Ambient Light Volume", .editLabel = "Create Ambient Light Volume", .separatorBefore = true,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::AmbientLightVolumeComponent>(c, "Ambient Light Volume"); },
                   .category = kLight},
            Preset{.menuLabel = "Adaptive Probe Volume", .editLabel = "Create Adaptive Probe Volume", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::AdaptiveProbeVolumeComponent>(c, "Adaptive Probe Volume"); },
                   .category = kLight, .tooltip = "Ambient light for a whole level: probes dense near geometry, sparse in open air."},
            Preset{.menuLabel = "IBL Capture", .editLabel = "Create IBL Capture", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::IblCaptureComponent>(c, "IBL Capture"); },
                   .category = kLight},
            Preset{.menuLabel = "Baked Lighting", .editLabel = "Create Baked Lighting", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::BakedLightingComponent>(c, "Baked Lighting"); },
                   .placeInView = false, .category = kLight, .tooltip = "Lightmap and probe baking settings for the scene."},

            Preset{.menuLabel = "Sky", .editLabel = "Create Sky", .separatorBefore = false, .create = &CreateSky, .placeInView = false,
                   .category = kEnvironment, .tooltip = "Physical sky with volumetric clouds."},
            Preset{.menuLabel = "Height Fog", .editLabel = "Create Height Fog", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::HeightFogComponent>(c, "Height Fog"); },
                   .placeInView = false, .category = kEnvironment},
            Preset{.menuLabel = "Fog Volume", .editLabel = "Create Fog Volume", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::FogVolumeComponent>(c, "Fog Volume"); },
                   .category = kEnvironment},
            Preset{.menuLabel = "Wind", .editLabel = "Create Wind", .separatorBefore = true,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::WindComponent>(c, "Wind"); },
                   .placeInView = false, .category = kEnvironment},
            Preset{.menuLabel = "Weather", .editLabel = "Create Weather", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::WeatherComponent>(c, "Weather"); },
                   .placeInView = false, .category = kEnvironment},

            Preset{.menuLabel = "Terrain", .editLabel = "Create Terrain", .separatorBefore = false, .create = &CreateTerrain,
                   .placeInView = false, .category = kTerrain},
            Preset{.menuLabel = "Terrain World", .editLabel = "Create Terrain World", .separatorBefore = false,
                   .create = &CreateTerrainWorld, .placeInView = false, .category = kTerrain,
                   .tooltip = "A streamed world of terrain tiles."},
            Preset{.menuLabel = "Road", .editLabel = "Create Road", .separatorBefore = true, .create = &CreateRoad,
                   .category = kTerrain, .tooltip = "A closed spline track; edit its points in the inspector."},
            Preset{.menuLabel = "Ocean", .editLabel = "Create Ocean", .separatorBefore = true,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::OceanComponent>(c, "Ocean"); },
                   .placeInView = false, .category = kTerrain},
            Preset{.menuLabel = "River", .editLabel = "Create River", .separatorBefore = false, .create = &CreateRiver,
                   .category = kTerrain, .tooltip = "Water along a spline, flowing from its first point to its last."},

            Preset{.menuLabel = "Particle System", .editLabel = "Create Particle System", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::ParticleSystemComponent>(c, "Particle System"); },
                   .category = kEffects},
            Preset{.menuLabel = "Decal", .editLabel = "Create Decal", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::DecalComponent>(c, "Decal"); },
                   .category = kEffects},
            Preset{.menuLabel = "Cloth", .editLabel = "Create Cloth", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::ClothComponent>(c, "Cloth"); },
                   .category = kEffects},

            Preset{.menuLabel = "Trigger Volume", .editLabel = "Create Trigger Volume", .separatorBefore = false,
                   .create = &CreateTriggerVolume, .category = kPhysics, .tooltip = "A 2 m box trigger collider."},
            Preset{.menuLabel = "Navigation Mesh", .editLabel = "Create Navigation Mesh", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::NavigationMeshComponent>(c, "Navigation Mesh"); },
                   .placeInView = false, .category = kPhysics},

            Preset{.menuLabel = "Sound Emitter", .editLabel = "Create Sound Emitter", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::SoundEmitterComponent>(c, "Sound Emitter"); },
                   .category = kAudio},
            Preset{.menuLabel = "Sound Listener", .editLabel = "Create Sound Listener", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::SoundListenerComponent>(c, "Sound Listener"); },
                   .category = kAudio},
            Preset{.menuLabel = "Audio Environment Volume", .editLabel = "Create Audio Environment Volume", .separatorBefore = false,
                   .create = [](const EntityPresetContext &c) { return AddEntityWith<scene::AudioEnvironmentVolumeComponent>(c, "Audio Environment Volume"); },
                   .category = kAudio},

            Preset{.menuLabel = "Outdoor Environment", .editLabel = "Create Outdoor Environment", .separatorBefore = false,
                   .create = &CreateOutdoorEnvironment, .placeInView = false, .category = kTemplates,
                   .tooltip = "Sun, sky and height fog under one parent."},
            Preset{.menuLabel = "Basic Scene", .editLabel = "Create Basic Scene", .separatorBefore = false,
                   .create = &CreateBasicScene, .placeInView = false, .category = kTemplates,
                   .tooltip = "Sun, sky, fog, ground, a cube and a camera."},
            Preset{.menuLabel = "Car Hierarchy", .editLabel = "Create Car Hierarchy", .separatorBefore = true,
                   .create = &CreateCarHierarchy, .category = kTemplates,
                   .tooltip = "Chassis, wheel anchors and visuals laid out for the vehicle scripts."},
        };

        bool HasCamera(const scene::Entity &entity)
        {
            if (entity.HasComponent<scene::CameraComponent>())
            {
                return true;
            }
            for (const auto *child : entity.GetChildren())
            {
                if (child && HasCamera(*child))
                {
                    return true;
                }
            }
            return false;
        }
    }

    std::span<const EntityPresetDefinition> GetEntityPresets()
    {
        return kPresets;
    }

    const EntityPresetDefinition &GetEmptyEntityPreset()
    {
        return kPresets.front();
    }

    bool SceneHasAnyCamera(const scene::Scene &scene)
    {
        for (const auto *root : scene.GetRootEntities())
        {
            if (root && HasCamera(*root))
            {
                return true;
            }
        }
        return false;
    }
}
