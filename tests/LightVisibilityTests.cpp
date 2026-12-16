// CPU contracts of light visibility (docs/LIGHT_OCCLUSION.md): which lights take the light visibility mask's slots
// (SelectLightVisibilitySlots), the surfaces' id-to-slot table, and which scene lights a view shades and gives shadow
// maps (LocalLightSelector).
#include "lighting/LightVisibilitySlots.h"
#include "lighting/LocalLightPacking.h"
#include "lighting/LocalShadowAtlasLayout.h"
#include "PlutoGE/render/LocalLightSelection.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE::render;

namespace
{
    void Check(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    BasicPointLight Lamp(glm::vec3 position, float intensity = 4.0f)
    {
        BasicPointLight light;
        light.position = position;
        light.range = 20.0f;
        light.intensity = intensity;
        return light;
    }

    const LightVisibilitySlot *SlotFor(const std::vector<LightVisibilitySlot> &slots, std::uint32_t id)
    {
        const auto found = std::find_if(slots.begin(), slots.end(), [&](const auto &slot) { return slot.id == id; });
        return found == slots.end() ? nullptr : &*found;
    }

    void CheckSlots()
    {
        BasicLighting lighting;
        lighting.shadowsEnabled = true;
        lighting.cameraPosition = {0.0f, 1.0f, 0.0f};
        lighting.directionalIntensity = 3.0f;
        lighting.directionalDirection = {0.0f, -1.0f, 0.0f};
        lighting.contactShadowLength = 0.25f;
        const LocalShadowMapFlags noMaps{};

        // Contact: the directional light first, with its id and the direction towards it.
        auto slots = SelectLightVisibilitySlots(lighting, {}, noMaps);
        Check(slots.size() == 1 && slots[0].kind == LightVisibilitySlot::Kind::Directional &&
                  slots[0].id == PLUTO_LIGHT_VISIBILITY_DIRECTIONAL && slots[0].vector == glm::vec3(0.0f, 1.0f, 0.0f) &&
                  !slots[0].traced,
              "The directional light did not take the first contact slot");

        // Local contact lights: brightest at the camera first, within the budget, only around the camera.
        lighting.pointLights = {Lamp({8.0f, 1.0f, 0.0f}), Lamp({1.0f, 1.0f, 0.0f}), Lamp({3.0f, 1.0f, 0.0f}),
                                Lamp({2.0f, 1.0f, 0.0f})};
        for (auto &light : lighting.pointLights) light.contactShadowLength = 0.4f;
        lighting.pointLights[0].range = 5.0f; // the camera is outside its range
        slots = SelectLightVisibilitySlots(lighting, {.contactLights = 3, .tracedLights = 0}, noMaps);
        Check(slots.size() == 3 && slots[1].id == 1 && slots[2].id == 3,
              "Contact slots were not the brightest local lights around the camera");

        // Traced: lights without a shadow map that opted in, brightest first, within the budget; a light that also has
        // contact shares its slot.
        for (auto &light : lighting.pointLights) light.contactShadowLength = 0.0f;
        lighting.pointLights[1].contactShadowLength = 0.4f;
        lighting.pointLights[0].range = 20.0f;
        LocalShadowMapFlags maps{};
        maps[3] = true; // light 3 has a shadow map
        lighting.pointLights[2].tracedShadows = true;
        lighting.pointLights.push_back(Lamp({0.0f, 1.0f, 2.0f}));
        lighting.pointLights[4].tracedShadows = false;
        slots = SelectLightVisibilitySlots(lighting, {.contactLights = 3, .tracedLights = 2}, maps);
        Check(SlotFor(slots, 1) && SlotFor(slots, 1)->traced && SlotFor(slots, 1)->contactLength > 0.0f,
              "A light with contact and traced shadows did not share one slot");
        Check(SlotFor(slots, 2) && SlotFor(slots, 2)->traced, "The next brightest traced light got no slot");
        Check(!SlotFor(slots, 0), "The traced budget was exceeded");
        Check(!SlotFor(slots, 3), "A light with a shadow map was traced");
        Check(!SlotFor(slots, 4), "A light that opted out of traced shadows was traced");
        Check(slots.size() == 3, "Slots were duplicated");

        // Never more slots than the mask holds.
        lighting.pointLights.assign(16, Lamp({0.0f, 1.0f, 3.0f}));
        lighting.spotLights.assign(16, BasicLighting::SpotLight{Lamp({0.0f, 1.0f, -3.0f})});
        slots = SelectLightVisibilitySlots(lighting, {.contactLights = 3, .tracedLights = 32}, noMaps);
        Check(slots.size() == PLUTO_LIGHT_VISIBILITY_SLOTS, "The mask's slot count was exceeded");

        // Rectangles jitter over half their smaller side; spots and points over their emitter radius.
        lighting.pointLights.clear();
        lighting.spotLights.clear();
        BasicRectLight rect;
        rect.light = Lamp({0.0f, 2.0f, 0.0f});
        rect.width = 2.0f;
        rect.height = 0.5f;
        lighting.rectLights = {rect};
        slots = SelectLightVisibilitySlots(lighting, {.contactLights = 1, .tracedLights = 1}, noMaps);
        Check(SlotFor(slots, 0) && SlotFor(slots, 0)->sourceRadius == 0.25f, "A rectangle's traced extent was wrong");

        // The id table: slot + 1 at [id / 4][id % 4], zero for lights without one.
        const auto table = MakeLightVisibilitySlotTable(slots);
        Check(table[PLUTO_LIGHT_VISIBILITY_DIRECTIONAL / 4][PLUTO_LIGHT_VISIBILITY_DIRECTIONAL % 4] == 1 &&
                  table[0][0] == 2 && table[0][1] == 0,
              "The light id to slot table was wrong");

        // Shadows off: nothing.
        lighting.shadowsEnabled = false;
        Check(SelectLightVisibilitySlots(lighting, {.contactLights = 3, .tracedLights = 8}, noMaps).empty(),
              "Slots were chosen with shadows off");
    }

    std::vector<LocalLightCandidate> Row(std::size_t count, float spacing, bool castsShadows)
    {
        std::vector<LocalLightCandidate> lights;
        for (std::size_t i = 0; i < count; ++i)
            lights.push_back({.key = 100 + i, .type = LocalLightCandidate::Type::Point,
                              .position = {0.0f, 1.0f, -2.0f - spacing * float(i)}, .range = 10.0f, .intensity = 10.0f,
                              .castsShadows = castsShadows});
        return lights;
    }

    void CheckSelection()
    {
        const glm::vec3 camera{0.0f, 1.0f, 0.0f};
        const glm::mat4 viewProjection = glm::perspective(glm::radians(60.0f), 1.5f, 0.1f, 500.0f) *
                                         glm::lookAt(camera, glm::vec3(0.0f, 1.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        // More lights than the renderer shades, in scene order farthest first: the nearest 16 come first, the nearest
        // four casters leading.
        auto lights = Row(20, 3.0f, true);
        std::reverse(lights.begin(), lights.end());
        LocalLightSelector selector;
        auto order = selector.Order(lights, camera, viewProjection);
        Check(order.size() == lights.size(), "The selector dropped or duplicated lights");
        for (std::size_t i = 0; i < 16; ++i)
            Check(lights[order[i]].key < 116, "A far light was shaded before a near one");
        for (std::size_t i = 0; i < 4; ++i)
            Check(lights[order[i]].key < 104, "The shadow maps did not go to the nearest casters");

        // Hysteresis: a newcomer slightly brighter than a shaded light does not displace it; a much brighter one does.
        LocalLightSelector held;
        auto pair = Row(2, 0.0f, true);
        pair[0].position = {0.0f, 1.0f, -5.0f};
        pair[1].position = {0.0f, 1.0f, -5.0f};
        pair[1].intensity = 0.0f; // not yet lit
        const LocalLightSelectionBudget oneShadow{.points = 16, .spots = 16, .total = 32, .pointShadows = 1, .spotShadows = 1};
        order = held.Order(pair, camera, viewProjection, oneShadow);
        Check(pair[order[0]].key == 100, "The only lit caster did not get the shadow map");
        pair[1].intensity = 10.0f * 1.3f; // brighter, within ShadowRetainedBonus
        order = held.Order(pair, camera, viewProjection, oneShadow);
        Check(pair[order[0]].key == 100, "A shadow map moved to a light only slightly brighter");
        pair[1].intensity = 10.0f * 2.0f;
        order = held.Order(pair, camera, viewProjection, oneShadow);
        Check(pair[order[0]].key == 101, "A shadow map stayed with a light much dimmer than another");

        // Shaded lights keep their relative order as their scores change, so shadow maps keep their rows.
        LocalLightSelector stable;
        auto four = Row(4, 2.0f, true);
        order = stable.Order(four, camera, viewProjection);
        std::reverse(four.begin(), four.end());
        for (std::size_t i = 0; i < four.size(); ++i) four[i].position = {0.0f, 1.0f, -2.0f - 2.0f * float(i)};
        const auto reordered = stable.Order(four, camera, viewProjection);
        for (std::size_t i = 0; i < four.size(); ++i)
            Check(four[reordered[i]].key == 100 + i, "Shaded lights were reordered as their scores changed");

        // A light whose range lies outside the view ranks behind one in view, however near.
        LocalLightSelector framed;
        std::vector<LocalLightCandidate> sides{
            {.key = 1, .position = {0.0f, 1.0f, 10.0f}, .range = 3.0f, .intensity = 10.0f, .castsShadows = true},
            {.key = 2, .position = {0.0f, 1.0f, -20.0f}, .range = 30.0f, .intensity = 10.0f, .castsShadows = true}};
        const LocalLightSelectionBudget single{.points = 1, .spots = 0, .total = 1, .pointShadows = 1, .spotShadows = 0};
        order = framed.Order(sides, camera, viewProjection, single);
        Check(sides[order[0]].key == 2, "A light behind the camera outranked one lighting the view");
        // Left out behind the camera, it misses nothing on screen: it is not counted as dropped.
        Check(framed.DroppedCount() == 0 && !framed.ReachesView(0) && framed.ReachesView(1),
              "A light out of view was counted as over budget");
        // Range decides: the same light reaching back into the view is.
        sides[0].range = 20.0f;
        sides[0].intensity = 1.0f;
        order = framed.Order(sides, camera, viewProjection, single);
        Check(sides[order[0]].key == 2 && framed.DroppedCount() == 1 && framed.ReachesView(0),
              "A light reaching the view past the budget was not counted");

        // Types keep their sequence: points, spots, rectangles.
        LocalLightSelector types;
        std::vector<LocalLightCandidate> mixed{
            {.key = 1, .type = LocalLightCandidate::Type::Rect, .position = {0, 1, -3}, .range = 10, .intensity = 10},
            {.key = 2, .type = LocalLightCandidate::Type::Spot, .position = {0, 1, -3}, .range = 10, .intensity = 10},
            {.key = 3, .type = LocalLightCandidate::Type::Point, .position = {0, 1, -3}, .range = 10, .intensity = 10}};
        order = types.Order(mixed, camera, viewProjection);
        Check(mixed[order[0]].key == 3 && mixed[order[1]].key == 2 && mixed[order[2]].key == 1,
              "Light types were interleaved");

        // The budget goes to the most important lights of any type: two bright near spots beat three dim far points.
        LocalLightSelector shared;
        std::vector<LocalLightCandidate> contest{
            {.key = 1, .type = LocalLightCandidate::Type::Point, .position = {0, 1, -40}, .range = 50, .intensity = 1},
            {.key = 2, .type = LocalLightCandidate::Type::Point, .position = {2, 1, -40}, .range = 50, .intensity = 1},
            {.key = 3, .type = LocalLightCandidate::Type::Point, .position = {-2, 1, -40}, .range = 50, .intensity = 1},
            {.key = 4, .type = LocalLightCandidate::Type::Spot, .position = {0, 1, -3}, .range = 10, .intensity = 10},
            {.key = 5, .type = LocalLightCandidate::Type::Spot, .position = {1, 1, -3}, .range = 10, .intensity = 10}};
        const LocalLightSelectionBudget two{.points = 256, .spots = 256, .total = 2, .pointShadows = 0, .spotShadows = 0};
        order = shared.Order(contest, camera, viewProjection, two);
        Check(order.size() == contest.size(), "The cross-type selection dropped or duplicated lights");
        const auto counts = shared.ShadedCounts();
        Check(counts[0] == 0 && counts[1] == 2 && counts[2] == 0, "Points took the budget from brighter spots");
        Check(shared.DroppedCount() == 3, "Lights past the budget were not counted as dropped");
    }

    // Packing follows the selector's counts, and the frame subset holds the lights brightest at the camera.
    void CheckPacking()
    {
        BasicLighting lighting;
        lighting.cameraPosition = {0.0f, 0.0f, 0.0f};
        for (int index = 0; index < 300; ++index)
        {
            BasicPointLight light;
            light.position = {0.0f, 0.0f, -2.0f - float(index)};
            light.range = 1.0f;
            light.intensity = 10.0f;
            lighting.pointLights.push_back(light);
        }
        BasicLighting::SpotLight spot;
        spot.light.position = {0.0f, 0.0f, -0.5f};
        spot.light.range = 4.0f; // holds the camera
        spot.light.intensity = 0.1f;
        lighting.spotLights.push_back(spot);
        auto counts = PackLocalLightCounts(lighting);
        Check(counts.points == PLUTO_MAX_LOCAL_LIGHTS && counts.spots == 0, "List-order packing did not fill the budget");
        Check(DroppedLocalLights(lighting) == 301 - PLUTO_MAX_LOCAL_LIGHTS, "List-order drops were not counted");

        lighting.shadedLocalLights = {100, 1, 0};
        counts = PackLocalLightCounts(lighting);
        Check(counts.points == 100 && counts.spots == 1 && counts.rects == 0, "Packing ignored the selector's counts");
        Check(DroppedLocalLights(lighting) == 0, "A selector's unlit tail was counted as dropped");

        const auto frame = SelectFrameLocalLights(lighting);
        Check(frame.count == PLUTO_FRAME_LOCAL_LIGHTS, "The frame subset was not filled");
        Check(std::is_sorted(frame.ids.begin(), frame.ids.end()), "The frame subset is not in id order");
        // The spot (id 100) holds the camera, so it is in; then the 31 nearest points (ids 0 to 30).
        Check(frame.ids.back() == 100, "The light around the camera missed the frame subset");
        for (std::size_t slot = 0; slot + 1 < frame.count; ++slot)
            Check(frame.ids[slot] == slot, "The frame subset did not hold the nearest lights");
        std::size_t visited = 0;
        ForEachFrameLocalLight(lighting, frame, [&](const BasicPointLight &, std::uint32_t slot, std::uint32_t id,
                                                    PackedLocalLightType type, std::size_t)
        {
            Check(slot == visited++ && id == frame.ids[slot], "Frame lights were visited out of order");
            Check((type == PackedLocalLightType::Spot) == (id == 100), "A frame light had the wrong type");
        });
        Check(visited == PLUTO_FRAME_LOCAL_LIGHTS, "Not every frame light was visited");
    }

    // The local shadow atlas plan: tiles never overlap, the most important keep full-size faces, and nothing is
    // silently lost.
    void CheckLocalShadowLayout()
    {
        using namespace PlutoGE::render;
        const auto overlapFree = [](const std::vector<std::uint8_t> &points, const LocalShadowLayout &layout)
        {
            std::array<int, PLUTO_LOCAL_SHADOW_GRID_X * PLUTO_LOCAL_SHADOW_GRID_Y> owner;
            owner.fill(-1);
            for (std::size_t index = 0; index < layout.tiles.size(); ++index)
            {
                const auto &tile = layout.tiles[index];
                if (!tile.Valid()) continue;
                const int face = tile.full ? 2 : 1, width = points[index] ? 6 * face : face;
                for (int y = tile.cellY; y < tile.cellY + face; ++y)
                    for (int x = tile.cellX; x < tile.cellX + width; ++x)
                    {
                        if (x >= PLUTO_LOCAL_SHADOW_GRID_X || y >= PLUTO_LOCAL_SHADOW_GRID_Y) return false;
                        auto &cell = owner[std::size_t(y * PLUTO_LOCAL_SHADOW_GRID_X + x)];
                        if (cell >= 0) return false;
                        cell = int(index);
                    }
            }
            return true;
        };
        // Four points: the whole atlas at full size, as the old fixed layout had it.
        std::vector<std::uint8_t> four(4, 1);
        auto layout = PlanLocalShadowTiles(four);
        Check(layout.full == 4 && layout.half == 0 && layout.dropped == 0, "Four point lights keep full-size cubes");
        Check(overlapFree(four, layout), "Four point cubes overlap");
        // Eight points: the most important stay full, the rest go half size.
        std::vector<std::uint8_t> eight(8, 1);
        layout = PlanLocalShadowTiles(eight);
        Check(layout.dropped == 0 && layout.full == 2 && layout.half == 6, "Eight point lights share the atlas 2 full + 6 half");
        Check(layout.tiles[0].full && !layout.tiles[7].full, "The most important point light lost its full-size cube first");
        Check(overlapFree(eight, layout), "Eight point cubes overlap");
        // Mixed points and spots, then more than the atlas holds: the least important go without and are counted.
        std::vector<std::uint8_t> mixed{1, 0, 1, 0, 0, 1, 0, 1, 0, 0};
        layout = PlanLocalShadowTiles(mixed);
        Check(layout.dropped == 0 && overlapFree(mixed, layout), "Mixed point and spot shadows did not pack");
        std::vector<std::uint8_t> crowded(20, 1);
        layout = PlanLocalShadowTiles(crowded);
        Check(layout.dropped == 4 && layout.full + layout.half == 16, "Twenty point lights did not keep 16 and drop 4");
        Check(!layout.tiles[19].Valid() && layout.tiles[0].Valid(), "The least important point light kept its shadow");
        Check(overlapFree(crowded, layout), "Sixteen half-size point cubes overlap");
        // The tile code BasicLit.slang decodes.
        LocalShadowTile tile{3, 2, true};
        Check(tile.Code() == float(2 * PLUTO_LOCAL_SHADOW_GRID_X + 3 + PLUTO_LOCAL_SHADOW_FULL_TILE), "Tile code layout changed");
        Check(tile.FaceX(1, 256) == 3 * 256 + 512 && tile.FaceY(256) == 512 && tile.FaceSize(256) == 512, "Tile face placement");
    }
}

int main()
{
    try
    {
        CheckSlots();
        CheckSelection();
        CheckPacking();
        CheckLocalShadowLayout();
        std::cout << "PASS: light visibility slots, id table and local light selection\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
