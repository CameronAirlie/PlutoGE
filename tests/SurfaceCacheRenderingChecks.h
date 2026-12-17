#pragma once
// Surface cache card capture on the device (docs/dev/surface-cache-plan.md, step 2; surfacecache/SurfaceCacheScene):
// a cube's six cards hold its albedo and outward normals, an emissive quad's card its emission, a textured quad's card
// its texture, a static scene captures nothing more, and a material change captures again.
#include "GlobalIlluminationRenderingChecks.h"
#include "PlutoGE/render/SurfaceCacheConfig.h"
#include "surfacecache/SurfaceCacheLighting.h"
#include "surfacecache/SurfaceCacheRenderer.h"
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

// Surface cache card lighting on the device (step 3; surfacecache/SurfaceCacheLighting): a white floor's top card holds
// the analytic sun term, a point light's falloff at each texel's reconstructed position, a shadow map's shadow, an
// emissive quad's emission, and a static scene relights only its sweep.
inline void CheckSurfaceCacheLighting(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                                      const PlutoGE::render::SurfaceCacheScene::Shaders &sceneShaders,
                                      const PlutoGE::render::SurfaceCacheLighting::Shaders &lightingShaders,
                                      const std::function<std::vector<float>(PlutoGE::render::rhi::TextureHandle)> &readFloat)
{
    using namespace PlutoGE::render;
    using GlobalIlluminationChecks::MakeQuad;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error("Surface cache lighting: " + message);
    };
    constexpr float pi = 3.14159265f;

    SurfaceCacheScene::Settings settings;
    settings.residency.atlasSize = 256;
    settings.minimumRadius = 0.0f;
    SurfaceCacheScene scene;
    require(scene.Initialize(device, sceneShaders, settings), "the scene could not be created");
    SurfaceCacheLighting lighting;
    require(lighting.Initialize(device, lightingShaders), "the lighting could not be created");

    // A white floor spanning -1..1 in x and z (its normal up), and an emissive black quad to the side.
    auto quadMesh = MakeQuad(renderer, {0, 0, 0}, {1, 0, 0}, {0, 0, -1});
    BasicDraw floor{.mesh = &quadMesh};
    floor.localBoundsMin = {-1.0f, 0.0f, -1.0f};
    floor.localBoundsMax = {1.0f, 0.0f, 1.0f};
    floor.baseColor = glm::vec4(1.0f);
    BasicDraw glow = floor;
    glow.model = glm::translate(glm::mat4(1.0f), {6.0f, 0.0f, 0.0f});
    glow.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    glow.emission = {2.0f, 0.0f, 0.0f};
    const std::array draws{floor, glow};

    auto &commands = device.GetImmediateContext();
    const auto frame = [&](const SurfaceCacheLightingInputs &inputs)
    {
        commands.BeginFrame();
        scene.Update(commands, draws, glm::vec3(0.0f, 2.0f, 4.0f));
        lighting.Update(commands, scene, inputs);
        commands.Submit();
        return lighting.FrameStats();
    };
    const auto cardOf = [&](std::size_t draw, int face) -> std::pair<const SurfaceCacheObject *, AtlasRect>
    {
        for (const auto &object : scene.Objects())
            if (object.draw == draw)
                return {&object, scene.Residency().Find(object.key)->cards[face]};
        throw std::runtime_error("Surface cache lighting: object missing");
    };
    // The radiance at the texel nearest (u, v) of a card, and that texel's world position.
    const auto sample = [&](const std::vector<float> &radiance, std::size_t draw, int face, float u, float v)
    {
        const auto [object, card] = cardOf(draw, face);
        const auto width = card.width - PLUTO_SURFACE_CACHE_CARD_PADDING, height = card.height - PLUTO_SURFACE_CACHE_CARD_PADDING;
        const auto column = std::min<std::uint32_t>(std::uint32_t(u * float(width)), width - 1);
        const auto row = std::min<std::uint32_t>(std::uint32_t((1.0f - v) * float(height)), height - 1);
        const std::size_t offset = (std::size_t(card.y + row) * settings.residency.atlasSize + card.x + column) * 4;
        const glm::vec3 world = SurfaceCacheCardToWorld(*object, face) *
                                glm::vec4((float(column) + 0.5f) / float(width), 1.0f - (float(row) + 0.5f) / float(height), 0.5f, 1.0f);
        return std::pair{glm::vec4(radiance[offset], radiance[offset + 1], radiance[offset + 2], radiance[offset + 3]), world};
    };
    const auto show = [](glm::vec4 value) {
        return "(" + std::to_string(value.x) + ", " + std::to_string(value.y) + ", " + std::to_string(value.z) + ", " +
               std::to_string(value.w) + ")";
    };
    constexpr int top = 2; // +Y

    // The sun straight down, with pi of radiance: a white floor reflects exactly 1.
    SurfaceCacheLightingInputs sun;
    sun.sun = true;
    sun.sunDirection = {0.0f, -1.0f, 0.0f};
    sun.sunRadiance = glm::vec3(pi);
    sun.signature = 1;
    auto stats = frame(sun);
    require(stats.schedule.captured == 4 && stats.litCards == 4, "the four captured cards are lit in their frame, lit " +
                                                                     std::to_string(stats.litCards));
    auto radiance = readFloat(lighting.Radiance());
    require(radiance.size() == std::size_t(settings.residency.atlasSize) * settings.residency.atlasSize * 4, "radiance readback");
    const auto [lit, litAt] = sample(radiance, 0, top, 0.5f, 0.5f);
    require(std::abs(lit.r - 1.0f) < 0.02f && std::abs(lit.b - 1.0f) < 0.02f && lit.a == 1.0f, "the sunlit floor reflects 1, got " + show(lit));
    require(std::abs(litAt.y) < 1e-3f && std::abs(litAt.x) < 0.1f && std::abs(litAt.z) < 0.1f, "the card centre lies at the floor's centre");
    // Emission alone on the black quad (RGBM: within a step).
    const auto [glowing, glowAt] = sample(radiance, 1, top, 0.5f, 0.5f);
    require(std::abs(glowing.r - 2.0f) < 0.05f && glowing.g < 0.01f, "the emissive quad radiates 2, got " + show(glowing));
    // The padding stays dark.
    {
        const auto [object, card] = cardOf(0, top);
        const std::size_t offset = (std::size_t(card.y) * settings.residency.atlasSize + card.x + card.width - 1) * 4;
        require(radiance[offset] == 0.0f && radiance[offset + 3] == 0.0f, "the padding stays dark");
    }

    // A point light a unit above the centre: each texel follows the inverse square law at its reconstructed position.
    SurfaceCacheLightingInputs lamp;
    lamp.localLights.push_back({{0.0f, 1.0f, 0.0f, 10.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, glm::vec4(0.0f), glm::vec4(0.0f)});
    lamp.signature = 2;
    stats = frame(lamp);
    require(stats.litCards == 4, "a lighting change relights every card, lit " + std::to_string(stats.litCards));
    radiance = readFloat(lighting.Radiance());
    for (const auto [u, v] : {std::pair{0.5f, 0.5f}, std::pair{0.1f, 0.1f}, std::pair{0.9f, 0.3f}})
    {
        const auto [value, world] = sample(radiance, 0, top, u, v);
        const glm::vec3 toLight = glm::vec3(0.0f, 1.0f, 0.0f) - world;
        const float distance = glm::length(toLight);
        const float expected = toLight.y / distance / (distance * distance) / pi;
        require(std::abs(value.r - expected) < 0.01f + expected * 0.02f,
                "the lamp at (" + std::to_string(u) + ", " + std::to_string(v) + ") gives " + std::to_string(value.r) +
                    ", expected " + std::to_string(expected));
    }

    // The sun again, with a shadow map whose left half (x < 0) holds an occluder.
    std::array<float, 16> depths{};
    for (std::size_t texel = 8; texel < depths.size(); ++texel)
        depths[texel] = 1.0f;
    rhi::TextureDescriptor shadowDescriptor{16, 1, rhi::Format::R32Float, rhi::TextureUsage::Sampled, "Surface cache test shadow"};
    shadowDescriptor.mipLevels = 1;
    rhi::Texture shadowMap(device, device.CreateTexture(shadowDescriptor, std::as_bytes(std::span(depths))));
    SurfaceCacheLightingInputs shadowed = sun;
    shadowed.sunShadow.depth = shadowMap.Get();
    shadowed.sunShadow.resolution = 16;
    // Clip x = world x, clip y = world z, clip z = 0.5.
    shadowed.sunShadow.matrix = glm::mat4(glm::vec4(1, 0, 0, 0), glm::vec4(0, 0, 0, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 0.5f, 1));
    shadowed.signature = 3;
    frame(shadowed);
    radiance = readFloat(lighting.Radiance());
    // The +Y card's v runs along x.
    const auto [shade, shadeAt] = sample(radiance, 0, top, 0.5f, 0.2f);
    const auto [light, lightAt] = sample(radiance, 0, top, 0.5f, 0.8f);
    require(shadeAt.x < -0.4f && lightAt.x > 0.4f, "v runs along x");
    require(shade.r < 0.02f && std::abs(light.r - 1.0f) < 0.02f, "the shadow map shades x < 0: " + show(shade) + " and " + show(light));

    // Unchanged light: only the sweep relights (a thirtieth of the texels, so one card a frame here).
    stats = frame(shadowed);
    require(stats.schedule.captured == 0 && stats.litCards == 1, "a static frame relights one card, lit " + std::to_string(stats.litCards));

    // A local light that changes relights the cards its range reaches, and no others: one far from both quads none,
    // one over the emissive quad (replacing the far one) that quad's two cards.
    SurfaceCacheLightingInputs far = shadowed;
    far.localLights.push_back({{100.0f, 1.0f, 0.0f, 2.0f}, glm::vec4(1.0f), glm::vec4(0.0f), glm::vec4(0.0f)});
    stats = frame(far);
    require(stats.schedule.captured == 0, "a light out of reach relights no card, relit " + std::to_string(stats.schedule.captured));
    SurfaceCacheLightingInputs over = shadowed;
    over.localLights.push_back({{6.0f, 1.0f, 0.0f, 2.0f}, glm::vec4(1.0f), glm::vec4(0.0f), glm::vec4(0.0f)});
    stats = frame(over);
    require(stats.schedule.captured == 2, "a light over the quad relights its two cards, relit " + std::to_string(stats.schedule.captured));
    stats = frame(over);
    require(stats.schedule.captured == 0, "an unchanged light relights nothing more");
    std::cout << "Surface cache lighting: sun, point light falloff, shadow map, emission, the relight sweep and changed lights passed\n";
}

// Surface cache lookups on the device (step 4; surfacecache/SurfaceCacheRenderer, SurfaceCacheSampling.slang), through
// the debug views: a row of four pixels looks down on empty ground, a sunlit floor, empty ground and an emissive quad.
// The radiance view shows each surface's cached radiance where the cache holds it and pink elsewhere; the coverage view
// shows the scene in grey where it holds it.
inline void CheckSurfaceCacheLookup(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                                    const PlutoGE::render::SurfaceCacheRenderer::Shaders &shaders,
                                    const std::function<std::vector<float>(PlutoGE::render::rhi::TextureHandle)> &readFloat)
{
    using namespace PlutoGE::render;
    using GlobalIlluminationChecks::MakeQuad;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error("Surface cache lookup: " + message);
    };
    constexpr float pi = 3.14159265f;

    SurfaceCacheRenderer cache;
    require(cache.Initialize(device, shaders), "the cache could not be created");
    SurfaceCacheRenderer::Settings settings;
    settings.scene.residency.atlasSize = 256;
    settings.scene.minimumRadius = 0.0f;
    settings.lighting.bounce = false;
    settings.grid.extent = 32.0f;
    settings.grid.chunksPerAxis = 8;

    // A white floor at x = -2 and an emissive black quad at x = 6, both spanning two units and facing up.
    auto quadMesh = MakeQuad(renderer, {0, 0, 0}, {1, 0, 0}, {0, 0, -1});
    BasicDraw floor{.mesh = &quadMesh};
    floor.model = glm::translate(glm::mat4(1.0f), {-2.0f, 0.0f, 0.0f});
    floor.localBoundsMin = {-1.0f, 0.0f, -1.0f};
    floor.localBoundsMax = {1.0f, 0.0f, 1.0f};
    floor.baseColor = glm::vec4(1.0f);
    BasicDraw glow = floor;
    glow.model = glm::translate(glm::mat4(1.0f), {6.0f, 0.0f, 0.0f});
    glow.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    glow.emission = {2.0f, 0.0f, 0.0f};
    const std::array draws{floor, glow};
    SurfaceCacheLightingInputs sun;
    sun.sun = true;
    sun.sunDirection = {0.0f, -1.0f, 0.0f};
    sun.sunRadiance = glm::vec3(pi);
    sun.signature = 1;

    // The view: four pixels whose surfaces lie at x = -6, -2, 2 and 6 on the ground plane, facing up.
    const std::array<float, 4> depths{0.5f, 0.5f, 0.5f, 0.5f};
    rhi::TextureDescriptor depthDescriptor{4, 1, rhi::Format::R32Float, rhi::TextureUsage::Sampled, "Surface cache lookup depth"};
    depthDescriptor.mipLevels = 1;
    rhi::Texture depth(device, device.CreateTexture(depthDescriptor, std::as_bytes(std::span(depths))));
    std::array<std::uint8_t, 16> normals{};
    std::array<std::uint8_t, 16> greys{};
    for (std::size_t pixel = 0; pixel < 4; ++pixel)
    {
        normals[pixel * 4] = 128; normals[pixel * 4 + 1] = 255; normals[pixel * 4 + 2] = 128; normals[pixel * 4 + 3] = 255;
        greys[pixel * 4] = greys[pixel * 4 + 1] = greys[pixel * 4 + 2] = 128; greys[pixel * 4 + 3] = 255;
    }
    rhi::TextureDescriptor colourDescriptor{4, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "Surface cache lookup normals"};
    colourDescriptor.mipLevels = 1;
    rhi::Texture normal(device, device.CreateTexture(colourDescriptor, std::as_bytes(std::span(normals))));
    rhi::Texture scene(device, device.CreateTexture(colourDescriptor, std::as_bytes(std::span(greys))));
    rhi::SamplerDescriptor pointDescriptor;
    pointDescriptor.linearFiltering = false;
    pointDescriptor.repeat = false;
    rhi::Sampler point(device, device.CreateSampler(pointDescriptor));
    ScreenSpaceView view;
    view.depth = depth.Get();
    view.normal = normal.Get();
    view.pointSampler = view.linearSampler = point.Get();
    view.width = 4;
    view.height = 1;
    view.zeroToOneDepth = true;
    // World x = 8 * NDC x; y and z 0.
    view.inverseViewProjection = glm::mat4(glm::vec4(8, 0, 0, 0), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0, 0, 0, 1));

    auto &commands = device.GetImmediateContext();
    const auto draw = [&](SurfaceCacheRenderer::DebugView mode)
    {
        commands.BeginFrame();
        cache.Update(commands, draws, glm::vec3(0.0f, 2.0f, 4.0f), settings, sun);
        const auto target = cache.DrawDebug(commands, view, scene.Get(), mode, 0.25f);
        commands.Submit();
        require(target != scene.Get(), "the debug view drew");
        return readFloat(target);
    };
    const auto pixel = [](const std::vector<float> &image, std::size_t x) {
        return glm::vec4(image[x * 4], image[x * 4 + 1], image[x * 4 + 2], image[x * 4 + 3]);
    };
    const auto show = [](glm::vec4 value) {
        return "(" + std::to_string(value.x) + ", " + std::to_string(value.y) + ", " + std::to_string(value.z) + ")";
    };
    const auto near = [](glm::vec4 value, glm::vec3 expected) { return glm::length(glm::vec3(value) - expected) < 0.02f; };

    auto image = draw(SurfaceCacheRenderer::DebugView::Radiance);
    require(cache.Lookup().Valid() && cache.FrameStats().gridObjects == 2, "both quads are in the lookup grid");
    // Tone mapped x / (1 + x): the floor's 1 shows as 0.5, the quad's emission of 2 as two thirds.
    require(near(pixel(image, 1), glm::vec3(0.5f)), "the floor's cached radiance, got " + show(pixel(image, 1)));
    require(near(pixel(image, 3), {2.0f / 3.0f, 0.0f, 0.0f}), "the quad's cached emission, got " + show(pixel(image, 3)));
    for (const std::size_t empty : {0u, 2u})
        require(near(pixel(image, empty), {0.5f, 0.0f, 0.5f}), "uncached ground is dark pink, got " + show(pixel(image, empty)));

    image = draw(SurfaceCacheRenderer::DebugView::Coverage);
    // The scene's grey 128 (linear in an UNORM texture: 0.502) tone mapped: 0.334.
    const float grey = (128.0f / 255.0f) / (1.0f + 128.0f / 255.0f);
    require(near(pixel(image, 1), glm::vec3(grey)) && near(pixel(image, 3), glm::vec3(grey)),
            "covered pixels show the scene in grey, got " + show(pixel(image, 1)));
    require(near(pixel(image, 0), {1.0f, 0.0f, 1.0f}), "uncovered pixels are pink, got " + show(pixel(image, 0)));

    // The lookup holds a surface in front of the position within the threshold (0.25), but not one behind it: a
    // position under a thin sunlit floor or roof (a voxel centre in the room below) must not take the lit side's light.
    const auto lifted = [&](float height)
    {
        view.inverseViewProjection[3] = glm::vec4(0.0f, height, 0.0f, 1.0f);
        return pixel(draw(SurfaceCacheRenderer::DebugView::Radiance), 1);
    };
    const auto above = lifted(0.2f);
    require(near(above, glm::vec3(0.5f)), "a position above the floor takes its radiance, got " + show(above));
    const auto below = lifted(-0.2f);
    require(near(below, {0.5f, 0.0f, 0.5f}), "a position under the floor is not covered, got " + show(below));
    view.inverseViewProjection[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

    // Without the cache the lookups find nothing.
    cache.Disable();
    commands.BeginFrame();
    const auto off = cache.DrawDebug(commands, view, scene.Get(), SurfaceCacheRenderer::DebugView::Radiance, 0.25f);
    commands.Submit();
    require(near(pixel(readFloat(off), 1), {0.5f, 0.0f, 0.5f}), "a disabled cache covers nothing");
    std::cout << "Surface cache lookup: cached radiance, emission, coverage and a disabled cache passed\n";
}
