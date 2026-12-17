// The lightmap atlas' layers (render/BakedLighting.h): which atlases are valid, and how the renderer stacks their
// layers into one texture (StackLightmapLayers, read by LightmapSampling.slang lightmapLayerCoordinate). File round
// trips and the bake itself are covered by BakedLightingTests.
#include "PlutoGE/render/BakedLighting.h"

#include <cmath>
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

    LightmapLayer Layer(LightmapEncoding encoding, std::uint16_t value, std::size_t texels = 2 * 2 * 4)
    {
        return {encoding, std::vector<std::uint16_t>(texels, value)};
    }

    LightmapAtlas Atlas(std::vector<LightmapLayer> layers)
    {
        LightmapAtlas atlas;
        atlas.width = 2;
        atlas.height = 2;
        atlas.layers = std::move(layers);
        return atlas;
    }

    void CheckValidity()
    {
        Require(Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 1)}).IsValid(), "One irradiance layer is a valid atlas");
        Require(!Atlas({}).IsValid(), "An atlas needs a layer");
        Require(!Atlas({Layer(LightmapEncoding::SkyVisibility, 1)}).IsValid(), "The first layer must be irradiance");
        Require(!Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 1), Layer(LightmapEncoding::IrradianceShadowMask, 2)}).IsValid(),
                "An encoding may appear once");
        Require(!Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 1), Layer(LightmapEncoding::SkyVisibility, 2, 3)}).IsValid(),
                "Every layer covers the whole page");
        std::cout << "PASS lightmap atlas validity\n";
    }

    void CheckStacking()
    {
        const auto single = StackLightmapLayers(Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 7)}));
        Require(single.layerCount == 1 && single.skyVisibilityLayer == -1 && single.texels.size() == 16,
                "One layer stacks alone, without sky visibility");
        // Layers stack in LightmapLayerOrder, whatever order the atlas lists them in after the first.
        const auto both = StackLightmapLayers(Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 7),
                                                     Layer(LightmapEncoding::SkyVisibility, 9)}));
        Require(both.layerCount == 2 && both.skyVisibilityLayer == 1 && both.texels.size() == 32 &&
                    both.texels.front() == 7 && both.texels.back() == 9,
                "Sky visibility stacks below irradiance");
        Require(StackLightmapLayers(Atlas({})).layerCount == 0, "An invalid atlas stacks nothing");
        // Directionality without sky visibility takes the next slot; with it, the one after.
        const auto directional = StackLightmapLayers(Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 7),
                                                            Layer(LightmapEncoding::Directionality, 5)}));
        Require(directional.layerCount == 2 && directional.directionalityLayer == 1 && directional.skyVisibilityLayer == -1,
                "Directionality stacks below irradiance");
        const auto all = StackLightmapLayers(Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 7),
                                                    Layer(LightmapEncoding::Directionality, 5),
                                                    Layer(LightmapEncoding::SkyVisibility, 9)}));
        Require(all.layerCount == 3 && all.skyVisibilityLayer == 1 && all.directionalityLayer == 2 &&
                    all.texels[16] == 9 && all.texels.back() == 5,
                "Every layer stacks in LightmapLayerOrder");
        std::cout << "PASS lightmap layer stacking\n";
    }

    // Pages: every layer holds every page, the renderer uploads one slice per page and layer (page after page, each
    // page's layers in LightmapLayerOrder), and a rect carries its page in the integer part of its packed U offset.
    void CheckPages()
    {
        auto paged = Atlas({Layer(LightmapEncoding::IrradianceShadowMask, 7, 2 * 2 * 4 * 3),
                            Layer(LightmapEncoding::SkyVisibility, 9, 2 * 2 * 4 * 3)});
        paged.pages = 3;
        // Mark each page of the irradiance layer so the slice order is visible.
        for (std::uint16_t page = 0; page < 3; ++page)
            paged.layers[0].texels[paged.PageValues() * page] = std::uint16_t(100 + page);
        Require(paged.IsValid(), "Three pages of two layers are a valid atlas");
        auto missing = paged;
        missing.pages = 4;
        Require(!missing.IsValid(), "Every layer must hold every page");
        missing.pages = 0;
        Require(!missing.IsValid(), "An atlas has at least one page");

        const auto stacked = StackLightmapLayers(paged);
        Require(stacked.pages == 3 && stacked.layerCount == 2 && stacked.SliceCount() == 6 &&
                    stacked.texels.size() == paged.PageValues() * 6,
                "A paged atlas stacks one slice per page and layer");
        for (std::uint32_t page = 0; page < 3; ++page)
        {
            const auto slice = [&](std::uint32_t layer) { return stacked.texels[paged.PageValues() * (page * 2 + layer)]; };
            Require(slice(0) == 100 + page && slice(1) == 9, "Slices go page by page, each page's layers in order");
        }

        LightmapRect rect;
        rect.scale = {0.5f, 0.5f};
        rect.offset = {0.25f, 0.125f};
        rect.page = 2;
        const auto packed = rect.Packed();
        Require(packed.z == 2.25f && packed.w == 0.125f && rect.IsValid(), "The page rides in the packed U offset");
        rect.page = 0;
        Require(rect.Packed().z == 0.25f, "Page 0 packs as before pages existed");
        std::cout << "PASS lightmap pages\n";
    }

    // The renderer's directional response (LightmapSampling.slang applies the same formula).
    void CheckDirectionalResponse()
    {
        const auto near = [](float a, float b) { return std::abs(a - b) < 1.0e-5f; };
        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        // Light from 45 degrees towards +x of the baked normal.
        const glm::vec3 direction = glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f));
        const glm::vec4 stored(direction, 0.5f + 0.5f * glm::dot(up, direction));
        Require(near(LightmapDirectionalResponse(stored, up), 1.0f), "The baked normal gets the stored radiance");
        Require(LightmapDirectionalResponse(stored, direction) > 1.1f, "A normal turned to the light brightens");
        Require(LightmapDirectionalResponse(stored, glm::normalize(glm::vec3(-1.0f, 1.0f, 0.0f))) < 0.8f,
                "A normal turned away darkens");
        // Light from everywhere keeps no direction: every normal gets the stored radiance.
        const glm::vec4 diffuse(0.0f, 0.0f, 0.0f, 0.5f);
        Require(near(LightmapDirectionalResponse(diffuse, glm::vec3(1.0f, 0.0f, 0.0f)), 1.0f) &&
                    near(LightmapDirectionalResponse(diffuse, up), 1.0f),
                "Undirected light ignores the normal");
        std::cout << "PASS lightmap directional response\n";
    }
}

int main()
{
    try
    {
        CheckValidity();
        CheckStacking();
        CheckPages();
        CheckDirectionalResponse();
        std::cout << "PASS lightmap layers\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
