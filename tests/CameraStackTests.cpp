#include "PlutoGE/render/Camera.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/render/RenderCommand.h"
#include "PlutoGE/render/RenderTexture.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/render/RhiOcean.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"
#include "PlutoGE/scene/CameraStack.h"
#include "PlutoGE/scene/CameraTagFilter.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
    using namespace PlutoGE;
    using namespace PlutoGE::scene;

    void Require(bool condition, const char *message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    CameraComponent *AddCamera(Scene &scene, CameraRenderType type, Entity *parent = nullptr)
    {
        auto *entity = scene.AddEntity(std::make_unique<Entity>(), parent);
        auto *camera = entity->CreateComponent<CameraComponent>(new render::Camera(render::CameraConfig{}), false);
        camera->SetRenderType(type);
        return camera;
    }

    void TagListsParseAndFormat()
    {
        const auto tags = CameraTagFilter::ParseTagList(" Weapon, ,Hands ,Weapon,");
        Require(tags == std::vector<std::string>{"Weapon", "Hands"}, "Tag lists must trim, drop empties and deduplicate");
        Require(CameraTagFilter::FormatTagList(tags) == "Weapon, Hands", "Tag lists must format for the Inspector");
        Require(CameraTagFilter::ParseTagList("").empty(), "An empty tag list must parse to no tags");
    }

    void TagFilterInheritsAndExcludes()
    {
        Scene scene;
        auto *weapon = scene.AddEntity(std::make_unique<Entity>());
        weapon->AddTag("Weapon");
        auto *barrel = scene.AddEntity(std::make_unique<Entity>(), weapon);
        auto *world = scene.AddEntity(std::make_unique<Entity>());

        const CameraTagFilter everything;
        Require(everything.AcceptsEverything() && everything.Accepts(world) && everything.Accepts(nullptr),
                "An empty filter must accept every entity");

        const CameraTagFilter weaponOnly({"Weapon"}, {});
        Require(weaponOnly.Accepts(weapon) && weaponOnly.Accepts(barrel), "Included tags must be inherited by children");
        Require(!weaponOnly.Accepts(world) && !weaponOnly.Accepts(nullptr),
                "An include filter must reject untagged and procedural geometry");

        const CameraTagFilter noWeapons({}, {"Weapon"});
        Require(!noWeapons.Accepts(barrel) && noWeapons.Accepts(world) && noWeapons.Accepts(nullptr),
                "Excluded tags must be inherited and leave other geometry visible");

        barrel->AddTag("Hidden");
        const CameraTagFilter conflicting({"Weapon"}, {"Hidden"});
        Require(conflicting.Accepts(weapon) && !conflicting.Accepts(barrel), "Exclusion must take precedence over inclusion");
    }

    void StackResolution()
    {
        Scene empty;
        Require(!ResolveCameraStack(empty), "A scene without cameras has no stack");

        Scene scene;
        auto *lateOverlay = AddCamera(scene, CameraRenderType::Overlay);
        lateOverlay->SetOverlayOrder(5);
        auto *firstBase = AddCamera(scene, CameraRenderType::Base);
        auto *earlyOverlay = AddCamera(scene, CameraRenderType::Overlay);
        earlyOverlay->SetOverlayOrder(-1);
        auto *tiedOverlay = AddCamera(scene, CameraRenderType::Overlay);
        tiedOverlay->SetOverlayOrder(5);

        auto stack = ResolveCameraStack(scene);
        Require(stack.base == firstBase, "The first base camera must be used when none is main");
        Require(stack.overlays == std::vector<CameraComponent *>{earlyOverlay, lateOverlay, tiedOverlay},
                "Overlays must sort by order, keeping hierarchy order for ties");

        auto *mainBase = AddCamera(scene, CameraRenderType::Base);
        mainBase->SetMainCamera(true);
        Require(ResolveCameraStack(scene).base == mainBase, "The main base camera must win");

        // A main overlay is still an overlay; it never replaces the base view.
        lateOverlay->SetMainCamera(true);
        Require(ResolveCameraStack(scene).base == mainBase, "Overlay cameras must never become the base camera");

        earlyOverlay->SetEnabled(false);
        tiedOverlay->GetOwner()->SetActive(false);
        stack = ResolveCameraStack(scene);
        Require(stack.overlays == std::vector<CameraComponent *>{lateOverlay},
                "Disabled cameras and inactive entities must be skipped");

        Scene overlaysOnly;
        AddCamera(overlaysOnly, CameraRenderType::Overlay);
        stack = ResolveCameraStack(overlaysOnly);
        Require(!stack && stack.overlays.empty(), "Overlays without a base camera must not render");
    }

    void CommandFiltering()
    {
        Scene scene;
        auto *weapon = scene.AddEntity(std::make_unique<Entity>());
        weapon->AddTag("Weapon");
        auto *barrel = scene.AddEntity(std::make_unique<Entity>(), weapon);
        auto *world = scene.AddEntity(std::make_unique<Entity>());
        const std::array commands{
            render::RenderCommand{.ownerEntity = world->GetID()},
            render::RenderCommand{.ownerEntity = barrel->GetID()},
            render::RenderCommand{.ownerEntity = 0},
            render::RenderCommand{.ownerEntity = weapon->GetID()},
        };
        const render::RenderCommandView all(commands);

        CameraCommandFilter filter;
        const auto unfiltered = filter.Apply(scene, CameraTagFilter{}, all);
        Require(unfiltered.size() == commands.size() && &unfiltered[0] == &commands[0],
                "A pass-through filter must return the original view without copying");

        const auto weapons = filter.Apply(scene, CameraTagFilter({"Weapon"}, {}), all);
        Require(weapons.size() == 2 && &weapons[0] == &commands[1] && &weapons[1] == &commands[3],
                "An overlay filter must keep only tagged commands, in submission order");

        CameraCommandFilter baseFilter;
        const auto worldOnly = baseFilter.Apply(scene, CameraTagFilter({}, {"Weapon"}), all);
        Require(worldOnly.size() == 2 && &worldOnly[0] == &commands[0] && &worldOnly[1] == &commands[2],
                "A base filter must drop tagged commands and keep procedural geometry");
    }

    void OverlayLayers()
    {
        Scene scene;
        auto *weapon = scene.AddEntity(std::make_unique<Entity>());
        weapon->AddTag("Weapon");
        auto *world = scene.AddEntity(std::make_unique<Entity>());
        AddCamera(scene, CameraRenderType::Base);
        auto *overlay = AddCamera(scene, CameraRenderType::Overlay);
        overlay->SetTagFilter(CameraTagFilter({"Weapon"}, {}));
        overlay->GetCamera()->SetFOV(60.0f);
        for (const char *type : {"AutoExposure", "TAA", "MotionBlur", "ToneMapping", "FXAA"})
            Require(overlay->AddPostProcessEffectByType(type), "Overlay test effects must be registered");

        const std::array commands{
            render::RenderCommand{.ownerEntity = world->GetID()},
            render::RenderCommand{.ownerEntity = weapon->GetID()},
        };
        const auto stack = ResolveCameraStack(scene);
        CameraOverlayLayerBuilder builder;
        const auto layers = builder.Build(scene, stack.overlays, commands, 1280, 720);
        Require(layers.size() == 1, "Each overlay camera must produce one layer");
        const auto &layer = layers.front();
        Require(layer.commands.size() == 1 && &layer.commands[0] == &commands[1], "Layers must contain filtered commands");
        Require(layer.shadowCommands.size() == commands.size() &&
                    &layer.shadowCommands[0] == &commands[0] && &layer.shadowCommands[1] == &commands[1],
                "Overlay shadow casters must include world meshes excluded by its visibility filter");
        Require(layer.postProcessEffects.size() == 2 &&
                    layer.postProcessEffects[0]->GetTypeName() == "ToneMapping" &&
                    layer.postProcessEffects[1]->GetTypeName() == "FXAA",
                "Whole-frame metering and temporal effects must be skipped on overlays");
        const auto expected = overlay->GetCameraData(1280, 720);
        Require(layer.cameraData.projection == expected.projection, "Layers must use the overlay camera's own projection");
    }

    void Serialization()
    {
        Scene scene;
        auto *camera = AddCamera(scene, CameraRenderType::Overlay);
        camera->SetOverlayOrder(3);
        Require(camera->GetCameraData(64, 64).renderRuntimeUI, "Existing cameras must retain runtime UI by default");
        camera->SetRenderRuntimeUI(false);
        Require(!camera->GetCameraData(64, 64).renderRuntimeUI, "Camera UI switch must reach the rendered view");
        camera->SetTagFilter(CameraTagFilter({"Weapon", "Hands"}, {"Hidden"}));

        Scene restoredScene;
        auto *restored = AddCamera(restoredScene, CameraRenderType::Base);
        restored->Deserialize(camera->Serialize());
        Require(!restored->RendersRuntimeUI(), "Camera UI selection must round-trip");
        Require(restored->IsOverlay() && restored->GetOverlayOrder() == 3, "Render type and order must round-trip");
        Require(restored->GetTagFilter() == camera->GetTagFilter(), "Tag filters must round-trip");

        // Scenes saved before camera stacking keep their single base camera.
        auto *legacy = AddCamera(restoredScene, CameraRenderType::Overlay);
        legacy->Deserialize({{"FOV", PropertyType::Float, "50"}});
        Require(legacy->IsOverlay(), "Absent properties must not reset existing state");
        CameraComponent fresh(new render::Camera(render::CameraConfig{}), false);
        Require(!fresh.IsOverlay() && fresh.GetTagFilter().AcceptsEverything(),
                "New cameras must default to an unfiltered base camera");
    }
}

void RenderTextureAssets()
{
    const auto directory = std::filesystem::temp_directory_path() / "PlutoGE-render-texture-tests";
    std::filesystem::create_directories(directory);
    const auto path = directory / "Monitor.plutorendertexture";
    Require(render::RenderTexture::SaveDescriptor(path, {.width = 320, .height = 99999}), "Descriptor must save");
    const auto loaded = render::RenderTexture::LoadDescriptor(path);
    Require(loaded && loaded->width == 320 && loaded->height == render::RenderTextureDescriptor::kMaxSize,
            "Descriptors must round-trip and clamp to the supported size");
    Require(!render::RenderTexture::LoadDescriptor(directory / "Missing.plutorendertexture"), "Missing assets must not load");

    Require(render::RenderTexture::IsAssetPath("Textures/Screen.PlutoRenderTexture") &&
                !render::RenderTexture::IsAssetPath("Textures/Screen.png"),
            "Render texture paths must be recognized case-insensitively");
    Require(assets::Project::GetAssetTypeForReference("project://Textures/Screen.plutorendertexture") ==
                assets::ProjectAssetType::Texture,
            "Render textures must be offered wherever textures are");

    // Material slots and cameras share one instance per asset, whatever the
    // requested colour space or path spelling.
    auto *srgb = render::Texture::LoadFromFile(path.string().c_str(), render::TextureColorSpace::SRGB);
    const auto alternateSpelling = (directory / "." / "Monitor.plutorendertexture").string();
    auto *linear = render::Texture::LoadFromFile(alternateSpelling.c_str(), render::TextureColorSpace::Linear);
    auto *renderTexture = dynamic_cast<render::RenderTexture *>(srgb);
    Require(renderTexture && srgb == linear, "One render texture instance must back every reference");
    Require(renderTexture->GetWidth() == 320 && renderTexture->GetRgba8Pixels().empty(),
            "Render textures expose their size but no CPU pixels");

    const auto revision = renderTexture->GetContentRevision();
    renderTexture->SetDescriptor({.width = 320, .height = render::RenderTextureDescriptor::kMaxSize});
    Require(renderTexture->GetContentRevision() == revision, "An unchanged size must not invalidate materials");
    renderTexture->SetDescriptor({.width = 64, .height = 32});
    Require(renderTexture->GetContentRevision() != revision && renderTexture->GetHeight() == 32,
            "Resizing must invalidate sampling materials");
    std::filesystem::remove_all(directory);
}

void TextureCameras()
{
    render::RenderTexture monitor("Monitor.plutorendertexture", {.width = 256, .height = 128});
    Scene scene;
    auto *screenCamera = AddCamera(scene, CameraRenderType::Base);
    auto *securityCamera = AddCamera(scene, CameraRenderType::Base);
    securityCamera->SetMainCamera(true);
    securityCamera->SetTargetTexture(&monitor);
    auto *missingTarget = AddCamera(scene, CameraRenderType::Base);
    missingTarget->Deserialize({{"TargetTexture", PropertyType::String, "project://Missing.plutorendertexture"}});
    auto *offscreenOverlay = AddCamera(scene, CameraRenderType::Overlay);
    offscreenOverlay->SetTargetTexture(&monitor);

    const auto stack = ResolveCameraStack(scene);
    Require(stack.base == screenCamera, "A main camera with a target texture must not take the screen");
    Require(stack.overlays.empty(), "Texture cameras must never composite on screen");
    Require(stack.textureCameras == std::vector<CameraComponent *>{securityCamera, offscreenOverlay},
            "Texture cameras with a target must render offscreen, in hierarchy order");
    Require(missingTarget->RendersToTexture() &&
                missingTarget->GetTargetTextureAssetReference() == "project://Missing.plutorendertexture",
            "A missing target asset must stay referenced and keep its camera offscreen");

    const std::array commands{render::RenderCommand{}};
    RenderTextureViewBuilder builder;
    const auto views = builder.Build(scene, stack.textureCameras, commands);
    Require(views.size() == 2 && views[0].target == &monitor && views[0].view.commands.size() == 1,
            "Each texture camera must produce a view of its target");
    Require(views[0].view.shadowCommands.size() == commands.size() &&
                &views[0].view.shadowCommands[0] == &commands[0],
            "Render texture views must retain the scene shadow commands");
    const auto expected = securityCamera->GetCameraData(256, 128);
    Require(views[0].view.cameraData.projection == expected.projection, "Views must use the target texture's aspect");

    Scene textureOnly;
    AddCamera(textureOnly, CameraRenderType::Base)->SetTargetTexture(&monitor);
    const auto offscreenStack = ResolveCameraStack(textureOnly);
    Require(!offscreenStack && offscreenStack.textureCameras.size() == 1,
            "Texture cameras must render even when no camera draws to the screen");
}

void LightsFollowTagFilter()
{
    Scene scene;
    auto *weapon = scene.AddEntity(std::make_unique<Entity>());
    weapon->AddTag("Weapon");
    auto *weaponLamp = scene.AddEntity(std::make_unique<Entity>(), weapon);
    auto *weaponLight = weaponLamp->CreateComponent<LightComponent>();
    auto *world = scene.AddEntity(std::make_unique<Entity>());
    world->CreateComponent<LightComponent>();
    auto *sun = scene.AddEntity(std::make_unique<Entity>())->CreateComponent<LightComponent>();
    sun->SetLightType(LightType::Directional);
    sun->SetIntensity(3.0f);
    AddCamera(scene, CameraRenderType::Base);
    auto *overlay = AddCamera(scene, CameraRenderType::Overlay);
    overlay->SetTagFilter(CameraTagFilter({"Weapon"}, {}));
    const std::array commands{render::RenderCommand{.ownerEntity = world->GetID()},
                              render::RenderCommand{.ownerEntity = weapon->GetID()}};
    const auto stack = ResolveCameraStack(scene);

    CameraOverlayLayerBuilder builder;
    auto layer = builder.Build(scene, stack.overlays, commands, 64, 64).front();
    Require(!layer.lights && layer.shadowCommands.size() == 2,
            "By default overlays use every scene light and receive world shadows");

    overlay->SetFilterLightsByTags(true);
    layer = builder.Build(scene, stack.overlays, commands, 64, 64).front();
    Require(layer.lights && layer.lights->size() == 1 && (*layer.lights)[0] == &weaponLight->GetLight(),
            "Tag-filtered lighting must keep only lights on tagged entities (inherited by children)");
    Require(layer.shadowCommands.size() == 1 && &layer.shadowCommands[0] == &commands[1],
            "Tag-filtered lighting must limit shadow casters to the camera's own geometry");
    Require(render::BuildSceneLighting(layer.cameraData, &scene, *layer.lights).directionalIntensity == 0.0f &&
                render::BuildSceneLighting(layer.cameraData, &scene).directionalIntensity > 0.0f,
            "An untagged sun must not light a tag-filtered camera");

    Scene restoredScene;
    auto *restored = AddCamera(restoredScene, CameraRenderType::Overlay);
    restored->Deserialize(overlay->Serialize());
    Require(restored->FiltersLightsByTags(), "Tag-filtered lighting must round-trip");
}

void IgnoredTagsAlwaysExcludeLights()
{
    Scene scene;
    auto *ignoredRoot = scene.AddEntity(std::make_unique<Entity>());
    ignoredRoot->AddTag("Ignore");
    auto *sun = scene.AddEntity(std::make_unique<Entity>(), ignoredRoot)->CreateComponent<LightComponent>();
    sun->SetLightType(LightType::Directional);
    sun->SetIntensity(3.0f);
    auto *ignoredLamp = scene.AddEntity(std::make_unique<Entity>());
    ignoredLamp->AddTag("Ignore");
    ignoredLamp->AddTag("Subject");
    ignoredLamp->CreateComponent<LightComponent>()->SetLightType(LightType::Spot);
    auto *acceptedLamp = scene.AddEntity(std::make_unique<Entity>());
    auto *acceptedLight = acceptedLamp->CreateComponent<LightComponent>();
    auto *base = AddCamera(scene, CameraRenderType::Base);
    auto *overlay = AddCamera(scene, CameraRenderType::Overlay);
    auto *textureCamera = AddCamera(scene, CameraRenderType::Base);
    render::RenderTexture target("IgnoredLights.plutorendertexture", {.width = 64, .height = 64});
    textureCamera->SetTargetTexture(&target);
    for (auto *camera : {base, overlay, textureCamera})
    {
        camera->SetTagFilter(CameraTagFilter({"Subject"}, {"Ignore"}));
        Require(!camera->FiltersLightsByTags(), "The ignore-list regression must exercise default camera settings");
        const auto lights = CollectCameraLights(scene, *camera);
        Require(lights.size() == 1 && lights[0] == &acceptedLight->GetLight(),
                "Ignore tags must exclude direct and inherited tags without hiding untagged lights");
        Require(render::BuildSceneLighting(camera->GetCameraData(64, 64), &scene, lights).directionalIntensity == 0.0f,
                "An ignored sun must not be restored by lighting setup");
    }
    const std::array commands{render::RenderCommand{.ownerEntity = ignoredLamp->GetID()},
                              render::RenderCommand{.ownerEntity = acceptedLamp->GetID()}};
    const auto stack = ResolveCameraStack(scene);
    CameraOverlayLayerBuilder overlayBuilder;
    const auto layer = overlayBuilder.Build(scene, stack.overlays, commands, 64, 64).front();
    Require(layer.lights && layer.lights->size() == 1 && (*layer.lights)[0] == &acceptedLight->GetLight(),
            "Overlay views must pass their ignored-light list to the renderer");
    Require(layer.shadowCommands.size() == commands.size(),
            "Ignoring lights must not opt into restricting shadow casters by included tags");
    RenderTextureViewBuilder textureBuilder;
    const auto view = textureBuilder.Build(scene, stack.textureCameras, commands).front();
    Require(view.view.lights && view.view.lights->size() == 1 && (*view.view.lights)[0] == &acceptedLight->GetLight(),
            "Render texture views must pass their ignored-light list to the renderer");
    base->SetFilterLightsByTags(true);
    Require(CollectCameraLights(scene, *base).empty(), "Enabling include-tag lighting must preserve an empty result");
    acceptedLamp->AddTag("Subject");
    const auto included = CollectCameraLights(scene, *base);
    Require(included.size() == 1 && included[0] == &acceptedLight->GetLight(),
            "Ignore tags must take precedence over include tags for lights");
}

void EnvironmentFollowsCameraTags()
{
    Scene scene;
    auto *environment = scene.AddEntity(std::make_unique<Entity>());
    environment->CreateComponent<PhysicalSkyComponent>();
    environment->CreateComponent<VolumetricCloudComponent>();
    auto *water = scene.AddEntity(std::make_unique<Entity>(), environment);
    water->CreateComponent<OceanComponent>();
    auto *camera = AddCamera(scene, CameraRenderType::Base);
    camera->SetTagFilter(CameraTagFilter({"Weapon"}, {"Ignore"}));
    const auto data = camera->GetCameraData(64, 64);
    Require(data.tagFilter == &camera->GetTagFilter(), "Camera data must carry environment visibility");
    const render::BasicLighting lighting;
    Require(render::BuildSceneAtmosphere(&scene, lighting).size() == 2, "Unfiltered views must retain sky and clouds");
    Require(render::CollectRhiOceans(scene, lighting).size() == 1, "Unfiltered views must retain oceans");
    Require(render::BuildSceneAtmosphere(&scene, lighting, data.tagFilter).empty(), "Weapon camera must exclude untagged sky and clouds");
    Require(render::CollectRhiOceans(scene, lighting, data.tagFilter).empty(), "Weapon camera must exclude untagged oceans");
    environment->AddTag("Weapon");
    Require(render::BuildSceneAtmosphere(&scene, lighting, data.tagFilter).size() == 2, "Matching environment must render");
    Require(render::CollectRhiOceans(scene, lighting, data.tagFilter).size() == 1, "Ocean must inherit matching parent tags");
    environment->AddTag("Ignore");
    Require(render::BuildSceneAtmosphere(&scene, lighting, data.tagFilter).empty(), "Excluded environment tags must win");
    Require(render::CollectRhiOceans(scene, lighting, data.tagFilter).empty(), "Oceans must inherit excluded parent tags");
}

// WorldToViewport is ViewportToWorldRay run backwards: a point projects to where its ray comes from.
void WorldToViewportRoundTrip()
{
    Scene scene;
    auto *camera = AddCamera(scene, CameraRenderType::Base);
    camera->GetOwner()->SetLocalTransform(Transform{.position = {10.0f, 2.0f, -4.0f}});
    const auto ahead = camera->WorldToViewport({10.0f, 2.0f, -54.0f}, 1280, 720);
    Require(ahead && std::abs(ahead->x - 0.5f) < 1e-4f && std::abs(ahead->y - 0.5f) < 1e-4f && std::abs(ahead->z - 50.0f) < 1e-3f,
            "A point straight ahead projects to the viewport centre at its distance");
    const auto upperRight = camera->WorldToViewport({14.0f, 5.0f, -24.0f}, 1280, 720);
    Require(upperRight && upperRight->x > 0.5f && upperRight->y < 0.5f, "Right and up project right of centre and toward the top");
    Require(!camera->WorldToViewport({10.0f, 2.0f, 20.0f}, 1280, 720), "Points behind the camera do not project");
    // Back through the inverse view-projection, as the script bridge's ViewportToWorldRay does.
    const auto data = camera->GetCameraData(1280, 720);
    const auto inverse = glm::inverse(data.projection * data.view);
    auto nearPoint = inverse * glm::vec4(upperRight->x * 2 - 1, 1 - upperRight->y * 2, 1, 1);
    auto farPoint = inverse * glm::vec4(upperRight->x * 2 - 1, 1 - upperRight->y * 2, -1, 1);
    const glm::vec3 origin = glm::vec3(nearPoint) / nearPoint.w;
    const glm::vec3 ray = glm::normalize(glm::vec3(farPoint) / farPoint.w - origin);
    const glm::vec3 toPoint = glm::normalize(glm::vec3(14.0f, 5.0f, -24.0f) - origin);
    Require(glm::dot(ray, toPoint) > 0.99999f, "The viewport point's ray passes through the projected point");
}

int main()
{
    try
    {
        WorldToViewportRoundTrip();
        EnvironmentFollowsCameraTags();
        TagListsParseAndFormat();
        TagFilterInheritsAndExcludes();
        StackResolution();
        CommandFiltering();
        OverlayLayers();
        Serialization();
        RenderTextureAssets();
        TextureCameras();
        LightsFollowTagFilter();
        IgnoredTagsAlwaysExcludeLights();
        std::cout << "PASS: camera stack resolution, tag filtering, overlay layers and serialization\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
