#pragma once

#include "PlutoGE/render/RayTracingConfig.h"

#include <glm/glm.hpp>

#include <array>

namespace PlutoGE::render
{
    struct BasicLighting;

    // The lights hardware ray hits are shaded by (RayTracedHitShading.slang, which mirrors this as its RayTracedLighting
    // constant buffer): the directional light, shadowed by a ray when the scene casts shadows, and up to
    // PLUTO_RT_MAX_LOCAL_LIGHTS local lights, unshadowed. Shared by every pass that shades traced hits.
    struct alignas(16) RayTracedLighting
    {
        glm::vec4 sunDirectionIntensity{0.0f}; // xyz towards the light, w illuminance
        glm::vec4 sunColor{0.0f};              // rgb colour, w 1 when shadowed by rays
        glm::uvec4 localLightCount{0u};        // x count
        std::array<glm::vec4, PLUTO_RT_MAX_LOCAL_LIGHTS> localPositionRange{};
        std::array<glm::vec4, PLUTO_RT_MAX_LOCAL_LIGHTS> localColorIntensity{};
        std::array<glm::vec4, PLUTO_RT_MAX_LOCAL_LIGHTS> localDirectionType{};
        std::array<glm::vec4, PLUTO_RT_MAX_LOCAL_LIGHTS> localCone{};
    };

    // `lighting`'s lights for hit shading. A Baked sun is left out (its bounce is already in lightmaps and probes),
    // and local lights past the limit are dropped. The sun's intensity is without clouds: hits take the clouds over them.
    [[nodiscard]] RayTracedLighting PackRayTracedLighting(const BasicLighting &lighting);
}
