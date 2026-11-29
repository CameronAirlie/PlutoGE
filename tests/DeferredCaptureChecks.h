#pragma once
// Deferred capture reflections (src/DeferredSurfaceLighting.h) and the exact shadow mask (kSurfaceShadowMaskOnly)
// must draw what the forward path draws. A lightmapped scene under shadowmask: a glossy floor and a smooth metal sphere
// (both static, lightmapped with a sky visibility layer), a moving cube casting the only realtime shadow, and two
// overlapping reflection captures, the specific one relighting from the lightmap and blending out across the view. Each
// path is compared with the forward reference, within the G-buffer's 8-bit normal and material precision; the captures
// must visibly matter, both deferred terms (with a point light) must share the pass, and an ineligible material
// (clear coat) must keep the forward path.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

template <class ReadPixels>
void CheckDeferredCaptures(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                           ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const std::string &message) {
        if (!value) throw std::runtime_error("Deferred captures: " + message);
    };
    constexpr std::uint32_t width = 192, height = 112;
    struct RestoreSize
    {
        BasicRenderer &renderer;
        std::uint32_t width, height;
        ~RestoreSize() { renderer.Resize(width, height); }
    } restoreSize{renderer, renderer.GetWidth(), renderer.GetHeight()};
    require(renderer.Resize(width, height), "fixture resize failed");

    // A 24 m floor, subdivided so its lightmap coordinate spans the atlas.
    std::vector<BasicVertex> floorVertices;
    std::vector<std::uint32_t> floorIndices;
    constexpr unsigned divisions = 16;
    for (unsigned z = 0; z <= divisions; ++z)
        for (unsigned x = 0; x <= divisions; ++x)
        {
            BasicVertex vertex{};
            const float u = float(x) / divisions, v = float(z) / divisions;
            vertex.position = {u * 24.0f - 12.0f, 0.0f, v * 24.0f - 20.0f};
            vertex.normal = {0, 1, 0};
            vertex.uv = {u, v};
            vertex.uv2 = {u, v};
            floorVertices.push_back(vertex);
        }
    for (unsigned z = 0; z < divisions; ++z)
        for (unsigned x = 0; x < divisions; ++x)
        {
            const auto a = z * (divisions + 1) + x, b = a + divisions + 1;
            floorIndices.insert(floorIndices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    auto floor = renderer.CreateMesh({floorVertices, floorIndices});
    // A smooth sphere of 1 m radius: its terminator faces the camera.
    std::vector<BasicVertex> sphereVertices;
    std::vector<std::uint32_t> sphereIndices;
    constexpr int segments = 32, rings = 16;
    for (int ring = 0; ring <= rings; ++ring)
        for (int segment = 0; segment <= segments; ++segment)
        {
            const float theta = glm::pi<float>() * float(ring) / rings;
            const float phi = glm::two_pi<float>() * float(segment) / segments;
            const glm::vec3 normal(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            BasicVertex vertex{};
            vertex.position = {normal.x, normal.y, normal.z};
            vertex.normal = {normal.x, normal.y, normal.z};
            vertex.uv = {float(segment) / segments, float(ring) / rings};
            vertex.uv2 = vertex.uv;
            sphereVertices.push_back(vertex);
        }
    for (int ring = 0; ring < rings; ++ring)
        for (int segment = 0; segment < segments; ++segment)
        {
            const std::uint32_t a = ring * (segments + 1) + segment, b = a + segments + 1;
            sphereIndices.insert(sphereIndices.end(), {a, a + 1, b, a + 1, b + 1, b});
        }
    auto sphere = renderer.CreateMesh({sphereVertices, sphereIndices});
    constexpr std::array<BasicVertex, 8> cubeVertices = {{
        {{{-.5f,-.5f,-.5f}},{{0,0,-1}},{{0,0}}}, {{{.5f,-.5f,-.5f}},{{0,0,-1}},{{1,0}}},
        {{{.5f,.5f,-.5f}},{{0,0,-1}},{{1,1}}}, {{{-.5f,.5f,-.5f}},{{0,0,-1}},{{0,1}}},
        {{{-.5f,-.5f,.5f}},{{0,0,1}},{{0,0}}}, {{{.5f,-.5f,.5f}},{{0,0,1}},{{1,0}}},
        {{{.5f,.5f,.5f}},{{0,0,1}},{{1,1}}}, {{{-.5f,.5f,.5f}},{{0,0,1}},{{0,1}}}}};
    constexpr std::array<std::uint32_t, 36> cubeIndices{
        0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4, 3,6,2, 3,7,6, 0,4,7, 0,7,3, 1,2,6, 1,6,5};
    auto cube = renderer.CreateMesh({cubeVertices, cubeIndices});

    // Two lightmap layers stacked (StackLightmapLayers): mean radiance rising across the floor (so relighting spans a
    // range of the encoding) with no static shadow, then a partly open sky.
    constexpr int atlasSize = 8;
    std::vector<std::uint16_t> lightmapTexels;
    for (int layer = 0; layer < 2; ++layer)
        for (int y = 0; y < atlasSize; ++y)
            for (int x = 0; x < atlasSize; ++x)
            {
                const float t = (float(x) + 0.5f) / atlasSize, s = (float(y) + 0.5f) / atlasSize;
                const glm::vec4 texel = layer == 0
                    ? glm::vec4(glm::vec3(0.015f + 0.4f * t * t, 0.014f + 0.35f * t * t, 0.012f + 0.3f * t * s), 1.0f)
                    : glm::vec4(0.0f, 0.25f, 0.05f, 0.45f + 0.4f * s);
                for (int channel = 0; channel < 4; ++channel)
                    lightmapTexels.push_back(glm::packHalf1x16(texel[channel]));
            }
    rhi::Texture lightmap(device, device.CreateTexture(
        {atlasSize, 2 * atlasSize, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::Sampled, "Deferred capture lightmap", true},
        std::as_bytes(std::span(lightmapTexels))));
    // Capture atlases (2R x 6R: each roughness level's six faces in a column, levels side by side, as BasicLit
    // sampleIblRoughnessLevel reads them) holding a smooth function of direction, continuous across face seams as a
    // real capture is: a seam step would turn the G-buffer normal's 8-bit rounding into a one-pixel shift of a hard edge.
    constexpr std::uint32_t captureResolution = 16;
    const auto cubeDirection = [](int face, glm::vec2 uv) {
        uv = uv * 2.0f - 1.0f; // EnvironmentSampling.slang environmentCubeDirection
        const glm::vec3 directions[6] = {{1, -uv.y, -uv.x}, {-1, -uv.y, uv.x}, {uv.x, 1, uv.y},
                                         {uv.x, -1, -uv.y}, {uv.x, -uv.y, 1}, {-uv.x, -uv.y, -1}};
        return glm::normalize(directions[face]);
    };
    const auto makeCapture = [&](glm::vec3 tint, const char *name) {
        std::vector<glm::vec4> texels(2 * captureResolution * 6 * captureResolution, glm::vec4(0.0f));
        for (std::uint32_t size = captureResolution; size >= 1; size /= 2)
            for (int face = 0; face < 6; ++face)
                for (std::uint32_t v = 0; v < size; ++v)
                    for (std::uint32_t u = 0; u < size; ++u)
                    {
                        const glm::vec3 d = cubeDirection(face, (glm::vec2(u, v) + 0.5f) / float(size));
                        const std::uint32_t x = 2 * captureResolution - 2 * size + u, y = face * size + v;
                        texels[y * 2 * captureResolution + x] =
                            glm::vec4(tint * glm::vec3(0.5f + 0.35f * d.x, 0.45f + 0.3f * d.y, 0.4f + 0.25f * d.z), 1.0f);
                    }
        return rhi::Texture(device, device.CreateTexture(
            {2 * captureResolution, 6 * captureResolution, rhi::Format::R32G32B32A32Float, rhi::TextureUsage::Sampled,
             name, true}, std::as_bytes(std::span(texels))));
    };
    auto specificAtlas = makeCapture({1.6f, 1.2f, 0.8f}, "Deferred capture specific");
    auto wideAtlas = makeCapture({0.7f, 0.9f, 1.3f}, "Deferred capture wide");

    std::vector<BasicDraw> draws(3);
    for (auto &draw : draws)
    {
        draw.lightmap.scale = {1.0f, 1.0f};
        draw.lightmap.staticReceiver = true;
        draw.staticGeometry = true;
    }
    draws[0].mesh = &floor;
    draws[0].baseColor = {0.55f, 0.5f, 0.45f, 1.0f};
    draws[0].roughness = 0.12f;
    draws[0].castsShadow = false;
    draws[1].mesh = &sphere;
    draws[1].model = glm::translate(glm::mat4(1.0f), glm::vec3(-2.0f, 1.0f, -9.0f));
    draws[1].baseColor = {1.0f, 0.78f, 0.34f, 1.0f};
    draws[1].metallic = 1.0f;
    draws[1].roughness = 0.3f;
    // The moving caster: not lightmapped, not static, so it is the realtime shadow maps' only caster.
    draws[2].mesh = &cube;
    draws[2].lightmap = {};
    draws[2].staticGeometry = false;
    draws[2].model = glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 1.5f, -8.0f));
    draws[2].baseColor = {0.3f, 0.4f, 0.5f, 1.0f};
    draws[2].roughness = 0.6f;

    BasicLighting lighting;
    lighting.shadowsEnabled = true;
    lighting.shadowMethod = ShadowMethod::Virtual;
    lighting.directionalDirection = glm::normalize(glm::vec3(-1.0f, -0.55f, -0.35f));
    lighting.directionalIntensity = 3.0f;
    lighting.ambientIntensity = 0.03f;
    auto &baked = lighting.bakedLighting;
    baked.active = true;
    baked.atlas = lightmap.Get();
    baked.atlasSize = {atlasSize, 2 * atlasSize};
    baked.directionalMode = LightBakeMode::Mixed;
    baked.directionalShadowMask = true;
    baked.shadowmask = true;
    baked.excludeStaticCasters = true; // PlanShadowmask's decision without fog, water or spot shadows
    baked.layerCount = 2;
    baked.skyVisibilityLayer = 1;
    // The specific capture (first: most specific) relights from the lightmap and fades out over 4 m inside the view;
    // the wide one covers everything and reflects unscaled.
    auto &specific = lighting.iblCaptures[0];
    specific.atlas = specificAtlas.Get();
    specific.origin = {-12.0f, -1.0f, -20.0f};
    specific.size = {13.0f, 8.0f, 24.0f};
    specific.blendDistance = 4.0f;
    specific.intensity = 1.0f;
    specific.resolution = float(captureResolution);
    specific.relightFromAmbient = true;
    specific.irradiance[0] = glm::vec4(0.9f, 0.8f, 0.7f, 0.0f);
    specific.irradiance[1] = glm::vec4(0.2f, 0.2f, 0.25f, 0.0f); // brighter from above
    auto &wide = lighting.iblCaptures[1];
    wide.atlas = wideAtlas.Get();
    wide.origin = {-30.0f, -5.0f, -40.0f};
    wide.size = {60.0f, 30.0f, 60.0f};
    wide.intensity = 1.0f;
    wide.resolution = float(captureResolution);
    wide.irradiance[0] = glm::vec4(0.6f, 0.6f, 0.7f, 0.0f);
    lighting.cameraPosition = {0.0f, 3.0f, 2.0f};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0.0f, 0.5f, -9.0f), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspectiveRH_ZO(glm::radians(60.0f), float(width) / height, 100.0f, 0.1f);

    const auto originalCaptures = renderer.GetDeferredCaptures();
    const auto originalLocalLights = renderer.GetDeferredLocalLights();
    struct RestorePolicy
    {
        BasicRenderer &renderer;
        DeferredCapturePolicy captures;
        DeferredLocalLightPolicy localLights;
        ~RestorePolicy()
        {
            renderer.SetDeferredCaptures(captures);
            renderer.SetDeferredLocalLights(localLights);
            renderer.SetDirectionalShadowMaskOnly(true);
        }
    } restorePolicy{renderer, originalCaptures, originalLocalLights};
    // Local lights are deferred with captures (the shared pass's terms) unless `deferLocalLights` says otherwise.
    const auto render = [&](const BasicLighting &frameLighting, bool deferCaptures, bool maskOnly,
                            bool deferLocalLights = false) {
        auto policy = originalCaptures;
        policy.enabled = deferCaptures;
        renderer.SetDeferredCaptures(policy);
        auto localLights = originalLocalLights;
        localLights.enabled = deferLocalLights;
        renderer.SetDeferredLocalLights(localLights);
        renderer.SetDirectionalShadowMaskOnly(maskOnly);
        // Virtual shadow pages settle over a few frames.
        for (int frame = 0; frame < 6; ++frame)
            renderer.Render(projection * frameLighting.view, frameLighting, draws);
        return readPixels(renderer.GetColorTexture());
    };
    struct Difference { double mean; int p99, worst; };
    const auto difference = [&](const auto &a, const auto &b) {
        require(a.size() == b.size() && !a.empty(), "images differ in size");
        std::vector<int> errors;
        double total = 0.0;
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (i % 4 == 3) continue;
            const int error = std::abs(std::to_integer<int>(a[i]) - std::to_integer<int>(b[i]));
            errors.push_back(error);
            total += error;
        }
        std::sort(errors.begin(), errors.end());
        return Difference{total / errors.size(), errors[errors.size() * 99 / 100], errors.back()};
    };
    const auto compare = [&](const auto &reference, const auto &candidate, const std::string &label) {
        const auto d = difference(reference, candidate);
        std::cout << "Deferred captures (" << label << "): mean " << d.mean << ", p99 " << d.p99 << ", max " << d.worst << '\n';
        // Measured on an RTX 4070 and a Radeon Vega 8: the exact mask matches exactly; deferred captures differ by
        // mean 0.08 to 0.1, p99 1, max 4 (the G-buffer's 8-bit normal and roughness).
        require(d.mean < 0.25 && d.p99 <= 2 && d.worst <= 10, label + " differs from the forward path");
    };

    const auto reference = render(lighting, false, false);
    require(!renderer.GetFrameStats().deferredCaptures && !renderer.GetFrameStats().directionalShadowMaskOnly,
            "the forward reference ran a deferred path");
    // The fixture must exercise what it compares: the captures and the moving caster's shadow both show.
    {
        auto withoutCaptures = lighting;
        withoutCaptures.iblCaptures = {};
        const auto d = difference(reference, render(withoutCaptures, false, false));
        require(d.mean > 2.0, "the captures barely change the image (mean " + std::to_string(d.mean) + ")");
        const auto allDraws = draws;
        draws.pop_back(); // the moving caster
        const auto unshadowed = render(lighting, false, false);
        draws = allDraws;
        require(difference(reference, unshadowed).worst > 32, "the moving caster casts no visible shadow");
    }

    const auto maskOnly = render(lighting, false, true);
    require(renderer.GetFrameStats().directionalShadowMaskOnly && !renderer.GetFrameStats().deferredCaptures,
            "the shadow mask was not read alone");
    compare(reference, maskOnly, "exact shadow mask");

    const auto deferred = render(lighting, true, true);
    const auto &stats = renderer.GetFrameStats();
    require(stats.deferredCaptures && stats.deferredCapturePixels > 0, "the deferred capture pass did not run");
    compare(reference, deferred, "deferred captures");

    // Both terms in the one pass: a point light over the floor and the sphere, deferred with the captures.
    {
        auto lit = lighting;
        BasicPointLight light;
        light.position = {0.0f, 1.5f, -6.0f};
        light.range = 8.0f;
        light.color = {1.0f, 0.6f, 0.35f};
        light.intensity = 6.0f;
        lit.pointLights.push_back(light);
        const auto forward = render(lit, false, true);
        require(!renderer.GetFrameStats().deferredLocalLights, "the forward reference deferred its local lights");
        require(difference(forward, render(lighting, false, true)).mean > 1.0, "the point light barely shows");
        const auto both = render(lit, true, true, true);
        require(renderer.GetFrameStats().deferredLocalLights && renderer.GetFrameStats().deferredCaptures,
                "the pass did not take both terms");
        compare(forward, both, "local lights and captures");
    }

    // Clear coat keeps the floor's captures forward; the pass must leave its pixels alone.
    draws[0].clearCoat = 0.8f;
    draws[0].clearCoatRoughness = 0.1f;
    compare(render(lighting, false, false), render(lighting, true, true), "clear coat floor");
}
