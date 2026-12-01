#pragma once

namespace PlutoGE::scene
{
    class Scene;
    class Entity;

    // Moves fog saved on a camera before fog became a scene component (its preset's or its own legacy Volumetric Fog
    // post-process effect, CameraComponent::GetLegacyHeightFog) onto a new "Height Fog" entity, when the scene has no
    // HeightFogComponent: the main camera's fog, else the first camera's. The entity stands at the fog's old Height
    // Offset (the component's base height is its entity's height). Returns the new entity, or null when there was
    // nothing to move. The editor runs it as scenes open; the scene then needs saving.
    Entity *MigrateLegacyCameraFog(Scene &scene);
}
