#pragma once

#include <span>

namespace PlutoGE::assets
{
    class AssetManager;
}

namespace PlutoGE::scene
{
    class Entity;
    class Scene;
}

namespace PlutoGE::ui
{
    struct EntityPresetContext
    {
        scene::Scene &scene;
        scene::Entity *parent = nullptr; // Null creates a scene root.
        assets::AssetManager &assets;
        bool sceneHasCamera = false; // The first camera becomes the main camera.
    };

    // An entry in the hierarchy's Create menu. `create` runs inside an undoable
    // scene edit and returns the new root entity (null on failure).
    struct EntityPresetDefinition
    {
        const char *menuLabel;
        const char *editLabel;
        bool separatorBefore;
        scene::Entity *(*create)(const EntityPresetContext &context);
        // New scene roots appear where the user is looking. World-level objects (sky, terrain, ocean, sun)
        // keep their authored position instead.
        bool placeInView = true;
        // Submenu the preset is listed in; null lists it at the top of the Create menu. Submenus appear in the
        // order their first preset does.
        const char *category = nullptr;
        const char *tooltip = nullptr;
    };

    // Menu order. Add a preset by appending a definition in HierarchyEntityPresets.cpp.
    [[nodiscard]] std::span<const EntityPresetDefinition> GetEntityPresets();
    // The "Empty Entity" preset, also used by the hierarchy's create shortcuts.
    [[nodiscard]] const EntityPresetDefinition &GetEmptyEntityPreset();

    [[nodiscard]] bool SceneHasAnyCamera(const scene::Scene &scene);
}
