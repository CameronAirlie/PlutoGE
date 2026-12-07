#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace PlutoGE::render
{
    // Ground cover the terrain stands in for where the cover itself is not drawn: one detail grass layer
    // (docs/DETAIL_GRASS.md, "Past the draw distance"). The grass thins and shrinks away toward its draw distance; from
    // there on the terrain takes the grass's average colour, roughness and root shade, so the ground keeps the colour
    // the grass gave it. Placement mirrors the grass's own (DetailGrassGenerate.slang), so the cover continues the field.
    inline constexpr std::size_t kMaxTerrainGroundCover = 4;

    struct TerrainGroundCover
    {
        int terrainLayer = -1;          // whose painted weight is the density; -1 grows everywhere
        std::uint32_t excludedLayers = 0; // a bit per terrain layer whose painted weight keeps it away (streets)
        float weightThreshold = 0.2f;   // weight below which nothing grows; above it the cover ramps to full
        float maxSlopeDegrees = 45.0f;  // steeper ground thins out to nothing over the last 10 degrees
        float minAltitude = -10000.0f, maxAltitude = 10000.0f, altitudeFade = 4.0f; // world height band
        float clustering = 0.0f;        // share of bare patches
        float patchSize = 9.0f;         // metres across a colour (and bare) patch
        std::uint32_t seed = 1;         // the grass's seed: the same patches as the clumps
        glm::vec3 color{0.24f, 0.36f, 0.09f}; // linear albedo of healthy grass
        glm::vec3 dryColor{0.48f, 0.43f, 0.20f};
        float dryAmount = 0.25f;
        // How thickly the blades cover the ground where the grass grows in full, as optical depths: blade area per
        // square metre of ground seen from the side (looking along the ground) and from straight above. Seen at an
        // elevation a over the ground the grass hides 1 - exp(-(side * cot(a) + top)) of it: from low down even sparse
        // grass hides the soil, from above the soil shows between the clumps.
        float sideDepth = 1.0f;
        float topDepth = 0.5f;
        float groundTint = 0.6f;        // the blades' root tint toward the ground colour
        float occlusion = 1.0f;         // the grass's mean ambient occlusion (its roots' shade)
        float roughness = 0.6f;
        float drawDistance = 70.0f;     // metres: the cover fades in over the last fifth of this, as the grass fades out

        bool operator==(const TerrainGroundCover &) const = default;
    };

    // Elevation (degrees over the ground) bakes assume for distant ground: far terrain is seen at low angles.
    inline constexpr float kTerrainGroundCoverBakeElevation = 5.0f;
    // The elevation's sine is held above this, so ground seen edge-on stays finite (TerrainLayers.slang mirrors it).
    inline constexpr float kTerrainGroundCoverMinSine = 0.02f;

    // The share of the ground the blades hide where `cover` grows in full, seen at an elevation with this sine.
    float TerrainGroundCoverOpacity(const TerrainGroundCover &cover, float elevationSine);

    // The share of the ground `cover` hides at a point seen at `elevationDegrees` over it, averaged over its patches
    // (no noise): for bakes that see the ground from far away. `layerWeights` are the terrain's painted weights,
    // `normalY` the ground normal's vertical component and `height` the world height.
    float TerrainGroundCoverShare(const TerrainGroundCover &cover, std::span<const float> layerWeights, float normalY, float height,
                                  float elevationDegrees = kTerrainGroundCoverBakeElevation);
    // `ground` (linear albedo) seen from far away with every cover laid over it in order (each hides its share of
    // what lies beneath), with the covers' average colours.
    glm::vec3 ApplyTerrainGroundCover(glm::vec3 ground, std::span<const TerrainGroundCover> covers, std::span<const float> layerWeights,
                                      float normalY, float height, float elevationDegrees = kTerrainGroundCoverBakeElevation);
}
