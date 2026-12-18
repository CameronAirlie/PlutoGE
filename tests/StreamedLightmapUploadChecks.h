#pragma once
// A streamed section's lightmap pages reach the GPU through RhiSceneRenderer::WriteLightmapSlots: a band of rows per
// frame, never waited for, and the section counts as uploaded (BakedLightingComponent::IsSectionUploaded, which
// SceneStreaming waits on before loading its entities) only once its whole slot is written. docs/BAKED_LIGHTING.md
// "Streamed sections".
#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"

#include <glm/gtc/packing.hpp>

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

inline void CheckStreamedLightmapUpload(PlutoGE::render::rhi::IRenderDevice &device,
                                        PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error("Streamed lightmap upload: " + message);
    };
    shaders.virtualShadows = {};
    render::RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "scene renderer initialization failed");

    // One 2048x2048 irradiance layer is 32 MB a slot: two of the renderer's 16 MB bands.
    constexpr std::uint32_t size = 2048;
    const auto page = [&](glm::vec3 colour) {
        auto atlas = std::make_shared<render::LightmapAtlas>();
        atlas->width = atlas->height = size;
        render::LightmapLayer layer{render::LightmapEncoding::IrradianceShadowMask, {}};
        const std::uint16_t texel[4] = {glm::packHalf1x16(colour.r), glm::packHalf1x16(colour.g), glm::packHalf1x16(colour.b),
                                        glm::packHalf1x16(1.0f)};
        layer.texels.resize(atlas->PageValues());
        for (std::size_t index = 0; index < layer.texels.size(); ++index)
            layer.texels[index] = texel[index % 4];
        atlas->layers.push_back(std::move(layer));
        return std::shared_ptr<const render::LightmapAtlas>(std::move(atlas));
    };
    scene::Scene world;
    auto *entity = world.AddEntity(std::make_unique<scene::Entity>());
    auto *baked = entity->CreateComponent<scene::BakedLightingComponent>();
    scene::LightmapBakeOutput bake;
    bake.atlas = page({0.0f, 0.0f, 1.0f});
    render::LightmapRect rect;
    rect.scale = {0.5f, 0.5f};
    rect.offset = {0.25f, 0.25f};
    bake.rects[{1, 0}] = rect;
    scene::LightmapSectionBake section;
    section.scene = "section.plutoscene";
    section.rects[{2, 0}] = rect;
    bake.sections.push_back(std::move(section));
    bake.pageSize = {size, size};
    baked->SetBake(std::move(bake));
    require(baked->IsActive(), "the baked scene is not active");

    render::CameraData camera{glm::mat4(1), glm::mat4(1)};
    const auto frame = [&] {
        render::BasicLighting lighting;
        render::ResolveBakedLighting(lighting, &world, nullptr);
        require(lighting.bakedLighting.active, "the frame's baked lighting is not active");
        require(renderer.Render(64, 64, camera, lighting, {}, {}, {}, {}, {}, render::PostProcessDebugView::None, true, &world),
                "render failed");
    };
    frame();
    const auto ledger = baked->GetResidency().uploads;
    require(ledger && ledger->hasRenderer.load() && ledger->IsUploaded(0, baked->GetResidency().slots[0].serial),
            "the scene's own page was not recorded as uploaded");
    // The scene's own page, written whole into a texture created empty: slot 0, layer 0 reads its blue.
    const auto ownPageBlue = [&](const char *when) {
        const auto texels = device.ReadTextureRgbaFloat(renderer.GetLightmapAtlasTexture());
        const std::size_t centre = (std::size_t(size / 2) * size + size / 2) * 4;
        require(texels.size() == std::size_t(size) * size * 4 && texels[centre] == 0.0f && texels[centre + 2] == 1.0f &&
                    texels.back() == 1.0f,
                std::string("slot 0 does not hold the scene's page ") + when);
    };
    ownPageBlue("after the first frame");

    // Without a renderer nothing would wait; with one, the reserved slot is uploaded over two frames.
    const scene::SceneSectionID id = 1;
    require(baked->ReserveSection(id, 0, page({0.0f, 1.0f, 0.0f})), "reserving the section's slot failed");
    require(baked->GetResidency().slots.size() == 2 && !baked->IsSectionUploaded(id),
            "a reserved slot counts as uploaded before any frame wrote it");
    frame();
    require(!baked->IsSectionUploaded(id), "a 32 MB slot was written in one frame, not in bands");
    frame();
    require(baked->IsSectionUploaded(id), "the slot was not uploaded after two frames");
    ownPageBlue("after the texture grew for the section");

    // A section reserved again (streamed out and in) is written again, into the slot it frees.
    const auto firstSerial = baked->GetResidency().slots[1].serial;
    baked->DetachSection(id);
    frame();
    require(baked->ReserveSection(id, 0, page({1.0f, 0.0f, 0.0f})) && baked->GetResidency().slots[1].serial != firstSerial &&
                !baked->IsSectionUploaded(id),
            "a section reserved again was not written again");
    frame();
    frame();
    require(baked->IsSectionUploaded(id), "the section reserved again was not uploaded");
    renderer.Shutdown();
    std::cout << "PASS streamed lightmap upload: a 32 MB slot in two frames\n";
}
