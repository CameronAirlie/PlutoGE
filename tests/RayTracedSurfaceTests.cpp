// Ray-traced hit records (raytracing/RayTracedSurface.h): which textures a draw's hits sample, and the record that
// textured hits read (layout, addresses, factors). No device: textured hits need a ray tracing GPU, so these checks are
// what covers them on machines without one. The traced scene itself is checked by PlutoGEVulkanDdgiTests.
#include "PlutoGE/render/RayTracingConfig.h"
#include "raytracing/RayTracedSurface.h"

#include <cmath>
#include <cstddef>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 1.0e-5f) { return std::abs(a - b) <= tolerance; }

    rhi::TextureHandle Texture(std::uint32_t index) { return {index, 1}; }

    void CheckLayout()
    {
        // RayTracedScene.slang mirrors the record member by member at 16-byte steps.
        Require(offsetof(RayTracedInstance, geometry) == 48 && offsetof(RayTracedInstance, surface) == 64 &&
                    offsetof(RayTracedInstance, albedoFactor) == 80 && offsetof(RayTracedInstance, emissionFactor) == 96 &&
                    offsetof(RayTracedInstance, uvScale) == 112,
                "record members sit where RayTracedScene.slang reads them");
        Require(PLUTO_RT_VERTEX_STRIDE == sizeof(BasicVertex) && PLUTO_RT_VERTEX_UV_OFFSET == offsetof(BasicVertex, uv) &&
                    PLUTO_RT_VERTEX_UV2_OFFSET == offsetof(BasicVertex, uv2),
                "the shader's vertex layout matches BasicVertex");
        std::cout << "PASS ray-traced record layout\n";
    }

    void CheckTextureChoice()
    {
        BasicDraw plain;
        Require(!RayTracedTexturesOf(plain).Any(), "an untextured draw samples nothing");

        BasicDraw textured;
        textured.baseColorTexture = Texture(3);
        textured.emissionTexture = Texture(4);
        auto wanted = RayTracedTexturesOf(textured);
        Require(wanted.baseColor == Texture(3) && wanted.emission == Texture(4), "base colour and emission are sampled");

        // A metallic texture without its mean leaves the diffuse share unknown: the mean albedo stands.
        textured.metallicTexture = Texture(5);
        Require(!RayTracedTexturesOf(textured).baseColor, "an unknown metallic share keeps the mean albedo");
        textured.meanMetalness = 0.25f;
        Require(RayTracedTexturesOf(textured).baseColor == Texture(3), "a known metallic share samples the base colour");

        // Channel-masked emission reads one channel as a mask, which hits do not model.
        textured.emissionChannelMask = true;
        Require(!RayTracedTexturesOf(textured).emission, "channel-masked emission keeps the mean");
        std::cout << "PASS ray-traced texture choice\n";
    }

    void CheckRecords()
    {
        BasicDraw draw;
        draw.baseColor = {0.8f, 0.6f, 0.4f, 1.0f};
        draw.metallic = 1.0f;
        draw.meanMetalness = 0.5f;
        draw.meanDiffuse = {0.2f, 0.15f, 0.1f};
        draw.emission = {2.0f, 1.0f, 0.0f};
        draw.meanEmission = {1.0f, 0.5f, 0.0f};
        draw.uvScale = {2.0f, 3.0f};
        draw.emissionTexCoord = 1;
        draw.baseColorTexture = Texture(7);
        draw.emissionTexture = Texture(8);
        draw.metallicTexture = Texture(9);

        // Without addresses or indices, the means alone, as before textured hits.
        const auto means = MakeRayTracedInstance(draw);
        Require(means.geometry == glm::uvec4(0u) && means.surface.y == PLUTO_RT_NO_TEXTURE &&
                    means.surface.z == PLUTO_RT_NO_TEXTURE,
                "a record without addresses names no textures");
        Require(Near(means.albedo.r, 0.2f) && Near(means.emission.r, 1.0f) && Near(means.foliage.a, 1.0f),
                "means fill the first members");
        Require(MakeRayTracedInstance(draw, {0x1000, 0x2000, 6}).geometry == glm::uvec4(0u),
                "addresses without texture indices stay on the means");
        Require(MakeRayTracedInstance(draw, {0, 0x2000, 6}, {11, 12}).geometry == glm::uvec4(0u),
                "a missing buffer address stays on the means");

        const RayTracedGeometryAddresses geometry{0x0000000500001000ull, 0x0000000600002000ull, 42};
        const auto record = MakeRayTracedInstance(draw, geometry, {11, 12});
        Require(record.geometry == glm::uvec4(0x1000u, 5u, 0x2000u, 6u), "addresses split into low and high words");
        Require(record.surface == glm::uvec4(42u, 11u, 12u, PLUTO_RT_SURFACE_EMISSION_UV2),
                "first index, texture indices and the uv2 emission flag");
        // The sampled base colour stands in for the texture's mean: base colour times the diffuse (non-metal) share.
        Require(Near(record.albedoFactor.r, 0.4f) && Near(record.albedoFactor.g, 0.3f) && Near(record.albedoFactor.b, 0.2f),
                "albedo factor is base colour times one minus the mean metalness");
        Require(Near(record.emissionFactor.r, 2.0f) && Near(record.emissionFactor.g, 1.0f), "emission factor is the emission colour");
        Require(Near(record.uvScale.x, 2.0f) && Near(record.uvScale.y, 3.0f), "uv scale carried");
        Require(Near(record.albedo.r, 0.2f) && Near(record.emission.r, 1.0f), "means kept beside the textured members");

        // One texture refused by the bindless table: the other is still sampled.
        const auto partial = MakeRayTracedInstance(draw, geometry, {rhi::InvalidBindlessIndex, 12});
        Require(partial.surface.y == PLUTO_RT_NO_TEXTURE && partial.surface.z == 12 && partial.albedoFactor == glm::vec4(0.0f),
                "a refused base colour falls back to the mean");

        // Foliage: transmission takes its share out of the reflected light, sampled or mean.
        auto leaf = draw;
        leaf.diffuseTransmission = 0.5f;
        const auto leafRecord = MakeRayTracedInstance(leaf, geometry, {11, rhi::InvalidBindlessIndex});
        Require(Near(leafRecord.albedoFactor.r, 0.2f) && leafRecord.foliage.a < 1.0f && leafRecord.surface.w == 0u,
                "a leaf's albedo factor loses its transmitted share; no emission flag without emission");
        std::cout << "PASS ray-traced records\n";
    }
}

int main()
{
    try
    {
        CheckLayout();
        CheckTextureChoice();
        CheckRecords();
        std::cout << "PASS ray-traced surfaces\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
