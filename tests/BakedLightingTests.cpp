// Baked lighting (docs/BAKED_LIGHTING.md), CPU side: lightmap UV generation and packing, the lightmap file, light
// modes and their migration from the old Static flag, Baked Lighting persistence, and scene bakes that must produce
// static shadows in the shadow mask, baked direct light and bounce light.
#include "PlutoGE/render/LightmapUvs.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/render/SkylinePacker.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/SceneStreaming.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "../engine/scene/src/bake/BakeKernel.h"
#include "../engine/scene/src/lightmap/LightmapBake.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace PlutoGE;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // Rasterises a range's uv2 triangles at a resolution and counts texels claimed by more than one triangle.
    std::size_t CountUvOverlaps(const render::MeshData &data, render::LightmapUvRange range, int resolution)
    {
        std::vector<int> owner(std::size_t(resolution) * resolution, -1);
        std::size_t overlaps = 0;
        for (std::uint32_t offset = 0; offset + 2 < range.indexCount; offset += 3)
        {
            glm::vec2 p[3];
            for (int k = 0; k < 3; ++k)
            {
                const auto &uv = data.vertices[data.indices[range.indexOffset + offset + k]].uv2;
                p[k] = glm::vec2(uv[0], uv[1]) * float(resolution);
            }
            const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
            if (std::abs(area) < 1e-9f) continue;
            for (int y = 0; y < resolution; ++y)
                for (int x = 0; x < resolution; ++x)
                {
                    const glm::vec2 c(x + 0.5f, y + 0.5f);
                    const float b0 = ((p[1].x - c.x) * (p[2].y - c.y) - (p[1].y - c.y) * (p[2].x - c.x)) / area;
                    const float b1 = ((p[2].x - c.x) * (p[0].y - c.y) - (p[2].y - c.y) * (p[0].x - c.x)) / area;
                    const float b2 = 1.0f - b0 - b1;
                    // Strictly inside: shared edges are not overlaps.
                    if (b0 <= 1e-4f || b1 <= 1e-4f || b2 <= 1e-4f) continue;
                    auto &claimed = owner[std::size_t(y) * resolution + x];
                    if (claimed >= 0 && claimed != int(offset)) ++overlaps;
                    claimed = int(offset);
                }
        }
        return overlaps;
    }

    void CheckLightmapUvGeneration()
    {
        for (const char *shape : {"sphere", "cylinder", "quad"})
        {
            std::unique_ptr<render::Mesh> mesh(std::string(shape) == "sphere" ? render::Mesh::Sphere()
                                               : std::string(shape) == "cylinder" ? render::Mesh::Cylinder() : render::Mesh::Quad());
            Require(mesh->HasLightmapUvs(), std::string(shape) + " has no generated lightmap UVs");
            const auto &data = mesh->GetMeshData();
            const render::LightmapUvRange range{0, static_cast<std::uint32_t>(data.indices.size())};
            const auto check = render::CheckLightmapUvs(data, range);
            Require(check.Usable(), std::string(shape) + " lightmap UVs are unusable");
            Require(check.outside == 0 && check.degenerate == 0, std::string(shape) + " lightmap UVs leave 0..1 or collapse");
            Require(CountUvOverlaps(data, range, 256) == 0, std::string(shape) + " lightmap UV charts overlap");
            // Charts should fill a fair share of the layout (gutters and packing waste the rest).
            Require(check.uvArea > 0.3f, std::string(shape) + " lightmap UVs waste most of the layout: " + std::to_string(check.uvArea));
        }
        // Each submesh gets its own layout; vertices shared across charts are split, never stretched.
        std::unique_ptr<render::Mesh> cube(render::Mesh::Cube());
        render::MeshData data = cube->GetMeshData();
        std::vector<render::LightmapUvRange> ranges{{0, 18}, {18, 18}};
        const auto result = render::GenerateLightmapUvs(data, ranges);
        Require(result.charts >= 6, "Cube faces did not become separate charts");
        for (const auto &range : ranges)
        {
            Require(render::CheckLightmapUvs(data, range).Usable(), "Cube submesh lightmap UVs are unusable");
            Require(CountUvOverlaps(data, range, 128) == 0, "Cube submesh lightmap UV charts overlap");
        }
        std::cout << "PASS lightmap UV generation\n";
    }

    // The lightmap UV at a point of a mesh face: interpolated over the face's triangles (vertex normal `normal`),
    // projected along that normal's dominant axis.
    std::optional<glm::vec2> FaceLightmapUv(const render::Mesh &mesh, const glm::vec3 &point, const glm::vec3 &normal)
    {
        const auto &data = mesh.GetMeshData();
        const int axis = std::abs(normal.x) > 0.5f ? 0 : std::abs(normal.y) > 0.5f ? 1 : 2;
        const auto flat = [&](glm::vec3 p) { return axis == 0 ? glm::vec2(p.y, p.z) : axis == 1 ? glm::vec2(p.x, p.z) : glm::vec2(p.x, p.y); };
        const auto position = [](const render::MeshVertexData &v) { return glm::vec3(v.position[0], v.position[1], v.position[2]); };
        const glm::vec2 q = flat(point);
        for (std::size_t offset = 0; offset + 2 < data.indices.size(); offset += 3)
        {
            const auto &a = data.vertices[data.indices[offset]];
            const auto &b = data.vertices[data.indices[offset + 1]];
            const auto &c = data.vertices[data.indices[offset + 2]];
            if (glm::dot(glm::vec3(a.normal[0], a.normal[1], a.normal[2]), normal) < 0.99f)
                continue;
            const glm::vec2 pa = flat(position(a)), pb = flat(position(b)), pc = flat(position(c));
            const float area = (pb.x - pa.x) * (pc.y - pa.y) - (pb.y - pa.y) * (pc.x - pa.x);
            if (std::abs(area) < 1e-9f)
                continue;
            const float wb = ((q.x - pa.x) * (pc.y - pa.y) - (q.y - pa.y) * (pc.x - pa.x)) / area;
            const float wc = ((pb.x - pa.x) * (q.y - pa.y) - (pb.y - pa.y) * (q.x - pa.x)) / area;
            const float wa = 1.0f - wb - wc;
            if (wa < -1e-4f || wb < -1e-4f || wc < -1e-4f)
                continue;
            return glm::vec2(a.uv2[0], a.uv2[1]) * wa + glm::vec2(b.uv2[0], b.uv2[1]) * wb + glm::vec2(c.uv2[0], c.uv2[1]) * wc;
        }
        return std::nullopt;
    }

    // Summed uv2 area of a mesh's triangles facing `normal`.
    float FaceUvArea(const render::MeshData &data, const glm::vec3 &normal)
    {
        float area = 0.0f;
        for (std::size_t offset = 0; offset + 2 < data.indices.size(); offset += 3)
        {
            const auto &a = data.vertices[data.indices[offset]];
            const auto &b = data.vertices[data.indices[offset + 1]];
            const auto &c = data.vertices[data.indices[offset + 2]];
            if (glm::dot(glm::vec3(a.normal[0], a.normal[1], a.normal[2]), normal) < 0.99f)
                continue;
            area += 0.5f * std::abs((b.uv2[0] - a.uv2[0]) * (c.uv2[1] - a.uv2[1]) - (b.uv2[1] - a.uv2[1]) * (c.uv2[0] - a.uv2[0]));
        }
        return area;
    }

    // Stretched built-in shapes take a copy unwrapped at their scale, so their faces get uv2 area in proportion to
    // their world area; only static meshes in scenes with baked lighting take copies.
    void CheckScaleFittedLightmapUvs()
    {
        std::unique_ptr<render::Mesh> cube(render::Mesh::Cube());
        Require(cube->CanFitLightmapUvsToScale(), "The built-in cube cannot refit its lightmap UVs");
        const auto fitted = cube->CreateScaleFittedLightmapUvs({20.0f, 1.0f, 10.0f});
        Require(fitted && fitted->HasLightmapUvs(), "No scale-fitted cube");
        const auto &data = fitted->GetMeshData();
        const render::LightmapUvRange range{0, static_cast<std::uint32_t>(data.indices.size())};
        Require(render::CheckLightmapUvs(data, range).Usable() && CountUvOverlaps(data, range, 256) == 0,
                "Scale-fitted cube lightmap UVs are unusable or overlap");
        // Top 20x10 m against a side 10x1 m: 20 times the area, so 20 times the texels.
        const float ratio = FaceUvArea(data, {0, 1, 0}) / FaceUvArea(data, {1, 0, 0});
        Require(ratio > 15.0f && ratio < 25.0f, "Scale-fitted cube faces are not sized by world area: " + std::to_string(ratio));

        scene::Scene scene;
        render::Material material;
        const auto add = [&](glm::vec3 scale, bool isStatic) {
            auto entity = std::make_unique<scene::Entity>();
            entity->SetScale(scale);
            auto *mesh = entity->AddComponent(new scene::MeshComponent({cube.get(), &material}));
            mesh->SetStatic(isStatic);
            scene.AddEntity(std::move(entity));
            return mesh;
        };
        auto *stretched = add({20.0f, 1.0f, 10.0f}, true);
        auto *even = add({3.0f, 3.0f, 3.0f}, true);
        auto *moving = add({20.0f, 1.0f, 10.0f}, false);
        Require(stretched->GetLightmapMesh() == cube.get(), "A scene without baked lighting refitted a shared mesh");
        auto bakedEntity = std::make_unique<scene::Entity>();
        bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        scene.AddEntity(std::move(bakedEntity));
        Require(stretched->GetLightmapMesh() != cube.get(), "A stretched static cube kept the shared lightmap layout");
        Require(stretched->GetLightmapMesh() == stretched->GetLightmapMesh(), "The scale-fitted copy is rebuilt on every call");
        Require(even->GetLightmapMesh() == cube.get(), "An evenly scaled cube was refitted");
        Require(moving->GetLightmapMesh() == cube.get(), "A non-static cube was refitted");
        std::cout << "PASS scale-fitted lightmap UVs\n";
    }

    void CheckSkylinePacking()
    {
        std::mt19937 random(7);
        std::vector<render::PackSize> sizes;
        for (int index = 0; index < 300; ++index)
            sizes.push_back({1u + random() % 40u, 1u + random() % 40u});
        std::uint32_t height = 0;
        const auto positions = render::SkylinePacker::Pack(sizes, 256, 4096, &height);
        Require(positions.has_value(), "Skyline packing failed");
        std::vector<int> grid(256u * height, -1);
        double used = 0.0;
        for (std::size_t index = 0; index < sizes.size(); ++index)
        {
            const auto [x, y] = (*positions)[index];
            Require(x + sizes[index].width <= 256 && y + sizes[index].height <= height, "Packed rectangle leaves the strip");
            for (std::uint32_t py = y; py < y + sizes[index].height; ++py)
                for (std::uint32_t px = x; px < x + sizes[index].width; ++px)
                {
                    Require(grid[py * 256u + px] < 0, "Packed rectangles overlap");
                    grid[py * 256u + px] = int(index);
                }
            used += double(sizes[index].width) * sizes[index].height;
        }
        Require(used / (256.0 * height) > 0.7, "Skyline packing wastes over 30% of the strip");
        Require(!render::SkylinePacker::Pack(sizes, 256, 64).has_value(), "Packing ignores the height limit");

        // PackWhatFits fills a short bin with some of them and leaves the rest for the next bin.
        std::uint32_t binHeight = 0;
        const auto partial = render::SkylinePacker::PackWhatFits(sizes, 256, 64, &binHeight);
        Require(partial.size() == sizes.size() && binHeight <= 64, "PackWhatFits does not answer every size within the bin");
        std::vector<int> bin(256u * 64u, -1);
        std::size_t placed = 0;
        for (std::size_t index = 0; index < sizes.size(); ++index)
        {
            if (!partial[index])
                continue;
            ++placed;
            const auto [x, y] = *partial[index];
            Require(x + sizes[index].width <= 256 && y + sizes[index].height <= 64, "A rectangle PackWhatFits placed leaves the bin");
            for (std::uint32_t py = y; py < y + sizes[index].height; ++py)
                for (std::uint32_t px = x; px < x + sizes[index].width; ++px)
                {
                    Require(bin[py * 256u + px] < 0, "Rectangles PackWhatFits placed overlap");
                    bin[py * 256u + px] = int(index);
                }
        }
        Require(placed > 10 && placed < sizes.size(), "PackWhatFits should place some sizes, not none or all: " + std::to_string(placed));
        std::cout << "PASS skyline packing\n";
    }

    void CheckLightmapFile()
    {
        render::LightmapAtlas atlas;
        atlas.width = 5;
        atlas.height = 3;
        for (const auto encoding : {render::LightmapEncoding::IrradianceShadowMask, render::LightmapEncoding::SkyVisibility,
                                    render::LightmapEncoding::Directionality})
        {
            auto &layer = atlas.layers.emplace_back();
            layer.encoding = encoding;
            for (int index = 0; index < 5 * 3 * 4; ++index)
                layer.texels.push_back(glm::packHalf1x16(float(index) * 0.25f + float(atlas.layers.size())));
        }
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests" / "atlas.plutolightmap";
        std::string error;
        Require(scene::WriteLightmapFile(path, atlas, &error), "Lightmap write failed: " + error);
        const auto read = scene::ReadLightmapFile(path, &error);
        Require(read.has_value(), "Lightmap read failed: " + error);
        Require(read->width == 5 && read->height == 3 && read->layers.size() == 3 &&
                    read->layers[0].texels == atlas.layers[0].texels &&
                    read->Find(render::LightmapEncoding::SkyVisibility)->texels == atlas.layers[1].texels &&
                    read->Find(render::LightmapEncoding::Directionality)->texels == atlas.layers[2].texels,
                "Lightmap file does not round trip its layers");

        // The renderer stacks layers in LightmapLayerOrder and says where the optional ones went.
        const auto stacked = render::StackLightmapLayers(atlas);
        Require(stacked.layerCount == 3 && stacked.skyVisibilityLayer == 1 && stacked.directionalityLayer == 2 &&
                    stacked.texels.size() == 3u * 5 * 3 * 4,
                "Lightmap layers do not stack in order");

        const auto fileVersion = [&]
        {
            std::ifstream file(path, std::ios::binary);
            char magic[8] = {};
            std::uint32_t version = 0;
            file.read(magic, sizeof(magic));
            file.read(reinterpret_cast<char *>(&version), sizeof(version));
            return version;
        };
        // One page stays a version 2 file, which older builds read.
        Require(fileVersion() == 2, "A one-page atlas should be written as version 2");

        // Several pages: version 3, every layer holding every page.
        {
            render::LightmapAtlas paged = atlas;
            paged.pages = 3;
            for (auto &layer : paged.layers)
                for (std::uint32_t page = 1; page < 3; ++page)
                    for (std::size_t index = 0; index < atlas.PageValues(); ++index)
                        layer.texels.push_back(glm::packHalf1x16(float(page) * 100.0f + float(index)));
            Require(paged.IsValid(), "A three-page atlas is not valid");
            Require(scene::WriteLightmapFile(path, paged, &error), "Paged lightmap write failed: " + error);
            Require(fileVersion() == 3, "A paged atlas should be written as version 3");
            const auto pagedRead = scene::ReadLightmapFile(path, &error);
            Require(pagedRead.has_value() && pagedRead->pages == 3 && pagedRead->width == 5 && pagedRead->height == 3 &&
                        pagedRead->layers.size() == 3 && pagedRead->layers[0].texels == paged.layers[0].texels &&
                        pagedRead->layers[2].texels == paged.layers[2].texels,
                    "A paged lightmap file does not round trip: " + error);
            const auto pagedStack = render::StackLightmapLayers(paged);
            Require(pagedStack.pages == 3 && pagedStack.SliceCount() == 9 &&
                        pagedStack.texels.size() == 9 * paged.PageValues(),
                    "A paged atlas does not stack a slice per page and layer");
            // Slice page * layers + layer: page 2's sky visibility layer is slice 7.
            Require(pagedStack.texels[7 * paged.PageValues()] == paged.layers[1].texels[2 * paged.PageValues()],
                    "Paged atlas slices are not page-major");
            paged.pages = 0;
            Require(!paged.IsValid(), "An atlas with no pages is valid");
            Require(scene::WriteLightmapFile(path, atlas, &error), "Lightmap rewrite failed: " + error);
        }

        // Version 1 files (one layer named in the header) still read.
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            const char magic[8] = {'P', 'L', 'M', 'A', 'P', 0, 0, 0};
            const std::uint32_t header[4] = {1, static_cast<std::uint32_t>(render::LightmapEncoding::IrradianceShadowMask), 5, 3};
            file.write(magic, sizeof(magic));
            file.write(reinterpret_cast<const char *>(header), sizeof(header));
            file.write(reinterpret_cast<const char *>(atlas.layers[0].texels.data()),
                       static_cast<std::streamsize>(atlas.layers[0].texels.size() * sizeof(std::uint16_t)));
        }
        const auto legacy = scene::ReadLightmapFile(path, &error);
        Require(legacy.has_value() && legacy->layers.size() == 1 && legacy->layers[0].texels == atlas.layers[0].texels &&
                    render::StackLightmapLayers(*legacy).skyVisibilityLayer == -1,
                "A version 1 lightmap should read as one layer: " + error);
        // Truncated files are rejected, not read as garbage.
        std::filesystem::resize_file(path, 40);
        Require(!scene::ReadLightmapFile(path, &error).has_value(), "Truncated lightmap was accepted");
        std::cout << "PASS lightmap file\n";
    }

    void CheckLightModes()
    {
        scene::LightComponent light;
        light.Deserialize({{"Static", scene::PropertyType::Bool, "true"}});
        Require(light.GetBakeMode() == render::LightBakeMode::Mixed, "Static lights do not migrate to Mixed");
        light.Deserialize({{"Static", scene::PropertyType::Bool, "false"}});
        Require(light.GetBakeMode() == render::LightBakeMode::Realtime, "Non-static lights do not migrate to Realtime");
        light.SetBakeMode(render::LightBakeMode::Baked);
        scene::LightComponent copy;
        copy.Deserialize(light.Serialize());
        Require(copy.GetBakeMode() == render::LightBakeMode::Baked, "Light mode does not persist");
        std::cout << "PASS light modes\n";
    }

    float Channel(const render::LightmapAtlas &atlas, glm::vec2 uv, int channel,
                  render::LightmapEncoding encoding = render::LightmapEncoding::IrradianceShadowMask, std::uint32_t page = 0)
    {
        const auto *layer = atlas.Find(encoding);
        Require(layer != nullptr, "The atlas has no such layer");
        Require(page < atlas.pages, "The atlas has no such page");
        const auto x = std::min(std::uint32_t(uv.x * atlas.width), atlas.width - 1);
        const auto y = std::min(std::uint32_t(uv.y * atlas.height), atlas.height - 1);
        return glm::unpackHalf1x16(layer->texels[atlas.PageValues() * page + (std::size_t(y) * atlas.width + x) * 4 + channel]);
    }
    float Luminance(const render::LightmapAtlas &atlas, glm::vec2 uv, std::uint32_t page = 0)
    {
        constexpr auto kIrradiance = render::LightmapEncoding::IrradianceShadowMask;
        return Channel(atlas, uv, 0, kIrradiance, page) * 0.2126f + Channel(atlas, uv, 1, kIrradiance, page) * 0.7152f +
               Channel(atlas, uv, 2, kIrradiance, page) * 0.0722f;
    }

    // A 10 m floor (the built-in cube, whose top face has its own lightmap chart) under a 2 m box held 2 m above it.
    struct ShadowScene
    {
        scene::Scene scene;
        std::unique_ptr<render::Mesh> cube{render::Mesh::Cube()};
        render::Material material;
        scene::Entity *floor = nullptr;
        scene::Entity *box = nullptr;
        scene::LightComponent *sun = nullptr;

        explicit ShadowScene(render::LightBakeMode sunMode)
        {
            material.SetCastsShadow(true);
            auto floorEntity = std::make_unique<scene::Entity>();
            floorEntity->SetName("Floor");
            floorEntity->SetScale({10.0f, 0.2f, 10.0f});
            floorEntity->AddComponent(new scene::MeshComponent({cube.get(), &material}))->SetStatic(true);
            floor = floorEntity.get();
            scene.AddEntity(std::move(floorEntity));
            auto box = std::make_unique<scene::Entity>();
            box->SetName("Box");
            box->SetPosition({0.0f, 2.1f, 0.0f});
            box->SetScale({2.0f, 2.0f, 2.0f});
            box->AddComponent(new scene::MeshComponent({cube.get(), &material}))->SetStatic(true);
            this->box = box.get();
            scene.AddEntity(std::move(box));
            auto sunEntity = std::make_unique<scene::Entity>();
            sun = sunEntity->CreateComponent<scene::LightComponent>();
            sun->GetLight().type = scene::LightType::Directional;
            sun->GetLight().intensity = 3.0f;
            sun->GetLight().castsShadows = true;
            sun->GetLight().directionalShadowSettings.softness = 0.0f;
            sun->SetBakeMode(sunMode);
            sunEntity->SetRotation({-90.0f, 0.0f, 0.0f}); // straight down
            scene.AddEntity(std::move(sunEntity));
            auto sky = std::make_unique<scene::Entity>();
            sky->CreateComponent<scene::PhysicalSkyComponent>();
            scene.AddEntity(std::move(sky));
        }

        // The floor's top-face texel at face UV (u, v), through the layout the floor draws with (it is stretched, so a
        // copy fitted to its scale).
        glm::vec2 TopFace(const scene::BakedLightingComponent &baked, float u, float v) const
        {
            auto *mesh = floor->GetComponent<scene::MeshComponent>()->GetLightmapMesh();
            const auto uv = FaceLightmapUv(*mesh, {u - 0.5f, 0.5f, 0.5f - v}, {0, 1, 0});
            Require(uv.has_value(), "The floor's top face has no lightmap UV there");
            const glm::vec2 uv2 = *uv;
            const auto rect = baked.FindRect(floor->GetID(), 0);
            Require(rect.IsValid(), "The floor was not lightmapped");
            return uv2 * rect.scale + rect.offset;
        }
    };

    struct EntityIdPair
    {
        scene::EntityID file = 0;
    };

    scene::SceneBakeSettings LightmapOnly()
    {
        auto settings = scene::SceneBakeSettings::Final();
        settings.bakeProbeVolume = false;
        settings.bakeLightmaps = true;
        return settings;
    }

    void CheckMixedShadowMask()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded && result.lightmappedDrawCount == 2, "Mixed bake failed: " + result.message);
        const auto *baked = shadow.scene.GetBakedLighting();
        Require(baked && baked->HasBake() && baked->GetBake().hasShadowMask, "Mixed bake produced no shadow mask");
        const auto &atlas = *baked->GetBake().atlas;
        const float underBox = Channel(atlas, shadow.TopFace(*baked, 0.5f, 0.5f), 3);
        const float open = Channel(atlas, shadow.TopFace(*baked, 0.1f, 0.1f), 3);
        Require(underBox < 0.05f, "The box casts no static shadow in the mask: " + std::to_string(underBox));
        Require(open > 0.95f, "Open floor is shadowed in the mask: " + std::to_string(open));
        Require(Luminance(atlas, shadow.TopFace(*baked, 0.1f, 0.1f)) > 0.0f, "Sky light was not baked");

        // The sky visibility layer, seen along the floor's normal (a + dot(rgb, up)). Open floor sees the whole sky
        // above it. Under the box (a 2 m square 1 m above the floor) the L1 form is 1/3 (the share of the sphere left
        // visible: half of it minus the box's 2pi/3 sr) plus 0.223 (twice the visible mean direction's up component:
        // (1 - 0.554) / 2, 0.554 being the box's form factor), about 0.556.
        const auto skyUp = [](const render::LightmapAtlas &layers, glm::vec2 uv)
        {
            using render::LightmapEncoding;
            return Channel(layers, uv, 3, LightmapEncoding::SkyVisibility) + Channel(layers, uv, 1, LightmapEncoding::SkyVisibility);
        };
        const float skyOpen = skyUp(atlas, shadow.TopFace(*baked, 0.1f, 0.1f));
        const float skyUnderBox = skyUp(atlas, shadow.TopFace(*baked, 0.5f, 0.5f));
        Require(skyOpen > 0.85f, "Open floor should see the sky: " + std::to_string(skyOpen));
        // The denoiser keeps that occlusion (its value stop does not average the open floor into it).
        Require(std::abs(skyUnderBox - 0.556f) < 0.08f, "The box should hide a third of the sky from the floor under it: " +
                                                            std::to_string(skyUnderBox));
        // Unfiltered, the texel under the box's centre holds the visibility the box leaves.
        auto settings = shadow.scene.GetBakedLighting()->GetBakeSettings();
        settings.denoise = false;
        settings.skyVisibilitySamples = 256;
        shadow.scene.GetBakedLighting()->SetBakeSettings(settings);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Unfiltered sky visibility bake failed");
        const auto *raw = shadow.scene.GetBakedLighting();
        const float rawUnderBox = skyUp(*raw->GetBake().atlas, shadow.TopFace(*raw, 0.5f, 0.5f));
        Require(std::abs(rawUnderBox - 0.556f) < 0.06f, "Sky visibility under the box is not the box's L1 occlusion (0.556): " +
                                                            std::to_string(rawUnderBox));
        std::cout << "PASS mixed sun shadow mask and sky visibility\n";
    }

    // The mask's shadow edge is anti-aliased: a texel the box's edge crosses holds the share of it in light, not 0 or
    // 1, so the edge does not step at the texel grid. The box sits off the grid so its edge crosses texels.
    void CheckShadowMaskAntialiasing()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        shadow.box->SetPosition({0.137f, 2.1f, 0.0f});
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Anti-aliasing bake failed: " + result.message);
        const auto *baked = shadow.scene.GetBakedLighting();
        const auto &atlas = *baked->GetBake().atlas;
        // Along the floor's middle row, across the box's edge at x = 1.137 m (face u 0.6137).
        int partial = 0;
        float previous = 0.0f;
        bool monotonic = true;
        for (float u = 0.55f; u <= 0.68f; u += 0.0025f)
        {
            const float mask = Channel(atlas, shadow.TopFace(*baked, u, 0.5f), 3);
            if (mask > 0.1f && mask < 0.9f)
                ++partial;
            monotonic = monotonic && mask >= previous - 0.02f;
            previous = mask;
        }
        Require(partial > 0, "No texel along the box's shadow edge holds a partial mask: the edge is stepped");
        Require(monotonic, "The mask across the shadow edge does not rise from shadow to light");
        Require(Channel(atlas, shadow.TopFace(*baked, 0.5f, 0.5f), 3) < 0.05f, "The middle of the box's shadow is lit");
        Require(Channel(atlas, shadow.TopFace(*baked, 0.85f, 0.5f), 3) > 0.95f, "Open floor is shadowed");
        std::cout << "PASS anti-aliased shadow mask edge (" << partial << " partial samples)\n";
    }

    // A switched-off Baked Lighting (object inactive or component disabled) is switched back on by a bake or a setting,
    // never joined by a second one: two would share one lightmap file, and turning the old one back on would put its
    // outdated layout in use.
    void CheckBakedLightingNeverDuplicated()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto &first = shadow.scene.EnsureBakedLighting();
        first.GetOwner()->SetActive(false);
        Require(shadow.scene.GetBakedLighting() == nullptr, "An inactive Baked Lighting is still in use");
        Require(shadow.scene.FindBakedLighting() == &first, "FindBakedLighting does not find the switched-off one");
        Require(&shadow.scene.EnsureBakedLighting() == &first && first.GetOwner()->IsActive(),
                "EnsureBakedLighting did not switch the inactive Baked Lighting back on");
        first.SetEnabled(false);
        Require(&shadow.scene.EnsureBakedLighting() == &first && first.IsEnabled(),
                "EnsureBakedLighting did not switch the disabled component back on");
        // A bake while it is off bakes into it.
        first.GetOwner()->SetActive(false);
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Bake with a switched-off Baked Lighting failed: " + result.message);
        Require(shadow.scene.GetSceneBakedLightingComponents().size() == 1, "The bake added a second Baked Lighting");
        Require(shadow.scene.GetBakedLighting() == &first && first.HasBake(), "The bake did not go to the existing Baked Lighting");
        std::cout << "PASS a switched-off Baked Lighting is reused, not duplicated\n";
    }

    void CheckBakedDirectLight()
    {
        ShadowScene shadow(render::LightBakeMode::Baked);
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Baked bake failed: " + result.message);
        const auto *baked = shadow.scene.GetBakedLighting();
        const auto &atlas = *baked->GetBake().atlas;
        Require(!baked->GetBake().hasShadowMask, "A Baked sun wrote a shadow mask");
        const float lit = Luminance(atlas, shadow.TopFace(*baked, 0.1f, 0.1f));
        const float shadowed = Luminance(atlas, shadow.TopFace(*baked, 0.5f, 0.5f));
        // 3 lux straight down is 3 / pi mean radiance on the open floor. A Mixed sun keeps that light realtime, so
        // the same floor baked with a Mixed sun holds everything but it (sky and bounce are identical).
        ShadowScene mixed(render::LightBakeMode::Mixed);
        Require(scene::SceneBaker().Bake(mixed.scene, LightmapOnly()).succeeded, "Mixed comparison bake failed");
        const auto *mixedBaked = mixed.scene.GetBakedLighting();
        const float mixedLit = Luminance(*mixedBaked->GetBake().atlas, mixed.TopFace(*mixedBaked, 0.1f, 0.1f));
        const float bakedDirect = lit - mixedLit;
        Require(std::abs(bakedDirect - 3.0f / 3.14159f) < 0.1f * 3.0f / 3.14159f,
                "A Baked sun's direct light is not 3/pi: " + std::to_string(bakedDirect));
        Require(shadowed < lit * 0.5f, "The Baked sun's shadow under the box is missing");
        // Under the box, light arrives by bounce and from the sky around it.
        Require(shadowed > 0.0f, "Nothing reaches the floor under the box");
        std::cout << "PASS baked sun direct light\n";
    }

    // Directional lightmaps (LightmapEncoding::Directionality): open floor under a tilted Baked sun keeps a dominant
    // direction leaning towards the sun, and the response at the baked normal matches the stored radiance.
    void CheckDirectionalBake()
    {
        ShadowScene shadow(render::LightBakeMode::Baked);
        auto *sunEntity = shadow.sun->GetOwner();
        sunEntity->SetRotation({-55.0f, 30.0f, 0.0f});
        const glm::vec3 towardsSun = glm::normalize(glm::vec3(sunEntity->GetWorldTransform()[2]));
        Require(towardsSun.y > 0.5f, "The test sun should shine down onto the floor");
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Directional bake failed: " + result.message);
        const auto *baked = shadow.scene.GetBakedLighting();
        Require(baked->GetBakeSettings().directionality == render::LightmapDirectionality::DominantDirection,
                "New Baked Lighting objects bake directional lightmaps");
        const auto &atlas = *baked->GetBake().atlas;
        Require(atlas.Find(render::LightmapEncoding::Directionality) != nullptr, "The bake has no directionality layer");
        // The open corner away from the box's shadow.
        const glm::vec2 uv = shadow.TopFace(*baked, 0.1f, 0.1f);
        const auto direction = [&](int channel) { return Channel(atlas, uv, channel, render::LightmapEncoding::Directionality); };
        const glm::vec3 v(direction(0), direction(1), direction(2));
        const float response = direction(3);
        const glm::vec2 horizontal(v.x, v.z), sunHorizontal(towardsSun.x, towardsSun.z);
        const float leaning = glm::dot(glm::normalize(horizontal), glm::normalize(sunHorizontal));
        Require(glm::length(v) > 0.5f && glm::length(v) <= 1.001f, "A sunlit texel's direction should be strong: " +
                                                                     std::to_string(glm::length(v)));
        Require(leaning > 0.9f && glm::length(horizontal) > 0.2f,
                "The direction should lean towards the sun: " + std::to_string(leaning));
        Require(v.y > 0.0f && std::abs(response - (0.5f + 0.5f * v.y)) < 0.02f,
                "The stored response is f(n_bake) for the floor's normal: " + std::to_string(response));

        // Off: no layer. And scenes saved before the setting existed keep baking without one.
        auto settings = baked->GetBakeSettings();
        settings.directionality = render::LightmapDirectionality::None;
        shadow.scene.GetBakedLighting()->SetBakeSettings(settings);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Non-directional bake failed");
        Require(!shadow.scene.GetBakedLighting()->GetBake().atlas->Find(render::LightmapEncoding::Directionality),
                "A non-directional bake wrote a directionality layer");
        scene::BakedLightingComponent roundTrip;
        auto properties = shadow.scene.GetBakedLighting()->Serialize();
        roundTrip.Deserialize(properties);
        Require(roundTrip.GetBakeSettings().directionality == render::LightmapDirectionality::None,
                "Directional Lightmaps does not persist");
        std::erase_if(properties, [](const scene::Property &property) { return property.name == "Directional Lightmaps"; });
        scene::BakedLightingComponent legacy;
        settings.directionality = render::LightmapDirectionality::DominantDirection;
        legacy.SetBakeSettings(settings);
        legacy.Deserialize(properties);
        Require(legacy.GetBakeSettings().directionality == render::LightmapDirectionality::None,
                "Scenes saved without the setting should not bake directional lightmaps");
        std::cout << "PASS directional lightmaps\n";
    }

    void CheckBakePersistence()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Bake for persistence failed");
        auto *baked = shadow.scene.GetBakedLighting();
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests" / "scene.plutolightmap";
        std::string error;
        Require(scene::WriteLightmapFile(path, *baked->GetBake().atlas, &error), "Atlas write failed: " + error);
        baked->SetAtlasReference(path.generic_string());
        baked->SetLightingMode(scene::SceneLightingMode::Realtime);
        auto settings = baked->GetBakeSettings();
        settings.texelsPerUnit = 7.5f;
        baked->SetBakeSettings(settings);

        scene::BakedLightingComponent loaded;
        loaded.Deserialize(baked->Serialize());
        Require(loaded.GetLightingMode() == scene::SceneLightingMode::Realtime, "Lighting mode does not persist");
        Require(loaded.GetBakeSettings().texelsPerUnit == 7.5f, "Bake settings do not persist");
        Require(loaded.HasBake(), "The bake does not load from its atlas file");
        Require(loaded.FindRect(shadow.floor->GetID(), 0) == baked->FindRect(shadow.floor->GetID(), 0), "Lightmap rects do not persist");
        Require(loaded.GetBake().hasShadowMask && glm::length(loaded.GetBake().shadowMaskDirection - baked->GetBake().shadowMaskDirection) < 1e-5f,
                "The shadow mask's light does not persist");
        Require(!loaded.IsActive(), "Realtime lighting mode reports baked lighting as active");
        std::cout << "PASS baked lighting persistence\n";
    }

    // A built-in cube stretched into a floor gets the requested texel density on its top face.
    void CheckStretchedFloorDensity()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        shadow.floor->SetScale({40.0f, 0.5f, 20.0f});
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Stretched floor bake failed");
        const auto *bakedLighting = shadow.scene.GetBakedLighting();
        const auto &atlas = *bakedLighting->GetBake().atlas;
        const auto rect = bakedLighting->FindRect(shadow.floor->GetID(), 0);
        auto *mesh = shadow.floor->GetComponent<scene::MeshComponent>()->GetLightmapMesh();
        const double texels = double(FaceUvArea(mesh->GetMeshData(), {0, 1, 0})) * rect.scale.x * rect.scale.y * atlas.width * atlas.height;
        const double perMetre = std::sqrt(texels / (40.0 * 20.0));
        const double requested = bakedLighting->GetBakeSettings().texelsPerUnit;
        Require(perMetre > requested * 0.75 && perMetre < requested * 1.4,
                "The stretched floor's top face has " + std::to_string(perMetre) + " texels per metre, not " + std::to_string(requested));
        std::cout << "PASS stretched floor texel density\n";
    }

    // The bake's BVH returns what an exhaustive search returns: the closest hit's distance, and for occlusion queries
    // whether anything accepted lies within range, over tiny and huge triangles together and with shadow opt-outs.
    void CheckBakeBvhMatchesBruteForce()
    {
        std::mt19937 random(1234);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        const auto point = [&](float extent) { return glm::vec3(unit(random), unit(random), unit(random)) * extent - extent * 0.5f; };
        std::vector<scene::bake::BakeTriangle> triangles(600);
        for (std::size_t index = 0; index < triangles.size(); ++index)
        {
            const float size = index % 10 == 0 ? 120.0f : index % 3 == 0 ? 4.0f : 0.3f;
            const glm::vec3 centre = point(80.0f);
            for (auto &corner : triangles[index].worldPositions)
                corner = centre + point(size);
            triangles[index].castsShadow = index % 4 != 0;
        }
        const auto acceleration = scene::bake::BuildAccelerationStructure(triangles);
        const auto bruteForce = [&](const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, bool shadowRay)
        {
            float closest = maxDistance;
            bool found = false;
            for (const auto &triangle : triangles)
            {
                if (shadowRay && !triangle.castsShadow) continue;
                const glm::vec3 e1 = triangle.worldPositions[1] - triangle.worldPositions[0];
                const glm::vec3 e2 = triangle.worldPositions[2] - triangle.worldPositions[0];
                const glm::vec3 p = glm::cross(direction, e2);
                const float det = glm::dot(e1, p);
                if (std::abs(det) < 1e-8f) continue;
                const glm::vec3 s = origin - triangle.worldPositions[0];
                const float u = glm::dot(s, p) / det;
                if (u < 0.0f || u > 1.0f) continue;
                const glm::vec3 q = glm::cross(s, e1);
                const float v = glm::dot(direction, q) / det;
                if (v < 0.0f || u + v > 1.0f) continue;
                const float t = glm::dot(e2, q) / det;
                if (t <= scene::bake::kMinRayHitDistance || t >= closest) continue;
                closest = t;
                found = true;
            }
            return found ? std::optional<float>(closest) : std::nullopt;
        };
        int hits = 0;
        for (int ray = 0; ray < 4000; ++ray)
        {
            const glm::vec3 origin = point(90.0f);
            const glm::vec3 direction = glm::normalize(point(2.0f) + glm::vec3(1e-3f));
            const float maxDistance = ray % 2 ? std::numeric_limits<float>::max() : 5.0f + unit(random) * 60.0f;
            const bool shadowRay = ray % 3 == 0;
            const auto expected = bruteForce(origin, direction, maxDistance, shadowRay);
            const auto hit = scene::bake::TraceScene(origin, direction, maxDistance, triangles, acceleration, nullptr, shadowRay);
            Require(expected.has_value() == hit.has_value(), "BVH and brute force disagree on a hit for ray " + std::to_string(ray));
            if (hit)
            {
                ++hits;
                Require(std::abs(hit->distance - *expected) <= 1e-4f * std::max(1.0f, *expected),
                        "BVH closest hit " + std::to_string(hit->distance) + " is not the nearest " + std::to_string(*expected));
            }
            Require(scene::bake::TraceOcclusion(origin, direction, maxDistance, triangles, acceleration, nullptr, shadowRay) ==
                        expected.has_value(), "BVH occlusion disagrees with brute force for ray " + std::to_string(ray));
        }
        Require(hits > 400, "Too few rays hit the test triangles to check the BVH: " + std::to_string(hits));
        std::cout << "PASS bake BVH matches brute force\n";
    }

    // Lightmap Scale sets a mesh's density relative to the scene's; 0 leaves it out of the atlas but in the bake.
    void CheckLightmapScale()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        shadow.floor->SetScale({40.0f, 0.5f, 20.0f});
        auto *floorMesh = shadow.floor->GetComponent<scene::MeshComponent>();
        floorMesh->SetLightmapScale(0.5f);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Half-scale floor bake failed");
        const auto *bakedLighting = shadow.scene.GetBakedLighting();
        const auto &atlas = *bakedLighting->GetBake().atlas;
        const auto rect = bakedLighting->FindRect(shadow.floor->GetID(), 0);
        const double texels = double(FaceUvArea(floorMesh->GetLightmapMesh()->GetMeshData(), {0, 1, 0})) *
                              rect.scale.x * rect.scale.y * atlas.width * atlas.height;
        const double perMetre = std::sqrt(texels / (40.0 * 20.0));
        const double requested = bakedLighting->GetBakeSettings().texelsPerUnit * 0.5;
        Require(perMetre > requested * 0.75 && perMetre < requested * 1.4,
                "A half-scale floor has " + std::to_string(perMetre) + " texels per metre, not " + std::to_string(requested));

        floorMesh->SetLightmapScale(0.0f);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Bake with an unlightmapped static mesh failed");
        Require(!shadow.scene.GetBakedLighting()->FindRect(shadow.floor->GetID(), 0).IsValid(),
                "A mesh with Lightmap Scale 0 should have no lightmap texels");

        const auto saved = floorMesh->Serialize();
        floorMesh->SetLightmapScale(1.0f);
        floorMesh->Deserialize(saved);
        Require(floorMesh->GetLightmapScale() == 0.0f, "Lightmap Scale does not persist");
        floorMesh->SetLightmapScale(1.0f);
        for (const auto &property : floorMesh->Serialize())
            Require(property.name != "Lightmap Scale", "The default Lightmap Scale should not be written");
        std::cout << "PASS lightmap scale\n";
    }

    // A static ground plane kilometres wide (Bistro's 10 km "Floor") is capped and baked at lower density on its own;
    // every other draw keeps the requested density, and the report names the capped draw.
    void CheckOversizedDrawCapped()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        shadow.floor->SetScale({40.0f, 0.5f, 20.0f});
        auto ground = std::make_unique<scene::Entity>();
        ground->SetName("Huge Ground");
        ground->SetPosition({0.0f, -5.0f, 0.0f});
        ground->SetScale({10000.0f, 0.1f, 10000.0f});
        ground->AddComponent(new scene::MeshComponent({shadow.cube.get(), &shadow.material}))->SetStatic(true);
        auto *groundEntity = shadow.scene.AddEntity(std::move(ground));
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Bake with a huge ground plane failed");
        Require(result.message.find("too large for the atlas") != std::string::npos &&
                    result.message.find("Huge Ground") != std::string::npos,
                "The capped ground plane is not reported: " + result.message);
        const auto *bakedLighting = shadow.scene.GetBakedLighting();
        const auto &atlas = *bakedLighting->GetBake().atlas;
        Require(bakedLighting->FindRect(groundEntity->GetID(), 0).IsValid(), "The capped ground plane has no lightmap texels");
        const auto rect = bakedLighting->FindRect(shadow.floor->GetID(), 0);
        auto *mesh = shadow.floor->GetComponent<scene::MeshComponent>()->GetLightmapMesh();
        const double texels = double(FaceUvArea(mesh->GetMeshData(), {0, 1, 0})) * rect.scale.x * rect.scale.y * atlas.width * atlas.height;
        const double perMetre = std::sqrt(texels / (40.0 * 20.0));
        const double requested = bakedLighting->GetBakeSettings().texelsPerUnit;
        Require(perMetre > requested * 0.75 && perMetre < requested * 1.4,
                "A huge ground plane lowered the floor to " + std::to_string(perMetre) + " texels per metre, not " +
                    std::to_string(requested));
        std::cout << "PASS oversized draw capped alone\n";
    }

    // Draws that overflow one page go onto more pages at the requested density; with Max Atlas Pages 1 the density
    // drops instead, as before pages existed.
    void CheckLayoutPages()
    {
        std::vector<scene::lightmap::LightmapTarget> targets(40);
        for (auto &target : targets)
        {
            target.worldArea = 625.0; // 25 m x 25 m: 100 x 100 texels at 4 per metre
            target.uvArea = 1.0;
            target.uvMax = {1.0f, 1.0f};
        }
        scene::LightmapBakeSettings settings;
        settings.maxAtlasSize = 512;
        settings.texelsPerUnit = 4.0f;
        settings.maxPages = 4;
        const auto paged = scene::lightmap::LayoutTargets(targets, settings);
        Require(paged.has_value(), "Forty draws did not lay out on four pages");
        Require(paged->pages >= 2 && paged->pages <= 4 && paged->width == 512 && paged->height <= 512,
                "Forty 100-texel draws should fill 2 to 4 pages of 512: " + std::to_string(paged->pages));
        Require(paged->texelsPerUnit == 4.0f, "Paging lowered the density to " + std::to_string(paged->texelsPerUnit));
        std::vector<int> owner(std::size_t(paged->width) * paged->height * paged->pages, -1);
        std::vector<bool> pageUsed(paged->pages, false);
        for (std::size_t index = 0; index < paged->placements.size(); ++index)
        {
            const auto &placement = paged->placements[index];
            Require(placement.rect.page < paged->pages, "A draw is placed past the last page");
            pageUsed[placement.rect.page] = true;
            Require(placement.origin.x + placement.size.width <= paged->width &&
                        placement.origin.y + placement.size.height <= paged->height,
                    "A draw leaves its page");
            // The packed rect carries the page in its U offset's whole part.
            const glm::vec4 packed = placement.rect.Packed();
            Require(std::floor(packed.z) == float(placement.rect.page) &&
                        std::abs(packed.z - std::floor(packed.z) - placement.rect.offset.x) < 1e-5f,
                    "The packed rect does not carry the draw's page");
            for (std::uint32_t y = placement.origin.y; y < placement.origin.y + placement.size.height; ++y)
                for (std::uint32_t x = placement.origin.x; x < placement.origin.x + placement.size.width; ++x)
                {
                    auto &texel = owner[(std::size_t(placement.rect.page) * paged->height + y) * paged->width + x];
                    Require(texel < 0, "Draws overlap on a page");
                    texel = int(index);
                }
        }
        for (const bool used : pageUsed)
            Require(used, "A page holds no draws");

        settings.maxPages = 1;
        const auto single = scene::lightmap::LayoutTargets(targets, settings);
        Require(single.has_value() && single->pages == 1 && single->texelsPerUnit < 3.0f,
                "With one page the density should drop below 3 texels per metre");
        std::cout << "PASS lightmap layout pages\n";
    }

    // A draw wider than a quarter of the page (an arena floor) fills a page of its own at full density when there may
    // be more pages; with one page it is capped as before. A draw that would stay blurry even on a whole page (a ground
    // plane kilometres wide) keeps the small cap instead of wasting a page.
    void CheckLayoutLargeDraw()
    {
        std::vector<scene::lightmap::LightmapTarget> targets(2);
        for (auto &target : targets)
        {
            target.uvArea = 1.0;
            target.uvMax = {1.0f, 1.0f};
        }
        targets[0].worldArea = 100.0 * 100.0; // 400 texels at 4 per metre: over the 128-texel quarter of 512
        targets[1].worldArea = 10.0 * 10.0;
        scene::LightmapBakeSettings settings;
        settings.maxAtlasSize = 512;
        settings.texelsPerUnit = 4.0f;
        settings.maxPages = 4;
        const auto paged = scene::lightmap::LayoutTargets(targets, settings);
        Require(paged.has_value(), "A 100 m floor did not lay out on four pages");
        Require(!paged->placements[0].capped && std::abs(paged->placements[0].texelsPerUnit - 4.0f) < 1e-4f,
                "With pages a 100 m floor should keep 4 texels per metre, not " +
                    std::to_string(paged->placements[0].texelsPerUnit));
        settings.maxPages = 1;
        const auto single = scene::lightmap::LayoutTargets(targets, settings);
        Require(single.has_value() && single->placements[0].capped && single->placements[0].texelsPerUnit < 1.5f,
                "With one page a 100 m floor should be capped to a quarter of it");
        settings.maxPages = 4;
        targets[0].worldArea = 10000.0 * 10000.0;
        const auto ground = scene::lightmap::LayoutTargets(targets, settings);
        Require(ground.has_value() && ground->placements[0].capped &&
                    ground->placements[0].size.width <= 128 && ground->placements[0].size.height <= 128,
                "A 10 km ground plane should keep the quarter-page cap");
        std::cout << "PASS lightmap layout large draw\n";
    }

    // The Lightmap Filter is saved and loaded, new and older scenes read bicubically, and the renderer's frame says so.
    void CheckLightmapFilter()
    {
        scene::BakedLightingComponent component;
        Require(component.GetLightmapFilter() == scene::LightmapFilter::Bicubic, "Lightmaps should filter bicubically by default");
        component.SetLightmapFilter(scene::LightmapFilter::Bilinear);
        scene::BakedLightingComponent loaded;
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetLightmapFilter() == scene::LightmapFilter::Bilinear, "Lightmap Filter does not persist");
        std::vector<scene::Property> legacy;
        for (const auto &property : component.Serialize())
            if (property.name != "Lightmap Filter")
                legacy.push_back(property);
        scene::BakedLightingComponent older;
        older.Deserialize(legacy);
        Require(older.GetLightmapFilter() == scene::LightmapFilter::Bicubic, "A scene saved before the filter should read bicubically");
        std::cout << "PASS lightmap filter\n";
    }

    // A scene too big for one small page bakes onto several, and draws on later pages hold their own lighting: the
    // sunlit top of every block is brighter than its underside, wherever the block landed.
    void CheckPagedBake()
    {
        ShadowScene shadow(render::LightBakeMode::Baked);
        auto bakedEntity = std::make_unique<scene::Entity>();
        auto *component = bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        auto settings = component->GetBakeSettings();
        // Small pages and a low density, so every block fits under the per-draw cap and the blocks still overflow a page.
        settings.maxAtlasSize = 128;
        settings.texelsPerUnit = 2.0f;
        settings.maxPages = 8;
        settings.indirectSamples = 16;
        settings.skyVisibilitySamples = 0;
        settings.bounces = 1;
        component->SetBakeSettings(settings);
        shadow.scene.AddEntity(std::move(bakedEntity));
        shadow.floor->GetComponent<scene::MeshComponent>()->SetLightmapScale(0.0f);
        std::vector<scene::Entity *> blocks;
        for (int index = 0; index < 40; ++index)
        {
            auto block = std::make_unique<scene::Entity>();
            block->SetName("Block " + std::to_string(index));
            block->SetPosition({30.0f + float(index % 6) * 8.0f, 3.0f, float(index / 6) * 8.0f});
            block->SetScale({3.0f, 3.0f, 3.0f});
            block->AddComponent(new scene::MeshComponent({shadow.cube.get(), &shadow.material}))->SetStatic(true);
            blocks.push_back(shadow.scene.AddEntity(std::move(block)));
        }
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded, "Paged bake failed: " + result.message);
        const auto *baked = shadow.scene.GetBakedLighting();
        Require(baked == component, "The bake did not use the scene's Baked Lighting");
        const auto &atlas = *baked->GetBake().atlas;
        Require(atlas.pages > 1 && atlas.IsValid(), "The scene should need more than one 128 page: " + result.message);
        Require(result.message.find("page") != std::string::npos, "The bake report does not mention pages: " + result.message);
        Require(result.message.find("too large") == std::string::npos, "A block was capped: " + result.message);
        Require(baked->GetBakeSettings().texelsPerUnit == settings.texelsPerUnit, "The bake changed the requested density");

        std::uint32_t laterPageBlocks = 0;
        for (auto *block : blocks)
        {
            const auto rect = baked->FindRect(block->GetID(), 0);
            Require(rect.IsValid(), block->GetName() + " was not lightmapped");
            auto *mesh = block->GetComponent<scene::MeshComponent>()->GetLightmapMesh();
            const auto top = FaceLightmapUv(*mesh, {0.0f, 0.5f, 0.0f}, {0, 1, 0});
            const auto bottom = FaceLightmapUv(*mesh, {0.0f, -0.5f, 0.0f}, {0, -1, 0});
            Require(top && bottom, block->GetName() + " has no lightmap UV on its top or bottom");
            const float lit = Luminance(atlas, *top * rect.scale + rect.offset, rect.page);
            const float under = Luminance(atlas, *bottom * rect.scale + rect.offset, rect.page);
            Require(lit > 0.8f * 3.0f / 3.14159f && lit > under * 2.0f,
                    block->GetName() + " on page " + std::to_string(rect.page) + " reads " + std::to_string(lit) +
                        " on top and " + std::to_string(under) + " underneath");
            if (rect.page > 0)
                ++laterPageBlocks;
        }
        Require(laterPageBlocks > 0, "No block landed past the first page");

        // The rects keep their pages through a save, and Max Atlas Pages persists; scenes saved before it bake to one page.
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests" / "paged.plutolightmap";
        std::string error;
        Require(scene::WriteLightmapFile(path, atlas, &error), "Paged atlas write failed: " + error);
        component->SetAtlasReference(path.generic_string());
        scene::BakedLightingComponent loaded;
        loaded.Deserialize(baked->Serialize());
        Require(loaded.GetBakeSettings().maxPages == 8, "Max Atlas Pages does not persist");
        Require(loaded.HasBake() && loaded.GetBake().atlas->pages == atlas.pages, "The paged atlas does not load back");
        for (auto *block : blocks)
            Require(loaded.FindRect(block->GetID(), 0) == baked->FindRect(block->GetID(), 0), "Paged lightmap rects do not persist");
        auto legacyProperties = baked->Serialize();
        std::erase_if(legacyProperties, [](const scene::Property &property) { return property.name == "Max Atlas Pages"; });
        scene::BakedLightingComponent legacy;
        legacy.Deserialize(legacyProperties);
        Require(legacy.GetBakeSettings().maxPages == 1, "A scene saved before Max Atlas Pages should keep one page");
        Require(scene::BakedLightingComponent().GetBakeSettings().maxPages == 4, "New scenes should allow four pages");
        // With one page the density drops, and the report says which setting buys it back.
        settings.maxPages = 1;
        component->SetBakeSettings(settings);
        const auto onePage = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(onePage.succeeded && onePage.message.find("Texels Per Unit was lowered") != std::string::npos &&
                    onePage.message.find("raise Max Atlas Pages") != std::string::npos,
                "A bake that lowered the density does not point at Max Atlas Pages: " + onePage.message);
        Require(result.message.find("was lowered") == std::string::npos, "The paged bake reported a lowered density");
        Require(onePage.warnings && !result.warnings, "Only the bake that lowered the density should flag warnings");
        Require(scene::LightmapPageMegabytes(scene::LightmapBakeSettings{}) == 96,
                "A default 2048 page with three layers should cost 96 MB");
        std::cout << "PASS paged bake\n";
    }


    // Streamed sections' pages share one texture array with the scene's (render::LightmapResidency): smaller pages
    // sit at a slot's top-left with their rects scaled to it, and layers an atlas lacks read as neutral.
    void CheckLightmapResidency()
    {
        render::LightmapAtlas small;
        small.width = 2;
        small.height = 3;
        small.pages = 2;
        small.layers.push_back({render::LightmapEncoding::IrradianceShadowMask, {}});
        for (std::size_t value = 0; value < small.PageValues() * small.pages; ++value)
            small.layers[0].texels.push_back(glm::packHalf1x16(float(value + 1)));
        render::LightmapResidency residency;
        residency.width = 4;
        residency.height = 4;
        residency.layers = {render::LightmapEncoding::IrradianceShadowMask, render::LightmapEncoding::Directionality};
        residency.slots.resize(3);
        residency.slots[2] = {std::make_shared<const render::LightmapAtlas>(small), 1, 7};
        Require(residency.IsValid() && residency.LayerIndex(render::LightmapEncoding::Directionality) == 1 &&
                    residency.LayerIndex(render::LightmapEncoding::SkyVisibility) == -1,
                "Residency layers are not addressed by encoding");

        const auto stacked = render::StackLightmapSlot(residency, 2);
        Require(stacked.size() == residency.SliceValues() * 2, "A slot does not stack one slice per layer");
        // Page 1's first texel at the slot's top-left; the texel right of the page's last column is empty.
        Require(stacked[0] == small.layers[0].texels[small.PageValues()], "The page is not at the slot's top-left");
        const std::size_t secondRow = 4 * 4; // one slot row of four RGBA texels
        Require(stacked[secondRow] == small.layers[0].texels[small.PageValues() + 2 * 4], "Page rows are not slot rows");
        Require(stacked[2 * 4] == 0, "Texels outside the page are not empty");
        // The atlas has no directionality: its texels respond 1 at every normal.
        const auto *direction = stacked.data() + residency.SliceValues();
        const glm::vec4 neutral(glm::unpackHalf1x16(direction[0]), glm::unpackHalf1x16(direction[1]),
                                glm::unpackHalf1x16(direction[2]), glm::unpackHalf1x16(direction[3]));
        Require(std::abs(render::LightmapDirectionalResponse(neutral, glm::vec3(0, 1, 0)) - 1.0f) < 1e-6f &&
                    std::abs(render::LightmapDirectionalResponse(neutral, glm::vec3(1, 0, 0)) - 1.0f) < 1e-6f,
                "A missing directionality layer does not read as neutral");
        Require(std::ranges::all_of(render::StackLightmapSlot(residency, 0), [](std::uint16_t v) { return v == 0; }),
                "A free slot is not empty");

        // A texel centre of the 2x3 page lands on the same texel centre of the 4x4 slot, two slots on.
        render::LightmapRect rect{glm::vec2(0.5f, 1.0f / 3.0f), glm::vec2(0.5f, 1.0f / 3.0f), 1};
        const auto moved = render::LightmapRectInSlot(rect, 2, 3, 4, 4, 2);
        const glm::vec2 uv2(0.5f, 0.5f);
        const glm::vec2 pageTexel = (uv2 * rect.scale + rect.offset) * glm::vec2(2.0f, 3.0f);
        const glm::vec2 slotTexel = (uv2 * moved.scale + moved.offset) * glm::vec2(4.0f, 4.0f);
        Require(moved.page == 3 && glm::length(pageTexel - slotTexel) < 1e-5f, "A rect moved to a slot reads other texels");
        Require(render::LightmapRectInSlot(rect, 4, 4, 4, 4, 0) == rect, "A page of the slot's size changed its rects");
        std::cout << "PASS lightmap residency\n";
    }

    // A scene and a streamed section baked together: the section's block shadows the scene's floor, the section's
    // texels go into its own atlas keyed by its file's entity IDs, and the pages follow the section in and out.
    void CheckStreamedSectionBake()
    {
        using assets::Project;
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        const std::string cubeReference(Project::kBuiltinCubeMeshReference);
        auto *cube = assets.LoadMeshAsset(cubeReference);
        Require(cube && cube->HasLightmapUvs(), "The built-in cube has no lightmap UVs");
        const auto directory = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests";
        std::filesystem::create_directories(directory);
        const auto sectionPath = (directory / "section.plutoscene").generic_string();
        EntityIdPair block;
        {
            scene::Scene section;
            auto entity = std::make_unique<scene::Entity>();
            entity->SetName("Section Block");
            entity->SetPosition({3.0f, 2.0f, 3.0f});
            entity->SetScale({1.5f, 1.5f, 1.5f});
            auto *mesh = entity->CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{
                .mesh = cube, .material = assets.LoadMaterialAsset(std::string(Project::kBuiltinDefaultShadedMaterialReference))});
            mesh->SetMeshAssetReference(cubeReference);
            mesh->SetStatic(true);
            block.file = section.AddEntity(std::move(entity))->GetID();
            std::string error;
            Require(scene::SceneSerializer::Save(section, sectionPath, &error), "Section save failed: " + error);
        }

        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto bakedEntity = std::make_unique<scene::Entity>();
        auto *component = bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        component->SetStreamedSections({sectionPath});
        shadow.scene.AddEntity(std::move(bakedEntity));
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded && result.lightmappedDrawCount == 3, "Section bake failed: " + result.message);
        Require(result.message.find("section") != std::string::npos, "The bake report does not name the section: " + result.message);
        const auto &bake = component->GetBake();
        Require(bake.atlas && bake.rects.size() == 2 && bake.sections.size() == 1, "The bake did not split the scene and its section");
        const auto &sectionBake = bake.sections.front();
        Require(sectionBake.scene == sectionPath && sectionBake.atlas && sectionBake.rects.size() == 1 &&
                    sectionBake.rects.contains({block.file, 0}),
                "The section's rects are not keyed by its file's entity IDs");
        Require(bake.pageSize.x >= std::max(bake.atlas->width, sectionBake.atlas->width) &&
                    bake.pageSize.y >= std::max(bake.atlas->height, sectionBake.atlas->height),
                "The page size does not hold every atlas");
        // The section's block shadows the scene's floor (its sun is straight down), and the block's top is sunlit.
        const float underBlock = Channel(*bake.atlas, shadow.TopFace(*component, 0.8f, 0.2f), 3);
        const float open = Channel(*bake.atlas, shadow.TopFace(*component, 0.2f, 0.8f), 3);
        Require(underBlock < 0.05f && open > 0.95f, "The section's block does not shadow the scene's floor: " +
                                                        std::to_string(underBlock) + " under it, " + std::to_string(open) + " in the open");
        // Without the section loaded, the renderer holds only the scene's pages.
        Require(component->GetResidency().slots.size() == bake.atlas->pages && component->GetAttachedSectionCount() == 0,
                "Section pages are resident before the section loads");

        // Saved and loaded again: the section's atlas stays on disk until the section streams in.
        std::string error;
        const auto ownPath = directory / "streamed.plutolightmap";
        const auto sectionAtlasPath = directory / "streamed_section.plutolightmap";
        Require(scene::WriteLightmapFile(ownPath, *bake.atlas, &error) &&
                    scene::WriteLightmapFile(sectionAtlasPath, *sectionBake.atlas, &error), "Atlas write failed: " + error);
        component->SetAtlasReference(ownPath.generic_string());
        component->SetSectionAtlasReference(0, sectionAtlasPath.generic_string());
        scene::Scene world;
        auto worldEntity = std::make_unique<scene::Entity>();
        auto *loaded = worldEntity->CreateComponent<scene::BakedLightingComponent>();
        world.AddEntity(std::move(worldEntity));
        loaded->Deserialize(component->Serialize());
        Require(loaded->GetStreamedSections() == component->GetStreamedSections(), "Streamed Sections do not persist");
        Require(loaded->HasBake() && loaded->GetBake().sections.size() == 1 && !loaded->GetBake().sections[0].atlas &&
                    loaded->GetBake().sections[0].rects == sectionBake.rects && loaded->GetBake().pageSize == bake.pageSize,
                "The section bake does not persist, or its atlas loads before the section");
        Require(loaded->FindRect(shadow.floor->GetID(), 0).IsValid(), "The scene's own rects do not load");
        Require(loaded->FindSectionBake(sectionPath) == 0 && loaded->FindSectionBake(directory / "other.plutoscene") == -1,
                "The section bake is not found by its scene's path");

        auto &streaming = world.GetStreaming();
        const auto stream = [&]() {
            const auto id = streaming.Load(sectionPath);
            Require(id != 0, "Section request rejected");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (streaming.Status(id).state != scene::SceneSectionState::Active)
            {
                Require(streaming.Status(id).state != scene::SceneSectionState::Failed, "Section load failed: " + streaming.Status(id).error);
                Require(std::chrono::steady_clock::now() < deadline, "Section streaming timed out");
                streaming.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return id;
        };
        const auto ownSlots = static_cast<std::uint32_t>(loaded->GetBake().atlas->pages);
        const auto id = stream();
        auto *loadedBlock = world.FindEntityByName("Section Block");
        Require(loadedBlock && loadedBlock->GetID() != block.file, "The section did not load with fresh entity IDs");
        const auto rect = loaded->FindRect(loadedBlock->GetID(), 0);
        const auto &residency = loaded->GetResidency();
        Require(loaded->GetAttachedSectionCount() == 1 && residency.slots.size() == ownSlots + sectionBake.atlas->pages,
                "The section's pages did not join the residency");
        Require(rect.IsValid() && rect.page == ownSlots + sectionBake.rects.at({block.file, 0}).page,
                "The loaded block's rect is not in the section's slots");
        Require(rect == render::LightmapRectInSlot(sectionBake.rects.at({block.file, 0}), sectionBake.atlas->width,
                                                   sectionBake.atlas->height, residency.width, residency.height, ownSlots),
                "The loaded block's rect is not scaled to the slot");
        Require(render::StackLightmapSlot(residency, ownSlots)[0] == sectionBake.atlas->layers[0].texels[0],
                "The section's slot does not hold its first page");
        Require(loaded->FindRect(shadow.floor->GetID(), 0).page < ownSlots, "The scene's own rects moved");
        const auto firstSerial = residency.slots[ownSlots].serial;

        // Unloaded, its pages and rects go; loaded again, it takes the freed slots and is uploaded again.
        Require(streaming.Unload(id), "Section unload failed");
        Require(loaded->GetAttachedSectionCount() == 0 && loaded->GetResidency().slots.size() == ownSlots &&
                    !loaded->FindRect(loadedBlock->GetID(), 0).IsValid(),
                "The unloaded section's pages or rects remain");
        world.Update(0);
        stream();
        auto *reloadedBlock = world.FindEntityByName("Section Block");
        Require(reloadedBlock && loaded->FindRect(reloadedBlock->GetID(), 0).page == rect.page &&
                    loaded->GetResidency().slots[ownSlots].serial != firstSerial,
                "A reloaded section does not reuse its freed slots");
        streaming.Reset();
        Require(loaded->GetAttachedSectionCount() == 0, "Reset left section pages resident");
        world.Update(0);

        // With a renderer drawing the scene (it marks slots in the ledger as it uploads them, RhiSceneRenderer::
        // WriteLightmapSlots), a section's pages are reserved and uploaded before its entities load.
        auto ledger = loaded->GetResidency().uploads;
        Require(ledger != nullptr, "The residency has no upload ledger");
        ledger->MarkUploaded(0, loaded->GetResidency().slots[0].serial);
        const auto waiting = streaming.Load(sectionPath);
        Require(waiting != 0, "Section request rejected");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (loaded->GetAttachedSectionCount() == 0)
        {
            Require(streaming.Status(waiting).state != scene::SceneSectionState::Failed, "Section load failed");
            Require(std::chrono::steady_clock::now() < deadline, "The section's pages were never reserved");
            streaming.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (int pump = 0; pump < 10; ++pump)
            streaming.Pump();
        Require(streaming.Status(waiting).state == scene::SceneSectionState::Ready && !world.FindEntityByName("Section Block") &&
                    !loaded->IsSectionUploaded(waiting) && loaded->GetResidency().slots.size() == ownSlots + sectionBake.atlas->pages,
                "A section loaded before its reserved pages were uploaded");
        for (std::uint32_t slot = ownSlots; slot < loaded->GetResidency().slots.size(); ++slot)
            ledger->MarkUploaded(slot, loaded->GetResidency().slots[slot].serial);
        streaming.Pump();
        auto *uploadedBlock = world.FindEntityByName("Section Block");
        Require(streaming.Status(waiting).state == scene::SceneSectionState::Active && uploadedBlock &&
                    loaded->FindRect(uploadedBlock->GetID(), 0).page == ownSlots,
                "A section whose pages were uploaded did not load with its rects");

        // Rects attached before their slots are uploaded (a renderer too slow for the wait) apply once they are.
        const auto uploadedId = uploadedBlock->GetID();
        Require(streaming.Unload(waiting), "Section unload failed");
        const scene::SceneSectionID direct = 1000;
        const std::unordered_map<scene::EntityID, scene::EntityID> remap{{block.file, uploadedId}};
        Require(loaded->AttachSection(direct, 0, sectionBake.atlas, remap), "Direct attach failed");
        Require(!loaded->FindRect(uploadedId, 0).IsValid(), "Rects applied before their slots were uploaded");
        loaded->PublishUploadedSections();
        Require(!loaded->FindRect(uploadedId, 0).IsValid(), "Rects published before their slots were uploaded");
        for (std::uint32_t slot = ownSlots; slot < loaded->GetResidency().slots.size(); ++slot)
            ledger->MarkUploaded(slot, loaded->GetResidency().slots[slot].serial);
        loaded->PublishUploadedSections();
        Require(loaded->FindRect(uploadedId, 0).IsValid(), "Uploaded rects were not published");
        loaded->DetachSection(direct);
        Require(!loaded->FindRect(uploadedId, 0).IsValid() && loaded->GetAttachedSectionCount() == 0,
                "A detached section's rects remain");
        std::cout << "PASS streamed section bake\n";
    }

    void CheckStreamedSectionVolumes()
    {
        // An Ambient Light Volume inside a streamed section is baked with the level (probes only, and with lightmaps),
        // stored in the persistent scene by the section file's entity ID, and given to the loaded volume on streaming.
        using assets::Project;
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        const std::string cubeReference(Project::kBuiltinCubeMeshReference);
        auto *cube = assets.LoadMeshAsset(cubeReference);
        const auto directory = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests";
        std::filesystem::create_directories(directory);
        const auto sectionPath = (directory / "volume_section.plutoscene").generic_string();
        scene::EntityID volumeFile = 0;
        {
            scene::Scene section;
            auto block = std::make_unique<scene::Entity>();
            block->SetName("Section Block");
            block->SetPosition({3.0f, 2.0f, 3.0f});
            auto *mesh = block->CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{
                .mesh = cube, .material = assets.LoadMaterialAsset(std::string(Project::kBuiltinDefaultShadedMaterialReference))});
            mesh->SetMeshAssetReference(cubeReference);
            mesh->SetStatic(true);
            section.AddEntity(std::move(block));
            auto entity = std::make_unique<scene::Entity>();
            entity->SetName("Section Volume");
            entity->SetPosition({3.0f, 2.0f, 3.0f});
            auto *volume = entity->CreateComponent<scene::AmbientLightVolumeComponent>();
            volume->SetSize({4.0f, 4.0f, 4.0f});
            volume->Configure(2.0f, 0.02f, 8, 64);
            volumeFile = section.AddEntity(std::move(entity))->GetID();
            std::string error;
            Require(scene::SceneSerializer::Save(section, sectionPath, &error), "Section save failed: " + error);
        }

        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto bakedEntity = std::make_unique<scene::Entity>();
        auto *component = bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        component->SetStreamedSections({sectionPath});
        shadow.scene.AddEntity(std::move(bakedEntity));
        auto probesOnly = scene::SceneBakeSettings::Final();
        probesOnly.bakeLightmaps = false;
        probesOnly.probesOnly = true;
        probesOnly.bakeProbeVolume = true;
        auto result = scene::SceneBaker().Bake(shadow.scene, probesOnly);
        Require(result.succeeded, "Section volume bake failed: " + result.message);
        Require(component->GetBake().sections.size() == 1 && component->GetBake().sections[0].volumes.contains(volumeFile) &&
                    component->GetBake().sections[0].volumes.at(volumeFile)->IsValid() && !component->HasBake(),
                "A probes-only bake did not keep the section's volume, keyed by its file's entity ID, without lightmaps");
        const auto baked = *component->GetBake().sections[0].volumes.at(volumeFile);

        // Persisted with the scene, and given to the volume when its section streams in.
        scene::Scene world;
        auto worldEntity = std::make_unique<scene::Entity>();
        auto *loaded = worldEntity->CreateComponent<scene::BakedLightingComponent>();
        world.AddEntity(std::move(worldEntity));
        loaded->Deserialize(component->Serialize());
        Require(loaded->GetBake().sections.size() == 1 && loaded->GetBake().sections[0].volumes.contains(volumeFile),
                "The section's volume does not persist");
        const auto &persisted = *loaded->GetBake().sections[0].volumes.at(volumeFile);
        Require(persisted.resolution == baked.resolution && persisted.irradiance.size() == baked.irradiance.size() &&
                    std::abs(persisted.irradiance[0].x - baked.irradiance[0].x) < 1e-3f,
                "The section's volume changed in the save");
        auto &streaming = world.GetStreaming();
        const auto id = streaming.Load(sectionPath);
        Require(id != 0, "Section request rejected");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (streaming.Status(id).state != scene::SceneSectionState::Active)
        {
            Require(streaming.Status(id).state != scene::SceneSectionState::Failed, "Section load failed: " + streaming.Status(id).error);
            Require(std::chrono::steady_clock::now() < deadline, "Section streaming timed out");
            streaming.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto *volumeEntity = world.FindEntityByName("Section Volume");
        auto *volume = volumeEntity ? volumeEntity->GetComponent<scene::AmbientLightVolumeComponent>() : nullptr;
        Require(volume && volume->HasUsableBake() && volume->GetBakedVolume().resolution == baked.resolution,
                "The streamed section's volume did not take its baked probes");
        Require(world.GetBakedProbeVolumes().size() == 1, "The streamed volume does not light the scene");
        streaming.Reset();

        // A bake of lightmaps and probes keeps both for the section.
        result = scene::SceneBaker().Bake(shadow.scene, scene::SceneBakeSettings::Final());
        Require(result.succeeded, "Full bake failed: " + result.message);
        Require(component->GetBake().sections.size() == 1 && !component->GetBake().sections[0].rects.empty() &&
                    component->GetBake().sections[0].volumes.contains(volumeFile),
                "A full bake lost the section's lightmaps or volume");
        std::cout << "PASS streamed section volumes\n";
    }

    void CheckUnusableTargetsReported()
    {
        // A static mesh without lightmap UVs is reported, not baked into other draws' texels.
        scene::Scene scene;
        render::MeshConfig config;
        std::unique_ptr<render::Mesh> source(render::Mesh::Cube());
        config.data = source->GetMeshData();
        std::unique_ptr<render::Mesh> withoutUvs(render::Mesh::FromConfig(config));
        render::Material material;
        auto entity = std::make_unique<scene::Entity>();
        entity->SetName("No UVs");
        entity->AddComponent(new scene::MeshComponent({withoutUvs.get(), &material}))->SetStatic(true);
        scene.AddEntity(std::move(entity));
        auto sky = std::make_unique<scene::Entity>();
        sky->CreateComponent<scene::PhysicalSkyComponent>();
        scene.AddEntity(std::move(sky));
        scene::SceneBakeResult result = scene::SceneBaker().Bake(scene, LightmapOnly());
        Require(!result.succeeded && result.message.find("lightmap UVs") != std::string::npos,
                "A mesh without lightmap UVs is not reported: " + result.message);
        std::cout << "PASS unusable lightmap targets reported\n";
    }
    // Shadowmask (Mixed Shadows: Moving Objects Only): the probes record the Mixed sun's static shadow for moving
    // objects, and the renderer and the editor's status agree on when it applies.
    void CheckShadowmaskBake()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        Require(!scene::DescribeMixedShadows(shadow.scene).shadowmask, "Shadowmask needs a bake");
        auto settings = scene::SceneBakeSettings::Final();
        settings.probeSpacing = 0.5f;
        const auto result = scene::SceneBaker().Bake(shadow.scene, settings);
        Require(result.succeeded, "Shadowmask bake failed: " + result.message);

        // The default bake's automatic probes record the sun, so moving objects take static shadows from them.
        const auto automaticStatus = scene::DescribeMixedShadows(shadow.scene);
        Require(automaticStatus.shadowmask && !automaticStatus.warning,
                "Automatic probes should give moving objects the sun's static shadows: " + automaticStatus.message);
        // The checks below read a grid's probes: the legacy automatic grid (SceneBakeSettings::AutomaticProbes).
        settings.automaticProbes = scene::SceneBakeSettings::AutomaticProbes::Grid;
        Require(scene::SceneBaker().Bake(shadow.scene, settings).succeeded, "Shadowmask grid bake failed");
        const auto volumes = shadow.scene.GetBakedProbeVolumes();
        Require(!volumes.empty() && volumes.front()->HasSunVisibility(), "The probe bake has no sun visibility");
        const auto &volume = *volumes.front();
        float underBox = 1.0f, open = 0.0f;
        for (std::size_t i = 0; i < volume.positions.size(); ++i)
        {
            const glm::vec4 probe = volume.positions[i];
            if (probe.w < 0.5f || probe.y < 0.15f || probe.y > 1.0f) continue;
            if (std::abs(probe.x) < 0.6f && std::abs(probe.z) < 0.6f) underBox = std::min(underBox, volume.sunVisibility[i]);
            if (std::abs(probe.x) > 3.0f && std::abs(probe.z) > 3.0f) open = std::max(open, volume.sunVisibility[i]);
        }
        Require(underBox < 0.1f, "A probe under the box should be in the sun's static shadow: " + std::to_string(underBox));
        Require(open > 0.9f, "A probe in the open should see the sun: " + std::to_string(open));

        auto *baked = shadow.scene.GetBakedLighting();
        Require(baked && baked->GetMixedShadows() == scene::MixedShadowMode::Shadowmask, "New scenes should default to shadowmask");
        render::CameraData camera;
        Require(render::BuildSceneLighting(camera, &shadow.scene).bakedLighting.shadowmask, "The renderer does not apply shadowmask");
        const auto status = scene::DescribeMixedShadows(shadow.scene);
        Require(status.shadowmask && !status.warning, "The editor should report shadowmask as working: " + status.message);

        // A turned sun no longer matches the bake: every caster is realtime again, and the editor says why. The light
        // follows its transform when the scene updates (LightComponent::Update), as it does every frame.
        shadow.sun->GetOwner()->SetRotation({-60.0f, 0.0f, 0.0f});
        shadow.sun->Update(0.0f);
        Require(!render::BuildSceneLighting(camera, &shadow.scene).bakedLighting.shadowmask, "A turned sun must not use the old bake");
        Require(scene::DescribeMixedShadows(shadow.scene).warning, "The editor should ask for a rebake after the sun turns");
        shadow.sun->GetOwner()->SetRotation({-90.0f, 0.0f, 0.0f});
        shadow.sun->Update(0.0f);

        baked->SetMixedShadows(scene::MixedShadowMode::Realtime);
        Require(!render::BuildSceneLighting(camera, &shadow.scene).bakedLighting.shadowmask, "All Realtime must turn shadowmask off");
        std::cout << "PASS shadowmask bake\n";
    }

    void CheckMixedShadowsSetting()
    {
        scene::BakedLightingComponent component;
        component.SetMixedShadows(scene::MixedShadowMode::Realtime);
        scene::BakedLightingComponent loaded;
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetMixedShadows() == scene::MixedShadowMode::Realtime, "Mixed Shadows does not persist");
        component.SetMixedShadows(scene::MixedShadowMode::Shadowmask);
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetMixedShadows() == scene::MixedShadowMode::Shadowmask, "Shadowmask does not persist");
        // Scenes saved before the setting rendered every caster in realtime, and keep doing so.
        scene::BakedLightingComponent legacy;
        legacy.Deserialize({{"Lighting Mode", scene::PropertyType::Enum, "1"}});
        Require(legacy.GetMixedShadows() == scene::MixedShadowMode::Realtime, "Older scenes should load as All Realtime");
        std::cout << "PASS mixed shadows setting\n";
    }

    // Realtime GI: new Baked Lighting objects leave DDGI and SSGI off while baked, scenes saved before the setting keep
    // them running, and the renderer turns them off only while a bake is active.
    void CheckRealtimeGiSetting()
    {
        scene::BakedLightingComponent component;
        Require(component.GetRealtimeGi() == scene::RealtimeGiMode::OffWhileBaked, "New scenes should leave realtime GI off while baked");
        component.SetRealtimeGi(scene::RealtimeGiMode::AlongsideBake);
        scene::BakedLightingComponent loaded;
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetRealtimeGi() == scene::RealtimeGiMode::AlongsideBake, "Realtime GI: Alongside Bake does not persist");
        component.SetRealtimeGi(scene::RealtimeGiMode::OffWhileBaked);
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetRealtimeGi() == scene::RealtimeGiMode::OffWhileBaked, "Realtime GI: Off While Baked does not persist");
        scene::BakedLightingComponent legacy;
        legacy.Deserialize({{"Lighting Mode", scene::PropertyType::Enum, "1"}});
        Require(legacy.GetRealtimeGi() == scene::RealtimeGiMode::AlongsideBake, "Older scenes should keep realtime GI running");
        // Auto Bake (the editor rebaking by itself): off unless the scene asks, and saved with it.
        Require(!component.GetAutoBake() && !legacy.GetAutoBake(), "Auto Bake should be off by default");
        component.SetAutoBake(true);
        loaded.Deserialize(component.Serialize());
        Require(loaded.GetAutoBake(), "Auto Bake does not persist");
        component.SetAutoBake(false);
        loaded.Deserialize(component.Serialize());
        Require(!loaded.GetAutoBake(), "Turning Auto Bake off does not persist");

        ShadowScene shadow(render::LightBakeMode::Mixed);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Realtime GI bake failed");
        auto *baked = shadow.scene.GetBakedLighting();
        render::CameraData camera;
        Require(render::BuildSceneLighting(camera, &shadow.scene).bakedLighting.realtimeGiOff,
                "The renderer should turn realtime GI off in a baked scene");
        baked->SetRealtimeGi(scene::RealtimeGiMode::AlongsideBake);
        Require(!render::BuildSceneLighting(camera, &shadow.scene).bakedLighting.realtimeGiOff,
                "Alongside Bake must keep realtime GI running");
        baked->SetRealtimeGi(scene::RealtimeGiMode::OffWhileBaked);
        baked->SetLightingMode(scene::SceneLightingMode::Realtime);
        const auto realtime = render::BuildSceneLighting(camera, &shadow.scene).bakedLighting;
        Require(!realtime.active && !realtime.realtimeGiOff, "A Realtime lighting mode must keep realtime GI running");
        std::cout << "PASS realtime GI setting\n";
    }

    // The denoiser removes sampling noise from the open floor without washing out the box's contact occlusion: against
    // a converged, unfiltered reference, a low-sample bake is closer once denoised both in the open and near the box,
    // and the floor under the box keeps the occlusion the box gives it.
    void CheckDenoiserKeepsContactDetail()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Denoiser bake failed");
        constexpr int kSide = 40; // the floor's top face at 4 texels per metre
        struct Field
        {
            std::vector<float> sky, irradiance; // sky visibility along the floor's normal, irradiance luminance
        };
        const auto bake = [&](bool denoise, int samples)
        {
            auto *component = shadow.scene.GetBakedLighting();
            auto settings = component->GetBakeSettings();
            settings.denoise = denoise;
            settings.skyVisibilitySamples = samples;
            settings.indirectSamples = samples;
            component->SetBakeSettings(settings);
            Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Denoiser comparison bake failed");
            const auto *baked = shadow.scene.GetBakedLighting();
            const auto &atlas = *baked->GetBake().atlas;
            Field field;
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                {
                    const auto uv = shadow.TopFace(*baked, (x + 0.5f) / kSide, (y + 0.5f) / kSide);
                    field.sky.push_back(Channel(atlas, uv, 3, render::LightmapEncoding::SkyVisibility) +
                                        Channel(atlas, uv, 1, render::LightmapEncoding::SkyVisibility));
                    field.irradiance.push_back(Luminance(atlas, uv));
                }
            return field;
        };
        // RMS error against the reference over the open floor (2.5 m or more from the box's axis) or near the box.
        const auto error = [&](const std::vector<float> &values, const std::vector<float> &reference, bool open)
        {
            double sum = 0.0;
            int count = 0;
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                {
                    const float distance = std::max(std::abs((x + 0.5f) / kSide - 0.5f), std::abs((y + 0.5f) / kSide - 0.5f)) * 10.0f;
                    if ((distance > 2.5f) != open || distance > 4.6f) // the face's edge texels hold the dilated border
                        continue;
                    const auto index = std::size_t(y) * kSide + x;
                    sum += double(values[index] - reference[index]) * (values[index] - reference[index]);
                    ++count;
                }
            return float(std::sqrt(sum / std::max(count, 1)));
        };
        const auto centre = [&](const std::vector<float> &values)
        {
            constexpr int c = kSide / 2;
            return 0.25f * (values[(c - 1) * kSide + c - 1] + values[(c - 1) * kSide + c] + values[c * kSide + c - 1] + values[c * kSide + c]);
        };
        const Field reference = bake(false, 1024), raw = bake(false, 32), denoised = bake(true, 32);
        const float skyOpen = error(denoised.sky, reference.sky, true), skyNear = error(denoised.sky, reference.sky, false);
        const float lightOpen = error(denoised.irradiance, reference.irradiance, true);
        const float lightNear = error(denoised.irradiance, reference.irradiance, false);
        Require(skyOpen < 0.4f * error(raw.sky, reference.sky, true),
                "The denoiser leaves sky visibility noise on the open floor: " + std::to_string(skyOpen));
        Require(lightOpen < 0.6f * error(raw.irradiance, reference.irradiance, true),
                "The denoiser leaves irradiance noise on the open floor: " + std::to_string(lightOpen));
        // A filter that blurs across the occlusion gradient is no closer to the reference near the box than the noise.
        Require(skyNear < 0.6f * error(raw.sky, reference.sky, false),
                "The denoiser blurs the sky occlusion near the box: " + std::to_string(skyNear));
        Require(lightNear < 0.75f * error(raw.irradiance, reference.irradiance, false),
                "The denoiser blurs the irradiance near the box: " + std::to_string(lightNear));
        Require(std::abs(centre(denoised.sky) - centre(reference.sky)) < 0.07f,
                "The denoiser washes out the sky occlusion under the box: " + std::to_string(centre(denoised.sky)) + " instead of " +
                    std::to_string(centre(reference.sky)));
        std::cout << "PASS denoiser keeps contact detail\n";
    }

    // Automatic probes (docs/ADAPTIVE_PROBE_VOLUMES.md): a scene without probe volumes gets adaptive probes fitted to its
    // static geometry, kept by the Baked Lighting object; the bake creates no volume object. A placed Adaptive Probe
    // Volume replaces them, and with Automatic Probes off and no volume the bake reports that nothing lights moving
    // objects.
    void CheckAutomaticProbes()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto settings = scene::SceneBakeSettings::Final();
        settings.bakeLightmaps = false;
        settings.bakeProbeVolume = true;
        settings.probesOnly = true;
        auto result = scene::SceneBaker().Bake(shadow.scene, settings);
        Require(result.succeeded && result.message.find("Automatic probes:") != std::string::npos,
                "A scene without volumes baked no automatic probes: " + result.message);
        Require(shadow.scene.GetAmbientLightVolumes().empty() && shadow.scene.GetAdaptiveProbeVolumes().empty(),
                "The bake created a probe volume object");
        auto *baked = shadow.scene.GetBakedLighting();
        Require(baked && baked->GetAutomaticProbeVolume() && baked->HasUsableAutomaticProbes(),
                "The Baked Lighting object does not keep the automatic probes");
        const auto &automatic = *baked->GetAutomaticProbeVolume();
        // The 10 x 10 m floor is covered, with room around it.
        Require(automatic.origin.x < -5.0f && automatic.origin.z < -5.0f && automatic.origin.x + automatic.size.x > 5.0f &&
                    automatic.origin.y + automatic.size.y > 3.1f,
                "The automatic probes do not cover the static geometry");
        Require(automatic.hasSunVisibility && automatic.hasSkyVisibility, "The automatic probes left out sun or sky visibility");
        auto active = shadow.scene.GetActiveAdaptiveProbes();
        Require(active.automatic && active.volume == baked->GetAutomaticProbeVolume(), "The renderer is not given the automatic probes");
        // A Realtime scene leaves them unused.
        baked->SetLightingMode(scene::SceneLightingMode::Realtime);
        Require(!shadow.scene.GetActiveAdaptiveProbes().volume, "A Realtime scene still draws the automatic probes");
        baked->SetLightingMode(scene::SceneLightingMode::Baked);

        // The settings persist; the probes stay in memory while their file is unnamed.
        baked->SetAutomaticProbeSpacing(2.5f);
        scene::BakedLightingComponent loaded;
        loaded.SetAutomaticProbes(false);
        loaded.Deserialize(baked->Serialize());
        Require(loaded.GetAutomaticProbes() && std::abs(loaded.GetAutomaticProbeSpacing() - 2.5f) < 1e-5f,
                "Automatic Probes settings do not persist");
        baked->Deserialize(baked->Serialize());
        Require(baked->GetAutomaticProbeVolume() != nullptr, "Re-reading the scene's own properties dropped unsaved probes");
        // Saved and loaded through their file.
        const auto file = std::filesystem::temp_directory_path() / "PlutoGEAutomaticProbesTest.plutoprobes";
        std::string error;
        Require(scene::WriteAdaptiveProbeFile(file, automatic, &error), "Cannot write automatic probes: " + error);
        baked->SetAutomaticProbeReference(file.generic_string());
        scene::BakedLightingComponent reopened;
        reopened.Deserialize(baked->Serialize());
        Require(reopened.GetAutomaticProbeVolume() && reopened.GetAutomaticProbeVolume()->ProbeCount() == automatic.ProbeCount(),
                "Automatic probes do not load from their file");
        std::filesystem::remove(file);

        // A placed Adaptive Probe Volume lights moving objects instead, and the automatic probes are dropped.
        auto volumeEntity = std::make_unique<scene::Entity>();
        volumeEntity->SetPosition({0.0f, 2.0f, 0.0f});
        auto *placed = volumeEntity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
        placed->SetSize({12.0f, 4.0f, 12.0f});
        placed->Configure(1.0f, 2, scene::AdaptiveProbeVolumeComponent::kDefaultBudget, 64, 0.02f);
        auto *volumeOwner = shadow.scene.AddEntity(std::move(volumeEntity));
        result = scene::SceneBaker().Bake(shadow.scene, settings);
        Require(result.succeeded && placed->HasUsableBake() && !baked->GetAutomaticProbeVolume(),
                "A placed volume should replace the automatic probes: " + result.message);
        active = shadow.scene.GetActiveAdaptiveProbes();
        Require(!active.automatic && active.volume == placed->GetBakedVolume(), "The renderer is not given the placed volume");

        // Automatic Probes off and no volume: no probes, and the report says why.
        shadow.scene.RemoveEntity(volumeOwner);
        baked->SetAutomaticProbes(false);
        result = scene::SceneBaker().Bake(shadow.scene, settings);
        Require(!baked->GetAutomaticProbeVolume() && !shadow.scene.GetActiveAdaptiveProbes().volume,
                "Automatic Probes off still baked probes");
        Require(result.message.find("Automatic Probes is off") != std::string::npos ||
                    std::ranges::any_of(result.issues, [](const auto &issue) { return issue.kind == scene::SceneBakeIssue::Kind::Probes; }),
                "Baking without any probes is not reported: " + result.message);
        std::cout << "PASS automatic probes\n";
    }

    // An Adaptive Probe Volume baked over the shadow scene (docs/ADAPTIVE_PROBE_VOLUMES.md): refined toward the floor and
    // the box, probes inside the box invalid, the Mixed sun's visibility baked (dark under the box), and no grid fitted.
    void CheckAdaptiveProbeBake()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto entity = std::make_unique<scene::Entity>();
        entity->SetName("Adaptive Probes");
        entity->SetPosition({0.0f, 2.0f, 0.0f});
        auto *adaptive = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
        adaptive->SetSize({12.0f, 4.0f, 12.0f});
        adaptive->Configure(0.5f, 2, scene::AdaptiveProbeVolumeComponent::kDefaultBudget, 64, 0.02f);
        shadow.scene.AddEntity(std::move(entity));
        auto settings = scene::SceneBakeSettings::Final();
        settings.bakeLightmaps = false;
        settings.bakeProbeVolume = true;
        settings.probesOnly = true;
        const auto start = std::chrono::steady_clock::now();
        const auto result = scene::SceneBaker().Bake(shadow.scene, settings);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        Require(result.succeeded, "Adaptive probe bake failed: " + result.message);
        Require(result.message.find("Adaptive probes:") != std::string::npos, "The bake report leaves out the adaptive probes");
        Require(adaptive->HasUsableBake() && shadow.scene.GetActiveAdaptiveProbeVolume() == adaptive,
                "The adaptive volume is not usable after its bake");
        Require(shadow.scene.GetBakedProbeVolumes().empty(), "A grid volume was fitted beside the adaptive volume");
        const auto &volume = *adaptive->GetBakedVolume();
        Require(volume.levels == 2 && std::ranges::any_of(volume.bricks, [](const auto &brick) { return brick.level == 0; }),
                "The adaptive bake did not refine toward the geometry");
        Require(volume.hasSunVisibility, "The adaptive bake left out the Mixed sun's visibility");
        const auto nearest = [&](glm::vec3 position) {
            std::size_t best = 0;
            for (std::size_t index = 1; index < volume.ProbeCount(); ++index)
                if (glm::distance(volume.ProbePosition(index), position) < glm::distance(volume.ProbePosition(best), position))
                    best = index;
            return volume.GetProbe(best);
        };
        Require(!nearest({0.0f, 2.1f, 0.0f}).valid, "A probe inside the box is valid");
        const auto under = nearest({0.0f, 0.6f, 0.0f});
        const auto open = nearest({4.5f, 0.6f, 4.5f});
        Require(under.valid && open.valid, "Probes beside the box are invalid");
        Require(under.sunVisibility < 0.2f && open.sunVisibility > 0.8f,
                "Adaptive probes' sun visibility ignores the box: " + std::to_string(under.sunVisibility) + " under, " +
                std::to_string(open.sunVisibility) + " open");
        Require(under.skyVisibility.w < open.skyVisibility.w, "Adaptive probes under the box see as much sky as open ones");
        std::cout << "PASS adaptive probe bake: " << volume.ProbeCount() << " probes, " << volume.bricks.size()
                  << " bricks, " << volume.MemoryBytes() / 1024 << " KB, " << seconds << " s\n";
    }

    void CheckAdaptiveProbeSectionBake()
    {
        // A streamed section's geometry refines bricks of the level's adaptive volume that page with the section: the
        // bake names the section, and streaming it in and out is what the renderer asks about.
        using assets::Project;
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        const std::string cubeReference(Project::kBuiltinCubeMeshReference);
        auto *cube = assets.LoadMeshAsset(cubeReference);
        const auto directory = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests";
        std::filesystem::create_directories(directory);
        const auto sectionPath = (directory / "adaptive_section.plutoscene").generic_string();
        {
            // A ledge high in the volume's far corner, in a top cell the floor and box do not reach.
            scene::Scene section;
            auto block = std::make_unique<scene::Entity>();
            block->SetName("Section Ledge");
            block->SetPosition({5.25f, 6.5f, -5.25f});
            block->SetScale(glm::vec3(0.5f));
            auto *mesh = block->CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{
                .mesh = cube, .material = assets.LoadMaterialAsset(std::string(Project::kBuiltinDefaultShadedMaterialReference))});
            mesh->SetMeshAssetReference(cubeReference);
            mesh->SetStatic(true);
            section.AddEntity(std::move(block));
            std::string error;
            Require(scene::SceneSerializer::Save(section, sectionPath, &error), "Section save failed: " + error);
        }
        ShadowScene shadow(render::LightBakeMode::Mixed);
        auto bakedEntity = std::make_unique<scene::Entity>();
        auto *component = bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        component->SetStreamedSections({sectionPath});
        shadow.scene.AddEntity(std::move(bakedEntity));
        auto entity = std::make_unique<scene::Entity>();
        entity->SetPosition({0.0f, 4.0f, 0.0f});
        auto *adaptive = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
        adaptive->SetSize({12.0f, 8.0f, 12.0f});
        adaptive->Configure(0.5f, 2, scene::AdaptiveProbeVolumeComponent::kDefaultBudget, 64, 0.02f);
        shadow.scene.AddEntity(std::move(entity));
        auto settings = scene::SceneBakeSettings::Final();
        settings.bakeLightmaps = false;
        settings.bakeProbeVolume = true;
        settings.probesOnly = true;
        const auto result = scene::SceneBaker().Bake(shadow.scene, settings);
        Require(result.succeeded && adaptive->HasUsableBake(), "Sectioned adaptive bake failed: " + result.message);
        const auto &volume = *adaptive->GetBakedVolume();
        Require(volume.sections == std::vector<std::string>{sectionPath} && volume.groups.size() == 1 &&
                    volume.groups[0].sections == std::vector<std::uint32_t>{0},
                "The adaptive bake does not name the streamed section's group: " + std::to_string(volume.groups.size()) +
                    " group(s), " + std::to_string(volume.sections.size()) + " section(s); " + result.message);
        const auto paging = scene::BuildAdaptiveProbePaging(volume);
        Require(!paging.groups[0].bricks.empty() && !paging.groups[0].fallbacks.empty() && !paging.groups[0].probes.empty(),
                "The section's group has no bricks, fallback or probes");
        for (const auto brick : paging.groups[0].bricks)
        {
            const glm::vec3 low = volume.LatticePosition(volume.bricks[brick].lattice);
            Require(low.x >= 2.9f && low.z < -1.4f && low.y >= 4.4f, "A brick far from the section's ledge pages with it");
        }

        // At runtime: streaming the section in and out is what the renderer pages by.
        scene::Scene world;
        auto worldEntity = std::make_unique<scene::Entity>();
        auto *loaded = worldEntity->CreateComponent<scene::BakedLightingComponent>();
        world.AddEntity(std::move(worldEntity));
        loaded->Deserialize(component->Serialize());
        Require(!loaded->IsStreamedSectionLoaded(sectionPath), "An unloaded section reads as loaded");
        auto &streaming = world.GetStreaming();
        const auto id = streaming.Load(sectionPath);
        Require(id != 0, "Section request rejected");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (streaming.Status(id).state != scene::SceneSectionState::Active)
        {
            Require(streaming.Status(id).state != scene::SceneSectionState::Failed, "Section load failed: " + streaming.Status(id).error);
            Require(std::chrono::steady_clock::now() < deadline, "Section streaming timed out");
            streaming.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto revision = loaded->GetLoadedSectionsRevision();
        Require(loaded->IsStreamedSectionLoaded(sectionPath) && revision != 0, "A streamed-in section does not read as loaded");
        Require(streaming.Unload(id), "Section unload failed");
        Require(!loaded->IsStreamedSectionLoaded(sectionPath) && loaded->GetLoadedSectionsRevision() != revision,
                "An unloaded section still reads as loaded");
        streaming.Reset();
        std::cout << "PASS adaptive probe section bake: " << paging.groups[0].bricks.size() << " section bricks, "
                  << paging.groups[0].probes.size() << " of " << volume.ProbeCount() << " probes paged\n";
    }

    // The editor's "out of date" check: the fingerprint follows static meshes and baking lights, not realtime ones,
    // and survives saving.
    void CheckLightingFingerprint()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        const auto original = scene::ComputeLightingFingerprint(shadow.scene);
        Require(original != 0 && original == scene::ComputeLightingFingerprint(shadow.scene), "The lighting fingerprint is not stable");
        shadow.floor->SetPosition({0.0f, 0.5f, 0.0f});
        Require(scene::ComputeLightingFingerprint(shadow.scene) != original, "Moving a static mesh does not change the fingerprint");
        shadow.floor->SetPosition({0.0f, 0.0f, 0.0f});
        Require(scene::ComputeLightingFingerprint(shadow.scene) == original, "Moving a mesh back does not restore the fingerprint");
        shadow.floor->SetPosition({0.0f, 0.0001f, 0.0f});
        Require(scene::ComputeLightingFingerprint(shadow.scene) == original, "A sub-millimetre move changes the fingerprint");
        shadow.floor->SetPosition({0.0f, 0.0f, 0.0f});
        shadow.sun->GetLight().intensity = 5.0f;
        Require(scene::ComputeLightingFingerprint(shadow.scene) != original, "A Mixed light's intensity does not change the fingerprint");
        shadow.sun->GetLight().intensity = 3.0f;
        shadow.floor->GetComponent<scene::MeshComponent>()->SetStatic(false);
        Require(scene::ComputeLightingFingerprint(shadow.scene) != original, "A mesh leaving the bake does not change the fingerprint");
        shadow.floor->GetComponent<scene::MeshComponent>()->SetStatic(true);
        shadow.sun->SetBakeMode(render::LightBakeMode::Realtime);
        const auto realtime = scene::ComputeLightingFingerprint(shadow.scene);
        Require(realtime != original, "A light leaving the bake does not change the fingerprint");
        shadow.sun->GetLight().intensity = 9.0f;
        Require(scene::ComputeLightingFingerprint(shadow.scene) == realtime, "A Realtime light changes the fingerprint");
        shadow.sun->GetLight().intensity = 3.0f;
        shadow.sun->SetBakeMode(render::LightBakeMode::Mixed);

        Require(scene::SceneBaker().Bake(shadow.scene, LightmapOnly()).succeeded, "Bake for the fingerprint failed");
        auto *baked = shadow.scene.GetBakedLighting();
        baked->SetBakeFingerprint(original);
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEBakedLightingTests" / "fingerprint.plutolightmap";
        std::string error;
        Require(scene::WriteLightmapFile(path, *baked->GetBake().atlas, &error), "Atlas write failed: " + error);
        baked->SetAtlasReference(path.generic_string());
        scene::BakedLightingComponent loaded;
        loaded.Deserialize(baked->Serialize());
        Require(loaded.HasBake() && loaded.GetBakeFingerprint() == original, "The bake fingerprint does not persist");
        loaded.ClearBake();
        Require(loaded.GetBakeFingerprint() == 0, "Clearing the bake keeps its fingerprint");
        std::cout << "PASS lighting fingerprint\n";
    }

    void CheckQualityPresets()
    {
        Require(scene::GetLightmapQuality(scene::LightmapBakeSettings{}) == scene::LightmapQuality::Standard,
                "Default bake settings are not the Standard preset");
        for (const auto quality : {scene::LightmapQuality::Draft, scene::LightmapQuality::Standard, scene::LightmapQuality::High})
        {
            scene::LightmapBakeSettings settings;
            settings.indirectSamples = 7;
            scene::ApplyLightmapQuality(settings, quality);
            Require(scene::GetLightmapQuality(settings) == quality, "A quality preset does not round-trip");
        }
        scene::LightmapBakeSettings custom;
        custom.indirectSamples = 300;
        Require(scene::GetLightmapQuality(custom) == scene::LightmapQuality::Custom, "Edited samples are not reported as Custom");
        std::cout << "PASS lightmap quality presets\n";
    }

    // Issues name the objects they are about, for the Lighting panel's Select buttons.
    void CheckBakeIssueEntities()
    {
        ShadowScene shadow(render::LightBakeMode::Mixed);
        render::MeshConfig config;
        std::unique_ptr<render::Mesh> source(render::Mesh::Cube());
        config.data = source->GetMeshData();
        std::unique_ptr<render::Mesh> withoutUvs(render::Mesh::FromConfig(config));
        auto entity = std::make_unique<scene::Entity>();
        entity->SetName("No UVs");
        entity->SetPosition({6.0f, 1.0f, 0.0f});
        entity->AddComponent(new scene::MeshComponent({withoutUvs.get(), &shadow.material}))->SetStatic(true);
        const auto id = shadow.scene.AddEntity(std::move(entity))->GetID();
        const auto result = scene::SceneBaker().Bake(shadow.scene, LightmapOnly());
        Require(result.succeeded && result.warnings, "A bake with one mesh lacking UVs should succeed with a warning: " + result.message);
        const auto found = std::find_if(result.issues.begin(), result.issues.end(),
                                        [](const auto &issue) { return issue.kind == scene::SceneBakeIssue::Kind::MissingLightmapUvs; });
        Require(found != result.issues.end(), "Missing lightmap UVs are not listed as an issue");
        Require(found->entities == std::vector<std::uint32_t>{id}, "The missing-UV issue does not name the mesh's object");
        std::cout << "PASS bake issues name their objects\n";
    }
}

int main()
{
    try
    {
        CheckLightmapUvGeneration();
        CheckScaleFittedLightmapUvs();
        CheckSkylinePacking();
        CheckLightmapFile();
        CheckLightModes();
        CheckMixedShadowMask();
        CheckShadowMaskAntialiasing();
        CheckBakedLightingNeverDuplicated();
        CheckBakedDirectLight();
        CheckDirectionalBake();
        CheckBakePersistence();
        CheckStretchedFloorDensity();
        CheckLightmapScale();
        CheckOversizedDrawCapped();
        CheckLayoutPages();
        CheckLayoutLargeDraw();
        CheckLightmapFilter();
        CheckAutomaticProbes();
        CheckPagedBake();
        CheckLightmapResidency();
        CheckStreamedSectionBake();
        CheckStreamedSectionVolumes();
        CheckBakeBvhMatchesBruteForce();
        CheckUnusableTargetsReported();
        CheckMixedShadowsSetting();
        CheckRealtimeGiSetting();
        CheckShadowmaskBake();
        CheckDenoiserKeepsContactDetail();
        CheckAdaptiveProbeBake();
        CheckAdaptiveProbeSectionBake();
        CheckLightingFingerprint();
        CheckQualityPresets();
        CheckBakeIssueEntities();
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    std::cout << "All baked lighting checks passed\n";
    return 0;
}
