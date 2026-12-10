#include "RayTracedLighting.h"
#include "PlutoGE/render/BasicRenderer.h"

namespace PlutoGE::render
{
    RayTracedLighting PackRayTracedLighting(const BasicLighting &lighting)
    {
        RayTracedLighting packed;
        const float directionLength = glm::length(lighting.directionalDirection);
        // A Baked sun's bounce is already in the lightmaps and probes.
        if (lighting.directionalIntensity > 0.0f && directionLength > 1.e-6f && !lighting.bakedLighting.DirectionalBaked())
        {
            packed.sunDirectionIntensity = {-lighting.directionalDirection / directionLength, lighting.directionalIntensity};
            packed.sunColor = {lighting.directionalColor, lighting.shadowsEnabled ? 1.0f : 0.0f};
        }
        const auto add = [&](const BasicPointLight &light, glm::vec3 direction, float type, glm::vec2 cone)
        {
            const auto index = packed.localLightCount.x;
            if (index == PLUTO_RT_MAX_LOCAL_LIGHTS || light.intensity <= 0.0f || light.range <= 0.0f)
                return;
            packed.localPositionRange[index] = {light.position, light.range};
            // Hit shading has no profile table: the profile's mean keeps the bounce's energy.
            packed.localColorIntensity[index] = {light.color, light.UnshapedIntensity()};
            const float length = glm::length(direction);
            packed.localDirectionType[index] = {length > 1.e-6f ? direction / length : glm::vec3(0, -1, 0), type};
            packed.localCone[index] = {cone, 0.0f, 0.0f};
            ++packed.localLightCount.x;
        };
        for (const auto &light : lighting.pointLights) add(light, glm::vec3(0.0f), 0.0f, glm::vec2(0.0f));
        for (const auto &spot : lighting.spotLights) add(spot.light, spot.direction, 1.0f, spot.cone.Cosines());
        for (const auto &rect : lighting.rectLights) add(rect.light, rect.direction, 2.0f, glm::vec2(0.0f));
        return packed;
    }
}
