#pragma once

// The frame's distant shadow lanes (SceneLightingParameters.slang distantTerrainShadow, distantCanopyShadow,
// distantShadowParameters and distantCanopySky; SunOcclusion.slang reads them). Kept apart from BasicRenderer so the fades are testable.

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/SunOcclusion.h"

#include <algorithm>

namespace PlutoGE::render
{
    struct DistantShadowLanes
    {
        // The terrain layer: grid origin x and z, extent (0: off), and the camera distance its shadow fades in from.
        glm::vec4 terrain{0.0f};
        // The canopy layer, the same way.
        glm::vec4 canopy{0.0f};
        // x the terrain fade's length, y the canopy fade's, z impostor ground shading (0..1), w 1 when the terrain layer
        // shadows surfaces (it may be bound only for the impostors' ground).
        glm::vec4 parameters{0.0f};
        // x how far the canopy dims sky light inside its trees' shadow reach (DistantShadowSettings::canopySkyOcclusion;
        // 0 without a canopy layer); y the terrain layer's texels per side (its shadow band is a tenth of a texel deep);
        // z how far the terrain hides the sky (DistantShadowSettings::terrainSkyOcclusion; 0 without its horizons);
        // w reserved.
        glm::vec4 canopySky{0.0f};

        [[nodiscard]] bool Active() const noexcept { return terrain.z > 0.0f || canopy.z > 0.0f; }
    };

    // Each layer takes over across the last quarter of the reach it continues: the sun's shadow distance for the
    // terrain, its trees' own shadow distance for the canopy. Distant shadows continue the directional light's shadows,
    // so a light without them, or without intensity, gets none. `terrain` and `canopy` are the uploaded layers' grids
    // (null when absent); `terrainHorizons` whether the terrain layer carries sky horizons (terrain sky occlusion).
    [[nodiscard]] inline DistantShadowLanes PackDistantShadowLanes(const BasicLighting &lighting,
                                                                   const SunOcclusionGrid *terrain,
                                                                   const SunOcclusionGrid *canopy, float canopyShadowReach,
                                                                   bool terrainHorizons = false)
    {
        DistantShadowLanes lanes;
        if (!lighting.shadowsEnabled || !(lighting.directionalIntensity > 0.0f))
            return lanes;
        const auto settings = lighting.distantShadows.Sanitized();
        // A shadow distance of 0 follows the camera's far plane: nothing lies beyond it.
        constexpr float kNever = 1.0e30f;
        const float shadowDistance = lighting.shadowDistance > 0.0f ? lighting.shadowDistance : kNever;
        const auto fadeStart = [](float reach) { return reach >= kNever ? kNever : 0.75f * std::max(reach, 0.0f); };
        const auto fadeLength = [](float reach) { return reach >= kNever ? 1.0f : std::max(0.25f * reach, 1.0f); };
        const bool groundShading = settings.impostorGroundShading > 0.0f;
        const bool skyOcclusion = terrainHorizons && settings.terrainSkyOcclusion > 0.0f;
        if (terrain && terrain->Valid() && (settings.terrain || groundShading || skyOcclusion))
        {
            lanes.terrain = {terrain->origin.x, terrain->origin.y, terrain->extent, fadeStart(shadowDistance)};
            lanes.parameters.x = fadeLength(shadowDistance);
            lanes.parameters.z = settings.impostorGroundShading;
            lanes.parameters.w = settings.terrain ? 1.0f : 0.0f;
            lanes.canopySky.y = static_cast<float>(terrain->resolution);
            lanes.canopySky.z = skyOcclusion ? settings.terrainSkyOcclusion : 0.0f;
        }
        if (canopy && canopy->Valid() && settings.canopy)
        {
            const float reach = std::min(std::max(canopyShadowReach, 0.0f), shadowDistance);
            lanes.canopy = {canopy->origin.x, canopy->origin.y, canopy->extent, fadeStart(reach)};
            lanes.parameters.y = fadeLength(reach);
            lanes.canopySky.x = settings.canopySkyOcclusion;
        }
        return lanes;
    }
}
