#pragma once

// Contact-hardening directional shadows (docs/CONTACT_HARDENING_SHADOWS.md, ShadowPenumbra.slang).

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/Camera.h"
#include "../engine/render/src/DirectionalShadowCascades.h"
#include "PlutoGE/render/GraphicsQuality.h"
#include "PlutoGE/scene/DirectionalShadowLighting.h"
#include "PlutoGE/scene/components/LightComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ContactHardeningChecks
{
    inline void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    inline constexpr const char *SourceAngleProperty = "Source Angle (degrees, 0 = Fixed Softness)";
}

// The light's Source Angle: new lights take the sun's, saved lights keep it, lights saved before it load the fixed
// softness they had, single-property updates leave it alone, and the quality ceiling can switch it off.
inline void CheckContactHardeningSettings()
{
    using namespace ContactHardeningChecks;
    using namespace PlutoGE;
    scene::LightComponent light;
    light.GetLight().type = scene::LightType::Directional;
    Require(std::abs(light.GetLight().directionalShadowSettings.sourceAngle - 0.53f) < 1e-6f,
            "A new directional light does not take the sun's source angle");

    auto saved = light.Serialize();
    Require(std::ranges::any_of(saved, [](const scene::Property &property) { return property.name == SourceAngleProperty; }),
            "Directional lights do not save their source angle");
    light.Deserialize({{SourceAngleProperty, scene::PropertyType::Float, "2.5"}});
    Require(std::abs(light.GetLight().directionalShadowSettings.sourceAngle - 2.5f) < 1e-6f, "Source angle does not load");
    light.Deserialize({{"Shadow Softness (0 = Hard Shadows)", scene::PropertyType::Float, "2"}});
    Require(std::abs(light.GetLight().directionalShadowSettings.sourceAngle - 2.5f) < 1e-6f,
            "A single-property update reset the source angle");
    light.Deserialize({{SourceAngleProperty, scene::PropertyType::Float, "90"}});
    Require(light.GetLight().directionalShadowSettings.sourceAngle == render::MaxShadowSourceAngle,
            "Source angle is not clamped");

    scene::LightComponent copy;
    copy.GetLight().type = scene::LightType::Directional;
    copy.Deserialize(saved);
    Require(std::abs(copy.GetLight().directionalShadowSettings.sourceAngle - 0.53f) < 1e-6f, "Source angle does not round-trip");

    std::erase_if(saved, [](const scene::Property &property) { return property.name == SourceAngleProperty; });
    scene::LightComponent legacy;
    legacy.GetLight().type = scene::LightType::Directional;
    legacy.Deserialize(saved);
    Require(legacy.GetLight().directionalShadowSettings.sourceAngle == 0.0f,
            "A light saved before source angles gained contact hardening");

    render::BasicLighting lighting;
    scene::ApplyDirectionalShadowSettings(lighting, light.GetLight().directionalShadowSettings);
    Require(lighting.shadowSourceAngle == render::MaxShadowSourceAngle, "Source angle does not reach the renderer");
    for (const auto preset : {render::GraphicsPreset::Low, render::GraphicsPreset::Medium, render::GraphicsPreset::High,
                              render::GraphicsPreset::Ultra})
    {
        auto capped = lighting;
        render::GraphicsQuality::FromPreset(preset).Apply(capped);
        const bool expected = preset == render::GraphicsPreset::High || preset == render::GraphicsPreset::Ultra;
        Require((capped.shadowSourceAngle > 0.0f) == expected, "Contact-hardening quality ceiling is wrong for a tier");
    }
    std::cout << "Contact-hardening settings passed\n";
}

// A quad leaning over a floor: its edge shadow runs from where it nearly touches the floor (the near end) to where it
// stands 1.5 units above it (the far end). With a source angle the far end's penumbra widens and the near end's keeps
// the softness width; without one both ends match. The search must also agree between the gather filter and the
// scalar reference, on virtual shadow maps and cascades.
template <class ReadPixels>
void CheckContactHardeningShadows(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace ContactHardeningChecks;
    using namespace PlutoGE::render;
    constexpr std::uint32_t Size = 256;
    Require(renderer.Resize(Size, Size), "Contact-hardening viewport resize failed");
    const std::array<BasicVertex, 4> floorVertices{{
        {{{-4, -4, 0}}, {{0, 0, 1}}, {{0, 0}}},
        {{{4, -4, 0}}, {{0, 0, 1}}, {{1, 0}}},
        {{{4, 4, 0}}, {{0, 0, 1}}, {{1, 1}}},
        {{{-4, 4, 0}}, {{0, 0, 1}}, {{0, 1}}},
    }};
    // Rising from 0.08 above the floor at y = -1.6 to 1.6 at y = 1.6; its shadow edge lies along x = 0.
    const glm::vec3 leanNormal = glm::normalize(glm::vec3(0, -1.52f, 3.2f));
    const std::array<BasicVertex, 4> leanVertices{{
        {{{-3, -1.6f, 0.08f}}, {{leanNormal.x, leanNormal.y, leanNormal.z}}, {{0, 0}}},
        {{{0, -1.6f, 0.08f}}, {{leanNormal.x, leanNormal.y, leanNormal.z}}, {{1, 0}}},
        {{{0, 1.6f, 1.6f}}, {{leanNormal.x, leanNormal.y, leanNormal.z}}, {{1, 1}}},
        {{{-3, 1.6f, 1.6f}}, {{leanNormal.x, leanNormal.y, leanNormal.z}}, {{0, 1}}},
    }};
    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    auto floorMesh = renderer.CreateMesh({floorVertices, indices});
    auto leanMesh = renderer.CreateMesh({leanVertices, indices});
    BasicDraw floor;
    floor.mesh = &floorMesh;
    floor.castsShadow = false;
    BasicDraw lean;
    lean.mesh = &leanMesh;
    lean.twoSided = true;
    lean.shadowBoundsCenter = {-1.5f, 0, 0.8f};
    lean.shadowBoundsRadius = 3;

    BasicLighting lighting;
    lighting.shadowsEnabled = true;
    lighting.shadowSoftness = 0; // A one-texel tent: the fixed baseline is sharp.
    lighting.shadowFilterEnabled = false;
    lighting.contactShadowLength = 0;
    lighting.shadowDistance = 8;
    lighting.shadowCasterDistance = 8;
    lighting.directionalDirection = {0, 0, -1};
    lighting.cameraPosition = {0, 0, 4};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0), glm::vec3(0, 1, 0));
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 100.0f, 0.1f);
    const auto render = [&](int frames)
    {
        for (int frame = 0; frame < frames; ++frame)
            renderer.Render(projection * lighting.view, lighting, std::span(&floor, 1), {}, std::span(&lean, 1),
                            PostProcessDebugView::DirectionalShadowMaskFiltered);
        return readPixels(renderer.GetColorTexture());
    };
    // Penumbra pixels across the edge on rows a quarter of the image above and below the centre: one row near each
    // end of the quad. Which is which depends on the readback's orientation, so callers compare the change at each.
    const auto widths = [&](const auto &pixels)
    {
        Require(pixels.size() == Size * Size * 4, "Contact-hardening readback size mismatch");
        std::array<int, 2> result{};
        for (int end = 0; end < 2; ++end)
        {
            const std::uint32_t row = end == 0 ? Size / 4 : 3 * Size / 4;
            for (std::uint32_t x = Size / 4; x < 3 * Size / 4; ++x)
            {
                const int value = static_cast<unsigned char>(pixels[(row * Size + x) * 4]);
                result[end] += value > 12 && value < 243;
            }
        }
        return result;
    };
    const auto checkReference = [&](const auto &gathered, const char *method)
    {
        lighting.geometryDiagnosticMode = GeometryDiagnosticMode::ReferenceDirectionalShadows;
        const auto scalar = render(1);
        lighting.geometryDiagnosticMode = GeometryDiagnosticMode::None;
        Require(scalar.size() == gathered.size(), "Contact-hardening reference readback size mismatch");
        for (std::size_t i = 0; i < scalar.size(); ++i)
            if (std::abs(int(static_cast<unsigned char>(gathered[i])) - int(static_cast<unsigned char>(scalar[i]))) > 1)
                throw std::runtime_error(std::string(method) + " contact-hardening gather differs from the scalar reference");
    };

    for (const auto method : {ShadowMethod::Virtual, ShadowMethod::Cascaded})
    {
        const char *name = method == ShadowMethod::Virtual ? "VSM" : "CSM";
        lighting.shadowMethod = method;
        if (method == ShadowMethod::Cascaded)
        {
            // One cascade fitted to the view, as RhiSceneRenderer fits them (Vulkan: the map's rows flip).
            lighting.shadowCascadeCount = 1;
            lighting.shadowResolution = 512;
            lighting.shadowFlipY = true;
            const CameraData camera{lighting.view, projection, 0.1f, 100.0f};
            const auto cascade = BuildDirectionalShadowProjection(camera, lighting, 0.1f, 6.0f, 6.0f,
                                                                  lighting.shadowResolution);
            lighting.shadowMatrices[0] = cascade.matrix;
            lighting.shadowCascadeMetrics[0] = {cascade.worldTexelSize, cascade.depthRange, 0.0f, 0.0f};
            lighting.shadowCascadeSplits[0] = 6.0f;
        }
        lighting.shadowSourceAngle = 0;
        const auto fixed = render(16);
        const auto fixedWidths = widths(fixed);
        lighting.shadowSourceAngle = 6;
        const auto hardened = render(16);
        const auto hardenedWidths = widths(hardened);
        std::cout << name << " contact hardening: penumbra pixels at the two ends " << fixedWidths[0] << ", "
                  << fixedWidths[1] << " fixed -> " << hardenedWidths[0] << ", " << hardenedWidths[1] << " at 6 degrees\n";
        // A floor pixel is 1.8 cm across. The fixed one-texel tent is a few millimetres wide (VSM) or about a pixel
        // (CSM) at both ends.
        Require(std::max(fixedWidths[0], fixedWidths[1]) <= 2, std::string(name) + " fixed softness is not sharp");
        Require(std::abs(fixedWidths[0] - fixedWidths[1]) <= 1,
                std::string(name) + " fixed softness differs between the quad's ends");
        // The rows cross the quad 0.30 m and 1.38 m above the floor: a 6 degree light's penumbra there is 3.1 cm
        // (1.7 pixels) and 14.5 cm (8 pixels) wide, of which the 12..243 band counts most.
        const int nearWidth = std::min(hardenedWidths[0], hardenedWidths[1]);
        const int farWidth = std::max(hardenedWidths[0], hardenedWidths[1]);
        Require(nearWidth <= 3, std::string(name) + " contact hardening widened the shadow where the quad nearly touches");
        Require(farWidth >= 5 && farWidth <= 10 && farWidth >= nearWidth + 3,
                std::string(name) + " contact hardening did not widen the far end's penumbra to the light's size");
        checkReference(hardened, name);
    }
    std::cout << "Contact-hardening shadows passed\n";
}
