#include "GpuBakeScene.h"

#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Texture.h"

#include <map>
#include <tuple>

namespace PlutoGE::scene::bake
{
    namespace
    {
        // The CPU kernel's resolution for a tabulated physical sky: smooth enough that bilinear reads follow it.
        constexpr std::uint32_t kSkyTableResolution = 128;

        std::uint32_t BucketOf(const BakeTriangle &triangle)
        {
            const bool masked = triangle.alphaMode == render::AlphaMode::Mask;
            if (triangle.castsShadow)
                return masked ? render::GpuBakeCastingMasked : render::GpuBakeCastingOpaque;
            return masked ? render::GpuBakeNonCastingMasked : render::GpuBakeNonCastingOpaque;
        }

        // RGBA8 as the CPU kernel reads its cache (SampleCpuTexture, SampleCpuTextureAlpha): one channel is grey,
        // missing channels are 1 and alpha is opaque below four channels. `out` holds width x height pixels.
        void ConvertPixels(const CpuTextureData &texture, std::uint32_t *out)
        {
            const std::size_t count = std::size_t(texture.width) * std::size_t(texture.height);
            const auto *in = texture.pixels.data();
            switch (texture.channels)
            {
            case 1:
                for (std::size_t index = 0; index < count; ++index)
                    out[index] = in[index] * 0x010101u | 0xff000000u;
                break;
            case 2:
                for (std::size_t index = 0; index < count; ++index)
                    out[index] = in[index * 2] | std::uint32_t(in[index * 2 + 1]) << 8 | 0xffff0000u;
                break;
            case 3:
                for (std::size_t index = 0; index < count; ++index)
                    out[index] = in[index * 3] | std::uint32_t(in[index * 3 + 1]) << 8 | std::uint32_t(in[index * 3 + 2]) << 16 |
                                 0xff000000u;
                break;
            default:
                for (std::size_t index = 0; index < count; ++index)
                {
                    const auto *texel = in + index * std::size_t(texture.channels);
                    out[index] = texel[0] | std::uint32_t(texel[1]) << 8 | std::uint32_t(texel[2]) << 16 |
                                 std::uint32_t(texel[3]) << 24;
                }
                break;
            }
        }

        // Appends a texture's pixels to the scene: one at a time (graph textures).
        std::uint32_t AppendTexture(render::GpuBakeScene &scene, const CpuTextureData &texture)
        {
            const auto index = std::uint32_t(scene.textures.size());
            const std::size_t offset = scene.pixels.size();
            scene.textures.push_back({std::uint32_t(offset), std::uint32_t(texture.width), std::uint32_t(texture.height), 0});
            scene.pixels.resize(offset + std::size_t(texture.width) * std::size_t(texture.height));
            ConvertPixels(texture, scene.pixels.data() + offset);
            return index;
        }

        render::GpuBakeLight ConvertLight(const BakeLight &light)
        {
            render::GpuBakeLight converted;
            converted.positionRange = glm::vec4(light.position, light.range);
            converted.colorIntensity = glm::vec4(light.color, light.intensity);
            converted.directionSoftness = glm::vec4(light.direction, light.shadowSoftness);
            converted.spotCosines = glm::vec4(light.spotCosines, 0.0f, 0.0f);
            // Rect lights bake as points (ResolveBakeLightPath).
            converted.type = light.type == LightType::Directional ? render::GpuBakeLight::Directional
                             : light.type == LightType::Spot      ? render::GpuBakeLight::Spot
                                                                  : render::GpuBakeLight::Local;
            converted.castsShadows = light.castsShadows ? 1u : 0u;
            converted.baked = light.mode == render::LightBakeMode::Baked ? 1u : 0u;
            return converted;
        }
    }

    std::shared_ptr<const render::GpuBakeScene> BuildGpuBakeScene(const std::vector<BakeTriangle> &triangles,
                                                                  const TextureCache &textures,
                                                                  const std::vector<BakeLight> &lights,
                                                                  const BakeEnvironment &environment,
                                                                  GpuBakeSceneStats *stats)
    {
        auto scene = std::make_shared<render::GpuBakeScene>();

        // The albedo cache first, as the CPU kernel reads it; graph textures join as their materials name them. The
        // cache is sized once and converted on every core (Bistro: 122 textures, 33 M pixels).
        std::map<const render::Texture *, std::uint32_t> textureIndex;
        std::vector<const CpuTextureData *> cached;
        std::size_t cachedPixels = 0;
        for (const auto &[texture, data] : textures)
        {
            if (data.width <= 0 || data.height <= 0 || data.channels <= 0 ||
                data.pixels.size() < std::size_t(data.width) * std::size_t(data.height) * std::size_t(data.channels))
                continue;
            textureIndex[texture] = std::uint32_t(scene->textures.size());
            scene->textures.push_back({std::uint32_t(cachedPixels), std::uint32_t(data.width), std::uint32_t(data.height), 0});
            cached.push_back(&data);
            cachedPixels += std::size_t(data.width) * std::size_t(data.height);
        }
        scene->pixels.resize(cachedPixels);
        ParallelFor(cached.size(), ResolveBakeWorkerCount(cached.size(), 1), [&](std::size_t task, std::size_t)
        {
            ConvertPixels(*cached[task], scene->pixels.data() + scene->textures[task].offset);
        });
        // A texture as EvaluateMaterialShaderGraph reads it (AcquireRgba8Pixels), or NoTexture where it reads none.
        const auto graphTexture = [&](const render::Texture *texture) -> std::uint32_t
        {
            if (!texture)
                return render::GpuBakeMaterial::NoTexture;
            if (const auto found = textureIndex.find(texture); found != textureIndex.end())
                return found->second;
            const auto pixels = texture->AcquireRgba8Pixels();
            const int width = texture->GetWidth(), height = texture->GetHeight();
            if (!pixels || pixels->empty() || width <= 0 || height <= 0 ||
                pixels->size() < std::size_t(width) * std::size_t(height) * 4)
                return render::GpuBakeMaterial::NoTexture;
            CpuTextureData data;
            data.width = width;
            data.height = height;
            data.channels = 4;
            data.pixels.assign(pixels->begin(), pixels->begin() + std::ptrdiff_t(std::size_t(width) * std::size_t(height) * 4));
            const auto index = AppendTexture(*scene, data);
            textureIndex[texture] = index;
            return index;
        };

        // Graph materials by configuration and time (a triangle's graph time is its scene's).
        std::map<std::pair<const render::MaterialConfig *, float>, std::uint32_t> graphIndex;
        const auto graphOf = [&](const BakeTriangle &triangle)
        {
            const auto key = std::make_pair(triangle.graphMaterial.get(), triangle.graphTime);
            if (const auto found = graphIndex.find(key); found != graphIndex.end())
                return found->second;
            const auto &config = *triangle.graphMaterial;
            render::GpuBakeGraphMaterial graph;
            graph.color = config.color;
            graph.emissionTime = glm::vec4(config.emission, triangle.graphTime);
            graph.metallicRoughness = glm::vec4(config.metallic, config.roughness, float(int(config.metallicTextureChannel)),
                                                float(int(config.roughnessTextureChannel)));
            graph.textures[0] = graphTexture(config.albedoTexture);
            graph.textures[1] = graphTexture(config.normalTexture);
            graph.textures[2] = graphTexture(config.metallicTexture);
            graph.textures[3] = graphTexture(config.roughnessTexture);
            for (int slot = 0; slot < 4; ++slot)
            {
                graph.textures[4 + slot] = graphTexture(config.graphTextures[std::size_t(slot)]);
                graph.samplers[slot] = config.graphSamplers[std::size_t(slot)];
            }
            graph.textures[render::GpuBakeGraphMaterial::EmissionSlot] = graphTexture(config.emissionTexture);
            for (std::size_t slot = render::GpuBakeGraphMaterial::EmissionSlot + 1; slot < 12; ++slot)
                graph.textures[slot] = render::GpuBakeMaterial::NoTexture;
            graph.emissionTexCoord = config.emissionTexCoord == 1 ? 1u : 0u;
            graph.emissionChannelMask = config.emissionChannelMask ? 1u : 0u;
            graph.hasEmissionTexture = config.emissionTexture ? 1u : 0u;
            for (std::size_t channel = 0; channel < 3; ++channel)
                graph.emissionChannels[channel] = config.emissionChannels[channel];
            const auto index = std::uint32_t(scene->graphMaterials.size());
            scene->graphMaterials.push_back(graph);
            scene->graphPrograms.push_back(config.shaderGraphProgram->data);
            graphIndex.emplace(key, index);
            return index;
        };

        // Materials as triangles carry them: graph, factors, texture and cutoff.
        using MaterialKey = std::tuple<const render::MaterialConfig *, float, float, float, float, render::Texture *, float, float>;
        std::map<MaterialKey, std::uint32_t> materialIndex;
        const auto materialOf = [&](const BakeTriangle &triangle)
        {
            const MaterialKey key{triangle.graphMaterial.get(), triangle.baseColor.r, triangle.baseColor.g, triangle.baseColor.b,
                                  triangle.baseAlpha, triangle.albedoTexture, triangle.alphaCutoff, triangle.graphTime};
            const auto found = materialIndex.find(key);
            if (found != materialIndex.end())
                return found->second;
            render::GpuBakeMaterial material;
            material.baseColorAlpha = glm::vec4(triangle.baseColor, triangle.baseAlpha);
            material.emissionCutoff = glm::vec4(triangle.graphMaterial->emission, triangle.alphaCutoff);
            if (const auto texture = textureIndex.find(triangle.albedoTexture); texture != textureIndex.end())
                material.texture = texture->second;
            if (const auto &program = triangle.graphMaterial->shaderGraphProgram)
            {
                material.flags |= render::GpuBakeMaterial::Graph;
                material.graph = graphOf(triangle);
                if (program->data.header.y != 0)
                    material.flags |= render::GpuBakeMaterial::Unlit;
            }
            const auto index = std::uint32_t(scene->materials.size());
            scene->materials.push_back(material);
            materialIndex.emplace(key, index);
            return index;
        };

        // Triangles in bucket order.
        std::vector<std::uint32_t> order(triangles.size());
        std::array<std::uint32_t, render::GpuBakeBucketCount> first{};
        for (const auto &triangle : triangles)
            ++scene->bucketTriangles[BucketOf(triangle)];
        for (std::uint32_t bucket = 1; bucket < render::GpuBakeBucketCount; ++bucket)
            first[bucket] = first[bucket - 1] + scene->bucketTriangles[bucket - 1];
        auto next = first;
        for (std::uint32_t index = 0; index < triangles.size(); ++index)
            order[next[BucketOf(triangles[index])]++] = index;

        // Materials in order (neighbouring triangles mostly share one, so the map is seldom asked), with each graph
        // triangle's place in graphUv2; then the vertices on every core.
        std::vector<std::uint32_t> materials(order.size()), graphUv2Slots(order.size(), render::kNoGraphUv2);
        std::size_t graphTriangles = 0;
        const BakeTriangle *previous = nullptr;
        std::uint32_t previousMaterial = 0;
        for (std::size_t slot = 0; slot < order.size(); ++slot)
        {
            const auto &triangle = triangles[order[slot]];
            const bool same = previous && previous->graphMaterial == triangle.graphMaterial &&
                              previous->baseColor == triangle.baseColor && previous->baseAlpha == triangle.baseAlpha &&
                              previous->albedoTexture == triangle.albedoTexture &&
                              previous->alphaCutoff == triangle.alphaCutoff && previous->graphTime == triangle.graphTime;
            materials[slot] = same ? previousMaterial : materialOf(triangle);
            previous = &triangle;
            previousMaterial = materials[slot];
            if (triangle.graphMaterial->shaderGraphProgram)
                graphUv2Slots[slot] = std::uint32_t(3 * graphTriangles++);
        }
        if (stats)
            stats->graphTriangles = graphTriangles;
        scene->vertices.resize(triangles.size() * 3);
        scene->graphUv2.resize(graphTriangles * 3);
        ParallelFor(order.size(), ResolveBakeWorkerCount(order.size(), 16384), [&](std::size_t slot, std::size_t)
        {
            const auto &triangle = triangles[order[slot]];
            for (int corner = 0; corner < 3; ++corner)
            {
                auto &vertex = scene->vertices[slot * 3 + std::size_t(corner)];
                vertex.position = triangle.worldPositions[corner];
                vertex.uv = triangle.primaryUvs[corner];
                vertex.normal = render::EncodeGpuBakeNormal(triangle.worldNormals[corner]);
                vertex.word = corner == 0 ? materials[slot] : corner == 1 ? graphUv2Slots[slot] : 0u;
            }
            if (graphUv2Slots[slot] != render::kNoGraphUv2)
                for (int corner = 0; corner < 3; ++corner)
                    scene->graphUv2[graphUv2Slots[slot] + std::size_t(corner)] = glm::vec4(triangle.emissionUvs[corner], 0.0f, 0.0f);
        });

        scene->lights.reserve(lights.size());
        for (const auto &light : lights)
            scene->lights.push_back(ConvertLight(light));
        environment.Tabulate(kSkyTableResolution, scene->sky, scene->skyResolution, scene->skyBilinear);
        return scene;
    }
}
