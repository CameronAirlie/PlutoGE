#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include <array>
#include <cmath>
#include <memory>
#include <span>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>

// Terrain layers on the GPU: a weight map giving the quad's left half to a red layer and its right half to a blue
// one must shade each half with its layer's albedo array slice, with linear and height blending, through the RHI
// texture arrays (both backends) and the BasicLitTerrain variant.
template<class ReadPixels>
void CheckTerrainLayers(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                        ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    std::array<BasicVertex, 4> vertices{};
    const std::array<std::array<float, 3>, 4> positions{{{-.8f, -.8f, .5f}, {.8f, -.8f, .5f}, {.8f, .8f, .5f}, {-.8f, .8f, .5f}}};
    const std::array<std::array<float, 2>, 4> uvs{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    for (unsigned i = 0; i < 4; ++i)
    {
        vertices[i].position = positions[i];
        vertices[i].normal = {0, 0, 1};
        vertices[i].uv = uvs[i];
    }
    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    const auto bytes = [](std::initializer_list<int> values) {
        std::vector<std::byte> data;
        for (const int value : values) data.push_back(std::byte(value));
        return data;
    };
    // Weight map 2x1: left texel all layer 0 (R), right texel all layer 1 (G).
    rhi::Texture weights(device, device.CreateTexture({2, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled,
        "Terrain weights", false, 1, false, 1}, bytes({255, 0, 0, 0, 0, 255, 0, 0})));
    const auto array = [&](rhi::Format format, std::initializer_list<int> data, const char *name) {
        rhi::TextureDescriptor descriptor{1, 1, format, rhi::TextureUsage::Sampled, name};
        descriptor.arrayLayers = 2;
        return rhi::Texture(device, device.CreateTexture(descriptor, bytes(data)));
    };
    // Albedo alpha is height: layer 1 is the taller surface, so height blending favours it. Normal alpha is roughness.
    auto albedo = array(rhi::Format::R8G8B8A8Srgb, {255, 0, 0, 0, 0, 0, 255, 255}, "Terrain albedo array");
    auto normal = array(rhi::Format::R8G8B8A8Unorm, {128, 128, 255, 255, 128, 128, 255, 255}, "Terrain normal array");

    auto terrain = std::make_shared<BasicTerrainLayers>();
    terrain->weights[0] = weights.Get();
    terrain->albedo = albedo.Get();
    terrain->normal = normal.Get();
    terrain->layerCount = 2;
    terrain->tiling = {glm::vec4(1, 1, 1, 0), glm::vec4(1, 1, 1, 0)};
    terrain->tint = {glm::vec4(1), glm::vec4(1)};

    BasicLighting lighting;
    lighting.cameraPosition = {0, 0, 2};
    BasicDraw draw;
    draw.mesh = &mesh;
    draw.twoSided = true;
    draw.terrainLayers = terrain;
    const auto require = [](bool condition, const char *message) { if (!condition) throw std::runtime_error(message); };
    const auto sample = [&](float x) {
        renderer.Render(glm::mat4(1), lighting, std::span(&draw, 1));
        const auto image = readPixels(renderer.GetColorTexture());
        const auto at = (renderer.GetHeight() / 2 * renderer.GetWidth() + static_cast<unsigned>(renderer.GetWidth() * x)) * 4;
        return std::array<int, 3>{int(image[at]), int(image[at + 1]), int(image[at + 2])};
    };
    const auto red = [](const std::array<int, 3> &c) { return c[0] > 20 && c[0] > 4 * (c[2] + 1); };
    const auto blue = [](const std::array<int, 3> &c) { return c[2] > 20 && c[2] > 4 * (c[0] + 1); };

    require(red(sample(0.3f)), "Terrain layer 0 did not shade the quad's left half from the albedo array");
    require(blue(sample(0.7f)), "Terrain layer 1 did not shade the quad's right half from the albedo array");
    terrain->heightBlend = 0.25f;
    require(red(sample(0.3f)) && blue(sample(0.7f)), "Height blending broke fully painted texels");
    // At the seam both layers have weight; the taller layer 1 wins under height blending.
    const auto seam = sample(0.5f);
    require(seam[2] > seam[0], "Height blending did not favour the taller layer at the seam");
    terrain->heightBlend = 0.0f;

    // Past the detail distance the draw shows its material albedo (white here) instead of the layers; inside the
    // fade band it is part way between. The camera is about 1.5 units from the quad.
    terrain->detailDistance = 0.5f;
    terrain->detailFade = 0.25f;
    const auto far = sample(0.3f);
    require(far[1] > 20 && std::abs(far[0] - far[1]) < 8 && std::abs(far[2] - far[1]) < 8,
            "Terrain past the detail distance still showed its layers");
    terrain->detailDistance = 1.0f;
    terrain->detailFade = 2.0f;
    const auto fading = sample(0.3f);
    require(fading[0] > fading[1] + 20 && fading[1] > 10, "Terrain inside the detail fade band did not blend layers and albedo");
    terrain->detailDistance = terrain->detailFade = 0.0f;

    // Ground cover (TerrainGroundCover): green grass on layer 1 (the right half). The camera is about 1.5 units away;
    // with a draw distance of 1 the grass has faded out there, so the ground shows the grass's colour; with the
    // distance scaled to 3 the grass is still drawn there, so the ground keeps its layer; a view that draws no grass
    // (scale 0) shows the cover at every distance. Layer 0 (the left half) has no grass. The quad's shading normal
    // points up, so the camera sees it along the ground, where the blades hide all of it.
    {
        auto upVertices = vertices;
        for (auto &vertex : upVertices)
            vertex.normal = {0, 1, 0};
        auto upMesh = renderer.CreateMesh({upVertices, indices});
        TerrainGroundCover grass;
        grass.terrainLayer = 1;
        grass.weightThreshold = 0.0f;
        grass.maxSlopeDegrees = 60.0f;
        grass.color = {0.05f, 0.6f, 0.05f};
        grass.dryAmount = 0.0f;
        grass.sideDepth = 2.0f;
        grass.topDepth = 1.0f;
        grass.groundTint = 0.0f;
        grass.drawDistance = 1.0f;
        auto covered = std::make_shared<BasicTerrainLayers>(*terrain);
        covered->SetGroundCover(std::span(&grass, 1));
        require(covered->groundCoverCount == 1 && std::abs(covered->groundCoverStart - 0.8f) < 1.0e-4f,
                "Ground cover did not pack, or fades in somewhere else than the grass fades out");
        auto coverDraw = draw;
        coverDraw.mesh = &upMesh;
        coverDraw.terrainLayers = covered;
        const auto sampleCover = [&](float x, float scale) {
            auto view = lighting;
            view.groundCoverDistanceScale = scale;
            renderer.Render(glm::mat4(1), view, std::span(&coverDraw, 1));
            const auto image = readPixels(renderer.GetColorTexture());
            const auto at = (renderer.GetHeight() / 2 * renderer.GetWidth() + static_cast<unsigned>(renderer.GetWidth() * x)) * 4;
            return std::array<int, 3>{int(image[at]), int(image[at + 1]), int(image[at + 2])};
        };
        const auto greenish = [](const std::array<int, 3> &c) { return c[1] > 20 && c[1] > 3 * (c[0] + 1) && c[1] > 3 * (c[2] + 1); };
        const auto past = sampleCover(0.7f, 1.0f), near = sampleCover(0.7f, 3.0f), noGrass = sampleCover(0.7f, 0.0f);
        const auto bare = sampleCover(0.3f, 1.0f);
        std::cout << "Ground cover: past the grass " << past[0] << "," << past[1] << "," << past[2] << "; inside it " << near[0] << ","
                  << near[1] << "," << near[2] << "; bare layer " << bare[0] << "," << bare[1] << "," << bare[2] << '\n';
        require(greenish(past), "Ground past the grass's draw distance did not take the grass's colour");
        require(blue(near), "Ground inside the grass's draw distance took the cover's colour");
        require(greenish(noGrass), "A view without grass did not show the cover at every distance");
        require(red(bare), "Ground cover spread to a terrain layer the grass does not grow on");
        covered->SetGroundCover({});
        require(blue(sampleCover(0.7f, 1.0f)), "A terrain without ground cover changed colour");
    }

    // Vertex layers (terrain volume chunks): uv.x packs the triangle's layers, uv.y / uv2.x weigh them and uv2.y is
    // occlusion; the weight map is ignored, there is no macro albedo to fade to, and triplanar projection shades a face
    // looking along z.
    {
        const auto setLayers = [&](std::array<BasicVertex, 4> &mesh, float packed, float weightA, float weightB, float occlusion) {
            for (auto &vertex : mesh)
            {
                vertex.uv = {packed, weightA};
                vertex.uv2 = {weightB, occlusion};
            }
        };
        auto layered = vertices;
        setLayers(layered, 1.0f, 1.0f, 0.0f, 1.0f); // layer 1 only
        auto layeredMesh = renderer.CreateMesh({layered, indices});
        auto volumeLayers = std::make_shared<BasicTerrainLayers>(*terrain);
        volumeLayers->vertexLayers = true;
        volumeLayers->triplanar = true;
        volumeLayers->detailDistance = 0.5f;
        volumeLayers->detailFade = 0.25f;
        BasicDraw volumeDraw = draw;
        volumeDraw.mesh = &layeredMesh;
        volumeDraw.terrainLayers = volumeLayers;
        const auto sampleVolume = [&](float x) {
            renderer.Render(glm::mat4(1), lighting, std::span(&volumeDraw, 1));
            const auto image = readPixels(renderer.GetColorTexture());
            const auto at = (renderer.GetHeight() / 2 * renderer.GetWidth() + static_cast<unsigned>(renderer.GetWidth() * x)) * 4;
            return std::array<int, 3>{int(image[at]), int(image[at + 1]), int(image[at + 2])};
        };
        require(blue(sampleVolume(0.3f)) && blue(sampleVolume(0.7f)), "Vertex layers did not shade the triangle's own layer triplanar");
        volumeLayers->triplanar = false;
        require(blue(sampleVolume(0.3f)), "Vertex layers did not shade top-down");

        // Layers 0 and 1 (packed 0 + 256 * 1) half and half: a blend of red and blue.
        auto blended = vertices;
        setLayers(blended, 256.0f, 0.5f, 0.5f, 1.0f);
        auto blendedMesh = renderer.CreateMesh({blended, indices});
        volumeDraw.mesh = &blendedMesh;
        const auto mixed = sampleVolume(0.5f);
        require(mixed[0] > 20 && mixed[2] > 20, "Vertex layer weights did not blend two layers");

        // No occlusion reaches no further than full occlusion: the occluded quad is never brighter.
        auto occluded = blended;
        for (auto &vertex : occluded)
            vertex.uv2[1] = 0.0f;
        auto occludedMesh = renderer.CreateMesh({occluded, indices});
        volumeDraw.mesh = &occludedMesh;
        const auto dark = sampleVolume(0.5f);
        require(dark[0] + dark[1] + dark[2] <= mixed[0] + mixed[1] + mixed[2], "Vertex occlusion brightened the surface");

        // Vertex occlusion is how much sky a point sees (cave depth): it darkens ambient light, but a light inside the
        // cave still lights the wall in full. Deep cave rock (0.15, as Buried Openness) under a grazing point light
        // (n.l about 0.3) must match open rock; micro-shadowing would remove that light entirely.
        auto deep = blended;
        for (auto &vertex : deep)
            vertex.uv2[1] = 0.15f;
        auto deepMesh = renderer.CreateMesh({deep, indices});
        const auto brightness = [&](auto &mesh) {
            volumeDraw.mesh = &mesh;
            const auto colour = sampleVolume(0.5f);
            return colour[0] + colour[1] + colour[2];
        };
        const auto saved = lighting;
        lighting.directionalIntensity = 0.0f;
        lighting.ambientIntensity = 0.6f;
        const int ambientOpen = brightness(blendedMesh), ambientDeep = brightness(deepMesh);
        lighting.ambientIntensity = 0.0f;
        lighting.pointLights = {BasicPointLight{.position = {1.5f, 0.0f, 1.0f}, .range = 20.0f, .color = glm::vec3(1.0f), .intensity = 6.0f}};
        const int torchOpen = brightness(blendedMesh), torchDeep = brightness(deepMesh);
        lighting = saved;
        std::cout << "Vertex occlusion 0.15: ambient " << ambientDeep << " of " << ambientOpen << ", grazing point light "
                  << torchDeep << " of " << torchOpen << '\n';
        require(ambientOpen > 40 && torchOpen > 40, "Vertex occlusion scene has too little light to measure");
        require(ambientDeep * 2 < ambientOpen, "Deep vertex occlusion did not darken ambient light");
        require(std::abs(torchDeep - torchOpen) <= 3, "Vertex occlusion micro-shadowed a point light inside the cave");
    }

    // Region updates patch textures in place (IRenderDevice::UpdateTexture): the left weight texel now belongs to
    // layer 1, then layer 1's albedo (array layer 1) turns green.
    require(device.UpdateTexture(weights.Get(), {0, 0, 1, 1}, bytes({0, 255, 0, 0})), "Weight map region update failed");
    require(blue(sample(0.3f)), "A weight map region update did not reach the GPU");
    require(device.UpdateTexture(albedo.Get(), {0, 0, 1, 1, 1}, bytes({0, 255, 0, 255})), "Array layer region update failed");
    const auto green = sample(0.3f);
    require(green[1] > 20 && green[1] > 4 * (green[0] + green[2] + 1), "An array layer region update did not reach the GPU");
    require(!device.UpdateTexture(weights.Get(), {1, 0, 2, 1}, bytes({0, 0, 0, 0, 0, 0, 0, 0})),
            "A region outside the texture was accepted");

    // Without the terrain shaders a layered draw still renders (its plain material), never a broken pipeline.
    auto fallback = draw;
    fallback.terrainLayers.reset();
    renderer.Render(glm::mat4(1), lighting, std::span(&fallback, 1));
}
