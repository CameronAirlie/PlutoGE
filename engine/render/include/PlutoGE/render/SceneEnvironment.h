#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/HeightFog.h"

#include <optional>

#include <span>
#include <vector>

namespace PlutoGE::scene
{
    class Scene;
    class CameraTagFilter;
    struct Light;
}

namespace PlutoGE::render
{
    // Shared scene lighting and atmosphere preparation for editor and built games.
    BasicLighting BuildSceneLighting(const CameraData &cameraData, const scene::Scene *scene);
    // Fills lighting.bakedLighting (all but the atlas texture, which the scene renderer uploads) from the scene's
    // Baked Lighting component and the directional light BuildSceneLighting chose. BuildSceneLighting calls it.
    void ResolveBakedLighting(BasicLighting &lighting, const scene::Scene *scene, const scene::Light *directional);
    // As above, but only `lights` illuminate the view (for tag-filtered cameras).
    // The scene still supplies sky and atmosphere.
    BasicLighting BuildSceneLighting(const CameraData &cameraData, const scene::Scene *scene,
                                     std::span<scene::Light *const> lights);
    // The scene's wind: the first enabled WindComponent on an active entity, or calm. BuildSceneLighting carries it
    // in BasicLighting::wind; other consumers (particles, cloth, audio) can read it directly.
    SceneWindSettings BuildSceneWind(const scene::Scene *scene);
    // The scene's weather: the first enabled WeatherComponent on an active entity, or dry. BuildSceneLighting carries
    // it in BasicLighting::weather.
    SceneWeatherSettings BuildSceneWeather(const scene::Scene *scene);
    // The scene's height fog: the first enabled HeightFogComponent on an active entity the filter accepts, or none.
    // BuildSceneAtmosphere packs it (PackHeightFogEffect) ahead of any camera fog, which it overrides.
    std::optional<HeightFogSettings> BuildSceneHeightFog(const scene::Scene *scene,
                                                         const scene::CameraTagFilter *filter = nullptr);
    // The scene's fog volumes: every enabled FogVolumeComponent on an active entity that draws something.
    // BuildSceneLighting carries them in BasicLighting::fogVolumes.
    std::vector<FogVolume> BuildSceneFogVolumes(const scene::Scene *scene);
    std::vector<BasicPostProcessEffect> BuildSceneAtmosphere(const scene::Scene *scene,
                                                           const BasicLighting &lighting,
                                                           const scene::CameraTagFilter *filter = nullptr);
}
