#pragma once
// Surface cache card capture on the device (docs/dev/surface-cache-plan.md, step 2; surfacecache/SurfaceCacheScene):
// a cube's six cards hold its albedo and outward normals, an emissive quad's card its emission, a textured quad's card
// its texture, a static scene captures nothing more, and a material change captures again.
#include "GlobalIlluminationRenderingChecks.h"
#include "PlutoGE/render/SurfaceCacheConfig.h"
#include "surfacecache/SurfaceCacheScene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

inline void CheckSurfaceCacheCapture(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                                     const PlutoGE::render::SurfaceCacheScene::Shaders &shaders,
                                     const std::function<std::vector<std::byte>(PlutoGE::render::rhi::TextureHandle)> &readRgba8)
{
    using namespace PlutoGE::render;
    using GlobalIlluminationChecks::MakeCube;
    using GlobalIlluminationChecks::MakeQuad;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error("Surface cache: " + message);
    };

    SurfaceCacheScene::Settings settings;
    settings.residency.atlasSize = 256;
    settings.minimumRadius = 0.0f;
    SurfaceCacheScene scene;
    require(scene.Initialize(device, shaders, settings), "the scene could not be created");

    // A 2-unit cube at the origin (MakeCube spans -0.5..0.5), dull red.
    auto cubeMesh = MakeCube(renderer);
    BasicDraw cube{.mesh = &cubeMesh};
    cube.model = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
    cube.localBoundsMin = glm::vec3(-0.5f);
    cube.localBoundsMax = glm::vec3(0.5f);
    cube.baseColor = {0.8f, 0.1f, 0.1f, 1.0f};
    // An emissive floor quad to the side, green.
    auto quadMesh = MakeQuad(renderer, {0, 0, 0}, {1, 0, 0}, {0, 0, -1});
    BasicDraw glow{.mesh = &quadMesh};
    glow.model = glm::translate(glm::mat4(1.0f), {6.0f, 0.0f, 0.0f});
    glow.localBoundsMin = {-1.0f, 0.0f, -1.0f};
    glow.localBoundsMax = {1.0f, 0.0f, 1.0f};
    glow.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    glow.emission = {0.0f, 2.0f, 0.0f};
    // A textured floor quad: green on its left half, blue on its right (four texels, so each half has a texel the
    // repeating filter never blends with the other colour).
    const std::array<std::uint8_t, 16> texels{0, 255, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255};
    rhi::TextureDescriptor textureDescriptor{4, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "Surface cache test texture"};
    textureDescriptor.mipLevels = 1;
    rhi::Texture texture(device, device.CreateTexture(textureDescriptor, std::as_bytes(std::span(texels))));
    BasicDraw textured = glow;
    textured.model = glm::translate(glm::mat4(1.0f), {-6.0f, 0.0f, 0.0f});
    textured.emission = glm::vec3(0.0f);
    textured.baseColor = glm::vec4(1.0f);
    textured.baseColorTexture = texture.Get();

    auto &commands = device.GetImmediateContext();
    const auto update = [&](std::span<const BasicDraw> draws)
    {
        commands.BeginFrame();
        scene.Update(commands, draws, glm::vec3(0.0f, 0.0f, 10.0f));
        commands.Submit();
        return scene.FrameStats();
    };
    std::array draws{cube, glow, textured};
    const auto first = update(draws);
    require(first.objects == 3 && first.resident == 3, "three objects resident, got " + std::to_string(first.resident));
    // Cube: six 16 x 16 cards; quads: their two flat faces only (the edges are a hundredth of a unit thick).
    require(first.capturedCards == 10, "ten cards captured, got " + std::to_string(first.capturedCards));

    const auto size = settings.residency.atlasSize;
    const auto albedo = readRgba8(scene.Albedo()), normal = readRgba8(scene.Normal()), emission = readRgba8(scene.Emission());
    require(albedo.size() == std::size_t(size) * size * 4, "albedo readback");
    const auto texel = [&](const std::vector<std::byte> &layer, const AtlasRect &card, float u, float v)
    {
        const auto x = card.x + std::uint32_t(u * float(card.width - PLUTO_SURFACE_CACHE_CARD_PADDING));
        const auto y = card.y + std::uint32_t(v * float(card.height - PLUTO_SURFACE_CACHE_CARD_PADDING));
        const auto offset = (std::size_t(y) * size + x) * 4;
        return glm::ivec4(int(layer[offset]), int(layer[offset + 1]), int(layer[offset + 2]), int(layer[offset + 3]));
    };
    const auto near = [](glm::ivec4 a, glm::ivec4 b, int tolerance) {
        return std::abs(a.x - b.x) <= tolerance && std::abs(a.y - b.y) <= tolerance && std::abs(a.z - b.z) <= tolerance &&
               std::abs(a.w - b.w) <= tolerance;
    };
    const auto *cubeCards = scene.Residency().Find(scene.Objects()[0].key);
    require(cubeCards && scene.Objects()[0].draw == 0, "the cube is the nearest object");
    // sRGB(0.8) = 231, sRGB(0.1) = 89.
    const glm::ivec4 red{231, 89, 89, 255};
    for (int face = 0; face < PLUTO_SURFACE_CACHE_FACES; ++face)
    {
        const auto &card = cubeCards->cards[face];
        require(card.width == 16 && card.height == 16, "cube cards are 16 texels");
        const auto colour = texel(albedo, card, 0.5f, 0.5f);
        require(near(colour, red, 3), "cube face " + std::to_string(face) + " albedo (" + std::to_string(colour.x) + ", " +
                                          std::to_string(colour.y) + ", " + std::to_string(colour.z) + ")");
        // The card of face f sees the cube's side facing f: its normal points along the face's axis and sign.
        glm::ivec4 expected{128, 128, 128, 255};
        expected[face / 2] = face % 2 == 0 ? 255 : 0;
        const auto stored = texel(normal, card, 0.5f, 0.5f);
        require(near(stored, expected, 2), "cube face " + std::to_string(face) + " normal (" + std::to_string(stored.x) + ", " +
                                               std::to_string(stored.y) + ", " + std::to_string(stored.z) + ")");
        // The padding row and column stay empty.
        const auto padding = texel(albedo, card, float(card.width - 1) / float(card.width - PLUTO_SURFACE_CACHE_CARD_PADDING), 0.5f);
        require(padding.w == 0, "padding stays empty");
    }

    // The emissive quad: green RGBM that decodes to 2.
    for (const auto &object : scene.Objects())
    {
        const auto *cards = scene.Residency().Find(object.key);
        if (object.draw == 1)
        {
            const auto &card = cards->cards[2]; // +Y
            const auto encoded = texel(emission, card, 0.5f, 0.5f);
            const float decoded = float(encoded.y) / 255.0f * float(encoded.w) / 255.0f * float(PLUTO_SURFACE_CACHE_EMISSION_RANGE);
            require(std::abs(decoded - 2.0f) < 0.05f && encoded.x == 0 && encoded.z == 0,
                    "emission decodes to 2, got " + std::to_string(decoded));
        }
        else if (object.draw == 2)
        {
            // +Y spans z (u) and x (v): the texture's left and right halves land at the two ends of v.
            const auto &card = cards->cards[2];
            const auto low = texel(albedo, card, 0.5f, 0.25f), high = texel(albedo, card, 0.5f, 0.75f);
            const bool greenLow = low.y > 200 && low.z < 50 && high.z > 200 && high.y < 50;
            const bool greenHigh = high.y > 200 && high.z < 50 && low.z > 200 && low.y < 50;
            const auto show = [](glm::ivec4 c) {
                return "(" + std::to_string(c.x) + ", " + std::to_string(c.y) + ", " + std::to_string(c.z) + ", " + std::to_string(c.w) + ")";
            };
            require(greenLow || greenHigh, "the textured card shows both texture halves, got " + show(low) + " and " + show(high) +
                                               " on a " + std::to_string(card.width) + " x " + std::to_string(card.height) + " card");
        }
    }

    // A static scene captures nothing more; a material change captures that object's cards again.
    for (int frame = 0; frame < 100; ++frame)
    {
        const auto still = update(draws);
        require(still.capturedCards == 0 && still.resident == 3,
                "a static scene captures nothing more, frame " + std::to_string(frame) + " captured " +
                    std::to_string(still.capturedCards));
    }
    draws[0].baseColor = {0.1f, 0.1f, 0.8f, 1.0f};
    const auto third = update(draws);
    require(third.capturedCards == 6, "a material change recaptures the cube's six cards");
    const auto recaptured = texel(readRgba8(scene.Albedo()), cubeCards->cards[0], 0.5f, 0.5f);
    require(recaptured.z > 200 && recaptured.x < 120, "the recapture shows the new colour");
    std::cout << "Surface cache capture: 10 cards, albedo, normals, RGBM emission, textures, 100 static frames and recapture passed\n";
}
