// TerrainWorldComponent::BakeOverview: remakes the distant overview (its heights and its per-tile colour images) from
// the tiles' files, so sculpting, painting and biome changes show past the loaded tiles too.
#include "PlutoGE/scene/components/TerrainWorldComponent.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/DetailGrassComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/ProceduralTerrainComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"

#include <glm/gtc/matrix_transform.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

namespace PlutoGE::scene
{
    namespace
    {
        std::string Resolve(const std::string &reference)
        {
            auto resolved = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(reference);
            return resolved.empty() ? reference : resolved;
        }

        bool ReadBytes(const std::string &path, std::string &bytes)
        {
            if (content::IsMounted(path))
                return content::ReadFile(path, bytes);
            std::ifstream input(path, std::ios::binary);
            if (!input)
                return false;
            bytes.assign(std::istreambuf_iterator<char>(input), {});
            return true;
        }

        bool WriteBytes(const std::filesystem::path &path, const std::vector<std::uint8_t> &bytes)
        {
            std::error_code ignored;
            if (path.has_parent_path())
                std::filesystem::create_directories(path.parent_path(), ignored);
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            return static_cast<bool>(output);
        }

        float SrgbToLinear(float value)
        {
            return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
        }

        std::uint8_t LinearToSrgbByte(float value)
        {
            value = std::clamp(value, 0.0f, 1.0f);
            const float srgb = value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
            return static_cast<std::uint8_t>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
        }

        std::vector<std::uint8_t> EncodeRgbPng(const std::vector<std::uint8_t> &pixels, int width, int height)
        {
            std::vector<std::uint8_t> png;
            stbi_write_png_to_func([](void *context, void *data, int length) {
                auto &out = *static_cast<std::vector<std::uint8_t> *>(context);
                const auto *bytes = static_cast<const std::uint8_t *>(data);
                out.insert(out.end(), bytes, bytes + length);
            }, &png, width, height, 3, pixels.data(), width * 3);
            return png;
        }

        // A tile's heights as a terrain draws them: the border ring past its edges, then Surface Smoothing (as
        // TerrainComponent::GetSurfaceSampleHeight).
        struct TileHeights
        {
            TerrainHeightData data;
            float smoothing = 0.0f;

            float Raw(int x, int z) const
            {
                const auto &field = data.field;
                if (!data.border.empty())
                {
                    x = std::clamp(x, -TerrainHeightBorder::Width, field.width - 1 + TerrainHeightBorder::Width);
                    z = std::clamp(z, -TerrainHeightBorder::Width, field.depth - 1 + TerrainHeightBorder::Width);
                    if (x < 0 || z < 0 || x >= field.width || z >= field.depth)
                        return data.border[TerrainHeightBorder::Index(field.width, field.depth, x, z)];
                }
                return field.At(std::clamp(x, 0, field.width - 1), std::clamp(z, 0, field.depth - 1));
            }

            float Surface(int x, int z) const
            {
                const float raw = Raw(x, z);
                if (smoothing <= 0.0f)
                    return raw;
                float total = 0.0f, weight = 0.0f;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const float w = (dx == 0 && dz == 0) ? 4.0f : (dx == 0 || dz == 0 ? 2.0f : 1.0f);
                        total += Raw(x + dx, z + dz) * w;
                        weight += w;
                    }
                return raw + (total / weight - raw) * smoothing;
            }
        };

        // One tile's work in a batch: read on workers, prepared on the main thread, baked on workers.
        struct TileJob
        {
            TerrainTileCoord coord;
            std::string heightPath;
            std::array<std::string, 2> weightPaths;
            std::optional<TileHeights> heights;
            std::optional<TerrainWeightMap> painted;
            std::optional<ProceduralTerrainComponent::PreparedGeneration> prepared;
            std::vector<std::uint8_t> png;
            std::vector<std::uint8_t> pixels; // raw rows, when the world shares one image
            std::vector<std::string> warnings;
            std::string error;
        };

        // What the bake reads from the tile source, copied once.
        struct TileLook
        {
            std::vector<std::string> layerNames;
            std::vector<glm::vec3> layerColours; // linear
            // The tiles' detail grass, as the terrain continues it past its draw distance.
            std::vector<render::TerrainGroundCover> groundCover;
            float smoothing = 0.0f;
            const ProceduralTerrainComponent *procedural = nullptr;
            std::vector<std::string> foliageTypes;
        };

    }

    std::string TerrainWorldComponent::DefaultOverviewFile() const
    {
        const auto slash = m_tileFiles.find_last_of("/\\");
        return (slash == std::string::npos ? std::string() : m_tileFiles.substr(0, slash + 1)) + "overview.plutoheight";
    }

    std::string TerrainWorldComponent::DefaultOverviewAlbedoFiles() const
    {
        const auto slash = m_tileFiles.find_last_of("/\\");
        return (slash == std::string::npos ? std::string() : m_tileFiles.substr(0, slash + 1)) + "overview_albedo.png";
    }

    TerrainWorldComponent::OverviewBakeResult TerrainWorldComponent::BakeOverview(bool bakeHeights, bool bakeColours)
    {
        core::CpuScope scope("TerrainWorld.BakeOverview");
        OverviewBakeResult result;
        auto *owner = GetOwner();
        auto *scene = owner ? owner->GetScene() : nullptr;
        if (!scene || !m_grid.Valid() || m_tileFiles.empty())
        {
            result.error = "The world needs a valid grid and tile files in a scene.";
            return result;
        }
        bakeHeights = bakeHeights && !m_overviewFile.empty();
        bakeColours = bakeColours && !m_overviewAlbedoFiles.empty();
        if (!bakeHeights && !bakeColours)
        {
            result.error = "The world names no Overview File or Overview Albedo Files to bake into.";
            return result;
        }
        const auto warn = [&](std::string message) {
            if (std::find(result.warnings.begin(), result.warnings.end(), message) == result.warnings.end())
                result.warnings.push_back(std::move(message));
        };

        // The overview keeps its detail (cells per tile); a new one gets 16.
        int perTile = 16;
        if (std::string bytes; ReadBytes(Resolve(m_overviewFile), bytes))
            if (auto current = TerrainHeightFile::Decode(std::span(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size())))
                if ((current->field.width - 1) % m_grid.tilesX == 0 && current->field.width > m_grid.tilesX)
                    perTile = (current->field.width - 1) / m_grid.tilesX;
        TerrainHeightField overview{m_grid.tilesX * perTile + 1, m_grid.tilesZ * perTile + 1, {}};
        overview.samples.assign(static_cast<std::size_t>(overview.width) * overview.depth, 0.0f);

        // What tiles look like: the template (or a tile made from the prefab, removed again afterwards).
        TileLook look;
        Entity *source = GetTileTemplate();
        Entity *temporary = nullptr;
        if (!source && bakeColours)
        {
            std::string error;
            temporary = MakeTileSource()->Create(*scene, *owner, &error);
            if (!temporary)
                warn("Tile source: " + error);
            source = temporary;
        }
        if (source)
        {
            if (auto *terrain = source->GetComponent<TerrainComponent>())
            {
                look.smoothing = terrain->GetSurfaceSmoothing();
                auto &layers = terrain->GetLayers();
                // The tiles' material colour tints their layers (near and far), so it tints the overview too.
                const auto *material = terrain->GetMaterial();
                const glm::vec3 tileColour = material ? glm::vec3(material->ReadConfig().color) : glm::vec3(1.0f);
                for (std::size_t layer = 0; layer < layers.GetLayers().size() && layer < TerrainWeightMap::kLayers; ++layer)
                {
                    look.layerNames.push_back(layers.GetLayers()[layer].name);
                    look.layerColours.push_back(layers.MeanLinearColour(layer) * tileColour);
                }
                if (const auto *grass = source->GetComponent<DetailGrassComponent>(); grass && grass->IsEnabled())
                    grass->GetGroundCover(layers.GetLayers(), look.groundCover);
            }
            look.procedural = source->GetComponent<ProceduralTerrainComponent>();
            if (const auto *foliage = source->GetComponent<FoliageComponent>())
                for (std::size_t type = 0; type < foliage->GetTypeCount(); ++type)
                    look.foliageTypes.push_back(foliage->GetType(type)->name);
        }
        if (bakeColours && look.layerColours.empty())
            warn("The tiles have no material layers: the overview shows white ground.");

        const int resolution = std::clamp(m_overviewBake.albedoResolution, 4, 1024);
        const glm::vec3 canopy(SrgbToLinear(m_overviewBake.canopyColour.r), SrgbToLinear(m_overviewBake.canopyColour.g),
                               SrgbToLinear(m_overviewBake.canopyColour.b));
        const glm::mat4 worldTransform = owner->GetWorldTransform();
        const int samples = m_grid.tileSamples;
        auto &textures = core::Engine::GetInstance().GetTextureManager();

        // One image for the world: tiles fill their part of it, written once at the end.
        const bool shared = bakeColours && OverviewAlbedoShared();
        const int atlasWidth = m_grid.tilesX * resolution, atlasHeight = m_grid.tilesZ * resolution;
        constexpr int kMaxImageSize = 16384;
        if (shared && (atlasWidth > kMaxImageSize || atlasHeight > kMaxImageSize))
        {
            result.error = "One overview image for the world would be " + std::to_string(atlasWidth) + " x " + std::to_string(atlasHeight) +
                           " pixels: lower Colour Detail to at most " + std::to_string(kMaxImageSize / std::max(m_grid.tilesX, m_grid.tilesZ)) + ".";
            return result;
        }
        std::vector<std::uint8_t> atlas(shared ? static_cast<std::size_t>(atlasWidth) * atlasHeight * 3 : 0);

        // Tiles in batches: enough for every worker, few enough that their heights stay small in memory.
        const int batchSize = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) * 2, 4, 64);
        std::vector<TerrainTileCoord> coords;
        for (int z = 0; z < m_grid.tilesZ; ++z)
            for (int x = 0; x < m_grid.tilesX; ++x)
                coords.push_back({x, z});
        for (std::size_t first = 0; first < coords.size(); first += static_cast<std::size_t>(batchSize))
        {
            std::vector<TileJob> jobs;
            for (std::size_t index = first; index < std::min(coords.size(), first + batchSize); ++index)
            {
                TileJob job;
                job.coord = coords[index];
                job.heightPath = Resolve(TerrainTileFile(m_tileFiles, job.coord));
                if (bakeColours)
                    for (std::size_t plane = 0; plane < 2; ++plane)
                        job.weightPaths[plane] = Resolve(TileWeightFile(job.coord, plane));
                jobs.push_back(std::move(job));
            }

            // Read and decode on workers.
            procedural::ParallelFor(static_cast<int>(jobs.size()), [&](int index) {
                auto &job = jobs[static_cast<std::size_t>(index)];
                std::string bytes, error;
                if (!ReadBytes(job.heightPath, bytes))
                {
                    job.error = "Could not read " + job.heightPath + ".";
                    return;
                }
                auto data = TerrainHeightFile::Decode(std::span(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size()), &error);
                if (!data || data->field.width != samples || data->field.depth != samples)
                {
                    job.error = job.heightPath + ": " + (data ? std::string("not the world's tile size") : error);
                    return;
                }
                job.heights = TileHeights{std::move(*data), look.smoothing};
                std::vector<std::string> planes;
                for (const auto &path : job.weightPaths)
                    if (std::string plane; !path.empty() && ReadBytes(path, plane))
                        planes.push_back(std::move(plane));
                    else
                        break;
                if (TerrainWeightMap weights; !planes.empty() && TerrainLayerStack::DecodeWeightPlanes(planes, weights))
                    job.painted = std::move(weights);
            });

            // Biome inputs (masks, distance sources, water) come from the scene: prepared here.
            if (bakeColours && look.procedural)
                for (auto &job : jobs)
                {
                    if (!job.heights || look.procedural->GetDefinition().biomes.empty())
                        continue;
                    const glm::vec2 origin = m_grid.TileOrigin(job.coord);
                    const glm::mat4 tileTransform = worldTransform * glm::translate(glm::mat4(1.0f), glm::vec3(origin.x, 0.0f, origin.y));
                    const auto &heights = *job.heights;
                    std::string error;
                    job.prepared = look.procedural->PrepareFor(
                        procedural::TerrainSurface(samples, samples, m_grid.cellSize, tileTransform,
                                                   [&heights](int x, int z) { return heights.Surface(x, z); }),
                        &error);
                    if (!job.prepared)
                        job.warnings.push_back(error);
                }

            // Bake on workers.
            procedural::ParallelFor(static_cast<int>(jobs.size()), [&](int index) {
                auto &job = jobs[static_cast<std::size_t>(index)];
                if (!job.heights)
                    return;
                const auto &field = job.heights->data.field;
                if (bakeHeights)
                {
                    // This tile's part of the overview; the far edges only on the world's last row and column, so tiles
                    // never write the same sample.
                    const int xEnd = job.coord.x == m_grid.tilesX - 1 ? perTile : perTile - 1;
                    const int zEnd = job.coord.z == m_grid.tilesZ - 1 ? perTile : perTile - 1;
                    const float step = static_cast<float>(samples - 1) / static_cast<float>(perTile);
                    for (int z = 0; z <= zEnd; ++z)
                        for (int x = 0; x <= xEnd; ++x)
                            overview.At(job.coord.x * perTile + x, job.coord.z * perTile + z) =
                                field.Sample(static_cast<float>(x) * step, static_cast<float>(z) * step);
                }
                if (!bakeColours)
                    return;

                const procedural::ProceduralTerrainDefinition *definition = job.prepared ? &job.prepared->definition : nullptr;
                procedural::BiomeWeights biomes;
                std::optional<TerrainWeightMap> generated;
                if (definition)
                {
                    biomes = procedural::EvaluateBiomeWeights(*definition, job.prepared->surface, *job.prepared->inputs, resolution);
                    // No instances here: layers that read Cover take what the rules are expected to grow.
                    const procedural::ExpectedPlantCover expected(*definition, biomes, job.prepared->surface, *job.prepared->inputs,
                                                                  look.foliageTypes);
                    if (!job.painted && !look.layerNames.empty() &&
                        std::any_of(definition->biomes.begin(), definition->biomes.end(), [](const auto &biome) { return !biome.layers.empty(); }))
                        generated = procedural::BakeLayerWeights(*definition, biomes, job.prepared->surface, *job.prepared->inputs,
                                                                 look.layerNames, job.warnings, &expected);
                    job.warnings.insert(job.warnings.end(), job.prepared->warnings.begin(), job.prepared->warnings.end());
                }
                const TerrainWeightMap *weights = job.painted ? &*job.painted : generated ? &*generated : nullptr;

                const glm::vec2 extent(static_cast<float>(samples - 1) * m_grid.cellSize);
                // The canopy's share of each texel: the plants' expected cover, crowns scaled by the bake's crown size.
                std::optional<procedural::ExpectedPlantCover> canopyCover;
                if (definition && !look.foliageTypes.empty() && m_overviewBake.crownSize > 0.0f)
                    canopyCover.emplace(*definition, biomes, job.prepared->surface, *job.prepared->inputs, look.foliageTypes,
                                        m_overviewBake.crownSize);
                const procedural::SettlementSet *settlements = job.prepared ? job.prepared->inputs->Settlements() : nullptr;
                if (settlements && settlements->Empty())
                    settlements = nullptr;
                std::vector<std::uint8_t> pixels(static_cast<std::size_t>(resolution) * resolution * 3);
                for (int z = 0; z < resolution; ++z)
                    for (int x = 0; x < resolution; ++x)
                    {
                        const glm::vec2 uv((static_cast<float>(x) + 0.5f) / resolution, (static_cast<float>(z) + 0.5f) / resolution);
                        glm::vec3 colour(1.0f);
                        // Unpainted ground shows the first layer.
                        std::array<float, TerrainWeightMap::kLayers> layerWeights{};
                        layerWeights[0] = 1.0f;
                        if (!look.layerColours.empty())
                        {
                            colour = glm::vec3(0.0f);
                            if (weights)
                            {
                                const auto sampled = weights->SampleWeights(uv);
                                float total = 0.0f;
                                for (std::size_t layer = 0; layer < look.layerColours.size(); ++layer)
                                {
                                    colour += look.layerColours[layer] * sampled[layer];
                                    total += sampled[layer];
                                }
                                if (total > 1e-4f)
                                {
                                    colour /= total;
                                    layerWeights = sampled;
                                }
                                else
                                    colour = look.layerColours.front();
                            }
                            else
                                colour = look.layerColours.front();
                        }
                        // The grass the tiles grow, as their terrain shows it past the grass's draw distance.
                        if (!look.groundCover.empty())
                        {
                            const auto &heights = *job.heights;
                            const float sx = uv.x * static_cast<float>(samples - 1), sz = uv.y * static_cast<float>(samples - 1);
                            const int ix = static_cast<int>(sx), iz = static_cast<int>(sz);
                            const float slopeX = (heights.Surface(ix + 1, iz) - heights.Surface(ix - 1, iz)) / (2.0f * m_grid.cellSize);
                            const float slopeZ = (heights.Surface(ix, iz + 1) - heights.Surface(ix, iz - 1)) / (2.0f * m_grid.cellSize);
                            const float normalY = 1.0f / std::sqrt(1.0f + slopeX * slopeX + slopeZ * slopeZ);
                            const float height = (worldTransform * glm::vec4(0.0f, heights.Surface(ix, iz), 0.0f, 1.0f)).y;
                            colour = render::ApplyTerrainGroundCover(colour, look.groundCover, layerWeights, normalY, height);
                        }
                        if (canopyCover)
                        {
                            const glm::vec2 world = job.prepared->surface.LocalToWorldXZ(uv * extent);
                            colour = glm::mix(colour, canopy, canopyCover->Cover({}, world, 0.0f));
                        }
                        // Settlements' roofs: the share of the texel under buildings (4 x 4 samples, as texels are
                        // larger than a house), in each settlement's roof colour.
                        if (settlements)
                        {
                            float roofs = 0.0f;
                            glm::vec3 roofColour(0.0f);
                            for (int sz = 0; sz < 4; ++sz)
                                for (int sx = 0; sx < 4; ++sx)
                                {
                                    const glm::vec2 sub((static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) / 4.0f) / resolution,
                                                        (static_cast<float>(z) + (static_cast<float>(sz) + 0.5f) / 4.0f) / resolution);
                                    glm::vec3 sampleColour(0.0f);
                                    const float cover = settlements->Roofs(job.prepared->surface.LocalToWorldXZ(sub * extent), sampleColour);
                                    roofs += cover;
                                    roofColour += sampleColour * cover;
                                }
                            if (roofs > 1e-4f)
                                colour = glm::mix(colour, roofColour / roofs, roofs / 16.0f);
                        }
                        // A painted albedo's top row is the terrain's -Z edge: rows go with z, unflipped.
                        auto *pixel = &pixels[(static_cast<std::size_t>(z) * resolution + x) * 3];
                        pixel[0] = LinearToSrgbByte(colour.r);
                        pixel[1] = LinearToSrgbByte(colour.g);
                        pixel[2] = LinearToSrgbByte(colour.b);
                    }
                if (shared)
                    job.pixels = std::move(pixels);
                else
                    job.png = EncodeRgbPng(pixels, resolution, resolution);
            });

            for (auto &job : jobs)
            {
                if (!job.error.empty())
                {
                    warn(job.error);
                    continue;
                }
                ++result.tiles;
                for (auto &warning : job.warnings)
                    warn(std::move(warning));
                if (shared && !job.pixels.empty())
                {
                    // Rows go with z in the world image as in a tile's: the tile's rows into its block.
                    const std::size_t row = static_cast<std::size_t>(resolution) * 3;
                    for (int z = 0; z < resolution; ++z)
                        std::copy_n(job.pixels.begin() + static_cast<std::ptrdiff_t>(z * row), row,
                                    atlas.begin() + static_cast<std::ptrdiff_t>(
                                        (static_cast<std::size_t>(job.coord.z * resolution + z) * atlasWidth + job.coord.x * resolution) * 3));
                    ++result.albedos;
                    continue;
                }
                if (job.png.empty())
                    continue;
                const auto path = Resolve(OverviewAlbedoFile(job.coord));
                if (!WriteBytes(path, job.png))
                {
                    result.error = "Could not write " + path + ".";
                    break;
                }
                // Overview terrains already showing the old image pick up the new one.
                textures.ReloadFileTexture(path);
                result.files.push_back(path);
                ++result.albedos;
            }
            if (!result.error.empty())
                break;
        }
        if (temporary)
            scene->RemoveEntity(temporary);

        if (result.Ok() && shared && result.albedos > 0)
        {
            if (result.albedos != static_cast<int>(coords.size()))
                warn("Some tiles could not be read: the overview image is black there.");
            const auto path = Resolve(m_overviewAlbedoFiles);
            if (!WriteBytes(path, EncodeRgbPng(atlas, atlasWidth, atlasHeight)))
                result.error = "Could not write " + path + ".";
            else
            {
                textures.ReloadFileTexture(path);
                result.files.push_back(path);
            }
        }

        if (result.Ok() && bakeHeights)
        {
            if (result.tiles != static_cast<int>(coords.size()))
                warn("Some tiles could not be read: the overview keeps zero heights there.");
            TerrainHeightData data;
            data.field = std::move(overview);
            const auto path = Resolve(m_overviewFile);
            if (!WriteBytes(path, TerrainHeightFile::Encode(data, TerrainHeightEncoding::Float32)))
                result.error = "Could not write " + path + ".";
            else
            {
                result.heights = true;
                result.files.push_back(path);
            }
        }
        ClearOverview();
        return result;
    }
}
