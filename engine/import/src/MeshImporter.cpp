#include "PlutoGE/platform/LoadingWork.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/import/MeshImporter.h"
#include "PlutoGE/import/PackagedMeshes.h"
#include "PlutoGE/import/FoliageCards.h"
#include "PlutoGE/import/MeshTriangleBudget.h"
#include "PlutoGE/import/MaterialUvSets.h"
#include "PlutoGE/render/LightmapUvs.h"
#include "SimplificationSeamLocks.h"
#include "SkinWeightAttributeSlots.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#define TINYGLTF_IMPLEMENTATION
// #define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include <tiny_gltf.h>
#include <meshoptimizer.h>
#include <assimp/config.h>
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execution>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace PlutoGE::assetimport
{
    namespace
    {
        struct AccessorView
        {
            const tinygltf::Accessor *accessor = nullptr;
            const tinygltf::BufferView *bufferView = nullptr;
            const tinygltf::Buffer *buffer = nullptr;
            const unsigned char *data = nullptr;
            size_t stride = 0;
        };

        struct PrimitiveWorkItem
        {
            AccessorView positionView;
            std::optional<AccessorView> normalView;
            std::optional<AccessorView> uvView;
            std::optional<AccessorView> lightmapUvView;
            std::optional<AccessorView> tangentView;
            std::optional<AccessorView> jointsView;
            std::optional<AccessorView> weightsView;
            std::optional<AccessorView> indexView;
            glm::mat4 worldTransform{1.0f};
            glm::mat3 normalMatrix{1.0f};
            uint32_t materialIndex = 0;
            uint32_t baseVertex = 0;
            uint32_t indexOffset = 0;
            uint32_t vertexCount = 0;
            uint32_t indexCount = 0;
            int nodeIndex = -1;
            int animatedNodeIndex = -1;
            std::string name;
            bool usesAnimatedNodeTransform = false;
            bool reversesWinding = false;
            size_t slot = 0;
        };

        constexpr size_t kLargeMeshOverdrawThreshold = 1'000'000;
        constexpr uint32_t kLodTriangleThreshold = 8;

        std::array<int, 4> ReadJointTupleUnchecked(const AccessorView &view, size_t elementIndex);
        void ValidateJointAccessorView(const AccessorView &view);

        using ImportClock = std::chrono::steady_clock;

        struct MeshImportProfile
        {
            bool enabled = false;
            std::string filePath;
            double loadMs = 0.0;
            double textureStageMs = 0.0;
            double materialStageMs = 0.0;
            double sceneTraversalMs = 0.0;
            double sceneVertexAssemblyMs = 0.0;
            double sceneIndexAssemblyMs = 0.0;
            double missingNormalsMs = 0.0;
            double submeshMergeMs = 0.0;
            double optimizeMs = 0.0;
            double optimizeRemapMs = 0.0;
            double optimizeVertexCacheMs = 0.0;
            double optimizeOverdrawMs = 0.0;
            double optimizeVertexFetchMs = 0.0;
            double metallicChannelCheckMs = 0.0;
            size_t metallicChannelCheckCount = 0;
            size_t metallicChannelDecodeCount = 0;
            double assimpReadMs = 0.0;
            double assimpMaterialMs = 0.0;
            double assimpSkeletonMs = 0.0;
            double assimpAnimationMs = 0.0;
            double assimpMeshAssemblyMs = 0.0;

            ~MeshImportProfile()
            {
                if (!enabled)
                {
                    return;
                }

                std::cerr
                    << "Mesh import profile for '" << filePath << "': "
                    << "load=" << loadMs << "ms, "
                    << "textures=" << textureStageMs << "ms, "
                    << "materials=" << materialStageMs << "ms, "
                    << "scene=" << sceneTraversalMs << "ms"
                    << " (vertices=" << sceneVertexAssemblyMs << "ms, "
                    << "indices=" << sceneIndexAssemblyMs << "ms), "
                    << "missingNormals=" << missingNormalsMs << "ms, "
                    << "mergeSubmeshes=" << submeshMergeMs << "ms, "
                    << "optimize=" << optimizeMs << "ms"
                    << " (remap=" << optimizeRemapMs << "ms, "
                    << "vcache=" << optimizeVertexCacheMs << "ms, "
                    << "overdraw=" << optimizeOverdrawMs << "ms, "
                    << "vfetch=" << optimizeVertexFetchMs << "ms), "
                    << "metallicChecks=" << metallicChannelCheckCount << " (" << metallicChannelCheckMs << "ms, "
                    << metallicChannelDecodeCount << " file decodes), "
                    << "assimp=(read=" << assimpReadMs << "ms, "
                    << "materials=" << assimpMaterialMs << "ms, "
                    << "skeleton=" << assimpSkeletonMs << "ms, "
                    << "animations=" << assimpAnimationMs << "ms, "
                    << "meshes=" << assimpMeshAssemblyMs << "ms)"
                    << std::endl;
            }
        };

        bool IsMeshImportProfilingEnabled()
        {
            static const bool enabled = []()
            {
                const char *value = std::getenv("PLUTOGE_PROFILE_MESH_IMPORT");
                return value != nullptr && value[0] != '\0' && value[0] != '0';
            }();
            return enabled;
        }

        double ElapsedMilliseconds(ImportClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(ImportClock::now() - startTime).count();
        }

        std::string NormalizePath(const std::string &filePath)
        {
            return std::filesystem::absolute(std::filesystem::path(filePath)).lexically_normal().string();
        }

        struct MeshSourceStamp
        {
            uint64_t fileSize = 0;
            int64_t writeTime = 0;
        };

        constexpr uint32_t kCookedMeshCacheMagic = 0x434d4750; // PGMC
        // Increment whenever imported geometry, skeleton, or animation
        // semantics change so unchanged source files are recooked.
        constexpr uint32_t kCookedMeshCacheVersion = 46;

        // Merges material slots that are indistinguishable: same authored name and same parameters. Differently named
        // materials stay separate even when their exportable parameters match.
        void DeduplicateImportedMaterials(ImportedMeshSourceAsset &asset)
        {
            if (asset.materials.size() < 2)
            {
                return;
            }

            std::vector<ImportedMaterialData> uniqueMaterials;
            uniqueMaterials.reserve(asset.materials.size());
            std::vector<uint32_t> remap(asset.materials.size(), 0);
            for (size_t oldIndex = 0; oldIndex < asset.materials.size(); ++oldIndex)
            {
                const auto match = std::find_if(uniqueMaterials.begin(), uniqueMaterials.end(),
                                                [&](const ImportedMaterialData &candidate)
                                                {
                                                    return candidate.name == asset.materials[oldIndex].name &&
                                                           ImportedMaterialParametersEqual(candidate, asset.materials[oldIndex]);
                                                });
                if (match != uniqueMaterials.end())
                {
                    remap[oldIndex] = static_cast<uint32_t>(std::distance(uniqueMaterials.begin(), match));
                }
                else
                {
                    remap[oldIndex] = static_cast<uint32_t>(uniqueMaterials.size());
                    uniqueMaterials.push_back(asset.materials[oldIndex]);
                }
            }

            for (auto &submesh : asset.submeshes)
            {
                if (submesh.materialIndex < remap.size())
                {
                    submesh.materialIndex = remap[submesh.materialIndex];
                }
            }
            asset.materials = std::move(uniqueMaterials);
        }

        bool ReadBooleanEnvironmentFlag(const char *name, bool defaultValue)
        {
            const char *value = std::getenv(name);
            return value != nullptr && value[0] != '\0' ? value[0] != '0' : defaultValue;
        }

        struct MeshCookOptions
        {
            bool generateLods = false;
            bool generateTangents = false;
            bool optimizeVertexCache = false;
            bool optimizeOverdraw = false;
            bool assimpQualityPostProcess = false;
            bool vegetationLods = false;
            bool generateLightmapUvs = false;
            uint32_t triangleBudget = 0; // MeshImportOptions::triangleBudget; part of the cache key, not the flags

            uint32_t ToFlags() const
            {
                uint32_t flags = 0;
                flags |= generateLods ? 1u : 0u;
                flags |= optimizeOverdraw ? 2u : 0u;
                flags |= assimpQualityPostProcess ? 4u : 0u;
                flags |= generateTangents ? 8u : 0u;
                flags |= optimizeVertexCache ? 16u : 0u;
                flags |= vegetationLods ? 32u : 0u;
                flags |= generateLightmapUvs ? 64u : 0u;
                return flags;
            }

            // Identifies the cooked result in the disk and in-process caches: the flags, plus the budget when set.
            std::string CacheKey() const
            {
                return std::to_string(ToFlags()) + (triangleBudget != 0 ? "-b" + std::to_string(triangleBudget) : std::string());
            }
        };

        // The vegetation profile's leaves: masked two-sided surfaces let light through unless the source says otherwise.
        // Few sources author a transmission colour, so it follows each texel's albedo (docs/FOLIAGE_TRANSMISSION.md).
        void ApplyVegetationMaterialDefaults(std::vector<ImportedMaterialData> &materials)
        {
            for (auto &material : materials)
                if (material.alphaMode == render::AlphaMode::Mask && material.twoSided && material.diffuseTransmission <= 0.0f)
                {
                    material.diffuseTransmission = render::VegetationDiffuseTransmission;
                    material.diffuseTransmissionColor = glm::vec3(1.0f);
                    material.diffuseTransmissionAlbedoTint = 1.0f;
                }
        }

        MeshCookOptions ResolveMeshCookOptions(const MeshImportOptions &requested = {})
        {
            return MeshCookOptions{
                .generateLods = requested.generateLods || ReadBooleanEnvironmentFlag("PLUTOGE_GENERATE_MESH_LODS", false),
                .generateTangents = ReadBooleanEnvironmentFlag("PLUTOGE_GENERATE_MESH_TANGENTS", false),
                .optimizeVertexCache = requested.optimizeVertexCache || ReadBooleanEnvironmentFlag("PLUTOGE_OPTIMIZE_MESH_VERTEX_CACHE", false),
                .optimizeOverdraw = requested.optimizeOverdraw || ReadBooleanEnvironmentFlag("PLUTOGE_OPTIMIZE_MESH_OVERDRAW", false),
                .assimpQualityPostProcess = ReadBooleanEnvironmentFlag("PLUTOGE_ASSIMP_QUALITY_POSTPROCESS", false),
                .vegetationLods = requested.vegetationLods,
                .generateLightmapUvs = requested.generateLightmapUvs,
                .triangleBudget = requested.triangleBudget,
            };
        }

        // Before LODs and cache optimisation: chart seams add vertices, which LODs and the vertex order then include.
        template <typename Asset>
        void ApplyGeneratedLightmapUvs(Asset &asset, const MeshCookOptions &cookOptions)
        {
            if (!cookOptions.generateLightmapUvs || asset.meshData.indices.empty())
                return;
            std::vector<render::LightmapUvRange> ranges;
            for (const auto &submesh : asset.submeshes)
                ranges.push_back({submesh.indexOffset, submesh.indexCount});
            if (ranges.empty())
                ranges.push_back({0u, static_cast<std::uint32_t>(asset.meshData.indices.size())});
            render::GenerateLightmapUvs(asset.meshData, ranges);
            asset.hasLightmapUvs = true;
        }

        bool IsMeshDiskCacheEnabled()
        {
            static const bool enabled = []()
            {
                return !ReadBooleanEnvironmentFlag("PLUTOGE_DISABLE_MESH_DISK_CACHE", false);
            }();
            return enabled;
        }

        std::optional<MeshSourceStamp> ReadMeshSourceStamp(const std::string &filePath)
        {
            std::error_code error;
            const auto size = std::filesystem::file_size(filePath, error);
            if (error)
            {
                return std::nullopt;
            }

            const auto writeTime = std::filesystem::last_write_time(filePath, error);
            if (error)
            {
                return std::nullopt;
            }

            return MeshSourceStamp{
                .fileSize = static_cast<uint64_t>(size),
                .writeTime = static_cast<int64_t>(writeTime.time_since_epoch().count()),
            };
        }

        uint64_t HashCacheKey(std::string_view value)
        {
            uint64_t hash = 1469598103934665603ull;
            for (const char character : value)
            {
                hash ^= static_cast<unsigned char>(character);
                hash *= 1099511628211ull;
            }
            return hash;
        }

        std::filesystem::path BuildCookedMeshCachePath(const std::string &filePath, const MeshCookOptions &cookOptions)
        {
            const std::string normalizedPath = NormalizePath(filePath);
            const auto sourcePath = std::filesystem::path(normalizedPath);
            const auto hash = HashCacheKey(normalizedPath);
            return sourcePath.parent_path() / ".plutoge-cache" / "meshes" / (std::to_string(hash) + "-" + cookOptions.CacheKey() + ".pmesh");
        }

        template <typename T>
        void WritePod(std::ostream &output, const T &value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            output.write(reinterpret_cast<const char *>(&value), sizeof(T));
            if (!output.good())
            {
                throw std::runtime_error("Failed to write cooked mesh cache.");
            }
        }

        template <typename T>
        T ReadPod(std::istream &input)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            T value{};
            input.read(reinterpret_cast<char *>(&value), sizeof(T));
            if (!input.good())
            {
                throw std::runtime_error("Failed to read cooked mesh cache.");
            }
            return value;
        }

        void WriteBool(std::ostream &output, bool value)
        {
            WritePod<uint8_t>(output, value ? 1u : 0u);
        }

        bool ReadBool(std::istream &input)
        {
            return ReadPod<uint8_t>(input) != 0;
        }

        void WriteString(std::ostream &output, const std::string &value)
        {
            const uint64_t size = static_cast<uint64_t>(value.size());
            WritePod(output, size);
            if (size > 0)
            {
                output.write(value.data(), static_cast<std::streamsize>(size));
                if (!output.good())
                {
                    throw std::runtime_error("Failed to write cooked mesh cache string.");
                }
            }
        }

        std::string ReadString(std::istream &input)
        {
            const uint64_t size = ReadPod<uint64_t>(input);
            std::string value(size, '\0');
            if (size > 0)
            {
                input.read(value.data(), static_cast<std::streamsize>(size));
                if (!input.good())
                {
                    throw std::runtime_error("Failed to read cooked mesh cache string.");
                }
            }
            return value;
        }

        template <typename T>
        void WritePodVector(std::ostream &output, const std::vector<T> &values)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            const uint64_t count = static_cast<uint64_t>(values.size());
            WritePod(output, count);
            if (!values.empty())
            {
                output.write(reinterpret_cast<const char *>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(T)));
                if (!output.good())
                {
                    throw std::runtime_error("Failed to write cooked mesh cache vector.");
                }
            }
        }

        template <typename T>
        std::vector<T> ReadPodVector(std::istream &input)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            const uint64_t count = ReadPod<uint64_t>(input);
            std::vector<T> values(static_cast<size_t>(count));
            if (!values.empty())
            {
                input.read(reinterpret_cast<char *>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(T)));
                if (!input.good())
                {
                    throw std::runtime_error("Failed to read cooked mesh cache vector.");
                }
            }
            return values;
        }

        void WriteVec4(std::ostream &output, const glm::vec4 &value)
        {
            WritePod(output, value.x);
            WritePod(output, value.y);
            WritePod(output, value.z);
            WritePod(output, value.w);
        }

        glm::vec4 ReadVec4(std::istream &input)
        {
            // Function arguments have no left-to-right evaluation guarantee.
            // MSVC read these in reverse order, turning cached RGBA into ABGR.
            glm::vec4 value;
            value.x = ReadPod<float>(input);
            value.y = ReadPod<float>(input);
            value.z = ReadPod<float>(input);
            value.w = ReadPod<float>(input);
            return value;
        }

        void WriteMat4(std::ostream &output, const glm::mat4 &value)
        {
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    WritePod(output, value[column][row]);
                }
            }
        }

        glm::mat4 ReadMat4(std::istream &input)
        {
            glm::mat4 value{1.0f};
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    value[column][row] = ReadPod<float>(input);
                }
            }
            return value;
        }

        void WriteBounds(std::ostream &output, const render::MeshBounds &bounds)
        {
            WritePod(output, bounds.center.x);
            WritePod(output, bounds.center.y);
            WritePod(output, bounds.center.z);
            WritePod(output, bounds.radius);
        }

        render::MeshBounds ReadBounds(std::istream &input)
        {
            render::MeshBounds bounds;
            bounds.center.x = ReadPod<float>(input);
            bounds.center.y = ReadPod<float>(input);
            bounds.center.z = ReadPod<float>(input);
            bounds.radius = ReadPod<float>(input);
            return bounds;
        }

        void WriteSubmesh(std::ostream &output, const render::Submesh &submesh)
        {
            WritePod(output, submesh.indexOffset);
            WritePod(output, submesh.indexCount);
            WritePod(output, submesh.materialIndex);
            WritePod(output, submesh.animatedNodeIndex);
            WriteBounds(output, submesh.bounds);
            WriteString(output, submesh.name);
            WritePodVector(output, submesh.lods);
        }

        render::Submesh ReadSubmesh(std::istream &input)
        {
            render::Submesh submesh;
            submesh.indexOffset = ReadPod<uint32_t>(input);
            submesh.indexCount = ReadPod<uint32_t>(input);
            submesh.materialIndex = ReadPod<uint32_t>(input);
            submesh.animatedNodeIndex = ReadPod<int>(input);
            submesh.bounds = ReadBounds(input);
            submesh.name = ReadString(input);
            submesh.lods = ReadPodVector<render::Submesh::LodRange>(input);
            return submesh;
        }

        void WriteImportedMaterial(std::ostream &output, const ImportedMaterialData &material)
        {
            WriteString(output, material.name);
            WriteVec4(output, material.color);
            WritePod(output, static_cast<uint32_t>(material.surfaceType));
            WritePod(output, static_cast<uint32_t>(material.alphaMode));
            WritePod(output, material.alphaCutoff);
            WriteBool(output, material.castsShadow);
            WriteBool(output, material.twoSided);
            WritePod(output, material.metallic);
            WritePod(output, material.roughness);
            WritePod(output, material.emission.r);
            WritePod(output, material.emission.g);
            WritePod(output, material.emission.b);
            WritePod(output, material.subsurface);
            WritePod(output, material.subsurfaceColor.r);
            WritePod(output, material.subsurfaceColor.g);
            WritePod(output, material.subsurfaceColor.b);
            WritePod(output, material.subsurfaceRadius);
            WritePod(output, material.diffuseTransmission);
            WritePod(output, material.diffuseTransmissionColor.r);
            WritePod(output, material.diffuseTransmissionColor.g);
            WritePod(output, material.diffuseTransmissionColor.b);
            WritePod(output, material.diffuseTransmissionAlbedoTint);
            WritePod(output, material.diffuseTransmissionTextureIndex);
            WritePod(output, material.transmission);
            WritePod(output, material.ior);
            WritePod(output, material.thickness);
            WritePod(output, material.attenuationColor.r);
            WritePod(output, material.attenuationColor.g);
            WritePod(output, material.attenuationColor.b);
            WritePod(output, material.attenuationDistance);
            WritePod(output, material.emissionTextureIndex);
            WritePod(output, material.emissionTexCoord);
            WritePod(output, material.albedoTextureIndex);
            WritePod(output, material.normalTextureIndex);
            WritePod(output, material.metallicRoughnessTextureIndex);
            WriteBool(output, material.metallicRoughnessTextureHasMetallicChannel);
            WriteBool(output, material.flipNormalY);
            WritePod(output, material.occlusionTextureIndex);
            WritePod(output, material.occlusionStrength);
            WritePod(output, material.clearCoat);
            WritePod(output, material.clearCoatRoughness);
            WritePod(output, material.clearCoatTextureIndex);
            WritePod(output, material.clearCoatRoughnessTextureIndex);
            WritePod(output, material.sheenColor.r);
            WritePod(output, material.sheenColor.g);
            WritePod(output, material.sheenColor.b);
            WritePod(output, material.sheenRoughness);
            WritePod(output, material.sheenColorTextureIndex);
            WritePod(output, material.sheenRoughnessTextureIndex);
        }

        ImportedMaterialData ReadImportedMaterial(std::istream &input)
        {
            ImportedMaterialData material;
            material.name = ReadString(input);
            material.color = ReadVec4(input);
            material.surfaceType = static_cast<render::MaterialSurfaceType>(ReadPod<uint32_t>(input));
            material.alphaMode = static_cast<render::AlphaMode>(ReadPod<uint32_t>(input));
            material.alphaCutoff = ReadPod<float>(input);
            material.castsShadow = ReadBool(input);
            material.twoSided = ReadBool(input);
            material.metallic = ReadPod<float>(input);
            material.roughness = ReadPod<float>(input);
            material.emission.r = ReadPod<float>(input);
            material.emission.g = ReadPod<float>(input);
            material.emission.b = ReadPod<float>(input);
            material.subsurface = ReadPod<float>(input);
            material.subsurfaceColor.r = ReadPod<float>(input);
            material.subsurfaceColor.g = ReadPod<float>(input);
            material.subsurfaceColor.b = ReadPod<float>(input);
            material.subsurfaceRadius = ReadPod<float>(input);
            material.diffuseTransmission = ReadPod<float>(input);
            material.diffuseTransmissionColor.r = ReadPod<float>(input);
            material.diffuseTransmissionColor.g = ReadPod<float>(input);
            material.diffuseTransmissionColor.b = ReadPod<float>(input);
            material.diffuseTransmissionAlbedoTint = ReadPod<float>(input);
            material.diffuseTransmissionTextureIndex = ReadPod<int>(input);
            material.transmission = ReadPod<float>(input);
            material.ior = ReadPod<float>(input);
            material.thickness = ReadPod<float>(input);
            material.attenuationColor.r = ReadPod<float>(input);
            material.attenuationColor.g = ReadPod<float>(input);
            material.attenuationColor.b = ReadPod<float>(input);
            material.attenuationDistance = ReadPod<float>(input);
            material.emissionTextureIndex = ReadPod<int>(input);
            material.emissionTexCoord = ReadPod<int>(input);
            material.albedoTextureIndex = ReadPod<int>(input);
            material.normalTextureIndex = ReadPod<int>(input);
            material.metallicRoughnessTextureIndex = ReadPod<int>(input);
            material.metallicRoughnessTextureHasMetallicChannel = ReadBool(input);
            material.flipNormalY = ReadBool(input);
            material.occlusionTextureIndex = ReadPod<int>(input);
            material.occlusionStrength = ReadPod<float>(input);
            material.clearCoat = ReadPod<float>(input);
            material.clearCoatRoughness = ReadPod<float>(input);
            material.clearCoatTextureIndex = ReadPod<int>(input);
            material.clearCoatRoughnessTextureIndex = ReadPod<int>(input);
            material.sheenColor.r = ReadPod<float>(input);
            material.sheenColor.g = ReadPod<float>(input);
            material.sheenColor.b = ReadPod<float>(input);
            material.sheenRoughness = ReadPod<float>(input);
            material.sheenColorTextureIndex = ReadPod<int>(input);
            material.sheenRoughnessTextureIndex = ReadPod<int>(input);
            return material;
        }

        void WriteImportedTexture(std::ostream &output, const ImportedTextureData &texture)
        {
            WriteString(output, texture.name);
            WriteString(output, texture.cacheKey);
            WriteString(output, texture.baseCacheKey);
            WriteString(output, texture.sourcePath);
            WritePod(output, static_cast<std::uint8_t>(texture.colorSpace));
            WritePod(output, texture.width);
            WritePod(output, texture.height);
            WritePod(output, texture.channels);
            WritePodVector(output, texture.pixels);
        }

        ImportedTextureData ReadImportedTexture(std::istream &input)
        {
            ImportedTextureData texture;
            texture.name = ReadString(input);
            texture.cacheKey = ReadString(input);
            texture.baseCacheKey = ReadString(input);
            texture.sourcePath = ReadString(input);
            texture.colorSpace = static_cast<ImportedTextureColorSpace>(ReadPod<std::uint8_t>(input));
            texture.width = ReadPod<int>(input);
            texture.height = ReadPod<int>(input);
            texture.channels = ReadPod<int>(input);
            texture.pixels = ReadPodVector<unsigned char>(input);
            return texture;
        }

        void WriteSkeleton(std::ostream &output, const render::Skeleton &skeleton)
        {
            WritePod<uint64_t>(output, static_cast<uint64_t>(skeleton.joints.size()));
            for (const auto &joint : skeleton.joints)
            {
                WriteString(output, joint.name);
                WritePod(output, joint.nodeIndex);
                WritePod(output, joint.parentJointIndex);
                WriteMat4(output, joint.localBindTransform);
                WriteMat4(output, joint.inverseBindMatrix);
                WriteMat4(output, joint.inverseRootMatrix);
            }
        }

        render::Skeleton ReadSkeleton(std::istream &input)
        {
            render::Skeleton skeleton;
            const uint64_t jointCount = ReadPod<uint64_t>(input);
            skeleton.joints.reserve(static_cast<size_t>(jointCount));
            for (uint64_t index = 0; index < jointCount; ++index)
            {
                render::SkeletonJoint joint;
                joint.name = ReadString(input);
                joint.nodeIndex = ReadPod<int>(input);
                joint.parentJointIndex = ReadPod<int>(input);
                joint.localBindTransform = ReadMat4(input);
                joint.inverseBindMatrix = ReadMat4(input);
                joint.inverseRootMatrix = ReadMat4(input);
                skeleton.joints.push_back(std::move(joint));
            }
            return skeleton;
        }

        void WriteAnimationNode(std::ostream &output, const render::AnimationNode &node)
        {
            WriteString(output, node.name);
            WritePod(output, node.parentNodeIndex);
            WriteMat4(output, node.localBindTransform);
        }

        render::AnimationNode ReadAnimationNode(std::istream &input)
        {
            render::AnimationNode node;
            node.name = ReadString(input);
            node.parentNodeIndex = ReadPod<int>(input);
            node.localBindTransform = ReadMat4(input);
            return node;
        }

        void WriteAnimationClip(std::ostream &output, const render::AnimationClip &clip)
        {
            WriteString(output, clip.name);
            WritePod(output, clip.duration);
            WritePod(output, clip.channelCount);
            WritePod<uint64_t>(output, static_cast<uint64_t>(clip.channels.size()));
            for (const auto &channel : clip.channels)
            {
                WritePod(output, channel.jointIndex);
                WritePod(output, channel.nodeIndex);
                WritePod(output, channel.sourceParentNodeIndex);
                WriteString(output, channel.targetName);
                WriteBool(output, channel.hasSourceLocalBindTransform);
                if (channel.hasSourceLocalBindTransform)
                {
                    WriteMat4(output, channel.sourceLocalBindTransform);
                }
                WriteBool(output, channel.hasSourceGlobalBindTransform);
                if (channel.hasSourceGlobalBindTransform)
                {
                    WriteMat4(output, channel.sourceGlobalBindTransform);
                }
                WritePod(output, static_cast<uint32_t>(channel.path));
                WritePod(output, static_cast<uint32_t>(channel.interpolation));
                WritePodVector(output, channel.times);
                WritePodVector(output, channel.values);
            }
        }

        render::AnimationClip ReadAnimationClip(std::istream &input)
        {
            render::AnimationClip clip;
            clip.name = ReadString(input);
            clip.duration = ReadPod<float>(input);
            clip.channelCount = ReadPod<int>(input);
            const uint64_t channelCount = ReadPod<uint64_t>(input);
            clip.channels.reserve(static_cast<size_t>(channelCount));
            for (uint64_t index = 0; index < channelCount; ++index)
            {
                render::AnimationChannel channel;
                channel.jointIndex = ReadPod<int>(input);
                channel.nodeIndex = ReadPod<int>(input);
                channel.sourceParentNodeIndex = ReadPod<int>(input);
                channel.targetName = ReadString(input);
                channel.hasSourceLocalBindTransform = ReadBool(input);
                if (channel.hasSourceLocalBindTransform)
                {
                    channel.sourceLocalBindTransform = ReadMat4(input);
                }
                channel.hasSourceGlobalBindTransform = ReadBool(input);
                if (channel.hasSourceGlobalBindTransform)
                {
                    channel.sourceGlobalBindTransform = ReadMat4(input);
                }
                channel.path = static_cast<render::AnimationTargetPath>(ReadPod<uint32_t>(input));
                channel.interpolation = static_cast<render::AnimationInterpolation>(ReadPod<uint32_t>(input));
                channel.times = ReadPodVector<float>(input);
                channel.values = ReadPodVector<glm::vec4>(input);
                clip.channels.push_back(std::move(channel));
            }
            return clip;
        }

        void WriteCookedMeshAsset(std::ostream &output, const ImportedMeshSourceAsset &asset)
        {
            WritePodVector(output, asset.meshData.vertices);
            WritePodVector(output, asset.meshData.indices);

            WritePod<uint64_t>(output, static_cast<uint64_t>(asset.submeshes.size()));
            for (const auto &submesh : asset.submeshes)
            {
                WriteSubmesh(output, submesh);
            }

            WritePod<uint64_t>(output, static_cast<uint64_t>(asset.materials.size()));
            for (const auto &material : asset.materials)
            {
                WriteImportedMaterial(output, material);
            }

            WritePod<uint64_t>(output, static_cast<uint64_t>(asset.textures.size()));
            for (const auto &texture : asset.textures)
            {
                WriteImportedTexture(output, texture);
            }

            WriteSkeleton(output, asset.skeleton);

            WritePod<uint64_t>(output, static_cast<uint64_t>(asset.animationNodes.size()));
            for (const auto &node : asset.animationNodes)
            {
                WriteAnimationNode(output, node);
            }

            WritePod<uint64_t>(output, static_cast<uint64_t>(asset.animations.size()));
            for (const auto &clip : asset.animations)
            {
                WriteAnimationClip(output, clip);
            }

            WriteBool(output, asset.hasLightmapUvs);
            WriteBool(output, asset.requiresMissingNormalFallback);
        }

        ImportedMeshSourceAsset ReadCookedMeshAsset(std::istream &input)
        {
            ImportedMeshSourceAsset asset;
            asset.meshData.vertices = ReadPodVector<render::MeshVertexData>(input);
            asset.meshData.indices = ReadPodVector<unsigned int>(input);

            const uint64_t submeshCount = ReadPod<uint64_t>(input);
            asset.submeshes.reserve(static_cast<size_t>(submeshCount));
            for (uint64_t index = 0; index < submeshCount; ++index)
            {
                asset.submeshes.push_back(ReadSubmesh(input));
            }

            const uint64_t materialCount = ReadPod<uint64_t>(input);
            asset.materials.reserve(static_cast<size_t>(materialCount));
            for (uint64_t index = 0; index < materialCount; ++index)
            {
                asset.materials.push_back(ReadImportedMaterial(input));
            }

            const uint64_t textureCount = ReadPod<uint64_t>(input);
            asset.textures.reserve(static_cast<size_t>(textureCount));
            for (uint64_t index = 0; index < textureCount; ++index)
            {
                asset.textures.push_back(ReadImportedTexture(input));
            }

            asset.skeleton = ReadSkeleton(input);

            const uint64_t animationNodeCount = ReadPod<uint64_t>(input);
            asset.animationNodes.reserve(static_cast<size_t>(animationNodeCount));
            for (uint64_t index = 0; index < animationNodeCount; ++index)
            {
                asset.animationNodes.push_back(ReadAnimationNode(input));
            }

            const uint64_t animationCount = ReadPod<uint64_t>(input);
            asset.animations.reserve(static_cast<size_t>(animationCount));
            for (uint64_t index = 0; index < animationCount; ++index)
            {
                asset.animations.push_back(ReadAnimationClip(input));
            }

            asset.hasLightmapUvs = ReadBool(input);
            asset.requiresMissingNormalFallback = ReadBool(input);
            return asset;
        }

        std::optional<ImportedMeshSourceAsset> TryLoadCookedMeshAsset(const std::string &filePath, const MeshCookOptions &cookOptions)
        {
            if (!IsMeshDiskCacheEnabled())
            {
                return std::nullopt;
            }

            const auto sourceStamp = ReadMeshSourceStamp(filePath);
            if (!sourceStamp)
            {
                return std::nullopt;
            }

            try
            {
                std::ifstream input(BuildCookedMeshCachePath(filePath, cookOptions), std::ios::binary);
                if (!input.is_open())
                {
                    // Keep existing cooked assets usable after upgrading. New writes
                    // use separate files for each set of optimization settings.
                    const auto normalizedPath = NormalizePath(filePath);
                    const auto legacyPath = std::filesystem::path(normalizedPath).parent_path() /
                        ".plutoge-cache" / "meshes" / (std::to_string(HashCacheKey(normalizedPath)) + ".pmesh");
                    input.clear();
                    input.open(legacyPath, std::ios::binary);
                }
                if (!input.is_open())
                {
                    return std::nullopt;
                }

                if (ReadPod<uint32_t>(input) != kCookedMeshCacheMagic ||
                    ReadPod<uint32_t>(input) != kCookedMeshCacheVersion)
                {
                    return std::nullopt;
                }

                const std::string cachedSourcePath = ReadString(input);
                const auto cachedStamp = MeshSourceStamp{
                    .fileSize = ReadPod<uint64_t>(input),
                    .writeTime = ReadPod<int64_t>(input),
                };
                const uint32_t cachedCookFlags = ReadPod<uint32_t>(input);

                if (cachedSourcePath != NormalizePath(filePath) ||
                    cachedStamp.fileSize != sourceStamp->fileSize ||
                    cachedStamp.writeTime != sourceStamp->writeTime ||
                    cachedCookFlags != cookOptions.ToFlags())
                {
                    return std::nullopt;
                }

                return ReadCookedMeshAsset(input);
            }
            catch (const std::exception &exception)
            {
                std::cerr << "Ignoring cooked mesh cache for '" << filePath << "': " << exception.what() << std::endl;
                return std::nullopt;
            }
        }

        void StoreCookedMeshAsset(const std::string &filePath, const MeshCookOptions &cookOptions, const ImportedMeshSourceAsset &asset)
        {
            if (!IsMeshDiskCacheEnabled())
            {
                return;
            }

            const auto sourceStamp = ReadMeshSourceStamp(filePath);
            if (!sourceStamp)
            {
                return;
            }

            try
            {
                const auto cachePath = BuildCookedMeshCachePath(filePath, cookOptions);
                std::filesystem::create_directories(cachePath.parent_path());
                std::ofstream output(cachePath, std::ios::binary | std::ios::trunc);
                if (!output.is_open())
                {
                    return;
                }

                WritePod(output, kCookedMeshCacheMagic);
                WritePod(output, kCookedMeshCacheVersion);
                WriteString(output, NormalizePath(filePath));
                WritePod(output, sourceStamp->fileSize);
                WritePod(output, sourceStamp->writeTime);
                WritePod(output, cookOptions.ToFlags());
                WriteCookedMeshAsset(output, asset);
            }
            catch (const std::exception &exception)
            {
                std::cerr << "Failed to write cooked mesh cache for '" << filePath << "': " << exception.what() << std::endl;
            }
        }

        // Cooked imports inside an exported game's content (PackagedMeshes.h).
        constexpr uint32_t kPackagedMeshMagic = 0x4d504750; // PGPM
        constexpr std::string_view kPackagedMeshDirectory = "Cooked/Meshes";

        // The game's import options only: developer environment flags (ResolveMeshCookOptions) never apply to a game.
        MeshCookOptions PackagedCookOptions(const MeshImportOptions &options)
        {
            return MeshCookOptions{
                .generateLods = options.generateLods,
                .optimizeVertexCache = options.optimizeVertexCache,
                .optimizeOverdraw = options.optimizeOverdraw,
                .vegetationLods = options.vegetationLods,
                .generateLightmapUvs = options.generateLightmapUvs,
                .triangleBudget = options.triangleBudget,
            };
        }

        std::string PackagedSourceIdentity(std::string_view relativeSource)
        {
            std::string identity(relativeSource);
            std::replace(identity.begin(), identity.end(), '\\', '/');
            std::transform(identity.begin(), identity.end(), identity.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return identity;
        }

        // Cooked imports of one source share this file name prefix.
        std::string PackagedMeshPrefix(std::string_view relativeSource)
        {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(HashCacheKey(PackagedSourceIdentity(relativeSource))));
            return std::string(hex) + "-";
        }

        std::filesystem::path PackagedMeshFile(const std::filesystem::path &contentRoot, std::string_view relativeSource,
                                               const MeshCookOptions &cookOptions)
        {
            return contentRoot / kPackagedMeshDirectory / (PackagedMeshPrefix(relativeSource) + cookOptions.CacheKey() + ".pmesh");
        }

        // Paths an import records (external texture files, source dependencies, texture cache keys) that lie under the
        // content root are stored from this token, so the game resolves them under its own mount root and no build
        // machine path ships.
        constexpr std::string_view kContentRootToken = "<content>";

        void RebasePaths(ImportedMeshSourceAsset &asset, std::string_view from, std::string_view to)
        {
            const auto rebase = [&](std::string &value) {
                if (!from.empty() && value.size() >= from.size() &&
                    std::equal(from.begin(), from.end(), value.begin(), [](char a, char b) {
                        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                    }))
                    value = std::string(to) + value.substr(from.size());
            };
            for (auto &texture : asset.textures)
            {
                rebase(texture.sourcePath);
                rebase(texture.cacheKey);
                rebase(texture.baseCacheKey);
            }
            for (auto &dependency : asset.sourceDependencies)
                rebase(dependency);
        }

        std::optional<ImportedMeshSourceAsset> ReadPackagedMesh(const std::filesystem::path &path, std::string_view relativeSource,
                                                               std::optional<uint32_t> expectedFlags)
        {
            std::string bytes;
            if (!PlutoGE::content::ReadFile(path, bytes))
                return std::nullopt;
            std::istringstream input(std::move(bytes), std::ios::binary);
            if (ReadPod<uint32_t>(input) != kPackagedMeshMagic || ReadPod<uint32_t>(input) != kCookedMeshCacheVersion)
                return std::nullopt;
            const auto identity = ReadString(input);
            const auto flags = ReadPod<uint32_t>(input);
            if (identity != PackagedSourceIdentity(relativeSource) || (expectedFlags && flags != *expectedFlags))
                return std::nullopt;
            auto asset = ReadCookedMeshAsset(input);
            // `path` is <root>/Cooked/Meshes/<file>.
            RebasePaths(asset, kContentRootToken, NormalizePath(path.parent_path().parent_path().parent_path().string()));
            return asset;
        }

        // The cooked import of a mounted source model, when its game content holds one. A source the content left out
        // falls back to another cooked variant of the same model (the one with the same LOD choice first): the export
        // cooks the variants the project was seen to use, and a game asking for another still shows the model.
        std::optional<ImportedMeshSourceAsset> TryLoadPackagedMeshAsset(const std::string &filePath, const MeshCookOptions &cookOptions)
        {
            const auto location = PlutoGE::content::LocateMounted(filePath);
            if (!location)
                return std::nullopt;
            try
            {
                if (auto asset = ReadPackagedMesh(PackagedMeshFile(location->root, location->relative, cookOptions), location->relative,
                                                  cookOptions.ToFlags()))
                    return asset;
                if (PlutoGE::content::Exists(filePath))
                    return std::nullopt; // the source is there: import it with exactly the requested options
                const auto prefix = PackagedMeshPrefix(location->relative);
                std::vector<std::filesystem::path> variants;
                for (const auto &file : PlutoGE::content::Files(location->root / kPackagedMeshDirectory))
                    if (file.filename().string().starts_with(prefix))
                        variants.push_back(file);
                std::stable_partition(variants.begin(), variants.end(), [&](const auto &file) {
                    const auto flags = file.filename().string().substr(prefix.size());
                    return (std::strtoul(flags.c_str(), nullptr, 10) & 1u) == (cookOptions.ToFlags() & 1u);
                });
                for (const auto &variant : variants)
                    if (auto asset = ReadPackagedMesh(variant, location->relative, std::nullopt))
                    {
                        std::cerr << "Model '" << location->relative << "' was not cooked with import options " << cookOptions.CacheKey()
                                  << "; using " << variant.filename().string() << std::endl;
                        return asset;
                    }
            }
            catch (const std::exception &exception)
            {
                std::cerr << "Ignoring cooked model import for '" << filePath << "': " << exception.what() << std::endl;
            }
            return std::nullopt;
        }

        std::string ToLower(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character)
                           { return static_cast<char>(std::tolower(character)); });
            return value;
        }

        bool StartsWithInsensitive(std::string_view value, std::string_view prefix)
        {
            if (value.size() < prefix.size())
            {
                return false;
            }

            for (size_t index = 0; index < prefix.size(); ++index)
            {
                if (std::tolower(static_cast<unsigned char>(value[index])) !=
                    std::tolower(static_cast<unsigned char>(prefix[index])))
                {
                    return false;
                }
            }

            return true;
        }

        std::string BuildSourceStampedCacheKey(const std::string &filePath)
        {
            std::string cacheKey = NormalizePath(filePath);
            if (const auto sourceStamp = ReadMeshSourceStamp(filePath))
            {
                cacheKey += "#stamp:" + std::to_string(sourceStamp->fileSize) + ":" + std::to_string(sourceStamp->writeTime);
            }
            return cacheKey;
        }

        std::string BuildImageCacheKey(const std::string &filePath, int imageIndex)
        {
            return BuildSourceStampedCacheKey(filePath) + "#image:" + std::to_string(imageIndex);
        }

        const char *ImportedTextureColorSpaceSuffix(ImportedTextureColorSpace colorSpace)
        {
            switch (colorSpace)
            {
            case ImportedTextureColorSpace::SRGB:
                return "#srgb";
            case ImportedTextureColorSpace::Linear:
                return "#linear";
            case ImportedTextureColorSpace::Unknown:
            default:
                return "#unknown";
            }
        }

        std::string BuildImportedTextureCacheKey(const std::string &baseCacheKey, ImportedTextureColorSpace colorSpace)
        {
            std::string cacheKey = baseCacheKey;
            cacheKey += ImportedTextureColorSpaceSuffix(colorSpace);
            return cacheKey;
        }

        std::string ResolveImageSourcePath(const std::string &filePath, const tinygltf::Image &image)
        {
            if (image.uri.empty() || tinygltf::IsDataURI(image.uri))
            {
                return {};
            }

            std::string decoded;
            if (!tinygltf::URIDecode(image.uri, &decoded, nullptr))
                throw std::runtime_error("Cannot decode external glTF URI.");
            return (std::filesystem::path(filePath).parent_path() / std::filesystem::path(decoded)).lexically_normal().string();
        }

        int ResolveImageIndex(const tinygltf::Model &model, int textureIndex)
        {
            if (textureIndex < 0 || textureIndex >= static_cast<int>(model.textures.size()))
            {
                return -1;
            }

            const auto &texture = model.textures[textureIndex];
            if (texture.source < 0 || texture.source >= static_cast<int>(model.images.size()))
            {
                return -1;
            }

            return texture.source;
        }

        int ResolveImportedTextureColorSpaceIndex(
            std::vector<ImportedTextureData> &textures,
            int textureIndex,
            ImportedTextureColorSpace colorSpace,
            std::unordered_map<std::string, int> &textureVariantByCacheKey)
        {
            if (textureIndex < 0 || textureIndex >= static_cast<int>(textures.size()) || colorSpace == ImportedTextureColorSpace::Unknown)
            {
                return textureIndex;
            }

            ImportedTextureData &sourceTexture = textures[static_cast<size_t>(textureIndex)];
            if (sourceTexture.baseCacheKey.empty())
            {
                sourceTexture.baseCacheKey = sourceTexture.cacheKey;
            }

            const std::string variantCacheKey = BuildImportedTextureCacheKey(sourceTexture.baseCacheKey, colorSpace);
            if (const auto existingVariant = textureVariantByCacheKey.find(variantCacheKey); existingVariant != textureVariantByCacheKey.end())
            {
                return existingVariant->second;
            }

            if (sourceTexture.colorSpace == ImportedTextureColorSpace::Unknown)
            {
                sourceTexture.colorSpace = colorSpace;
                sourceTexture.cacheKey = variantCacheKey;
                textureVariantByCacheKey.emplace(sourceTexture.cacheKey, textureIndex);
                return textureIndex;
            }

            if (sourceTexture.colorSpace == colorSpace)
            {
                sourceTexture.cacheKey = variantCacheKey;
                textureVariantByCacheKey.emplace(sourceTexture.cacheKey, textureIndex);
                return textureIndex;
            }

            ImportedTextureData variantTexture = sourceTexture;
            variantTexture.colorSpace = colorSpace;
            variantTexture.cacheKey = variantCacheKey;
            const int variantIndex = static_cast<int>(textures.size());
            textures.push_back(std::move(variantTexture));
            textureVariantByCacheKey.emplace(variantCacheKey, variantIndex);
            return variantIndex;
        }

        bool HasDistinctBlueChannel(const unsigned char *pixels, int width, int height, int channels)
        {
            if (!pixels || width <= 0 || height <= 0 || channels < 3)
            {
                return false;
            }

            const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
            const std::size_t sampleStep = std::max<std::size_t>(1, pixelCount / 4096);
            for (std::size_t pixelIndex = 0; pixelIndex < pixelCount; pixelIndex += sampleStep)
            {
                const std::size_t offset = pixelIndex * static_cast<std::size_t>(channels);
                const unsigned char red = pixels[offset];
                const unsigned char green = pixels[offset + 1];
                const unsigned char blue = pixels[offset + 2];
                if (blue != red || blue != green)
                {
                    return true;
                }
            }

            return false;
        }

        bool ImageHasDistinctBlueChannel(const tinygltf::Image &image, const std::string &sourcePath, MeshImportProfile *profile = nullptr)
        {
            const auto stageStart = ImportClock::now();
            if (image.component > 0 && image.component < 3)
            {
                if (profile && profile->enabled)
                {
                    profile->metallicChannelCheckCount += 1;
                    profile->metallicChannelCheckMs += ElapsedMilliseconds(stageStart);
                }
                return false;
            }

            if (!image.image.empty() && image.width > 0 && image.height > 0 && image.component >= 3)
            {
                const bool hasDistinctBlueChannel = HasDistinctBlueChannel(image.image.data(), image.width, image.height, image.component);
                if (profile && profile->enabled)
                {
                    profile->metallicChannelCheckCount += 1;
                    profile->metallicChannelCheckMs += ElapsedMilliseconds(stageStart);
                }
                return hasDistinctBlueChannel;
            }

            if (sourcePath.empty())
            {
                if (profile && profile->enabled)
                {
                    profile->metallicChannelCheckCount += 1;
                    profile->metallicChannelCheckMs += ElapsedMilliseconds(stageStart);
                }
                return true;
            }

            int width = 0;
            int height = 0;
            int channels = 0;
            unsigned char *pixels = stbi_load(sourcePath.c_str(), &width, &height, &channels, 0);
            if (!pixels)
            {
                if (profile && profile->enabled)
                {
                    profile->metallicChannelCheckCount += 1;
                    profile->metallicChannelDecodeCount += 1;
                    profile->metallicChannelCheckMs += ElapsedMilliseconds(stageStart);
                }
                return true;
            }

            const bool hasDistinctBlueChannel = HasDistinctBlueChannel(pixels, width, height, channels);
            stbi_image_free(pixels);
            if (profile && profile->enabled)
            {
                profile->metallicChannelCheckCount += 1;
                profile->metallicChannelDecodeCount += 1;
                profile->metallicChannelCheckMs += ElapsedMilliseconds(stageStart);
            }
            return hasDistinctBlueChannel;
        }

        bool LoadMeshImportImageData(
            tinygltf::Image *image,
            int imageIndex,
            std::string *errors,
            std::string *warnings,
            int requestedWidth,
            int requestedHeight,
            const unsigned char *bytes,
            int size,
            void *userData)
        {
            if (image != nullptr && !image->uri.empty() && !StartsWithInsensitive(image->uri, "data:"))
            {
                image->width = -1;
                image->height = -1;
                image->component = -1;
                image->bits = -1;
                image->pixel_type = -1;
                image->image.clear();
                image->as_is = true;
                return true;
            }

            return tinygltf::LoadImageData(
                image,
                imageIndex,
                errors,
                warnings,
                requestedWidth,
                requestedHeight,
                bytes,
                size,
                userData);
        }

        constexpr const char *kSpecularGlossinessExtension = "KHR_materials_pbrSpecularGlossiness";

        struct ExtensionTextureInfo
        {
            int index = -1;
            int texCoord = 0;
        };

        // A texture an extension references ({"index": n, "texCoord": m} under `propertyName`); index -1 when absent.
        ExtensionTextureInfo ReadExtensionTextureInfo(const tinygltf::Material &material, const char *extensionName,
                                                      const char *propertyName)
        {
            const auto extensionIt = material.extensions.find(extensionName);
            if (extensionIt == material.extensions.end() || !extensionIt->second.IsObject() ||
                !extensionIt->second.Has(propertyName))
                return {};
            const auto &info = extensionIt->second.Get(propertyName);
            if (!info.IsObject() || !info.Has("index") || !info.Get("index").IsInt()) return {};
            const int texCoord = info.Has("texCoord") && info.Get("texCoord").IsInt() ? info.Get("texCoord").Get<int>() : 0;
            return {info.Get("index").Get<int>(), texCoord};
        }

        // Specular-glossiness materials (common in Sketchfab exports) leave the core metallic-roughness block empty and
        // keep their colour in the extension. The core block wins when it carries textures of its own.
        bool UsesSpecularGlossiness(const tinygltf::Material &material)
        {
            const auto extensionIt = material.extensions.find(kSpecularGlossinessExtension);
            return extensionIt != material.extensions.end() && extensionIt->second.IsObject() &&
                   material.pbrMetallicRoughness.baseColorTexture.index < 0 &&
                   material.pbrMetallicRoughness.metallicRoughnessTexture.index < 0;
        }

        // The core glTF textures of a material, in the order they claim the primary UV stream.
        std::array<SourceTextureUvUse, 5> GltfTextureUvUses(const tinygltf::Material &material)
        {
            const auto use = [](int textureIndex, int texCoord) { return SourceTextureUvUse{textureIndex >= 0, texCoord}; };
            const auto &pbr = material.pbrMetallicRoughness;
            ExtensionTextureInfo baseColor{pbr.baseColorTexture.index, pbr.baseColorTexture.texCoord};
            ExtensionTextureInfo metallicRoughness{pbr.metallicRoughnessTexture.index, pbr.metallicRoughnessTexture.texCoord};
            if (UsesSpecularGlossiness(material))
            {
                baseColor = ReadExtensionTextureInfo(material, kSpecularGlossinessExtension, "diffuseTexture");
                metallicRoughness = ReadExtensionTextureInfo(material, kSpecularGlossinessExtension, "specularGlossinessTexture");
            }
            return {use(baseColor.index, baseColor.texCoord),
                    use(material.normalTexture.index, material.normalTexture.texCoord),
                    use(metallicRoughness.index, metallicRoughness.texCoord),
                    use(material.occlusionTexture.index, material.occlusionTexture.texCoord),
                    use(material.emissiveTexture.index, material.emissiveTexture.texCoord)};
        }

        int SelectGltfPrimaryUvSet(const tinygltf::Material &material)
        {
            // Emission on the secondary set samples the secondary stream, so it must not move the primary stream.
            auto uses = GltfTextureUvUses(material);
            auto &emissive = uses.back();
            if (emissive.uvSet == kSecondaryUvSourceSet)
                emissive.used = false;
            return SelectPrimaryUvSet(uses);
        }

        // Reports textures whose authored UV set neither engine stream carries; they sample the primary stream.
        void WarnUnmappedGltfUvSets(const std::string &filePath, const tinygltf::Material &material, int primaryUvSet)
        {
            constexpr std::array<const char *, 5> kTextureNames{"base colour", "normal", "metallic-roughness", "occlusion", "emissive"};
            constexpr std::size_t kEmissive = 4;
            const auto uses = GltfTextureUvUses(material);
            for (std::size_t index = 0; index < uses.size(); ++index)
            {
                if (!uses[index].used) continue;
                const auto stream = ResolveEngineUvStream(uses[index].uvSet, primaryUvSet);
                const bool mapped = stream == EngineUvStream::Primary || (index == kEmissive && stream == EngineUvStream::Secondary);
                if (!mapped)
                    std::cerr << "Mesh import warning for '" << filePath << "': material '" << material.name << "' "
                              << kTextureNames[index] << " texture uses TEXCOORD_" << uses[index].uvSet
                              << " but the material's UVs come from TEXCOORD_" << primaryUvSet << "." << std::endl;
            }
        }

        // Builds a glTF-layout metallic-roughness texture (roughness in green, no metallic) from a specular-glossiness
        // texture, whose glossiness sits in alpha. Returns -1 when the image cannot be decoded.
        int BuildSpecularGlossinessRoughnessTexture(
            std::vector<ImportedTextureData> &textures,
            int imageIndex,
            float glossinessFactor,
            std::unordered_map<std::string, int> &textureVariantByCacheKey)
        {
            if (imageIndex < 0 || imageIndex >= static_cast<int>(textures.size())) return -1;

            const ImportedTextureData &source = textures[static_cast<std::size_t>(imageIndex)];
            const std::string sourceKey = source.baseCacheKey.empty() ? source.cacheKey : source.baseCacheKey;
            const std::string baseCacheKey =
                sourceKey + "#specgloss-roughness-" + std::to_string(static_cast<int>(std::lround(glossinessFactor * 1000.0f)));
            const std::string cacheKey = BuildImportedTextureCacheKey(baseCacheKey, ImportedTextureColorSpace::Linear);
            if (const auto existing = textureVariantByCacheKey.find(cacheKey); existing != textureVariantByCacheKey.end())
                return existing->second;

            int width = source.width;
            int height = source.height;
            int channels = source.channels;
            const unsigned char *pixels = nullptr;
            std::unique_ptr<unsigned char, void (*)(void *)> decoded(nullptr, stbi_image_free);
            if (!source.pixels.empty() && width > 0 && height > 0 && channels > 0)
            {
                pixels = source.pixels.data();
            }
            else if (!source.sourcePath.empty())
            {
                decoded.reset(stbi_load(source.sourcePath.c_str(), &width, &height, &channels, 0));
                pixels = decoded.get();
            }
            if (!pixels || width <= 0 || height <= 0 || channels <= 0) return -1;

            ImportedTextureData roughness;
            roughness.name = (source.name.empty() ? std::string("SpecularGlossiness") : source.name) + "_Roughness";
            roughness.baseCacheKey = baseCacheKey;
            roughness.cacheKey = cacheKey;
            roughness.colorSpace = ImportedTextureColorSpace::Linear;
            roughness.width = width;
            roughness.height = height;
            roughness.channels = 4;
            const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
            roughness.pixels.resize(pixelCount * 4);
            // Glossiness is alpha; an image without alpha reads as fully glossy, so the factor alone decides.
            const int glossChannel = channels == 4 ? 3 : (channels == 2 ? 1 : -1);
            for (std::size_t pixel = 0; pixel < pixelCount; ++pixel)
            {
                const float gloss = glossChannel >= 0 ? pixels[pixel * channels + glossChannel] / 255.0f : 1.0f;
                const float value = std::clamp(1.0f - gloss * glossinessFactor, 0.0f, 1.0f);
                unsigned char *out = roughness.pixels.data() + pixel * 4;
                out[0] = 255;
                out[1] = static_cast<unsigned char>(std::lround(value * 255.0f));
                out[2] = 0;
                out[3] = 255;
            }

            const int roughnessIndex = static_cast<int>(textures.size());
            textures.push_back(std::move(roughness));
            textureVariantByCacheKey.emplace(cacheKey, roughnessIndex);
            return roughnessIndex;
        }

        ImportedMaterialData ParseMaterial(
            const tinygltf::Model &model,
            const tinygltf::Material &material,
            int primaryUvSet,
            const std::string &filePath,
            std::vector<ImportedTextureData> &textures,
            std::unordered_map<std::string, int> &textureVariantByCacheKey,
            std::vector<std::optional<bool>> &metallicChannelCache,
            MeshImportProfile *profile = nullptr)
        {
            ImportedMaterialData parsedMaterial;
            parsedMaterial.name = material.name;
            parsedMaterial.twoSided = material.doubleSided;
            const auto readExtensionNumber = [&material](const char *extensionName, const char *propertyName, float fallback)
            {
                const auto extensionIt = material.extensions.find(extensionName);
                if (extensionIt == material.extensions.end() || !extensionIt->second.IsObject() || !extensionIt->second.Has(propertyName))
                {
                    return fallback;
                }

                const auto &value = extensionIt->second.Get(propertyName);
                return value.IsNumber() ? static_cast<float>(value.Get<double>()) : fallback;
            };

            const auto readExtensionVec3 = [&material](const char *extensionName, const char *propertyName, const glm::vec3 &fallback)
            {
                const auto extensionIt = material.extensions.find(extensionName);
                if (extensionIt == material.extensions.end() || !extensionIt->second.IsObject() || !extensionIt->second.Has(propertyName))
                {
                    return fallback;
                }

                const auto &value = extensionIt->second.Get(propertyName);
                if (!value.IsArray() || value.ArrayLen() < 3)
                {
                    return fallback;
                }

                glm::vec3 parsedValue = fallback;
                for (int component = 0; component < 3; ++component)
                {
                    const auto &componentValue = value.Get(static_cast<size_t>(component));
                    if (!componentValue.IsNumber())
                    {
                        return fallback;
                    }
                    parsedValue[component] = static_cast<float>(componentValue.Get<double>());
                }
                return parsedValue;
            };

            if (material.pbrMetallicRoughness.baseColorFactor.size() == 4)
            {
                parsedMaterial.color = glm::vec4(
                    static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[0]),
                    static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[1]),
                    static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[2]),
                    static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[3]));
            }

            if (material.alphaMode == "MASK")
            {
                parsedMaterial.alphaMode = render::AlphaMode::Mask;
                parsedMaterial.alphaCutoff = static_cast<float>(material.alphaCutoff);
            }
            else if (material.alphaMode == "BLEND")
            {
                parsedMaterial.alphaMode = render::AlphaMode::Blend;
                parsedMaterial.castsShadow = false;
            }

            parsedMaterial.emissionTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures, ResolveImageIndex(model, material.emissiveTexture.index),
                ImportedTextureColorSpace::SRGB, textureVariantByCacheKey);
            parsedMaterial.emissionTexCoord =
                ResolveEngineUvStream(material.emissiveTexture.texCoord, primaryUvSet) == EngineUvStream::Secondary ? 1 : 0;
            WarnUnmappedGltfUvSets(filePath, material, primaryUvSet);
            const int albedoImageIndex = ResolveImageIndex(model, material.pbrMetallicRoughness.baseColorTexture.index);
            const int normalImageIndex = ResolveImageIndex(model, material.normalTexture.index);
            const int metallicRoughnessImageIndex = ResolveImageIndex(model, material.pbrMetallicRoughness.metallicRoughnessTexture.index);

            parsedMaterial.albedoTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                albedoImageIndex,
                ImportedTextureColorSpace::SRGB,
                textureVariantByCacheKey);
            parsedMaterial.normalTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                normalImageIndex,
                ImportedTextureColorSpace::Linear,
                textureVariantByCacheKey);
            parsedMaterial.metallicRoughnessTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                metallicRoughnessImageIndex,
                ImportedTextureColorSpace::Linear,
                textureVariantByCacheKey);
            if (metallicRoughnessImageIndex >= 0 && metallicRoughnessImageIndex < static_cast<int>(model.images.size()))
            {
                auto &cachedHasMetallicChannel = metallicChannelCache[metallicRoughnessImageIndex];
                if (!cachedHasMetallicChannel.has_value())
                {
                    const auto &packedImage = model.images[metallicRoughnessImageIndex];
                    cachedHasMetallicChannel = ImageHasDistinctBlueChannel(
                        packedImage,
                        ResolveImageSourcePath(filePath, packedImage),
                        profile);
                }

                parsedMaterial.metallicRoughnessTextureHasMetallicChannel = *cachedHasMetallicChannel;
            }

            // Occlusion is linear and always in red; packed ORM textures resolve to the metallic-roughness entry.
            parsedMaterial.occlusionTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures, ResolveImageIndex(model, material.occlusionTexture.index),
                ImportedTextureColorSpace::Linear, textureVariantByCacheKey);
            parsedMaterial.occlusionStrength = std::clamp(static_cast<float>(material.occlusionTexture.strength), 0.0f, 1.0f);

            // A texture an extension references ({"index": n} under `propertyName`), as an imported texture index.
            const auto readExtensionTexture = [&](const char *extensionName, const char *propertyName,
                                                  ImportedTextureColorSpace colorSpace)
            {
                const auto extensionIt = material.extensions.find(extensionName);
                if (extensionIt == material.extensions.end() || !extensionIt->second.IsObject() ||
                    !extensionIt->second.Has(propertyName))
                    return -1;
                const auto &info = extensionIt->second.Get(propertyName);
                if (!info.IsObject() || !info.Has("index") || !info.Get("index").IsInt()) return -1;
                return ResolveImportedTextureColorSpaceIndex(textures, ResolveImageIndex(model, info.Get("index").Get<int>()),
                                                             colorSpace, textureVariantByCacheKey);
            };
            parsedMaterial.clearCoat = std::clamp(readExtensionNumber("KHR_materials_clearcoat", "clearcoatFactor", 0.0f), 0.0f, 1.0f);
            parsedMaterial.clearCoatRoughness = std::clamp(
                readExtensionNumber("KHR_materials_clearcoat", "clearcoatRoughnessFactor", 0.0f), 0.0f, 1.0f);
            parsedMaterial.clearCoatTextureIndex = readExtensionTexture("KHR_materials_clearcoat", "clearcoatTexture",
                                                                        ImportedTextureColorSpace::Linear);
            parsedMaterial.clearCoatRoughnessTextureIndex = readExtensionTexture(
                "KHR_materials_clearcoat", "clearcoatRoughnessTexture", ImportedTextureColorSpace::Linear);
            parsedMaterial.sheenColor = glm::clamp(readExtensionVec3("KHR_materials_sheen", "sheenColorFactor", glm::vec3(0.0f)),
                                                   glm::vec3(0.0f), glm::vec3(1.0f));
            parsedMaterial.sheenRoughness = std::clamp(readExtensionNumber("KHR_materials_sheen", "sheenRoughnessFactor", 0.0f),
                                                       0.0f, 1.0f);
            parsedMaterial.sheenColorTextureIndex = readExtensionTexture("KHR_materials_sheen", "sheenColorTexture",
                                                                         ImportedTextureColorSpace::SRGB);
            parsedMaterial.sheenRoughnessTextureIndex = readExtensionTexture("KHR_materials_sheen", "sheenRoughnessTexture",
                                                                             ImportedTextureColorSpace::Linear);

            parsedMaterial.diffuseTransmissionTextureIndex = readExtensionTexture(
                "KHR_materials_diffuse_transmission", "diffuseTransmissionTexture", ImportedTextureColorSpace::Linear);

            const bool hasExplicitMetallicFactor = material.values.find("metallicFactor") != material.values.end();
            parsedMaterial.metallic = static_cast<float>(material.pbrMetallicRoughness.metallicFactor);
            if (!hasExplicitMetallicFactor &&
                (parsedMaterial.metallicRoughnessTextureIndex < 0 || !parsedMaterial.metallicRoughnessTextureHasMetallicChannel))
            {
                parsedMaterial.metallic = 0.0f;
            }

            parsedMaterial.roughness = static_cast<float>(material.pbrMetallicRoughness.roughnessFactor);
            if (UsesSpecularGlossiness(material))
            {
                // Imported as a dielectric: diffuse is the base colour and glossiness becomes roughness. Specular colour
                // has no direct metallic-roughness equivalent and is dropped.
                const auto &extension = material.extensions.at(kSpecularGlossinessExtension);
                if (extension.Has("diffuseFactor") && extension.Get("diffuseFactor").IsArray() &&
                    extension.Get("diffuseFactor").ArrayLen() >= 4)
                {
                    const auto &factor = extension.Get("diffuseFactor");
                    for (int component = 0; component < 4; ++component)
                        if (factor.Get(static_cast<size_t>(component)).IsNumber())
                            parsedMaterial.color[component] =
                                static_cast<float>(factor.Get(static_cast<size_t>(component)).Get<double>());
                }
                parsedMaterial.albedoTextureIndex = ResolveImportedTextureColorSpaceIndex(
                    textures, ResolveImageIndex(model, ReadExtensionTextureInfo(material, kSpecularGlossinessExtension, "diffuseTexture").index),
                    ImportedTextureColorSpace::SRGB, textureVariantByCacheKey);

                const float glossiness = std::clamp(readExtensionNumber(kSpecularGlossinessExtension, "glossinessFactor", 1.0f), 0.0f, 1.0f);
                parsedMaterial.metallic = 0.0f;
                parsedMaterial.roughness = 1.0f - glossiness;
                parsedMaterial.metallicRoughnessTextureHasMetallicChannel = false;
                parsedMaterial.metallicRoughnessTextureIndex = BuildSpecularGlossinessRoughnessTexture(
                    textures,
                    ResolveImageIndex(model, ReadExtensionTextureInfo(material, kSpecularGlossinessExtension, "specularGlossinessTexture").index),
                    glossiness,
                    textureVariantByCacheKey);
                if (parsedMaterial.metallicRoughnessTextureIndex >= 0) parsedMaterial.roughness = 1.0f;
            }
            if (material.emissiveFactor.size() >= 3)
            {
                const float emissiveStrength = std::max(readExtensionNumber("KHR_materials_emissive_strength", "emissiveStrength", 1.0f), 0.0f);
                parsedMaterial.emission = glm::max(glm::vec3(
                    static_cast<float>(material.emissiveFactor[0]),
                    static_cast<float>(material.emissiveFactor[1]),
                    static_cast<float>(material.emissiveFactor[2])) * emissiveStrength, glm::vec3(0.0f));
            }

            parsedMaterial.transmission = std::clamp(readExtensionNumber("KHR_materials_transmission", "transmissionFactor", 0.0f), 0.0f, 1.0f);
            parsedMaterial.diffuseTransmission = std::clamp(
                readExtensionNumber("KHR_materials_diffuse_transmission", "diffuseTransmissionFactor", 0.0f), 0.0f, 1.0f);
            parsedMaterial.diffuseTransmissionColor = glm::clamp(
                readExtensionVec3("KHR_materials_diffuse_transmission", "diffuseTransmissionColorFactor", glm::vec3(1.0f)),
                glm::vec3(0.0f), glm::vec3(1.0f));
            // Names used by exporter drafts of diffuse subsurface transport.
            parsedMaterial.subsurface = std::clamp(
                readExtensionNumber("KHR_materials_subsurface", "subsurfaceFactor",
                    readExtensionNumber("EXT_materials_subsurface_scattering", "subsurfaceFactor", 0.0f)),
                0.0f, 1.0f);
            parsedMaterial.subsurfaceColor = glm::max(
                readExtensionVec3("KHR_materials_subsurface", "subsurfaceColorFactor",
                    readExtensionVec3("EXT_materials_subsurface_scattering", "subsurfaceColorFactor", parsedMaterial.color)),
                glm::vec3(0.0f));
            parsedMaterial.subsurfaceRadius = std::max(
                readExtensionNumber("KHR_materials_subsurface", "subsurfaceRadius",
                    readExtensionNumber("EXT_materials_subsurface_scattering", "subsurfaceRadius", 1.0f)),
                0.001f);
            parsedMaterial.ior = std::clamp(readExtensionNumber("KHR_materials_ior", "ior", 1.45f), 1.0f, 2.5f);
            parsedMaterial.thickness = std::max(readExtensionNumber("KHR_materials_volume", "thicknessFactor", 0.01f), 0.0f);
            parsedMaterial.attenuationColor = glm::clamp(
                readExtensionVec3("KHR_materials_volume", "attenuationColor", glm::vec3(1.0f)),
                glm::vec3(0.0f),
                glm::vec3(1.0f));
            parsedMaterial.attenuationDistance = std::max(readExtensionNumber("KHR_materials_volume", "attenuationDistance", 1.0f), 0.0001f);
            if (parsedMaterial.transmission > 0.001f)
            {
                parsedMaterial.surfaceType = render::MaterialSurfaceType::Glass;
                parsedMaterial.alphaMode = render::AlphaMode::Blend;
                parsedMaterial.castsShadow = false;
                parsedMaterial.metallic = 0.0f;
            }
            return parsedMaterial;
        }

        AccessorView CreateAccessorView(const tinygltf::Model &model, int accessorIndex)
        {
            if (accessorIndex < 0 || accessorIndex >= static_cast<int>(model.accessors.size()))
            {
                throw std::runtime_error("Invalid glTF accessor index.");
            }

            const auto &accessor = model.accessors[accessorIndex];
            if (accessor.bufferView < 0 || accessor.bufferView >= static_cast<int>(model.bufferViews.size()))
            {
                throw std::runtime_error("Sparse glTF accessors are not supported for mesh import.");
            }

            const auto &bufferView = model.bufferViews[accessor.bufferView];
            if (bufferView.buffer < 0 || bufferView.buffer >= static_cast<int>(model.buffers.size()))
            {
                throw std::runtime_error("Invalid glTF buffer view.");
            }

            const auto &buffer = model.buffers[bufferView.buffer];
            const auto byteStride = accessor.ByteStride(bufferView);
            const auto componentSize = tinygltf::GetComponentSizeInBytes(accessor.componentType);
            const auto componentCount = tinygltf::GetNumComponentsInType(accessor.type);

            if (componentSize <= 0 || componentCount <= 0)
            {
                throw std::runtime_error("Unsupported glTF accessor layout.");
            }

            const auto *data = buffer.data.data() + bufferView.byteOffset + accessor.byteOffset;

            return {
                .accessor = &accessor,
                .bufferView = &bufferView,
                .buffer = &buffer,
                .data = data,
                .stride = byteStride != 0 ? byteStride : static_cast<size_t>(componentSize * componentCount),
            };
        }

        template <size_t ComponentCount>
        std::array<float, ComponentCount> ReadFloatTuple(const AccessorView &view, size_t elementIndex)
        {
            if (view.accessor->componentType != TINYGLTF_COMPONENT_TYPE_FLOAT)
            {
                throw std::runtime_error("Only floating-point glTF vertex attributes are supported.");
            }

            if (elementIndex >= view.accessor->count)
            {
                throw std::runtime_error("glTF accessor read out of bounds.");
            }

            std::array<float, ComponentCount> tuple{};
            const auto *elementData = view.data + (view.stride * elementIndex);
            for (size_t componentIndex = 0; componentIndex < ComponentCount; ++componentIndex)
            {
                std::memcpy(&tuple[componentIndex], elementData + sizeof(float) * componentIndex, sizeof(float));
            }
            return tuple;
        }

        template <size_t ComponentCount>
        void ReadFloatTupleIntoUnchecked(const AccessorView &view, size_t elementIndex, float *destination)
        {
            const auto *elementData = view.data + (view.stride * elementIndex);
            std::memcpy(destination, elementData, sizeof(float) * ComponentCount);
        }

        void ValidateFloatAccessorView(const AccessorView &view)
        {
            if (view.accessor->componentType != TINYGLTF_COMPONENT_TYPE_FLOAT)
            {
                throw std::runtime_error("Only floating-point glTF vertex attributes are supported.");
            }
        }

        uint32_t ReadIndex(const AccessorView &view, size_t elementIndex)
        {
            if (elementIndex >= view.accessor->count)
            {
                throw std::runtime_error("glTF index accessor read out of bounds.");
            }

            const auto *elementData = view.data + (view.stride * elementIndex);
            switch (view.accessor->componentType)
            {
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
            {
                uint8_t value = 0;
                std::memcpy(&value, elementData, sizeof(value));
                return value;
            }
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
            {
                uint16_t value = 0;
                std::memcpy(&value, elementData, sizeof(value));
                return value;
            }
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
            {
                uint32_t value = 0;
                std::memcpy(&value, elementData, sizeof(value));
                return value;
            }
            default:
                throw std::runtime_error("Unsupported glTF index component type.");
            }
        }

        glm::mat4 ComposeNodeTransform(const tinygltf::Node &node)
        {
            if (node.matrix.size() == 16)
            {
                return glm::make_mat4(node.matrix.data());
            }

            glm::mat4 transform(1.0f);
            if (node.translation.size() == 3)
            {
                transform = glm::translate(transform, glm::vec3(
                                                          static_cast<float>(node.translation[0]),
                                                          static_cast<float>(node.translation[1]),
                                                          static_cast<float>(node.translation[2])));
            }

            if (node.rotation.size() == 4)
            {
                const glm::quat rotation(
                    static_cast<float>(node.rotation[3]),
                    static_cast<float>(node.rotation[0]),
                    static_cast<float>(node.rotation[1]),
                    static_cast<float>(node.rotation[2]));
                transform *= glm::mat4_cast(rotation);
            }

            if (node.scale.size() == 3)
            {
                transform = glm::scale(transform, glm::vec3(
                                                      static_cast<float>(node.scale[0]),
                                                      static_cast<float>(node.scale[1]),
                                                      static_cast<float>(node.scale[2])));
            }

            return transform;
        }

        float SquaredLength(const glm::vec3 &value)
        {
            return glm::dot(value, value);
        }

        template <typename SourceIndexType>
        void WriteWidenedIndices(
            const AccessorView &view,
            uint32_t baseVertex,
            unsigned int *destination)
        {
            const auto *source = view.data;
            for (size_t index = 0; index < view.accessor->count; ++index, source += view.stride)
            {
                SourceIndexType value = 0;
                std::memcpy(&value, source, sizeof(value));
                destination[index] = baseVertex + static_cast<uint32_t>(value);
            }
        }

        void WriteIndices(
            const AccessorView &view,
            uint32_t baseVertex,
            unsigned int *destination)
        {
            if (view.accessor->count == 0)
            {
                return;
            }

            if (view.accessor->componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT && view.stride == sizeof(uint32_t))
            {
                const size_t indexCount = view.accessor->count;
                std::memcpy(destination, view.data, indexCount * sizeof(uint32_t));
                if (baseVertex != 0)
                {
                    for (size_t index = 0; index < indexCount; ++index)
                    {
                        destination[index] += baseVertex;
                    }
                }
                return;
            }

            switch (view.accessor->componentType)
            {
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                WriteWidenedIndices<uint8_t>(view, baseVertex, destination);
                return;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                WriteWidenedIndices<uint16_t>(view, baseVertex, destination);
                return;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
                WriteWidenedIndices<uint32_t>(view, baseVertex, destination);
                return;
            default:
                throw std::runtime_error("Unsupported glTF index component type.");
            }
        }

        void FinalizeMissingNormals(render::MeshData &meshData, bool requiresMissingNormalFallback)
        {
            if (!requiresMissingNormalFallback)
            {
                return;
            }

            std::vector<glm::vec3> accumulatedNormals(meshData.vertices.size(), glm::vec3(0.0f));

            for (size_t index = 0; index + 2 < meshData.indices.size(); index += 3)
            {
                const auto index0 = meshData.indices[index];
                const auto index1 = meshData.indices[index + 1];
                const auto index2 = meshData.indices[index + 2];

                const glm::vec3 position0(
                    meshData.vertices[index0].position[0],
                    meshData.vertices[index0].position[1],
                    meshData.vertices[index0].position[2]);
                const glm::vec3 position1(
                    meshData.vertices[index1].position[0],
                    meshData.vertices[index1].position[1],
                    meshData.vertices[index1].position[2]);
                const glm::vec3 position2(
                    meshData.vertices[index2].position[0],
                    meshData.vertices[index2].position[1],
                    meshData.vertices[index2].position[2]);

                const glm::vec3 faceNormal = glm::cross(position1 - position0, position2 - position0);
                if (SquaredLength(faceNormal) <= 1e-12f)
                {
                    continue;
                }

                const glm::vec3 normalizedFaceNormal = glm::normalize(faceNormal);
                accumulatedNormals[index0] += normalizedFaceNormal;
                accumulatedNormals[index1] += normalizedFaceNormal;
                accumulatedNormals[index2] += normalizedFaceNormal;
            }

            for (size_t vertexIndex = 0; vertexIndex < meshData.vertices.size(); ++vertexIndex)
            {
                const glm::vec3 currentNormal(
                    meshData.vertices[vertexIndex].normal[0],
                    meshData.vertices[vertexIndex].normal[1],
                    meshData.vertices[vertexIndex].normal[2]);

                if (SquaredLength(currentNormal) > 1e-12f)
                {
                    continue;
                }

                const glm::vec3 fallbackNormal = SquaredLength(accumulatedNormals[vertexIndex]) > 1e-12f
                                                     ? glm::normalize(accumulatedNormals[vertexIndex])
                                                     : glm::vec3(0.0f, 1.0f, 0.0f);

                meshData.vertices[vertexIndex].normal = {
                    fallbackNormal.x,
                    fallbackNormal.y,
                    fallbackNormal.z,
                };
            }
        }

        glm::vec3 BuildFallbackTangent(const glm::vec3 &normal)
        {
            const glm::vec3 referenceAxis = std::abs(normal.z) < 0.999f
                                                ? glm::vec3(0.0f, 0.0f, 1.0f)
                                                : glm::vec3(0.0f, 1.0f, 0.0f);
            return glm::normalize(glm::cross(referenceAxis, normal));
        }

        void GenerateMissingTangents(render::MeshData &meshData)
        {
            if (meshData.vertices.empty())
            {
                return;
            }

            std::vector<uint8_t> needsTangent(meshData.vertices.size(), 0u);
            bool anyMissingTangents = false;
            for (size_t vertexIndex = 0; vertexIndex < meshData.vertices.size(); ++vertexIndex)
            {
                auto &vertex = meshData.vertices[vertexIndex];
                glm::vec3 tangent(vertex.tangent[0], vertex.tangent[1], vertex.tangent[2]);
                if (SquaredLength(tangent) > 1e-8f && std::abs(vertex.tangent[3]) >= 0.5f)
                {
                    continue;
                }

                needsTangent[vertexIndex] = 1u;
                anyMissingTangents = true;
            }

            if (!anyMissingTangents)
            {
                return;
            }

            std::vector<glm::vec3> accumulatedTangents(meshData.vertices.size(), glm::vec3(0.0f));
            std::vector<glm::vec3> accumulatedBitangents(meshData.vertices.size(), glm::vec3(0.0f));

            for (size_t triangleStart = 0; triangleStart + 2 < meshData.indices.size(); triangleStart += 3)
            {
                const auto index0 = meshData.indices[triangleStart];
                const auto index1 = meshData.indices[triangleStart + 1];
                const auto index2 = meshData.indices[triangleStart + 2];

                if (index0 >= meshData.vertices.size() ||
                    index1 >= meshData.vertices.size() ||
                    index2 >= meshData.vertices.size())
                {
                    continue;
                }

                const auto &vertex0 = meshData.vertices[index0];
                const auto &vertex1 = meshData.vertices[index1];
                const auto &vertex2 = meshData.vertices[index2];

                const glm::vec3 position0(vertex0.position[0], vertex0.position[1], vertex0.position[2]);
                const glm::vec3 position1(vertex1.position[0], vertex1.position[1], vertex1.position[2]);
                const glm::vec3 position2(vertex2.position[0], vertex2.position[1], vertex2.position[2]);

                const glm::vec2 uv0(vertex0.uv[0], vertex0.uv[1]);
                const glm::vec2 uv1(vertex1.uv[0], vertex1.uv[1]);
                const glm::vec2 uv2(vertex2.uv[0], vertex2.uv[1]);

                const glm::vec3 edge1 = position1 - position0;
                const glm::vec3 edge2 = position2 - position0;
                const glm::vec2 deltaUv1 = uv1 - uv0;
                const glm::vec2 deltaUv2 = uv2 - uv0;
                const float determinant = deltaUv1.x * deltaUv2.y - deltaUv1.y * deltaUv2.x;
                if (std::abs(determinant) < 1e-8f)
                {
                    continue;
                }

                const float invDeterminant = 1.0f / determinant;
                const glm::vec3 tangent = (edge1 * deltaUv2.y - edge2 * deltaUv1.y) * invDeterminant;
                const glm::vec3 bitangent = (edge2 * deltaUv1.x - edge1 * deltaUv2.x) * invDeterminant;

                accumulatedTangents[index0] += tangent;
                accumulatedTangents[index1] += tangent;
                accumulatedTangents[index2] += tangent;

                accumulatedBitangents[index0] += bitangent;
                accumulatedBitangents[index1] += bitangent;
                accumulatedBitangents[index2] += bitangent;
            }

            for (size_t vertexIndex = 0; vertexIndex < meshData.vertices.size(); ++vertexIndex)
            {
                if (needsTangent[vertexIndex] == 0u)
                {
                    continue;
                }

                auto &vertex = meshData.vertices[vertexIndex];
                glm::vec3 normal(vertex.normal[0], vertex.normal[1], vertex.normal[2]);
                if (SquaredLength(normal) <= 1e-12f)
                {
                    normal = glm::vec3(0.0f, 1.0f, 0.0f);
                }
                else
                {
                    normal = glm::normalize(normal);
                }

                glm::vec3 tangent = accumulatedTangents[vertexIndex];
                tangent -= normal * glm::dot(normal, tangent);
                if (SquaredLength(tangent) <= 1e-8f)
                {
                    tangent = BuildFallbackTangent(normal);
                }
                else
                {
                    tangent = glm::normalize(tangent);
                }

                const glm::vec3 bitangent = accumulatedBitangents[vertexIndex];
                const float handedness = glm::dot(glm::cross(normal, tangent), bitangent) < 0.0f ? -1.0f : 1.0f;

                vertex.tangent = {tangent.x, tangent.y, tangent.z, handedness};
            }
        }

        void OptimizeMeshData(render::MeshData &meshData, const std::vector<render::Submesh> &submeshes, bool optimizeVertexCache, bool optimizeOverdraw, MeshImportProfile *profile = nullptr)
        {
            if (meshData.vertices.empty() || meshData.indices.empty() || (!optimizeVertexCache && !optimizeOverdraw))
            {
                return;
            }

            const auto remapStart = ImportClock::now();
            std::vector<unsigned int> remap(meshData.indices.size());
            const size_t vertexCount = meshopt_generateVertexRemap(
                remap.data(),
                meshData.indices.data(),
                meshData.indices.size(),
                meshData.vertices.data(),
                meshData.vertices.size(),
                sizeof(render::MeshVertexData));

            std::vector<render::MeshVertexData> remappedVertices(vertexCount);
            std::vector<unsigned int> remappedIndices(meshData.indices.size());
            meshopt_remapVertexBuffer(
                remappedVertices.data(),
                meshData.vertices.data(),
                meshData.vertices.size(),
                sizeof(render::MeshVertexData),
                remap.data());
            meshopt_remapIndexBuffer(
                remappedIndices.data(),
                meshData.indices.data(),
                meshData.indices.size(),
                remap.data());
            if (profile && profile->enabled)
            {
                profile->optimizeRemapMs += ElapsedMilliseconds(remapStart);
            }

            meshData.vertices = std::move(remappedVertices);
            meshData.indices = std::move(remappedIndices);

            std::mutex profileMutex;
            auto optimizeSubmesh = [&](const render::Submesh &submesh)
            {
                if (submesh.indexCount == 0)
                {
                    return;
                }

                auto *submeshIndices = meshData.indices.data() + submesh.indexOffset;
                uint32_t minIndex = std::numeric_limits<uint32_t>::max();
                uint32_t maxIndex = 0;
                for (uint32_t index = 0; index < submesh.indexCount; ++index)
                {
                    minIndex = std::min(minIndex, submeshIndices[index]);
                    maxIndex = std::max(maxIndex, submeshIndices[index]);
                }

                const size_t localVertexCount = static_cast<size_t>(maxIndex - minIndex) + 1;
                auto *localVertexData = meshData.vertices.data() + minIndex;
                std::vector<unsigned int> localizedIndices;
                unsigned int *optimizerIndices = submeshIndices;

                if (minIndex != 0)
                {
                    localizedIndices.resize(submesh.indexCount);
                    for (uint32_t index = 0; index < submesh.indexCount; ++index)
                    {
                        localizedIndices[index] = submeshIndices[index] - minIndex;
                    }
                    optimizerIndices = localizedIndices.data();
                }

                const auto vertexCacheStart = ImportClock::now();
                meshopt_optimizeVertexCache(optimizerIndices, optimizerIndices, submesh.indexCount, localVertexCount);
                if (profile && profile->enabled)
                {
                    const double vertexCacheMs = ElapsedMilliseconds(vertexCacheStart);
                    std::lock_guard<std::mutex> lock(profileMutex);
                    profile->optimizeVertexCacheMs += vertexCacheMs;
                }

                if (optimizeOverdraw && submesh.indexCount <= kLargeMeshOverdrawThreshold)
                {
                    const auto overdrawStart = ImportClock::now();
                    meshopt_optimizeOverdraw(
                        optimizerIndices,
                        optimizerIndices,
                        submesh.indexCount,
                        reinterpret_cast<const float *>(localVertexData),
                        localVertexCount,
                        sizeof(render::MeshVertexData),
                        1.05f);
                    if (profile && profile->enabled)
                    {
                        const double overdrawMs = ElapsedMilliseconds(overdrawStart);
                        std::lock_guard<std::mutex> lock(profileMutex);
                        profile->optimizeOverdrawMs += overdrawMs;
                    }
                }

                if (!localizedIndices.empty())
                {
                    for (uint32_t index = 0; index < submesh.indexCount; ++index)
                    {
                        submeshIndices[index] = optimizerIndices[index] + minIndex;
                    }
                }
            };

            if (submeshes.size() > 1)
            {
                std::for_each(std::execution::par, submeshes.begin(), submeshes.end(), optimizeSubmesh);
            }
            else
            {
                for (const auto &submesh : submeshes)
                {
                    optimizeSubmesh(submesh);
                }
            }

            const auto vertexFetchStart = ImportClock::now();
            meshopt_optimizeVertexFetch(
                meshData.vertices.data(),
                meshData.indices.data(),
                meshData.indices.size(),
                meshData.vertices.data(),
                meshData.vertices.size(),
                sizeof(render::MeshVertexData));
            if (profile && profile->enabled)
            {
                profile->optimizeVertexFetchMs += ElapsedMilliseconds(vertexFetchStart);
            }
        }

        std::string MakeFallbackSubmeshName(size_t index)
        {
            return "Submesh " + std::to_string(index);
        }

        std::string MergeDisplayNames(const std::string &existing, const std::string &next)
        {
            if (existing.empty())
            {
                return next;
            }

            if (next.empty() || next == existing || existing.find(" + more") != std::string::npos)
            {
                return existing;
            }

            return existing + " + more";
        }

        uint32_t AlignIndexCountToTriangles(uint32_t indexCount)
        {
            return (indexCount / 3) * 3;
        }

        // Standard keeps silhouettes and UV seams for props and architecture. Vegetation goes far deeper: its source
        // meshes (scanned trees with modelled leaves) carry millions of triangles in thousands of small islands, which
        // a border-locked simplifier cannot reduce; distant LODs prune the smallest islands and fall back to sloppy
        // clustering when topology-preserving simplification stalls.
        enum class LodProfile { Standard, Vegetation };

        // Each submesh's surface from its material (leaves are any non-opaque material), for the triangle budget and the
        // vegetation LODs.
        std::vector<TriangleBudgetSurface> SubmeshSurfaces(const std::vector<render::Submesh> &submeshes,
                                                           const std::vector<ImportedMaterialData> &materials)
        {
            std::vector<TriangleBudgetSurface> surfaces;
            surfaces.reserve(submeshes.size());
            for (const auto &submesh : submeshes)
                surfaces.push_back(submesh.materialIndex < materials.size() ? SurfaceFor(materials[submesh.materialIndex].alphaMode)
                                                                            : TriangleBudgetSurface::Solid);
            return surfaces;
        }

        // `surfaces` (one per submesh, SubmeshSurfaces): with the vegetation profile, leaf submeshes (Cards) get card LODs
        // (FoliageCards.h) that drop whole leaves and enlarge the rest, instead of simplified ones whose leaves collapse
        // into stray triangles.
        void GenerateSubmeshLods(render::MeshData &meshData, std::vector<render::Submesh> &submeshes, bool generateSimplifiedLods,
                                 LodProfile profile = LodProfile::Standard, std::span<const TriangleBudgetSurface> surfaces = {})
        {
            if (meshData.vertices.empty() || meshData.indices.empty())
            {
                return;
            }

            struct LodTarget
            {
                float targetRatio = 1.0f;
                float minDistanceFactor = 0.0f;
                float maxScreenRadiusPixels = std::numeric_limits<float>::max();
                float error = 0.02f;
                // Most triangles the whole model keeps at this LOD, shared among its submeshes by their triangles
                // (0: no cap). Fixed ratios alone leave a multi-million-triangle scan thousands of triangles at its
                // coarsest LOD; the caps bring every model's distant LODs down to a few hundred.
                std::uint32_t maxModelTriangles = 0;
            };

            struct PendingLodRange
            {
                uint32_t localIndexOffset = 0;
                uint32_t indexCount = 0;
                float minDistanceFactor = 0.0f;
                float maxScreenRadiusPixels = std::numeric_limits<float>::max();
                // Card LODs index the submesh's own new vertices (PendingSubmeshLods::vertices), not the mesh's.
                bool ownVertices = false;
            };

            struct PendingSubmeshLods
            {
                std::vector<unsigned int> indices;
                std::vector<PendingLodRange> lods;
                std::vector<render::MeshVertexData> vertices;
            };

            struct SourceRangeKey
            {
                uint32_t indexOffset = 0;
                uint32_t indexCount = 0;

                bool operator==(const SourceRangeKey &other) const
                {
                    return indexOffset == other.indexOffset && indexCount == other.indexCount;
                }
            };

            struct SourceRangeKeyHash
            {
                size_t operator()(const SourceRangeKey &key) const
                {
                    const size_t offsetHash = std::hash<uint32_t>{}(key.indexOffset);
                    const size_t countHash = std::hash<uint32_t>{}(key.indexCount);
                    return offsetHash ^ (countHash + 0x9e3779b9u + (offsetHash << 6u) + (offsetHash >> 2u));
                }
            };

            constexpr std::array<LodTarget, 3> kStandardLodTargets{{
                {.targetRatio = 0.55f, .minDistanceFactor = 8.0f, .maxScreenRadiusPixels = 260.0f, .error = 0.012f},
                {.targetRatio = 0.30f, .minDistanceFactor = 16.0f, .maxScreenRadiusPixels = 150.0f, .error = 0.020f},
                {.targetRatio = 0.12f, .minDistanceFactor = 32.0f, .maxScreenRadiusPixels = 80.0f, .error = 0.040f},
            }};
            // A tree fills a large part of the screen long before its detail is visible, so the first step comes early.
            constexpr std::array<LodTarget, 5> kVegetationLodTargets{{
                {.targetRatio = 0.25f, .minDistanceFactor = 4.0f, .maxScreenRadiusPixels = 420.0f, .error = 0.02f},
                {.targetRatio = 0.08f, .minDistanceFactor = 8.0f, .maxScreenRadiusPixels = 220.0f, .error = 0.05f},
                {.targetRatio = 0.025f, .minDistanceFactor = 16.0f, .maxScreenRadiusPixels = 110.0f, .error = 0.10f,
                 .maxModelTriangles = 4000},
                {.targetRatio = 0.008f, .minDistanceFactor = 32.0f, .maxScreenRadiusPixels = 55.0f, .error = 0.20f,
                 .maxModelTriangles = 1500},
                {.targetRatio = 0.0025f, .minDistanceFactor = 64.0f, .maxScreenRadiusPixels = 25.0f, .error = 0.35f,
                 .maxModelTriangles = 500},
            }};
            const bool vegetation = profile == LodProfile::Vegetation;
            const std::span<const LodTarget> kLodTargets = vegetation ? std::span<const LodTarget>(kVegetationLodTargets)
                                                                      : std::span<const LodTarget>(kStandardLodTargets);
            for (auto &submesh : submeshes)
            {
                submesh.lods.clear();
                submesh.lods.push_back(render::Submesh::LodRange{
                    .indexOffset = submesh.indexOffset,
                    .indexCount = submesh.indexCount,
                    .minDistanceFactor = 0.0f,
                    .maxScreenRadiusPixels = std::numeric_limits<float>::max(),
                });
            }

            if (!generateSimplifiedLods)
            {
                return;
            }

            std::vector<size_t> eligibleSubmeshIndices;
            eligibleSubmeshIndices.reserve(submeshes.size());
            std::unordered_map<SourceRangeKey, size_t, SourceRangeKeyHash> firstSubmeshForSourceRange;
            for (size_t submeshIndex = 0; submeshIndex < submeshes.size(); ++submeshIndex)
            {
                const auto &submesh = submeshes[submeshIndex];
                if (submesh.indexCount >= kLodTriangleThreshold * 3 &&
                    submesh.indexOffset + submesh.indexCount <= meshData.indices.size())
                {
                    const SourceRangeKey key{submesh.indexOffset, submesh.indexCount};
                    if (firstSubmeshForSourceRange.emplace(key, submeshIndex).second)
                    {
                        eligibleSubmeshIndices.push_back(submeshIndex);
                    }
                }
            }

            if (eligibleSubmeshIndices.empty())
            {
                return;
            }
            std::uint64_t modelTriangles = 0;
            for (const auto submeshIndex : eligibleSubmeshIndices) modelTriangles += submeshes[submeshIndex].indexCount / 3;

            std::vector<PendingSubmeshLods> pendingLods(submeshes.size());
            // A LOD step's index target for a submesh: its share of the step's ratio, within the model-wide cap.
            const auto lodTargetIndices = [&](const render::Submesh &submesh, const LodTarget &lodTarget)
            {
                float targetIndices = static_cast<float>(submesh.indexCount) * lodTarget.targetRatio;
                if (lodTarget.maxModelTriangles != 0)
                    targetIndices = std::min(targetIndices, 3.0f * static_cast<float>(lodTarget.maxModelTriangles) *
                                                                static_cast<float>(submesh.indexCount / 3) /
                                                                static_cast<float>(modelTriangles));
                return AlignIndexCountToTriangles(static_cast<uint32_t>(targetIndices));
            };
            const auto generateSubmeshLods = [&](size_t submeshIndex)
            {
                const auto &submesh = submeshes[submeshIndex];
                auto &pending = pendingLods[submeshIndex];
                // Leaves: each LOD keeps an evenly spread, enlarged subset of the leaf cards, with vertices of its own
                // (enlarging must not move the finer LODs' leaves).
                const auto cards = vegetation && submeshIndex < surfaces.size() && surfaces[submeshIndex] == TriangleBudgetSurface::Cards
                    ? MakeLeafCards(meshData, std::span<const std::uint32_t>(meshData.indices).subspan(submesh.indexOffset, submesh.indexCount))
                    : CardGeometry{};
                // Only where cards stand for most of the leaves; large leaves take the simplified LODs below.
                if (cards.MostlyCards())
                {
                    std::uint32_t previousTriangles = submesh.indexCount / 3;
                    for (const auto &lodTarget : kLodTargets)
                    {
                        const std::uint32_t targetTriangles = lodTargetIndices(submesh, lodTarget) / 3;
                        if (targetTriangles == 0 || targetTriangles >= previousTriangles) continue;
                        const auto lod = cards.Triangles() > targetTriangles ? ThinCards(cards, targetTriangles) : cards;
                        if (lod.Triangles() == 0 || lod.Triangles() >= previousTriangles) continue;
                        const auto vertexBase = static_cast<std::uint32_t>(pending.vertices.size());
                        const auto localIndexOffset = static_cast<uint32_t>(pending.indices.size());
                        pending.vertices.insert(pending.vertices.end(), lod.vertices.begin(), lod.vertices.end());
                        for (const auto index : lod.indices) pending.indices.push_back(vertexBase + index);
                        pending.lods.push_back(PendingLodRange{
                            .localIndexOffset = localIndexOffset,
                            .indexCount = static_cast<uint32_t>(lod.indices.size()),
                            .minDistanceFactor = lodTarget.minDistanceFactor,
                            .maxScreenRadiusPixels = lodTarget.maxScreenRadiusPixels,
                            .ownVertices = true,
                        });
                        previousTriangles = static_cast<std::uint32_t>(lod.Triangles());
                    }
                    return;
                }
                // Simplification builds vertex-sized working arrays. A scene-wide
                // vertex buffer here makes thousands of small submeshes quadratic
                // in scene size and also measures error against the whole scene.
                std::unordered_map<uint32_t, uint32_t> localByGlobal;
                std::vector<uint32_t> globalByLocal;
                std::vector<unsigned int> localIndices;
                std::vector<std::array<float, 3>> localPositions;
                localByGlobal.reserve(submesh.indexCount);
                localIndices.reserve(submesh.indexCount);
                for (uint32_t i = 0; i < submesh.indexCount; ++i)
                {
                    const auto global = meshData.indices[submesh.indexOffset + i];
                    const auto [it, inserted] = localByGlobal.emplace(global, static_cast<uint32_t>(globalByLocal.size()));
                    if (inserted)
                    {
                        globalByLocal.push_back(global);
                        localPositions.push_back(meshData.vertices[global].position);
                    }
                    localIndices.push_back(it->second);
                }
                uint32_t previousIndexCount = submesh.indexCount;
                // Joint IDs are categorical. Use weight attributes per joint
                // instead of interpolating the four packed joint indices.
                std::vector<int> joints;
                for (const auto global : globalByLocal)
                    for (size_t influence = 0; influence < 4; ++influence)
                        if (meshData.vertices[global].weights[influence] > 0)
                            joints.push_back(meshData.vertices[global].joints[influence]);
                std::sort(joints.begin(), joints.end());
                joints.erase(std::unique(joints.begin(), joints.end()), joints.end());
                // meshoptimizer supports 32 attributes; normals and UVs use 5.
                // Joints that never share a vertex neighbourhood share a slot.
                // Rigs that still exceed the budget stay at LOD0 rather than
                // silently dropping deformation constraints.
                constexpr uint32_t kMaxJointAttributeSlots = 27;
                const auto jointSlots = AssignSkinWeightAttributeSlots(
                    meshData.vertices, globalByLocal, localIndices, joints, kMaxJointAttributeSlots);
                if (!jointSlots) return;
                const size_t attributeCount = 5 + jointSlots->slotCount;
                std::vector<float> attributes(globalByLocal.size() * attributeCount, 0.0f);
                std::vector<float> attributeWeights(attributeCount, 1.0f);
                attributeWeights[0] = attributeWeights[1] = attributeWeights[2] = 0.5f;
                for (size_t local = 0; local < globalByLocal.size(); ++local)
                {
                    const auto &vertex = meshData.vertices[globalByLocal[local]];
                    auto *values = attributes.data() + local * attributeCount;
                    std::copy(vertex.normal.begin(), vertex.normal.end(), values);
                    std::copy(vertex.uv.begin(), vertex.uv.end(), values + 3);
                    for (size_t influence = 0; influence < 4; ++influence)
                        if (vertex.weights[influence] > 0)
                            values[5 + jointSlots->slotByJoint[static_cast<size_t>(
                                std::lower_bound(joints.begin(), joints.end(), vertex.joints[influence]) - joints.begin())]] += vertex.weights[influence];
                }
                // Conservative first. A submesh it cannot reduce at all is
                // usually seam-locked, and retries permissively with tearing
                // seams protected; see BuildTearingSeamLocks.
                std::vector<unsigned char> seamLocks;
                bool permissive = false;
                std::vector<unsigned int> simplified(submesh.indexCount);
                const auto simplify = [&](uint32_t targetIndexCount, float error)
                {
                    // Vegetation islands (leaves, twigs) are all border: locking borders would freeze them, and the
                    // smallest are the first detail that may disappear with distance.
                    const unsigned int options = vegetation
                        ? meshopt_SimplifyPrune
                        : meshopt_SimplifyLockBorder | (permissive ? meshopt_SimplifyPermissive : 0u);
                    size_t count = meshopt_simplifyWithAttributes(
                        simplified.data(),
                        localIndices.data(),
                        submesh.indexCount,
                        localPositions.front().data(),
                        localPositions.size(),
                        sizeof(localPositions.front()),
                        attributes.data(), attributeCount * sizeof(float),
                        attributeWeights.data(), attributeCount, permissive && !vegetation ? seamLocks.data() : nullptr,
                        targetIndexCount,
                        error, options);
                    // Seam-locked vegetation (bark with UV and normal splits) stalls: retry permissively with only tearing
                    // seams locked, which keeps the surface's shape, before resorting to clustering.
                    if (vegetation && count > targetIndexCount * 2u)
                    {
                        if (seamLocks.empty()) seamLocks = BuildTearingSeamLocks(meshData.vertices, globalByLocal, localPositions);
                        std::vector<unsigned int> relaxed(submesh.indexCount);
                        const size_t relaxedCount = meshopt_simplifyWithAttributes(
                            relaxed.data(), localIndices.data(), submesh.indexCount, localPositions.front().data(),
                            localPositions.size(), sizeof(localPositions.front()), attributes.data(),
                            attributeCount * sizeof(float), attributeWeights.data(), attributeCount, seamLocks.data(),
                            targetIndexCount, error, meshopt_SimplifyPrune | meshopt_SimplifyPermissive);
                        if (relaxedCount > 0 && relaxedCount < count)
                        {
                            std::copy_n(relaxed.begin(), relaxedCount, simplified.begin());
                            count = relaxedCount;
                        }
                    }
                    // Clustering reaches any target regardless of topology, but at small targets its coarse grid turns
                    // a surface into spikes; only vegetation LODs that still stalled well above the target use it.
                    if (vegetation && count > targetIndexCount * 2u)
                        count = meshopt_simplifySloppy(simplified.data(), localIndices.data(), submesh.indexCount,
                                                       localPositions.front().data(), localPositions.size(),
                                                       sizeof(localPositions.front()), targetIndexCount, error);
                    return count;
                };
                for (const auto &lodTarget : kLodTargets)
                {
                    const uint32_t targetIndexCount = lodTargetIndices(submesh, lodTarget);
                    if (targetIndexCount < 3 || targetIndexCount >= submesh.indexCount)
                    {
                        continue;
                    }

                    size_t simplifiedIndexCount = simplify(targetIndexCount, lodTarget.error);
                    if (!vegetation && !permissive && pending.lods.empty() && simplifiedIndexCount >= submesh.indexCount)
                    {
                        seamLocks = BuildTearingSeamLocks(meshData.vertices, globalByLocal, localPositions);
                        permissive = true;
                        simplifiedIndexCount = simplify(targetIndexCount, lodTarget.error);
                    }

                    const uint32_t alignedSimplifiedIndexCount = AlignIndexCountToTriangles(static_cast<uint32_t>(simplifiedIndexCount));
                    if (alignedSimplifiedIndexCount < 3 || alignedSimplifiedIndexCount >= previousIndexCount)
                    {
                        continue;
                    }

                    const uint32_t localIndexOffset = static_cast<uint32_t>(pending.indices.size());
                    for (uint32_t i = 0; i < alignedSimplifiedIndexCount; ++i)
                        simplified[i] = globalByLocal[simplified[i]];
                    pending.indices.insert(pending.indices.end(), simplified.begin(), simplified.begin() + alignedSimplifiedIndexCount);
                    pending.lods.push_back(PendingLodRange{
                        .localIndexOffset = localIndexOffset,
                        .indexCount = alignedSimplifiedIndexCount,
                        .minDistanceFactor = lodTarget.minDistanceFactor,
                        .maxScreenRadiusPixels = lodTarget.maxScreenRadiusPixels,
                    });
                    previousIndexCount = alignedSimplifiedIndexCount;
                }
            };

            if (eligibleSubmeshIndices.size() > 1)
            {
                std::for_each(std::execution::par, eligibleSubmeshIndices.begin(), eligibleSubmeshIndices.end(), generateSubmeshLods);
            }
            else
            {
                generateSubmeshLods(eligibleSubmeshIndices.front());
            }

            for (size_t submeshIndex = 0; submeshIndex < submeshes.size(); ++submeshIndex)
            {
                auto &pending = pendingLods[submeshIndex];
                if (pending.indices.empty())
                {
                    continue;
                }

                // Card LODs bring vertices of their own: append them and rebase their indices.
                const auto vertexBase = static_cast<uint32_t>(meshData.vertices.size());
                meshData.vertices.insert(meshData.vertices.end(), pending.vertices.begin(), pending.vertices.end());
                for (const auto &pendingLod : pending.lods)
                    if (pendingLod.ownVertices)
                        for (uint32_t i = 0; i < pendingLod.indexCount; ++i)
                            pending.indices[pendingLod.localIndexOffset + i] += vertexBase;
                const uint32_t globalIndexOffset = static_cast<uint32_t>(meshData.indices.size());
                meshData.indices.insert(meshData.indices.end(), pending.indices.begin(), pending.indices.end());
                auto &submesh = submeshes[submeshIndex];
                for (const auto &pendingLod : pending.lods)
                {
                    submesh.lods.push_back(render::Submesh::LodRange{
                        .indexOffset = globalIndexOffset + pendingLod.localIndexOffset,
                        .indexCount = pendingLod.indexCount,
                        .minDistanceFactor = pendingLod.minDistanceFactor,
                        .maxScreenRadiusPixels = pendingLod.maxScreenRadiusPixels,
                    });
                }
            }

            for (size_t submeshIndex = 0; submeshIndex < submeshes.size(); ++submeshIndex)
            {
                auto &submesh = submeshes[submeshIndex];
                if (submesh.lods.size() > 1)
                {
                    continue;
                }

                const SourceRangeKey key{submesh.indexOffset, submesh.indexCount};
                const auto sourceIt = firstSubmeshForSourceRange.find(key);
                if (sourceIt == firstSubmeshForSourceRange.end() || sourceIt->second == submeshIndex)
                {
                    continue;
                }

                const auto &sourceSubmesh = submeshes[sourceIt->second];
                if (sourceSubmesh.lods.size() > 1)
                {
                    submesh.lods = sourceSubmesh.lods;
                }
            }
        }

        // Simplifies a source over its triangle budget before optimisation and LOD generation, which then work on the
        // budgeted geometry. Vegetation prunes islands, as its LODs do.
        void ApplyCookTriangleBudget(render::MeshData &meshData, std::vector<render::Submesh> &submeshes,
                                     const std::vector<ImportedMaterialData> &materials, const MeshCookOptions &cookOptions)
        {
            if (cookOptions.triangleBudget == 0) return;
            // Leaves become cards that the budget thins whole, rather than simplified ones.
            const auto surfaces = SubmeshSurfaces(submeshes, materials);
            const auto result = ApplyTriangleBudget(meshData, submeshes, cookOptions.triangleBudget,
                                                    cookOptions.vegetationLods ? TriangleBudgetSimplification::PruneIslands
                                                                               : TriangleBudgetSimplification::PreserveTopology,
                                                    surfaces);
            if (result.applied)
                std::clog << "[Mesh import] Triangle budget " << cookOptions.triangleBudget << ": " << result.sourceTriangles
                          << " -> " << result.keptTriangles << " triangles\n";
        }

        void OptimizeGeneratedLodRanges(render::MeshData &meshData,
                                        const std::vector<render::Submesh> &submeshes,
                                        bool optimizeVertexCache,
                                        bool optimizeOverdraw)
        {
            if ((!optimizeVertexCache && !optimizeOverdraw) || meshData.vertices.empty())
            {
                return;
            }

            const auto optimizeSubmesh = [&](const render::Submesh &submesh)
            {
                for (std::size_t lodIndex = 1; lodIndex < submesh.lods.size(); ++lodIndex)
                {
                    const auto &lod = submesh.lods[lodIndex];
                    if (lod.indexCount < 3 || lod.indexOffset + lod.indexCount > meshData.indices.size())
                    {
                        continue;
                    }

                    auto *indices = meshData.indices.data() + lod.indexOffset;
                    std::unordered_map<uint32_t, uint32_t> localByGlobal;
                    std::vector<uint32_t> globalByLocal;
                    std::vector<unsigned int> localIndices;
                    std::vector<std::array<float, 3>> positions;
                    localByGlobal.reserve(lod.indexCount);
                    localIndices.reserve(lod.indexCount);
                    for (uint32_t i = 0; i < lod.indexCount; ++i)
                    {
                        const auto [it, inserted] = localByGlobal.emplace(indices[i], static_cast<uint32_t>(globalByLocal.size()));
                        if (inserted)
                        {
                            globalByLocal.push_back(indices[i]);
                            positions.push_back(meshData.vertices[indices[i]].position);
                        }
                        localIndices.push_back(it->second);
                    }
                    if (optimizeVertexCache || optimizeOverdraw)
                        meshopt_optimizeVertexCache(localIndices.data(), localIndices.data(), lod.indexCount, positions.size());
                    if (optimizeOverdraw && lod.indexCount <= kLargeMeshOverdrawThreshold)
                    {
                        meshopt_optimizeOverdraw(
                            localIndices.data(),
                            localIndices.data(),
                            lod.indexCount,
                            positions.front().data(),
                            positions.size(),
                            sizeof(positions.front()),
                            1.05f);
                        meshopt_optimizeVertexCache(localIndices.data(), localIndices.data(), lod.indexCount, positions.size());
                    }
                    for (uint32_t i = 0; i < lod.indexCount; ++i) indices[i] = globalByLocal[localIndices[i]];
                }
            };

            // Instances share LOD ranges: do not mutate those ranges concurrently.
            std::unordered_set<uint32_t> seenRanges;
            std::vector<render::Submesh> uniqueSubmeshes;
            for (const auto &submesh : submeshes)
                if (seenRanges.insert(submesh.indexOffset).second) uniqueSubmeshes.push_back(submesh);
            if (uniqueSubmeshes.size() > 1)
            {
                std::for_each(std::execution::par, uniqueSubmeshes.begin(), uniqueSubmeshes.end(), optimizeSubmesh);
            }
            else if (!uniqueSubmeshes.empty())
            {
                optimizeSubmesh(uniqueSubmeshes.front());
            }
        }

        std::optional<PrimitiveWorkItem> CreatePrimitiveWorkItem(
            const tinygltf::Model &model,
            const tinygltf::Primitive &primitive,
            const glm::mat4 &worldTransform,
            uint32_t materialIndex,
            int primaryUvSet,
            int nodeIndex,
            int animatedNodeIndex)
        {
            if (primitive.mode != TINYGLTF_MODE_TRIANGLES)
            {
                return std::nullopt;
            }

            const auto positionIt = primitive.attributes.find("POSITION");
            if (positionIt == primitive.attributes.end())
            {
                throw std::runtime_error("glTF primitive is missing POSITION data.");
            }

            PrimitiveWorkItem workItem;
            workItem.positionView = CreateAccessorView(model, positionIt->second);
            ValidateFloatAccessorView(workItem.positionView);
            workItem.vertexCount = static_cast<uint32_t>(workItem.positionView.accessor->count);
            const auto normalIt = primitive.attributes.find("NORMAL");
            // The primary stream reads the UV set the primitive's material textures were authored against; a
            // primitive without that set falls back to TEXCOORD_0.
            auto uvIt = primitive.attributes.find("TEXCOORD_" + std::to_string(primaryUvSet));
            if (uvIt == primitive.attributes.end()) uvIt = primitive.attributes.find("TEXCOORD_0");
            const auto lightmapUvIt = primitive.attributes.find("TEXCOORD_" + std::to_string(kSecondaryUvSourceSet));
            const auto tangentIt = primitive.attributes.find("TANGENT");
            const auto jointsIt = primitive.attributes.find("JOINTS_0");
            const auto weightsIt = primitive.attributes.find("WEIGHTS_0");

            if (normalIt != primitive.attributes.end())
            {
                workItem.normalView = CreateAccessorView(model, normalIt->second);
                ValidateFloatAccessorView(*workItem.normalView);
            }

            if (uvIt != primitive.attributes.end())
            {
                workItem.uvView = CreateAccessorView(model, uvIt->second);
                ValidateFloatAccessorView(*workItem.uvView);
            }

            if (lightmapUvIt != primitive.attributes.end())
            {
                workItem.lightmapUvView = CreateAccessorView(model, lightmapUvIt->second);
                ValidateFloatAccessorView(*workItem.lightmapUvView);
            }

            if (tangentIt != primitive.attributes.end())
            {
                workItem.tangentView = CreateAccessorView(model, tangentIt->second);
                ValidateFloatAccessorView(*workItem.tangentView);
            }

            if (jointsIt != primitive.attributes.end() && weightsIt != primitive.attributes.end())
            {
                workItem.jointsView = CreateAccessorView(model, jointsIt->second);
                ValidateJointAccessorView(*workItem.jointsView);
                workItem.weightsView = CreateAccessorView(model, weightsIt->second);
                ValidateFloatAccessorView(*workItem.weightsView);
            }

            if (primitive.indices >= 0)
            {
                workItem.indexView = CreateAccessorView(model, primitive.indices);
                workItem.indexCount = static_cast<uint32_t>(workItem.indexView->accessor->count);
            }
            else
            {
                workItem.indexCount = workItem.vertexCount;
            }

            const bool isSkinned = workItem.jointsView.has_value() && workItem.weightsView.has_value();
            workItem.nodeIndex = nodeIndex;
            workItem.animatedNodeIndex = animatedNodeIndex;
            if (nodeIndex >= 0 && nodeIndex < static_cast<int>(model.nodes.size()))
            {
                const auto &node = model.nodes[static_cast<size_t>(nodeIndex)];
                workItem.name = !node.name.empty() ? node.name : std::string{};
                if (workItem.name.empty() && node.mesh >= 0 && node.mesh < static_cast<int>(model.meshes.size()))
                {
                    workItem.name = model.meshes[static_cast<size_t>(node.mesh)].name;
                }
            }
            const bool usesAnimatedNodeTransform = animatedNodeIndex >= 0;
            workItem.usesAnimatedNodeTransform = usesAnimatedNodeTransform;
            workItem.worldTransform = isSkinned ? glm::mat4(1.0f) : worldTransform;
            workItem.normalMatrix = glm::transpose(glm::inverse(glm::mat3(workItem.worldTransform)));
            bool sourceWindingIsReversed = false;
            if (workItem.normalView.has_value() && workItem.indexCount >= 3)
            {
                // Some exporters emit double-sided primitives whose index
                // winding disagrees with their outward vertex normals. Since
                // PlutoGE culls back faces, canonicalize each primitive
                // independently instead of assuming every primitive in the
                // asset uses the same winding convention.
                constexpr size_t kMaximumWindingSamples = 512;
                const size_t triangleCount = workItem.indexCount / 3;
                const size_t sampleCount = std::min(triangleCount, kMaximumWindingSamples);
                size_t forwardFacingSamples = 0;
                size_t reversedSamples = 0;
                for (size_t sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
                {
                    const size_t triangleIndex = sampleIndex * triangleCount / sampleCount;
                    std::array<uint32_t, 3> vertexIndices{};
                    for (size_t corner = 0; corner < vertexIndices.size(); ++corner)
                    {
                        vertexIndices[corner] = workItem.indexView.has_value()
                                                    ? ReadIndex(*workItem.indexView, triangleIndex * 3 + corner)
                                                    : static_cast<uint32_t>(triangleIndex * 3 + corner);
                    }
                    if (vertexIndices[0] >= workItem.vertexCount ||
                        vertexIndices[1] >= workItem.vertexCount ||
                        vertexIndices[2] >= workItem.vertexCount)
                    {
                        continue;
                    }

                    const auto position0 = ReadFloatTuple<3>(workItem.positionView, vertexIndices[0]);
                    const auto position1 = ReadFloatTuple<3>(workItem.positionView, vertexIndices[1]);
                    const auto position2 = ReadFloatTuple<3>(workItem.positionView, vertexIndices[2]);
                    const auto normal0 = ReadFloatTuple<3>(*workItem.normalView, vertexIndices[0]);
                    const glm::vec3 edge01(
                        position1[0] - position0[0],
                        position1[1] - position0[1],
                        position1[2] - position0[2]);
                    const glm::vec3 edge02(
                        position2[0] - position0[0],
                        position2[1] - position0[1],
                        position2[2] - position0[2]);
                    const float orientation = glm::dot(
                        glm::cross(edge01, edge02),
                        glm::vec3(normal0[0], normal0[1], normal0[2]));
                    if (orientation > 1e-10f)
                    {
                        ++forwardFacingSamples;
                    }
                    else if (orientation < -1e-10f)
                    {
                        ++reversedSamples;
                    }
                }
                sourceWindingIsReversed = reversedSamples > forwardFacingSamples;
            }
            const bool transformReversesWinding = glm::determinant(glm::mat3(workItem.worldTransform)) < 0.0f;
            workItem.reversesWinding = sourceWindingIsReversed != transformReversesWinding;
            workItem.materialIndex = materialIndex;
            return workItem;
        }

        std::unordered_set<int> CollectAnimatedNodeIndices(const tinygltf::Model &model)
        {
            std::unordered_set<int> animatedNodes;
            for (const auto &animation : model.animations)
            {
                for (const auto &channel : animation.channels)
                {
                    if (channel.target_node >= 0)
                    {
                        animatedNodes.insert(channel.target_node);
                    }
                }
            }

            return animatedNodes;
        }

        void CollectPrimitiveWorkItems(
            const tinygltf::Model &model,
            int nodeIndex,
            const glm::mat4 &parentTransform,
            uint32_t defaultMaterialIndex,
            const std::vector<int> &primaryUvSetByMaterial,
            const std::unordered_set<int> &animatedNodeIndices,
            const std::vector<glm::mat4> &nodeGlobals,
            int activeAnimatedNodeIndex,
            std::unordered_set<int> &visitedNodes,
            std::vector<PrimitiveWorkItem> &primitiveWorkItems)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(model.nodes.size()))
            {
                return;
            }

            if (!visitedNodes.insert(nodeIndex).second)
            {
                return;
            }

            const auto &node = model.nodes[nodeIndex];
            const glm::mat4 worldTransform = parentTransform * ComposeNodeTransform(node);
            const int animatedNodeIndex = animatedNodeIndices.find(nodeIndex) != animatedNodeIndices.end() ? nodeIndex : activeAnimatedNodeIndex;
            const glm::mat4 primitiveTransform = animatedNodeIndex >= 0 && animatedNodeIndex < static_cast<int>(nodeGlobals.size())
                                                     ? glm::inverse(nodeGlobals[static_cast<size_t>(animatedNodeIndex)]) * worldTransform
                                                     : worldTransform;

            if (node.mesh >= 0 && node.mesh < static_cast<int>(model.meshes.size()))
            {
                const auto &mesh = model.meshes[node.mesh];
                for (const auto &primitive : mesh.primitives)
                {
                    const uint32_t materialIndex = primitive.material >= 0 && primitive.material < static_cast<int>(defaultMaterialIndex)
                                                       ? static_cast<uint32_t>(primitive.material)
                                                       : defaultMaterialIndex;
                    const int primaryUvSet = materialIndex < primaryUvSetByMaterial.size() ? primaryUvSetByMaterial[materialIndex] : 0;
                    if (auto workItem = CreatePrimitiveWorkItem(model, primitive, primitiveTransform, materialIndex, primaryUvSet, nodeIndex, animatedNodeIndex))
                    {
                        primitiveWorkItems.push_back(std::move(*workItem));
                    }
                }
            }

            for (const auto childIndex : node.children)
            {
                CollectPrimitiveWorkItems(model, childIndex, worldTransform, defaultMaterialIndex, primaryUvSetByMaterial, animatedNodeIndices, nodeGlobals, animatedNodeIndex, visitedNodes, primitiveWorkItems);
            }
        }

        void AssignPrimitiveWorkItemStorage(
            std::vector<PrimitiveWorkItem> &primitiveWorkItems,
            ImportedMeshSourceAsset &parsedMeshAsset)
        {
            parsedMeshAsset.submeshes.resize(primitiveWorkItems.size());

            uint32_t nextBaseVertex = 0;
            uint32_t nextIndexOffset = 0;
            for (size_t index = 0; index < primitiveWorkItems.size(); ++index)
            {
                auto &workItem = primitiveWorkItems[index];
                workItem.slot = index;
                workItem.baseVertex = nextBaseVertex;
                workItem.indexOffset = nextIndexOffset;
                nextBaseVertex += workItem.vertexCount;
                nextIndexOffset += workItem.indexCount;
                parsedMeshAsset.hasLightmapUvs = parsedMeshAsset.hasLightmapUvs || workItem.lightmapUvView.has_value();
                parsedMeshAsset.submeshes[index] = render::Submesh{
                    .indexOffset = workItem.indexOffset,
                    .indexCount = workItem.indexCount,
                    .materialIndex = workItem.materialIndex,
                    .animatedNodeIndex = workItem.animatedNodeIndex,
                    .name = workItem.name.empty() ? MakeFallbackSubmeshName(index) : workItem.name,
                };
            }

            parsedMeshAsset.meshData.vertices.resize(nextBaseVertex);
            parsedMeshAsset.meshData.indices.resize(nextIndexOffset);
        }

        void WritePrimitive(
            const PrimitiveWorkItem &workItem,
            render::MeshData &meshData,
            bool &requiresMissingNormalFallback,
            double &vertexAssemblyMs,
            double &indexAssemblyMs)
        {
            auto *vertexDestination = meshData.vertices.data() + workItem.baseVertex;
            auto *indexDestination = meshData.indices.data() + workItem.indexOffset;

            const bool hasNormals = workItem.normalView.has_value();
            const bool hasUvs = workItem.uvView.has_value();
            const bool hasLightmapUvs = workItem.lightmapUvView.has_value();
            const bool hasTangents = workItem.tangentView.has_value();
            const bool hasSkinning = workItem.jointsView.has_value() && workItem.weightsView.has_value();

            if (!hasNormals)
            {
                requiresMissingNormalFallback = true;
            }

            const auto vertexAssemblyStart = ImportClock::now();
            for (size_t vertexIndex = 0; vertexIndex < workItem.vertexCount; ++vertexIndex)
            {
                auto &vertex = vertexDestination[vertexIndex];
                float position[3] = {0.0f, 0.0f, 0.0f};
                ReadFloatTupleIntoUnchecked<3>(workItem.positionView, vertexIndex, position);
                const glm::vec4 transformedPosition = workItem.worldTransform * glm::vec4(position[0], position[1], position[2], 1.0f);
                vertex.position = {transformedPosition.x, transformedPosition.y, transformedPosition.z};

                vertex.normal = {0.0f, 0.0f, 0.0f};
                if (hasNormals)
                {
                    float sourceNormal[3] = {0.0f, 0.0f, 0.0f};
                    ReadFloatTupleIntoUnchecked<3>(*workItem.normalView, vertexIndex, sourceNormal);
                    glm::vec3 transformedNormal = workItem.normalMatrix * glm::vec3(sourceNormal[0], sourceNormal[1], sourceNormal[2]);
                    if (SquaredLength(transformedNormal) > 1e-12f)
                    {
                        transformedNormal = glm::normalize(transformedNormal);
                    }
                    else
                    {
                        requiresMissingNormalFallback = true;
                    }

                    vertex.normal = {
                        transformedNormal.x,
                        transformedNormal.y,
                        transformedNormal.z,
                    };
                }

                vertex.uv = {0.0f, 0.0f};
                if (hasUvs)
                {
                    ReadFloatTupleIntoUnchecked<2>(*workItem.uvView, vertexIndex, vertex.uv.data());
                }

                vertex.uv2 = {0.0f, 0.0f};
                if (hasLightmapUvs)
                {
                    ReadFloatTupleIntoUnchecked<2>(*workItem.lightmapUvView, vertexIndex, vertex.uv2.data());
                }

                vertex.tangent = {0.0f, 0.0f, 0.0f, 1.0f};
                if (hasTangents)
                {
                    float sourceTangent[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    ReadFloatTupleIntoUnchecked<4>(*workItem.tangentView, vertexIndex, sourceTangent);
                    glm::vec3 transformedTangent = workItem.normalMatrix * glm::vec3(sourceTangent[0], sourceTangent[1], sourceTangent[2]);
                    if (SquaredLength(transformedTangent) > 1e-12f)
                    {
                        transformedTangent = glm::normalize(transformedTangent);
                    }

                    vertex.tangent = {
                        transformedTangent.x,
                        transformedTangent.y,
                        transformedTangent.z,
                        workItem.reversesWinding ? -sourceTangent[3] : sourceTangent[3],
                    };
                }

                vertex.joints = {0, 0, 0, 0};
                vertex.weights = {0.0f, 0.0f, 0.0f, 0.0f};
                if (hasSkinning)
                {
                    vertex.joints = ReadJointTupleUnchecked(*workItem.jointsView, vertexIndex);
                    ReadFloatTupleIntoUnchecked<4>(*workItem.weightsView, vertexIndex, vertex.weights.data());
                    const float weightSum = vertex.weights[0] + vertex.weights[1] + vertex.weights[2] + vertex.weights[3];
                    if (weightSum > 0.000001f)
                    {
                        for (auto &weight : vertex.weights)
                        {
                            weight /= weightSum;
                        }
                    }
                }
            }
            vertexAssemblyMs = ElapsedMilliseconds(vertexAssemblyStart);

            const auto indexAssemblyStart = ImportClock::now();
            if (workItem.indexView.has_value())
            {
                WriteIndices(*workItem.indexView, workItem.baseVertex, indexDestination);
            }
            else
            {
                for (uint32_t index = 0; index < workItem.vertexCount; ++index)
                {
                    indexDestination[index] = workItem.baseVertex + index;
                }
            }
            if (workItem.reversesWinding)
            {
                for (uint32_t index = 0; index + 2 < workItem.indexCount; index += 3)
                {
                    std::swap(indexDestination[index + 1], indexDestination[index + 2]);
                }
            }
            indexAssemblyMs = ElapsedMilliseconds(indexAssemblyStart);
        }

        std::array<int, 4> ReadJointTupleUnchecked(const AccessorView &view, size_t elementIndex)
        {
            std::array<int, 4> tuple{0, 0, 0, 0};
            const auto *elementData = view.data + (view.stride * elementIndex);
            for (size_t componentIndex = 0; componentIndex < 4; ++componentIndex)
            {
                switch (view.accessor->componentType)
                {
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                {
                    uint8_t value = 0;
                    std::memcpy(&value, elementData + componentIndex * sizeof(uint8_t), sizeof(value));
                    tuple[componentIndex] = static_cast<int>(value);
                    break;
                }
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                {
                    uint16_t value = 0;
                    std::memcpy(&value, elementData + componentIndex * sizeof(uint16_t), sizeof(value));
                    tuple[componentIndex] = static_cast<int>(value);
                    break;
                }
                default:
                    break;
                }
            }

            return tuple;
        }

        void ValidateJointAccessorView(const AccessorView &view)
        {
            if (view.accessor->componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE &&
                view.accessor->componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
            {
                throw std::runtime_error("Only unsigned byte/short glTF joint attributes are supported.");
            }
        }

        void ComputeNodeGlobalsRecursive(const tinygltf::Model &model,
                                         int nodeIndex,
                                         int parentIndex,
                                         const glm::mat4 &parentTransform,
                                         std::vector<glm::mat4> &nodeGlobals,
                                         std::vector<int> &nodeParents)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(model.nodes.size()))
            {
                return;
            }

            nodeParents[static_cast<size_t>(nodeIndex)] = parentIndex;
            const auto &node = model.nodes[static_cast<size_t>(nodeIndex)];
            const glm::mat4 globalTransform = parentTransform * ComposeNodeTransform(node);
            nodeGlobals[static_cast<size_t>(nodeIndex)] = globalTransform;

            for (const auto childIndex : node.children)
            {
                ComputeNodeGlobalsRecursive(model, childIndex, nodeIndex, globalTransform, nodeGlobals, nodeParents);
            }
        }

        void ComputeNodeGlobals(const tinygltf::Model &model, std::vector<glm::mat4> &nodeGlobals, std::vector<int> &nodeParents)
        {
            nodeGlobals.assign(model.nodes.size(), glm::mat4(1.0f));
            nodeParents.assign(model.nodes.size(), -1);
            if (!model.scenes.empty())
            {
                const int defaultSceneIndex = model.defaultScene >= 0 ? model.defaultScene : 0;
                for (const int nodeIndex : model.scenes[static_cast<size_t>(defaultSceneIndex)].nodes)
                {
                    ComputeNodeGlobalsRecursive(model, nodeIndex, -1, glm::mat4(1.0f), nodeGlobals, nodeParents);
                }
                return;
            }

            for (int nodeIndex = 0; nodeIndex < static_cast<int>(model.nodes.size()); ++nodeIndex)
            {
                if (nodeParents[static_cast<size_t>(nodeIndex)] < 0)
                {
                    ComputeNodeGlobalsRecursive(model, nodeIndex, -1, glm::mat4(1.0f), nodeGlobals, nodeParents);
                }
            }
        }

        std::vector<render::AnimationNode> ParseAnimationNodes(const tinygltf::Model &model, const std::vector<int> &nodeParents)
        {
            std::vector<render::AnimationNode> animationNodes(model.nodes.size());
            for (size_t nodeIndex = 0; nodeIndex < model.nodes.size(); ++nodeIndex)
            {
                animationNodes[nodeIndex].name = model.nodes[nodeIndex].name;
                animationNodes[nodeIndex].parentNodeIndex = nodeIndex < nodeParents.size() ? nodeParents[nodeIndex] : -1;
                animationNodes[nodeIndex].localBindTransform = ComposeNodeTransform(model.nodes[nodeIndex]);
            }

            return animationNodes;
        }

        int FindPrimarySkinIndex(const tinygltf::Model &model)
        {
            for (size_t nodeIndex = 0; nodeIndex < model.nodes.size(); ++nodeIndex)
            {
                const auto &node = model.nodes[nodeIndex];
                if (node.mesh >= 0 && node.skin >= 0 && node.skin < static_cast<int>(model.skins.size()))
                {
                    return node.skin;
                }
            }

            return model.skins.empty() ? -1 : 0;
        }

        render::Skeleton ParseSkeleton(const tinygltf::Model &model,
                                       int skinIndex,
                                       const std::vector<glm::mat4> &nodeGlobals,
                                       const std::vector<int> &nodeParents)
        {
            render::Skeleton skeleton;
            if (skinIndex < 0 || skinIndex >= static_cast<int>(model.skins.size()))
            {
                return skeleton;
            }

            const auto &skin = model.skins[static_cast<size_t>(skinIndex)];
            skeleton.joints.resize(skin.joints.size());
            std::unordered_map<int, int> nodeToJoint;
            for (size_t jointIndex = 0; jointIndex < skin.joints.size(); ++jointIndex)
            {
                nodeToJoint[skin.joints[jointIndex]] = static_cast<int>(jointIndex);
            }

            std::vector<glm::mat4> inverseBindMatrices(skin.joints.size(), glm::mat4(1.0f));
            if (skin.inverseBindMatrices >= 0)
            {
                const auto inverseBindView = CreateAccessorView(model, skin.inverseBindMatrices);
                if (inverseBindView.accessor->componentType == TINYGLTF_COMPONENT_TYPE_FLOAT)
                {
                    for (size_t jointIndex = 0; jointIndex < skin.joints.size() && jointIndex < inverseBindView.accessor->count; ++jointIndex)
                    {
                        std::memcpy(glm::value_ptr(inverseBindMatrices[jointIndex]), inverseBindView.data + inverseBindView.stride * jointIndex, sizeof(float) * 16);
                    }
                }
            }

            // glTF inverse bind matrices already produce the model-space
            // deformation used by this importer. skin.skeleton is only a
            // hierarchy hint; treating it as a skinning-space origin leaves
            // its inverse transform in the bind pose and separates skinned
            // geometry from rigid sibling meshes.
            const glm::mat4 inverseRoot(1.0f);

            for (size_t jointIndex = 0; jointIndex < skin.joints.size(); ++jointIndex)
            {
                const int nodeIndex = skin.joints[jointIndex];
                auto &joint = skeleton.joints[jointIndex];
                joint.nodeIndex = nodeIndex;
                joint.name = nodeIndex >= 0 && nodeIndex < static_cast<int>(model.nodes.size()) ? model.nodes[static_cast<size_t>(nodeIndex)].name : std::string{};
                joint.inverseBindMatrix = inverseBindMatrices[jointIndex];
                joint.inverseRootMatrix = inverseRoot;

                if (nodeIndex >= 0 && nodeIndex < static_cast<int>(nodeParents.size()))
                {
                    int parentNodeIndex = nodeParents[static_cast<size_t>(nodeIndex)];
                    while (parentNodeIndex >= 0)
                    {
                        const auto parentJoint = nodeToJoint.find(parentNodeIndex);
                        if (parentJoint != nodeToJoint.end())
                        {
                            joint.parentJointIndex = parentJoint->second;
                            break;
                        }

                        parentNodeIndex = parentNodeIndex < static_cast<int>(nodeParents.size()) ? nodeParents[static_cast<size_t>(parentNodeIndex)] : -1;
                    }
                }

                if (nodeIndex >= 0 && nodeIndex < static_cast<int>(nodeGlobals.size()))
                {
                    if (joint.parentJointIndex >= 0)
                    {
                        const int parentNodeIndex = skeleton.joints[static_cast<size_t>(joint.parentJointIndex)].nodeIndex;
                        joint.localBindTransform = parentNodeIndex >= 0 && parentNodeIndex < static_cast<int>(nodeGlobals.size())
                                                       ? glm::inverse(nodeGlobals[static_cast<size_t>(parentNodeIndex)]) * nodeGlobals[static_cast<size_t>(nodeIndex)]
                                                       : nodeGlobals[static_cast<size_t>(nodeIndex)];
                    }
                    else
                    {
                        joint.localBindTransform = nodeGlobals[static_cast<size_t>(nodeIndex)];
                    }
                }
            }

            return skeleton;
        }

        render::AnimationTargetPath ParseAnimationTargetPath(const std::string &path)
        {
            if (path == "rotation")
            {
                return render::AnimationTargetPath::Rotation;
            }
            if (path == "scale")
            {
                return render::AnimationTargetPath::Scale;
            }
            return render::AnimationTargetPath::Translation;
        }

        render::AnimationInterpolation ParseAnimationInterpolation(const std::string &interpolation)
        {
            return interpolation == "STEP" ? render::AnimationInterpolation::Step : render::AnimationInterpolation::Linear;
        }

        std::vector<render::AnimationClip> ParseAnimations(const tinygltf::Model &model,
                                                            const render::Skeleton &skeleton,
                                                            const std::vector<glm::mat4> &nodeGlobals,
                                                            const std::vector<int> &nodeParents)
        {
            std::unordered_map<int, int> nodeToJoint;
            for (size_t jointIndex = 0; jointIndex < skeleton.joints.size(); ++jointIndex)
            {
                nodeToJoint[skeleton.joints[jointIndex].nodeIndex] = static_cast<int>(jointIndex);
            }

            std::vector<render::AnimationClip> clips;
            clips.reserve(model.animations.size());

            for (size_t animationIndex = 0; animationIndex < model.animations.size(); ++animationIndex)
            {
                const auto &animation = model.animations[animationIndex];
                render::AnimationClip clip;
                clip.name = animation.name.empty() ? "Animation " + std::to_string(animationIndex) : animation.name;

                for (const auto &sampler : animation.samplers)
                {
                    if (sampler.input < 0 || sampler.input >= static_cast<int>(model.accessors.size()))
                    {
                        continue;
                    }

                    const auto &timeAccessor = model.accessors[static_cast<size_t>(sampler.input)];
                    if (!timeAccessor.maxValues.empty())
                    {
                        clip.duration = std::max(clip.duration, static_cast<float>(timeAccessor.maxValues.front()));
                        continue;
                    }

                    const auto timeView = CreateAccessorView(model, sampler.input);
                    if (timeView.accessor->componentType != TINYGLTF_COMPONENT_TYPE_FLOAT)
                    {
                        continue;
                    }

                    for (size_t timeIndex = 0; timeIndex < timeView.accessor->count; ++timeIndex)
                    {
                        clip.duration = std::max(clip.duration, ReadFloatTuple<1>(timeView, timeIndex)[0]);
                    }
                }

                for (const auto &channelSource : animation.channels)
                {
                    if (channelSource.sampler < 0 || channelSource.sampler >= static_cast<int>(animation.samplers.size()))
                    {
                        continue;
                    }

                    if (channelSource.target_node < 0 || channelSource.target_node >= static_cast<int>(model.nodes.size()))
                    {
                        continue;
                    }

                    const auto &sampler = animation.samplers[static_cast<size_t>(channelSource.sampler)];
                    if (sampler.input < 0 || sampler.input >= static_cast<int>(model.accessors.size()))
                    {
                        continue;
                    }
                    if (sampler.output < 0 || sampler.output >= static_cast<int>(model.accessors.size()))
                    {
                        continue;
                    }

                    render::AnimationChannel channel;
                    const auto jointIt = nodeToJoint.find(channelSource.target_node);
                    channel.jointIndex = jointIt == nodeToJoint.end() ? -1 : jointIt->second;
                    channel.nodeIndex = channelSource.target_node;
                    channel.sourceParentNodeIndex = channelSource.target_node < static_cast<int>(nodeParents.size())
                                                        ? nodeParents[static_cast<size_t>(channelSource.target_node)]
                                                        : -1;
                    channel.targetName = model.nodes[static_cast<size_t>(channelSource.target_node)].name;
                    channel.sourceLocalBindTransform = ComposeNodeTransform(model.nodes[static_cast<size_t>(channelSource.target_node)]);
                    channel.hasSourceLocalBindTransform = true;
                    if (channelSource.target_node < static_cast<int>(nodeGlobals.size()))
                    {
                        channel.sourceGlobalBindTransform = nodeGlobals[static_cast<size_t>(channelSource.target_node)];
                        channel.hasSourceGlobalBindTransform = true;
                    }
                    if (channel.targetName.empty() && channel.jointIndex >= 0)
                    {
                        channel.targetName = skeleton.joints[static_cast<size_t>(channel.jointIndex)].name;
                    }
                    channel.path = ParseAnimationTargetPath(channelSource.target_path);
                    channel.interpolation = ParseAnimationInterpolation(sampler.interpolation);

                    const auto timeView = CreateAccessorView(model, sampler.input);
                    ValidateFloatAccessorView(timeView);
                    channel.times.reserve(timeView.accessor->count);
                    for (size_t timeIndex = 0; timeIndex < timeView.accessor->count; ++timeIndex)
                    {
                        channel.times.push_back(ReadFloatTuple<1>(timeView, timeIndex)[0]);
                        clip.duration = std::max(clip.duration, channel.times.back());
                    }

                    const auto valueView = CreateAccessorView(model, sampler.output);
                    ValidateFloatAccessorView(valueView);
                    const size_t componentCount = channel.path == render::AnimationTargetPath::Rotation ? 4 : 3;
                    channel.values.reserve(valueView.accessor->count);
                    for (size_t valueIndex = 0; valueIndex < valueView.accessor->count; ++valueIndex)
                    {
                        if (componentCount == 4)
                        {
                            const auto value = ReadFloatTuple<4>(valueView, valueIndex);
                            channel.values.push_back(glm::vec4(value[0], value[1], value[2], value[3]));
                        }
                        else
                        {
                            const auto value = ReadFloatTuple<3>(valueView, valueIndex);
                            channel.values.push_back(glm::vec4(value[0], value[1], value[2], 0.0f));
                        }
                    }

                    clip.channels.push_back(std::move(channel));
                }

                clip.channelCount = static_cast<int>(clip.channels.size());
                if (clip.duration > 0.0f && clip.channels.empty() && !animation.channels.empty())
                {
                    std::cerr << "Mesh import warning: animation clip '" << clip.name
                              << "' has timing data but no channels mapped to the selected skin joints." << std::endl;
                }

                clips.push_back(std::move(clip));
            }

            return clips;
        }

        glm::mat4 ToGlmMatrix(const aiMatrix4x4 &matrix)
        {
            glm::mat4 result(1.0f);
            result[0][0] = matrix.a1;
            result[1][0] = matrix.a2;
            result[2][0] = matrix.a3;
            result[3][0] = matrix.a4;
            result[0][1] = matrix.b1;
            result[1][1] = matrix.b2;
            result[2][1] = matrix.b3;
            result[3][1] = matrix.b4;
            result[0][2] = matrix.c1;
            result[1][2] = matrix.c2;
            result[2][2] = matrix.c3;
            result[3][2] = matrix.c4;
            result[0][3] = matrix.d1;
            result[1][3] = matrix.d2;
            result[2][3] = matrix.d3;
            result[3][3] = matrix.d4;
            return result;
        }

        std::string ToStdString(const aiString &value)
        {
            return std::string(value.C_Str());
        }

        struct AssimpNodeInfo
        {
            const aiNode *node = nullptr;
            int parentNodeIndex = -1;
            glm::mat4 localTransform{1.0f};
            glm::mat4 globalTransform{1.0f};
            std::string name;
        };

        struct AssimpMeshWorkItem
        {
            const aiMesh *sourceMesh = nullptr;
            glm::mat4 transform{1.0f};
            glm::mat3 normalMatrix{1.0f};
            uint32_t materialIndex = 0;
            uint32_t baseVertex = 0;
            uint32_t indexOffset = 0;
            uint32_t vertexCount = 0;
            uint32_t indexCount = 0;
            unsigned int primaryUvChannel = 0;
            int nodeIndex = -1;
            int animatedNodeIndex = -1;
            std::string name;
            bool hasSkinning = false;
            bool writesGeometry = true;
            size_t slot = 0;
        };

        void CollectAssimpNodes(
            const aiNode *node,
            int parentNodeIndex,
            const glm::mat4 &parentTransform,
            std::vector<AssimpNodeInfo> &nodes,
            std::unordered_map<const aiNode *, int> &nodeToIndex,
            std::unordered_map<std::string, int> &nameToNodeIndex)
        {
            if (!node)
            {
                return;
            }

            const int nodeIndex = static_cast<int>(nodes.size());
            const glm::mat4 localTransform = ToGlmMatrix(node->mTransformation);
            const glm::mat4 globalTransform = parentTransform * localTransform;
            nodeToIndex[node] = nodeIndex;
            nameToNodeIndex[ToStdString(node->mName)] = nodeIndex;
            nodes.push_back(AssimpNodeInfo{
                .node = node,
                .parentNodeIndex = parentNodeIndex,
                .localTransform = localTransform,
                .globalTransform = globalTransform,
                .name = ToStdString(node->mName),
            });

            for (unsigned int childIndex = 0; childIndex < node->mNumChildren; ++childIndex)
            {
                CollectAssimpNodes(node->mChildren[childIndex], nodeIndex, globalTransform, nodes, nodeToIndex, nameToNodeIndex);
            }
        }

        std::vector<render::AnimationNode> BuildAssimpAnimationNodes(const std::vector<AssimpNodeInfo> &nodes)
        {
            std::vector<render::AnimationNode> animationNodes(nodes.size());
            for (size_t nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
            {
                animationNodes[nodeIndex].name = nodes[nodeIndex].name;
                animationNodes[nodeIndex].parentNodeIndex = nodes[nodeIndex].parentNodeIndex;
                animationNodes[nodeIndex].localBindTransform = nodes[nodeIndex].localTransform;
            }
            return animationNodes;
        }

        bool IsTextureFileExtension(const std::filesystem::path &path)
        {
            std::string extension = path.extension().string();
            std::transform(extension.begin(), extension.end(), extension.begin(),
                           [](unsigned char character)
                           {
                               return static_cast<char>(std::tolower(character));
                           });
            return extension == ".png" || extension == ".jpg" || extension == ".jpeg" ||
                   extension == ".tga" || extension == ".bmp" || extension == ".psd" ||
                   extension == ".dds" || extension == ".tif" || extension == ".tiff" ||
                   extension == ".webp" || extension == ".hdr" || extension == ".exr";
        }

        std::string NormalizeAssimpTexturePathString(std::string path)
        {
            constexpr std::string_view fileUriPrefix = "file://";
            if (path.rfind(fileUriPrefix, 0) == 0)
            {
                path.erase(0, fileUriPrefix.size());
                if (path.size() >= 3 && path[0] == '/' && std::isalpha(static_cast<unsigned char>(path[1])) != 0 && path[2] == ':')
                {
                    path.erase(path.begin());
                }
            }

            while (!path.empty() && (path.front() == '"' || path.front() == '\''))
            {
                path.erase(path.begin());
            }
            while (!path.empty() && (path.back() == '"' || path.back() == '\''))
            {
                path.pop_back();
            }
            return path;
        }

        bool IsLikelyAssimpTextureProperty(const aiMaterialProperty &property)
        {
            std::string key = property.mKey.C_Str();
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char character)
                           {
                               return static_cast<char>(std::tolower(character));
                           });
            return key.find("$tex") != std::string::npos ||
                   key.find("texture") != std::string::npos ||
                   key.find("filename") != std::string::npos ||
                   key.find("file") != std::string::npos ||
                   key.find("path") != std::string::npos;
        }

        std::optional<std::filesystem::path> FindTextureFileByName(const std::filesystem::path &searchRoot, const std::filesystem::path &requestedPath)
        {
            if (requestedPath.filename().empty() || !std::filesystem::exists(searchRoot))
            {
                return std::nullopt;
            }

            const auto requestedFilename = requestedPath.filename();
            std::error_code errorCode;
            for (std::filesystem::recursive_directory_iterator iterator(searchRoot, errorCode), end; iterator != end && !errorCode; iterator.increment(errorCode))
            {
                if (!iterator->is_regular_file(errorCode) || errorCode)
                {
                    errorCode.clear();
                    continue;
                }

                if (iterator->path().filename() == requestedFilename)
                {
                    return iterator->path().lexically_normal();
                }
            }
            return std::nullopt;
        }

        std::string ResolveAssimpTextureSourcePath(const std::string &filePath, const aiString &texturePath)
        {
            const std::string normalizedTexturePath = NormalizeAssimpTexturePathString(texturePath.C_Str());
            const std::filesystem::path sourcePath(normalizedTexturePath);
            if (sourcePath.empty() || normalizedTexturePath.front() == '*')
            {
                return {};
            }

            if (sourcePath.is_absolute())
            {
                if (std::filesystem::exists(sourcePath))
                {
                    return sourcePath.lexically_normal().string();
                }

                if (auto found = FindTextureFileByName(std::filesystem::path(filePath).parent_path(), sourcePath))
                {
                    return found->string();
                }
                return sourcePath.lexically_normal().string();
            }

            const auto modelDirectory = std::filesystem::path(filePath).parent_path();
            const auto resolvedPath = (modelDirectory / sourcePath).lexically_normal();
            if (std::filesystem::exists(resolvedPath))
            {
                return resolvedPath.string();
            }

            if (auto found = FindTextureFileByName(modelDirectory, sourcePath))
            {
                return found->string();
            }
            return resolvedPath.string();
        }

        const aiTexture *FindEmbeddedAssimpTexture(const aiScene &scene, const aiString &texturePath)
        {
            const std::string path = texturePath.C_Str();
            if (path.empty())
            {
                return nullptr;
            }

            if (const aiTexture *texture = scene.GetEmbeddedTexture(path.c_str()))
            {
                return texture;
            }

            if (path.front() != '*')
            {
                return nullptr;
            }

            char *end = nullptr;
            const long textureIndex = std::strtol(path.c_str() + 1, &end, 10);
            if (end == path.c_str() + 1 || textureIndex < 0 || textureIndex >= static_cast<long>(scene.mNumTextures))
            {
                return nullptr;
            }

            return scene.mTextures[textureIndex];
        }

        // A texture's display name from an authored path: its file stem, or empty for Assimp's "*N" embedded indices.
        std::string TextureNameFromPath(std::string_view path)
        {
            if (path.empty() || path.front() == '*') return {};
            return std::filesystem::u8path(std::string(path)).stem().string();
        }

        int AddAssimpTexture(
            const aiScene &scene,
            const std::string &filePath,
            const aiString &texturePath,
            std::unordered_map<std::string, int> &textureIndexByKey,
            std::vector<ImportedTextureData> &textures)
        {
            const std::string path = texturePath.C_Str();
            if (path.empty())
            {
                return -1;
            }

            if (const aiTexture *embeddedTexture = FindEmbeddedAssimpTexture(scene, texturePath))
            {
                const std::string cacheKey = BuildSourceStampedCacheKey(filePath) + "#fbx-texture:" + path;
                if (const auto cachedIt = textureIndexByKey.find(cacheKey); cachedIt != textureIndexByKey.end())
                {
                    return cachedIt->second;
                }

                ImportedTextureData importedTexture;
                importedTexture.name = TextureNameFromPath(embeddedTexture->mFilename.C_Str());
                if (importedTexture.name.empty()) importedTexture.name = TextureNameFromPath(path);
                importedTexture.baseCacheKey = cacheKey;
                importedTexture.cacheKey = BuildImportedTextureCacheKey(importedTexture.baseCacheKey, ImportedTextureColorSpace::Unknown);
                importedTexture.colorSpace = ImportedTextureColorSpace::Unknown;
                if (embeddedTexture->mHeight == 0)
                {
                    int width = 0;
                    int height = 0;
                    int channels = 0;
                    unsigned char *pixels = stbi_load_from_memory(
                        reinterpret_cast<const unsigned char *>(embeddedTexture->pcData),
                        static_cast<int>(embeddedTexture->mWidth),
                        &width,
                        &height,
                        &channels,
                        0);
                    if (!pixels)
                    {
                        return -1;
                    }

                    importedTexture.width = width;
                    importedTexture.height = height;
                    importedTexture.channels = channels;
                    importedTexture.pixels.assign(pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(channels));
                    stbi_image_free(pixels);
                }
                else
                {
                    importedTexture.width = static_cast<int>(embeddedTexture->mWidth);
                    importedTexture.height = static_cast<int>(embeddedTexture->mHeight);
                    importedTexture.channels = 4;
                    importedTexture.pixels.resize(static_cast<size_t>(importedTexture.width) * static_cast<size_t>(importedTexture.height) * 4);
                    for (size_t texelIndex = 0; texelIndex < static_cast<size_t>(importedTexture.width) * static_cast<size_t>(importedTexture.height); ++texelIndex)
                    {
                        const aiTexel &texel = embeddedTexture->pcData[texelIndex];
                        importedTexture.pixels[texelIndex * 4 + 0] = texel.r;
                        importedTexture.pixels[texelIndex * 4 + 1] = texel.g;
                        importedTexture.pixels[texelIndex * 4 + 2] = texel.b;
                        importedTexture.pixels[texelIndex * 4 + 3] = texel.a;
                    }
                }

                const int textureIndex = static_cast<int>(textures.size());
                textures.push_back(std::move(importedTexture));
                textureIndexByKey[cacheKey] = textureIndex;
                return textureIndex;
            }

            const std::string sourcePath = ResolveAssimpTextureSourcePath(filePath, texturePath);
            if (sourcePath.empty())
            {
                return -1;
            }
            if (!std::filesystem::exists(sourcePath))
            {
                std::cerr << "Mesh import warning for '" << filePath << "': referenced FBX texture '"
                          << path << "' resolved to missing file '" << sourcePath << "'." << std::endl;
            }

            const std::string cacheKey = NormalizePath(sourcePath);
            if (const auto cachedIt = textureIndexByKey.find(cacheKey); cachedIt != textureIndexByKey.end())
            {
                return cachedIt->second;
            }

            ImportedTextureData importedTexture;
            importedTexture.baseCacheKey = cacheKey;
            importedTexture.cacheKey = BuildImportedTextureCacheKey(importedTexture.baseCacheKey, ImportedTextureColorSpace::Unknown);
            importedTexture.colorSpace = ImportedTextureColorSpace::Unknown;
            importedTexture.sourcePath = sourcePath;
            importedTexture.name = TextureNameFromPath(sourcePath);
            const int textureIndex = static_cast<int>(textures.size());
            textures.push_back(std::move(importedTexture));
            textureIndexByKey[cacheKey] = textureIndex;
            return textureIndex;
        }

        int AddAssimpEmbeddedTextureByIndex(
            const aiScene &scene,
            const std::string &filePath,
            unsigned int embeddedTextureIndex,
            std::unordered_map<std::string, int> &textureIndexByKey,
            std::vector<ImportedTextureData> &textures)
        {
            if (embeddedTextureIndex >= scene.mNumTextures)
            {
                return -1;
            }

            aiString texturePath;
            texturePath.Set(("*" + std::to_string(embeddedTextureIndex)).c_str());
            return AddAssimpTexture(scene, filePath, texturePath, textureIndexByKey, textures);
        }

        int FindAssimpMaterialTexture(
            const aiScene &scene,
            const aiMaterial &material,
            const std::string &filePath,
            const std::initializer_list<aiTextureType> textureTypes,
            std::unordered_map<std::string, int> &textureIndexByKey,
            std::vector<ImportedTextureData> &textures,
            unsigned int *uvChannel = nullptr)
        {
            for (const aiTextureType textureType : textureTypes)
            {
                const unsigned int textureCount = std::max(1u, material.GetTextureCount(textureType));
                for (unsigned int textureSlot = 0; textureSlot < textureCount; ++textureSlot)
                {
                    aiString texturePath;
                    unsigned int textureUvChannel = 0;
                    if (material.GetTexture(textureType, textureSlot, &texturePath, nullptr, &textureUvChannel) == AI_SUCCESS)
                    {
                        const int textureIndex = AddAssimpTexture(scene, filePath, texturePath, textureIndexByKey, textures);
                        if (textureIndex >= 0)
                        {
                            if (uvChannel)
                            {
                                *uvChannel = textureUvChannel;
                            }
                            return textureIndex;
                        }
                    }
                }
            }

            return -1;
        }

        int FindAssimpFallbackTexture(
            const aiScene &scene,
            const aiMaterial &material,
            const std::string &filePath,
            std::unordered_map<std::string, int> &textureIndexByKey,
            std::vector<ImportedTextureData> &textures,
            unsigned int *uvChannel = nullptr)
        {
            constexpr aiTextureType textureTypes[] = {
                aiTextureType_BASE_COLOR,
                aiTextureType_DIFFUSE,
                aiTextureType_NORMALS,
                aiTextureType_HEIGHT,
                aiTextureType_EMISSIVE,
                aiTextureType_OPACITY,
                aiTextureType_METALNESS,
                aiTextureType_DIFFUSE_ROUGHNESS,
                aiTextureType_AMBIENT,
                aiTextureType_SPECULAR,
                aiTextureType_UNKNOWN,
            };

            for (const auto textureType : textureTypes)
            {
                const int textureIndex = FindAssimpMaterialTexture(scene, material, filePath, {textureType}, textureIndexByKey, textures, uvChannel);
                if (textureIndex >= 0)
                {
                    return textureIndex;
                }
            }

            for (unsigned int propertyIndex = 0; propertyIndex < material.mNumProperties; ++propertyIndex)
            {
                const auto *property = material.mProperties[propertyIndex];
                if (!property || property->mDataLength == 0 || !property->mData)
                {
                    continue;
                }

                const bool maybeString = property->mType == aiPTI_String || property->mType == aiPTI_Buffer;
                if (!maybeString)
                {
                    continue;
                }

                std::string value;
                if (property->mType == aiPTI_String && property->mDataLength > sizeof(uint32_t))
                {
                    const auto *assimpString = reinterpret_cast<const aiString *>(property->mData);
                    value.assign(assimpString->C_Str());
                }
                else
                {
                    value.assign(property->mData, property->mData + property->mDataLength);
                    value.erase(std::find(value.begin(), value.end(), '\0'), value.end());
                }

                value = NormalizeAssimpTexturePathString(value);
                if (value.empty())
                {
                    continue;
                }

                const bool embeddedReference = value.front() == '*';
                const bool textureFilename = IsTextureFileExtension(std::filesystem::path(value));
                if (!embeddedReference && !textureFilename && !IsLikelyAssimpTextureProperty(*property))
                {
                    continue;
                }

                aiString texturePath;
                texturePath.Set(value);
                const int textureIndex = AddAssimpTexture(scene, filePath, texturePath, textureIndexByKey, textures);
                if (textureIndex >= 0)
                {
                    return textureIndex;
                }
            }

            return -1;
        }

        bool PixelsHaveTransparentAlpha(const unsigned char *pixels, int width, int height, int channels)
        {
            if (!pixels || width <= 0 || height <= 0 || channels < 4)
            {
                return false;
            }

            const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
            const std::size_t sampleStep = std::max<std::size_t>(1, pixelCount / 4096);
            for (std::size_t pixelIndex = 0; pixelIndex < pixelCount; pixelIndex += sampleStep)
            {
                if (pixels[pixelIndex * static_cast<std::size_t>(channels) + 3] < 250)
                {
                    return true;
                }
            }

            return false;
        }

        bool ImportedTextureHasTransparentAlpha(const std::vector<ImportedTextureData> &textures, int textureIndex)
        {
            if (textureIndex < 0 || textureIndex >= static_cast<int>(textures.size()))
            {
                return false;
            }

            const auto &texture = textures[static_cast<size_t>(textureIndex)];
            if (!texture.pixels.empty())
            {
                return PixelsHaveTransparentAlpha(texture.pixels.data(), texture.width, texture.height, texture.channels);
            }

            if (texture.sourcePath.empty())
            {
                return false;
            }

            int width = 0;
            int height = 0;
            int channels = 0;
            unsigned char *pixels = stbi_load(texture.sourcePath.c_str(), &width, &height, &channels, 0);
            if (!pixels)
            {
                return false;
            }

            const bool hasTransparentAlpha = PixelsHaveTransparentAlpha(pixels, width, height, channels);
            stbi_image_free(pixels);
            return hasTransparentAlpha;
        }

        ImportedMaterialData ParseAssimpMaterial(
            const aiScene &scene,
            const aiMaterial &material,
            const std::string &filePath,
            std::unordered_map<std::string, int> &textureIndexByKey,
            std::vector<ImportedTextureData> &textures,
            unsigned int *primaryUvChannel = nullptr)
        {
            ImportedMaterialData importedMaterial;
            // Assimp names materials it synthesises for unassigned meshes; those have no authored name.
            if (const aiString name = material.GetName(); std::strcmp(name.C_Str(), AI_DEFAULT_MATERIAL_NAME) != 0)
                importedMaterial.name = name.C_Str();
            int twoSided = 0;
            if (AI_SUCCESS == aiGetMaterialInteger(&material, AI_MATKEY_TWOSIDED, &twoSided))
            {
                importedMaterial.twoSided = twoSided != 0;
            }
            // Preserve renderer-specific SSS properties carried by FBX/Assimp even though
            // Assimp does not expose a single cross-format material key for them.
            for (unsigned int propertyIndex = 0; propertyIndex < material.mNumProperties; ++propertyIndex)
            {
                const aiMaterialProperty *property = material.mProperties[propertyIndex];
                if (!property)
                {
                    continue;
                }
                std::string key = property->mKey.C_Str();
                std::transform(key.begin(), key.end(), key.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
                if (key.find("subsurface") == std::string::npos && key.find("sss") == std::string::npos)
                {
                    continue;
                }

                if (key.find("color") != std::string::npos)
                {
                    aiColor4D color;
                    if (AI_SUCCESS == aiGetMaterialColor(&material, property->mKey.C_Str(), property->mSemantic, property->mIndex, &color))
                    {
                        importedMaterial.subsurfaceColor = glm::max(glm::vec3(color.r, color.g, color.b), glm::vec3(0.0f));
                    }
                }
                else
                {
                    ai_real value = 0.0;
                    if (AI_SUCCESS == aiGetMaterialFloat(&material, property->mKey.C_Str(), property->mSemantic, property->mIndex, &value))
                    {
                        if (key.find("radius") != std::string::npos || key.find("scale") != std::string::npos)
                        {
                            importedMaterial.subsurfaceRadius = std::max(static_cast<float>(value), 0.001f);
                        }
                        else
                        {
                            importedMaterial.subsurface = std::clamp(static_cast<float>(value), 0.0f, 1.0f);
                        }
                    }
                }
            }
            aiColor4D diffuseColor;
            if (AI_SUCCESS == aiGetMaterialColor(&material, AI_MATKEY_COLOR_DIFFUSE, &diffuseColor))
            {
                importedMaterial.color = glm::vec4(diffuseColor.r, diffuseColor.g, diffuseColor.b, diffuseColor.a);
                if (importedMaterial.color.a <= 0.001f)
                {
                    importedMaterial.color.a = 1.0f;
                }
            }

            aiColor4D emissiveColor;
            if (AI_SUCCESS == aiGetMaterialColor(&material, AI_MATKEY_COLOR_EMISSIVE, &emissiveColor))
            {
                importedMaterial.emission = glm::max(glm::vec3(emissiveColor.r, emissiveColor.g, emissiveColor.b), glm::vec3(0.0f));
            }

            float shininess = 0.0f;
            if (AI_SUCCESS == aiGetMaterialFloat(&material, AI_MATKEY_SHININESS, &shininess) && shininess > 0.0f)
            {
                importedMaterial.roughness = std::clamp(1.0f - shininess / 256.0f, 0.05f, 1.0f);
            }

            float opacity = 1.0f;
            bool hasPartialOpacityFactor = false;
            if (AI_SUCCESS == aiGetMaterialFloat(&material, AI_MATKEY_OPACITY, &opacity))
            {
                opacity = std::clamp(opacity, 0.0f, 1.0f);
                if (opacity > 0.001f && opacity < 0.999f)
                {
                    importedMaterial.color.a *= opacity;
                    hasPartialOpacityFactor = true;
                }
            }

            float transparency = 0.0f;
            bool hasPartialTransparencyFactor = false;
            if (AI_SUCCESS == aiGetMaterialFloat(&material, AI_MATKEY_TRANSPARENCYFACTOR, &transparency))
            {
                transparency = std::clamp(transparency, 0.0f, 1.0f);
                if (transparency > 0.001f && transparency < 0.999f)
                {
                    importedMaterial.color.a *= 1.0f - transparency;
                    hasPartialTransparencyFactor = true;
                }
            }

            aiColor4D transparentColor;
            bool hasTransparentColor = false;
            if (AI_SUCCESS == aiGetMaterialColor(&material, AI_MATKEY_COLOR_TRANSPARENT, &transparentColor))
            {
                const float transparentStrength = std::max({transparentColor.r, transparentColor.g, transparentColor.b, transparentColor.a});
                if (transparentStrength > 0.001f && transparentStrength < 0.999f)
                {
                    importedMaterial.color.a *= 1.0f - transparentStrength;
                    hasTransparentColor = true;
                }
            }

            unsigned int albedoUvChannel = 0;
            importedMaterial.albedoTextureIndex = FindAssimpMaterialTexture(
                scene,
                material,
                filePath,
                {aiTextureType_BASE_COLOR, aiTextureType_DIFFUSE},
                textureIndexByKey,
                textures,
                &albedoUvChannel);
            if (importedMaterial.albedoTextureIndex < 0)
            {
                importedMaterial.albedoTextureIndex = FindAssimpFallbackTexture(
                    scene,
                    material,
                    filePath,
                    textureIndexByKey,
                    textures,
                    &albedoUvChannel);
            }
            if (importedMaterial.albedoTextureIndex < 0 && scene.mNumTextures > 0)
            {
                importedMaterial.albedoTextureIndex = AddAssimpEmbeddedTextureByIndex(scene, filePath, 0, textureIndexByKey, textures);
            }
            if (primaryUvChannel)
            {
                *primaryUvChannel = albedoUvChannel;
            }
            importedMaterial.normalTextureIndex = FindAssimpMaterialTexture(
                scene,
                material,
                filePath,
                {aiTextureType_NORMALS, aiTextureType_HEIGHT},
                textureIndexByKey,
                textures);
            importedMaterial.metallicRoughnessTextureIndex = FindAssimpMaterialTexture(
                scene,
                material,
                filePath,
                {aiTextureType_METALNESS, aiTextureType_DIFFUSE_ROUGHNESS, aiTextureType_UNKNOWN},
                textureIndexByKey,
                textures);
            importedMaterial.metallicRoughnessTextureHasMetallicChannel = importedMaterial.metallicRoughnessTextureIndex >= 0;
            importedMaterial.occlusionTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                FindAssimpMaterialTexture(scene, material, filePath, {aiTextureType_AMBIENT_OCCLUSION, aiTextureType_LIGHTMAP},
                                          textureIndexByKey, textures),
                ImportedTextureColorSpace::Linear,
                textureIndexByKey);

            importedMaterial.albedoTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                importedMaterial.albedoTextureIndex,
                ImportedTextureColorSpace::SRGB,
                textureIndexByKey);
            importedMaterial.normalTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                importedMaterial.normalTextureIndex,
                ImportedTextureColorSpace::Linear,
                textureIndexByKey);
            importedMaterial.metallicRoughnessTextureIndex = ResolveImportedTextureColorSpaceIndex(
                textures,
                importedMaterial.metallicRoughnessTextureIndex,
                ImportedTextureColorSpace::Linear,
                textureIndexByKey);

            const int opacityTextureIndex = FindAssimpMaterialTexture(
                scene,
                material,
                filePath,
                {aiTextureType_OPACITY},
                textureIndexByKey,
                textures);
            const bool hasTransparentAlbedo = ImportedTextureHasTransparentAlpha(textures, importedMaterial.albedoTextureIndex);
            const bool hasOpacityTexture = opacityTextureIndex >= 0;
            if (hasOpacityTexture && importedMaterial.color.a >= 0.999f)
            {
                importedMaterial.color.a = 0.5f;
            }

            if (importedMaterial.color.a < 0.999f || hasTransparentAlbedo || hasPartialOpacityFactor || hasPartialTransparencyFactor || hasTransparentColor || hasOpacityTexture)
            {
                importedMaterial.alphaMode = render::AlphaMode::Blend;
                importedMaterial.castsShadow = false;
                if (importedMaterial.roughness <= 0.25f || hasPartialTransparencyFactor || hasTransparentColor)
                {
                    importedMaterial.surfaceType = render::MaterialSurfaceType::Glass;
                    importedMaterial.transmission = std::clamp(1.0f - importedMaterial.color.a, 0.0f, 1.0f);
                    importedMaterial.ior = 1.45f;
                    importedMaterial.metallic = 0.0f;
                }
            }

            return importedMaterial;
        }

        void AddBoneWeight(render::MeshVertexData &vertex, int jointIndex, float weight)
        {
            if (jointIndex < 0 || weight <= 0.0f)
            {
                return;
            }

            for (size_t slot = 0; slot < vertex.weights.size(); ++slot)
            {
                if (vertex.weights[slot] <= 0.0f)
                {
                    vertex.joints[slot] = jointIndex;
                    vertex.weights[slot] = weight;
                    return;
                }
            }

            size_t smallestSlot = 0;
            for (size_t slot = 1; slot < vertex.weights.size(); ++slot)
            {
                if (vertex.weights[slot] < vertex.weights[smallestSlot])
                {
                    smallestSlot = slot;
                }
            }

            if (weight > vertex.weights[smallestSlot])
            {
                vertex.joints[smallestSlot] = jointIndex;
                vertex.weights[smallestSlot] = weight;
            }
        }

        void NormalizeVertexWeights(render::MeshVertexData &vertex)
        {
            const float weightSum = vertex.weights[0] + vertex.weights[1] + vertex.weights[2] + vertex.weights[3];
            if (weightSum <= 0.000001f)
            {
                return;
            }

            for (auto &weight : vertex.weights)
            {
                weight /= weightSum;
            }
        }

        render::Skeleton BuildAssimpSkeleton(
            const aiScene &scene,
            const std::vector<AssimpNodeInfo> &nodes,
            const std::unordered_map<std::string, int> &nameToNodeIndex,
            std::unordered_map<std::string, int> &boneNameToJointIndex)
        {
            render::Skeleton skeleton;
            const glm::mat4 inverseRootTransform = nodes.empty()
                                                       ? glm::mat4(1.0f)
                                                       : glm::inverse(nodes.front().globalTransform);
            for (unsigned int meshIndex = 0; meshIndex < scene.mNumMeshes; ++meshIndex)
            {
                const aiMesh *mesh = scene.mMeshes[meshIndex];
                if (!mesh)
                {
                    continue;
                }

                for (unsigned int boneIndex = 0; boneIndex < mesh->mNumBones; ++boneIndex)
                {
                    const aiBone *bone = mesh->mBones[boneIndex];
                    if (!bone)
                    {
                        continue;
                    }

                    const std::string boneName = ToStdString(bone->mName);
                    if (boneNameToJointIndex.find(boneName) != boneNameToJointIndex.end())
                    {
                        continue;
                    }

                    render::SkeletonJoint joint;
                    joint.name = boneName;
                    const auto nodeIt = nameToNodeIndex.find(boneName);
                    joint.nodeIndex = nodeIt == nameToNodeIndex.end() ? -1 : nodeIt->second;
                    joint.inverseBindMatrix = ToGlmMatrix(bone->mOffsetMatrix);
                    joint.inverseRootMatrix = inverseRootTransform;
                    if (joint.nodeIndex >= 0 && joint.nodeIndex < static_cast<int>(nodes.size()))
                    {
                        joint.localBindTransform = nodes[static_cast<size_t>(joint.nodeIndex)].localTransform;
                    }

                    const int jointIndex = static_cast<int>(skeleton.joints.size());
                    boneNameToJointIndex[boneName] = jointIndex;
                    skeleton.joints.push_back(std::move(joint));
                }
            }

            for (size_t jointIndex = 0; jointIndex < skeleton.joints.size(); ++jointIndex)
            {
                auto &joint = skeleton.joints[jointIndex];
                int parentNodeIndex = joint.nodeIndex >= 0 && joint.nodeIndex < static_cast<int>(nodes.size())
                                          ? nodes[static_cast<size_t>(joint.nodeIndex)].parentNodeIndex
                                          : -1;
                while (parentNodeIndex >= 0)
                {
                    const auto parentJointIt = boneNameToJointIndex.find(nodes[static_cast<size_t>(parentNodeIndex)].name);
                    if (parentJointIt != boneNameToJointIndex.end())
                    {
                        joint.parentJointIndex = parentJointIt->second;
                        break;
                    }

                    parentNodeIndex = nodes[static_cast<size_t>(parentNodeIndex)].parentNodeIndex;
                }

                // A skeleton contains weighted bones, not necessarily every
                // transform node between them. Collapse any intermediary
                // nodes into the joint-local bind transform so the compact
                // joint hierarchy reproduces the source node hierarchy.
                if (joint.nodeIndex >= 0 && joint.nodeIndex < static_cast<int>(nodes.size()))
                {
                    const glm::mat4 jointGlobal = nodes[static_cast<size_t>(joint.nodeIndex)].globalTransform;
                    if (joint.parentJointIndex >= 0 &&
                        joint.parentJointIndex < static_cast<int>(skeleton.joints.size()))
                    {
                        const int parentJointNodeIndex = skeleton.joints[static_cast<size_t>(joint.parentJointIndex)].nodeIndex;
                        joint.localBindTransform = parentJointNodeIndex >= 0 &&
                                                           parentJointNodeIndex < static_cast<int>(nodes.size())
                                                       ? glm::inverse(nodes[static_cast<size_t>(parentJointNodeIndex)].globalTransform) * jointGlobal
                                                       : jointGlobal;
                    }
                    else
                    {
                        joint.localBindTransform = jointGlobal;
                    }
                }
            }

            return skeleton;
        }

        std::unordered_set<int> CollectAssimpAnimatedNodeIndices(
            const aiScene &scene,
            const std::unordered_map<std::string, int> &nameToNodeIndex)
        {
            std::unordered_set<int> animatedNodes;
            for (unsigned int animationIndex = 0; animationIndex < scene.mNumAnimations; ++animationIndex)
            {
                const aiAnimation *animation = scene.mAnimations[animationIndex];
                if (!animation)
                {
                    continue;
                }

                for (unsigned int channelIndex = 0; channelIndex < animation->mNumChannels; ++channelIndex)
                {
                    const aiNodeAnim *channel = animation->mChannels[channelIndex];
                    if (!channel)
                    {
                        continue;
                    }

                    const auto nodeIt = nameToNodeIndex.find(ToStdString(channel->mNodeName));
                    if (nodeIt != nameToNodeIndex.end())
                    {
                        animatedNodes.insert(nodeIt->second);
                    }
                }
            }

            return animatedNodes;
        }

        uint32_t CountAssimpTriangleIndices(const aiMesh &mesh)
        {
            uint32_t indexCount = 0;
            for (unsigned int faceIndex = 0; faceIndex < mesh.mNumFaces; ++faceIndex)
            {
                if (mesh.mFaces[faceIndex].mNumIndices == 3)
                {
                    indexCount += 3;
                }
            }
            return indexCount;
        }

        void CollectAssimpMeshWorkItems(
            const aiScene &scene,
            const std::vector<AssimpNodeInfo> &nodes,
            const std::unordered_map<const aiNode *, int> &nodeToIndex,
            int nodeIndex,
            const std::unordered_set<int> &animatedNodeIndices,
            int activeAnimatedNodeIndex,
            const std::vector<unsigned int> &materialPrimaryUvChannels,
            std::vector<AssimpMeshWorkItem> &workItems)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
            {
                return;
            }

            const auto &nodeInfo = nodes[static_cast<size_t>(nodeIndex)];
            const aiNode *node = nodeInfo.node;
            if (!node)
            {
                return;
            }

            const int animatedNodeIndex = animatedNodeIndices.find(nodeIndex) != animatedNodeIndices.end() ? nodeIndex : activeAnimatedNodeIndex;

            for (unsigned int meshSlot = 0; meshSlot < node->mNumMeshes; ++meshSlot)
            {
                const unsigned int meshIndex = node->mMeshes[meshSlot];
                if (meshIndex >= scene.mNumMeshes || !scene.mMeshes[meshIndex])
                {
                    continue;
                }

                const aiMesh &sourceMesh = *scene.mMeshes[meshIndex];
                if (!sourceMesh.HasPositions())
                {
                    continue;
                }

                const uint32_t indexCount = CountAssimpTriangleIndices(sourceMesh);
                if (indexCount == 0)
                {
                    continue;
                }

                const uint32_t materialIndex = sourceMesh.mMaterialIndex < materialPrimaryUvChannels.size()
                                                   ? sourceMesh.mMaterialIndex
                                                   : static_cast<uint32_t>(materialPrimaryUvChannels.empty() ? 0 : materialPrimaryUvChannels.size() - 1);
                const unsigned int primaryUvChannel = materialIndex < materialPrimaryUvChannels.size() ? materialPrimaryUvChannels[materialIndex] : 0;
                const bool hasSkinning = sourceMesh.HasBones();
                // Unskinned instances carry nodeIndex and apply the full node
                // transform at draw time. Keep shared geometry in node space;
                // baking staticTransform here applies it a second time.
                const glm::mat4 meshTransform(1.0f);
                std::string submeshName = ToStdString(node->mName);
                if (submeshName.empty() && sourceMesh.mName.length > 0)
                {
                    submeshName = ToStdString(sourceMesh.mName);
                }

                workItems.push_back(AssimpMeshWorkItem{
                    .sourceMesh = &sourceMesh,
                    .transform = meshTransform,
                    .normalMatrix = glm::transpose(glm::inverse(glm::mat3(meshTransform))),
                    .materialIndex = materialIndex,
                    .vertexCount = sourceMesh.mNumVertices,
                    .indexCount = indexCount,
                    .primaryUvChannel = primaryUvChannel,
                    .nodeIndex = nodeIndex,
                    .animatedNodeIndex = hasSkinning ? -1 : nodeIndex,
                    .name = std::move(submeshName),
                    .hasSkinning = hasSkinning,
                    .slot = workItems.size(),
                });
            }

            for (unsigned int childIndex = 0; childIndex < node->mNumChildren; ++childIndex)
            {
                const aiNode *child = node->mChildren[childIndex];
                const auto childIt = nodeToIndex.find(child);
                if (childIt != nodeToIndex.end())
                {
                    CollectAssimpMeshWorkItems(scene, nodes, nodeToIndex, childIt->second, animatedNodeIndices, animatedNodeIndex, materialPrimaryUvChannels, workItems);
                }
            }
        }

        void AssignAssimpMeshWorkItemStorage(std::vector<AssimpMeshWorkItem> &workItems, ImportedMeshSourceAsset &asset)
        {
            struct SharedMeshKey
            {
                const aiMesh *mesh = nullptr;
                unsigned int primaryUvChannel = 0;

                bool operator==(const SharedMeshKey &other) const
                {
                    return mesh == other.mesh && primaryUvChannel == other.primaryUvChannel;
                }
            };

            struct SharedMeshKeyHash
            {
                size_t operator()(const SharedMeshKey &key) const
                {
                    const auto pointerHash = std::hash<const aiMesh *>{}(key.mesh);
                    const auto uvHash = std::hash<unsigned int>{}(key.primaryUvChannel);
                    return pointerHash ^ (uvHash + 0x9e3779b9u + (pointerHash << 6u) + (pointerHash >> 2u));
                }
            };

            struct SharedMeshRange
            {
                uint32_t baseVertex = 0;
                uint32_t indexOffset = 0;
            };

            std::unordered_map<SharedMeshKey, SharedMeshRange, SharedMeshKeyHash> sharedMeshRanges;
            asset.submeshes.resize(workItems.size());

            uint64_t nextBaseVertex = 0;
            uint64_t nextIndexOffset = 0;
            for (size_t index = 0; index < workItems.size(); ++index)
            {
                auto &workItem = workItems[index];
                workItem.slot = index;

                const aiMesh *sourceMesh = workItem.sourceMesh;
                const bool canShareGeometry = sourceMesh && !workItem.hasSkinning;
                if (canShareGeometry)
                {
                    const SharedMeshKey key{sourceMesh, workItem.primaryUvChannel};
                    if (const auto sharedIt = sharedMeshRanges.find(key); sharedIt != sharedMeshRanges.end())
                    {
                        workItem.baseVertex = sharedIt->second.baseVertex;
                        workItem.indexOffset = sharedIt->second.indexOffset;
                        workItem.writesGeometry = false;
                    }
                    else
                    {
                        workItem.baseVertex = static_cast<uint32_t>(nextBaseVertex);
                        workItem.indexOffset = static_cast<uint32_t>(nextIndexOffset);
                        workItem.writesGeometry = true;
                        sharedMeshRanges.emplace(key, SharedMeshRange{workItem.baseVertex, workItem.indexOffset});
                        nextBaseVertex += workItem.vertexCount;
                        nextIndexOffset += workItem.indexCount;
                    }
                }
                else
                {
                    workItem.baseVertex = static_cast<uint32_t>(nextBaseVertex);
                    workItem.indexOffset = static_cast<uint32_t>(nextIndexOffset);
                    workItem.writesGeometry = true;
                    nextBaseVertex += workItem.vertexCount;
                    nextIndexOffset += workItem.indexCount;
                }

                if (nextBaseVertex > std::numeric_limits<uint32_t>::max() ||
                    nextIndexOffset > std::numeric_limits<uint32_t>::max())
                {
                    throw std::runtime_error("FBX mesh is too large for 32-bit mesh buffers after import expansion.");
                }

                asset.hasLightmapUvs = asset.hasLightmapUvs || (sourceMesh && sourceMesh->HasTextureCoords(1));
                asset.requiresMissingNormalFallback = asset.requiresMissingNormalFallback || !sourceMesh || !sourceMesh->HasNormals();
                asset.submeshes[index] = render::Submesh{
                    .indexOffset = workItem.indexOffset,
                    .indexCount = workItem.indexCount,
                    .materialIndex = workItem.materialIndex,
                    .animatedNodeIndex = workItem.animatedNodeIndex,
                    .name = workItem.name.empty() ? MakeFallbackSubmeshName(index) : workItem.name,
                };
            }

            try
            {
                asset.meshData.vertices.resize(static_cast<size_t>(nextBaseVertex));
                asset.meshData.indices.resize(static_cast<size_t>(nextIndexOffset));
            }
            catch (const std::bad_alloc &)
            {
                const uint64_t vertexBytes = nextBaseVertex * static_cast<uint64_t>(sizeof(render::MeshVertexData));
                const uint64_t indexBytes = nextIndexOffset * static_cast<uint64_t>(sizeof(unsigned int));
                throw std::runtime_error(
                    "Out of memory allocating imported FBX mesh buffers: vertices=" + std::to_string(nextBaseVertex) +
                    " (" + std::to_string(vertexBytes / (1024ull * 1024ull)) + " MiB), indices=" + std::to_string(nextIndexOffset) +
                    " (" + std::to_string(indexBytes / (1024ull * 1024ull)) + " MiB), submeshes=" + std::to_string(workItems.size()) + ".");
            }
        }

        void WriteAssimpMesh(
            const AssimpMeshWorkItem &workItem,
            const std::unordered_map<std::string, int> &boneNameToJointIndex,
            render::MeshData &meshData,
            bool &requiresMissingNormalFallback)
        {
            const aiMesh *sourceMesh = workItem.sourceMesh;
            if (!sourceMesh || !workItem.writesGeometry)
            {
                return;
            }

            auto *vertexDestination = meshData.vertices.data() + workItem.baseVertex;
            auto *indexDestination = meshData.indices.data() + workItem.indexOffset;

            for (unsigned int vertexIndex = 0; vertexIndex < sourceMesh->mNumVertices; ++vertexIndex)
            {
                auto &vertex = vertexDestination[vertexIndex];
                const aiVector3D sourcePosition = sourceMesh->mVertices[vertexIndex];
                const glm::vec4 position = workItem.transform * glm::vec4(sourcePosition.x, sourcePosition.y, sourcePosition.z, 1.0f);
                vertex.position = {position.x, position.y, position.z};

                vertex.normal = {0.0f, 0.0f, 0.0f};
                if (sourceMesh->HasNormals())
                {
                    const aiVector3D sourceNormal = sourceMesh->mNormals[vertexIndex];
                    glm::vec3 normal = workItem.normalMatrix * glm::vec3(sourceNormal.x, sourceNormal.y, sourceNormal.z);
                    if (SquaredLength(normal) > 1e-12f)
                    {
                        normal = glm::normalize(normal);
                    }
                    else
                    {
                        requiresMissingNormalFallback = true;
                    }
                    vertex.normal = {normal.x, normal.y, normal.z};
                }
                else
                {
                    requiresMissingNormalFallback = true;
                }

                vertex.uv = {0.0f, 0.0f};
                if (workItem.primaryUvChannel < AI_MAX_NUMBER_OF_TEXTURECOORDS && sourceMesh->HasTextureCoords(workItem.primaryUvChannel))
                {
                    const aiVector3D uv = sourceMesh->mTextureCoords[workItem.primaryUvChannel][vertexIndex];
                    vertex.uv = {uv.x, uv.y};
                }

                vertex.uv2 = {0.0f, 0.0f};
                if (sourceMesh->HasTextureCoords(1))
                {
                    const aiVector3D uv = sourceMesh->mTextureCoords[1][vertexIndex];
                    vertex.uv2 = {uv.x, uv.y};
                }

                vertex.tangent = {0.0f, 0.0f, 0.0f, 1.0f};
                if (sourceMesh->HasTangentsAndBitangents())
                {
                    const aiVector3D sourceTangent = sourceMesh->mTangents[vertexIndex];
                    glm::vec3 tangent = workItem.normalMatrix * glm::vec3(sourceTangent.x, sourceTangent.y, sourceTangent.z);
                    if (SquaredLength(tangent) > 1e-12f)
                    {
                        tangent = glm::normalize(tangent);
                    }
                    vertex.tangent = {tangent.x, tangent.y, tangent.z, 1.0f};
                }

                vertex.joints = {0, 0, 0, 0};
                vertex.weights = {0.0f, 0.0f, 0.0f, 0.0f};
            }

            if (workItem.hasSkinning)
            {
                for (unsigned int boneIndex = 0; boneIndex < sourceMesh->mNumBones; ++boneIndex)
                {
                    const aiBone *bone = sourceMesh->mBones[boneIndex];
                    if (!bone)
                    {
                        continue;
                    }

                    const auto jointIt = boneNameToJointIndex.find(ToStdString(bone->mName));
                    if (jointIt == boneNameToJointIndex.end())
                    {
                        continue;
                    }

                    for (unsigned int weightIndex = 0; weightIndex < bone->mNumWeights; ++weightIndex)
                    {
                        const auto &weight = bone->mWeights[weightIndex];
                        if (weight.mVertexId >= sourceMesh->mNumVertices)
                        {
                            continue;
                        }

                        AddBoneWeight(vertexDestination[weight.mVertexId], jointIt->second, weight.mWeight);
                    }
                }

                for (unsigned int vertexIndex = 0; vertexIndex < sourceMesh->mNumVertices; ++vertexIndex)
                {
                    NormalizeVertexWeights(vertexDestination[vertexIndex]);
                }
            }

            uint32_t writtenIndexCount = 0;
            for (unsigned int faceIndex = 0; faceIndex < sourceMesh->mNumFaces; ++faceIndex)
            {
                const aiFace &face = sourceMesh->mFaces[faceIndex];
                if (face.mNumIndices != 3)
                {
                    continue;
                }

                indexDestination[writtenIndexCount++] = workItem.baseVertex + face.mIndices[0];
                indexDestination[writtenIndexCount++] = workItem.baseVertex + face.mIndices[1];
                indexDestination[writtenIndexCount++] = workItem.baseVertex + face.mIndices[2];
            }
        }

        void AppendAssimpMesh(
            const aiMesh &sourceMesh,
            uint32_t materialIndex,
            unsigned int primaryUvChannel,
            const glm::mat4 &transform,
            int animatedNodeIndex,
            const std::string &submeshName,
            const std::unordered_map<std::string, int> &boneNameToJointIndex,
            ImportedMeshSourceAsset &asset)
        {
            if (!sourceMesh.HasPositions())
            {
                return;
            }

            const bool hasSkinning = sourceMesh.HasBones();
            const uint32_t baseVertex = static_cast<uint32_t>(asset.meshData.vertices.size());
            const uint32_t indexOffset = static_cast<uint32_t>(asset.meshData.indices.size());
            const glm::mat3 normalMatrix = glm::transpose(glm::inverse(glm::mat3(transform)));

            asset.meshData.vertices.resize(asset.meshData.vertices.size() + sourceMesh.mNumVertices);
            for (unsigned int vertexIndex = 0; vertexIndex < sourceMesh.mNumVertices; ++vertexIndex)
            {
                auto &vertex = asset.meshData.vertices[static_cast<size_t>(baseVertex) + vertexIndex];
                const aiVector3D sourcePosition = sourceMesh.mVertices[vertexIndex];
                const glm::vec4 position = transform * glm::vec4(sourcePosition.x, sourcePosition.y, sourcePosition.z, 1.0f);
                vertex.position = {position.x, position.y, position.z};

                vertex.normal = {0.0f, 0.0f, 0.0f};
                if (sourceMesh.HasNormals())
                {
                    const aiVector3D sourceNormal = sourceMesh.mNormals[vertexIndex];
                    glm::vec3 normal = normalMatrix * glm::vec3(sourceNormal.x, sourceNormal.y, sourceNormal.z);
                    if (SquaredLength(normal) > 1e-12f)
                    {
                        normal = glm::normalize(normal);
                    }
                    vertex.normal = {normal.x, normal.y, normal.z};
                }
                else
                {
                    asset.requiresMissingNormalFallback = true;
                }

                vertex.uv = {0.0f, 0.0f};
                if (primaryUvChannel < AI_MAX_NUMBER_OF_TEXTURECOORDS && sourceMesh.HasTextureCoords(primaryUvChannel))
                {
                    const aiVector3D uv = sourceMesh.mTextureCoords[primaryUvChannel][vertexIndex];
                    vertex.uv = {uv.x, uv.y};
                }

                vertex.uv2 = {0.0f, 0.0f};
                if (sourceMesh.HasTextureCoords(1))
                {
                    const aiVector3D uv = sourceMesh.mTextureCoords[1][vertexIndex];
                    vertex.uv2 = {uv.x, uv.y};
                    asset.hasLightmapUvs = true;
                }

                vertex.tangent = {0.0f, 0.0f, 0.0f, 1.0f};
                if (sourceMesh.HasTangentsAndBitangents())
                {
                    const aiVector3D sourceTangent = sourceMesh.mTangents[vertexIndex];
                    glm::vec3 tangent = normalMatrix * glm::vec3(sourceTangent.x, sourceTangent.y, sourceTangent.z);
                    if (SquaredLength(tangent) > 1e-12f)
                    {
                        tangent = glm::normalize(tangent);
                    }
                    vertex.tangent = {tangent.x, tangent.y, tangent.z, 1.0f};
                }

                vertex.joints = {0, 0, 0, 0};
                vertex.weights = {0.0f, 0.0f, 0.0f, 0.0f};
            }

            if (hasSkinning)
            {
                for (unsigned int boneIndex = 0; boneIndex < sourceMesh.mNumBones; ++boneIndex)
                {
                    const aiBone *bone = sourceMesh.mBones[boneIndex];
                    if (!bone)
                    {
                        continue;
                    }

                    const auto jointIt = boneNameToJointIndex.find(ToStdString(bone->mName));
                    if (jointIt == boneNameToJointIndex.end())
                    {
                        continue;
                    }

                    for (unsigned int weightIndex = 0; weightIndex < bone->mNumWeights; ++weightIndex)
                    {
                        const auto &weight = bone->mWeights[weightIndex];
                        if (weight.mVertexId >= sourceMesh.mNumVertices)
                        {
                            continue;
                        }

                        AddBoneWeight(asset.meshData.vertices[static_cast<size_t>(baseVertex) + weight.mVertexId], jointIt->second, weight.mWeight);
                    }
                }

                for (unsigned int vertexIndex = 0; vertexIndex < sourceMesh.mNumVertices; ++vertexIndex)
                {
                    NormalizeVertexWeights(asset.meshData.vertices[static_cast<size_t>(baseVertex) + vertexIndex]);
                }
            }

            for (unsigned int faceIndex = 0; faceIndex < sourceMesh.mNumFaces; ++faceIndex)
            {
                const aiFace &face = sourceMesh.mFaces[faceIndex];
                if (face.mNumIndices != 3)
                {
                    continue;
                }

                asset.meshData.indices.push_back(baseVertex + face.mIndices[0]);
                asset.meshData.indices.push_back(baseVertex + face.mIndices[1]);
                asset.meshData.indices.push_back(baseVertex + face.mIndices[2]);
            }

            const uint32_t indexCount = static_cast<uint32_t>(asset.meshData.indices.size()) - indexOffset;
            if (indexCount > 0)
            {
                asset.submeshes.push_back(render::Submesh{
                    .indexOffset = indexOffset,
                    .indexCount = indexCount,
                    .materialIndex = materialIndex,
                    .animatedNodeIndex = hasSkinning ? -1 : animatedNodeIndex,
                    .name = submeshName,
                });
            }
        }

        void AppendAssimpNodeMeshes(
            const aiScene &scene,
            const std::vector<AssimpNodeInfo> &nodes,
            const std::unordered_map<const aiNode *, int> &nodeToIndex,
            int nodeIndex,
            const std::unordered_set<int> &animatedNodeIndices,
            int activeAnimatedNodeIndex,
            const std::vector<unsigned int> &materialPrimaryUvChannels,
            const std::unordered_map<std::string, int> &boneNameToJointIndex,
            ImportedMeshSourceAsset &asset)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
            {
                return;
            }

            const auto &nodeInfo = nodes[static_cast<size_t>(nodeIndex)];
            const aiNode *node = nodeInfo.node;
            if (!node)
            {
                return;
            }

            const int animatedNodeIndex = animatedNodeIndices.find(nodeIndex) != animatedNodeIndices.end() ? nodeIndex : activeAnimatedNodeIndex;
            const glm::mat4 staticTransform = animatedNodeIndex >= 0
                                                  ? glm::inverse(nodes[static_cast<size_t>(animatedNodeIndex)].globalTransform) * nodeInfo.globalTransform
                                                  : nodeInfo.globalTransform;

            for (unsigned int meshSlot = 0; meshSlot < node->mNumMeshes; ++meshSlot)
            {
                const unsigned int meshIndex = node->mMeshes[meshSlot];
                if (meshIndex >= scene.mNumMeshes || !scene.mMeshes[meshIndex])
                {
                    continue;
                }

                const aiMesh &sourceMesh = *scene.mMeshes[meshIndex];
                const uint32_t materialIndex = sourceMesh.mMaterialIndex < asset.materials.size()
                                                   ? sourceMesh.mMaterialIndex
                                                   : static_cast<uint32_t>(asset.materials.empty() ? 0 : asset.materials.size() - 1);
                const unsigned int primaryUvChannel = materialIndex < materialPrimaryUvChannels.size() ? materialPrimaryUvChannels[materialIndex] : 0;
                const glm::mat4 meshTransform = sourceMesh.HasBones() ? glm::mat4(1.0f) : staticTransform;
                std::string submeshName = ToStdString(node->mName);
                if (submeshName.empty() && sourceMesh.mName.length > 0)
                {
                    submeshName = ToStdString(sourceMesh.mName);
                }
                AppendAssimpMesh(sourceMesh, materialIndex, primaryUvChannel, meshTransform, animatedNodeIndex, submeshName, boneNameToJointIndex, asset);
            }

            for (unsigned int childIndex = 0; childIndex < node->mNumChildren; ++childIndex)
            {
                const aiNode *child = node->mChildren[childIndex];
                const auto childIt = nodeToIndex.find(child);
                if (childIt != nodeToIndex.end())
                {
                    AppendAssimpNodeMeshes(scene, nodes, nodeToIndex, childIt->second, animatedNodeIndices, animatedNodeIndex, materialPrimaryUvChannels, boneNameToJointIndex, asset);
                }
            }
        }

        void AddAssimpVectorChannel(
            render::AnimationClip &clip,
            int nodeIndex,
            int sourceParentNodeIndex,
            int jointIndex,
            const std::string &targetName,
            const glm::mat4 &sourceLocalBindTransform,
            const glm::mat4 &sourceGlobalBindTransform,
            render::AnimationTargetPath path,
            const aiVectorKey *keys,
            unsigned int keyCount,
            double ticksPerSecond)
        {
            if (!keys || keyCount == 0 || ticksPerSecond <= 0.0)
            {
                return;
            }

            render::AnimationChannel channel;
            channel.nodeIndex = nodeIndex;
            channel.sourceParentNodeIndex = sourceParentNodeIndex;
            channel.jointIndex = jointIndex;
            channel.targetName = targetName;
            channel.sourceLocalBindTransform = sourceLocalBindTransform;
            channel.sourceGlobalBindTransform = sourceGlobalBindTransform;
            channel.hasSourceLocalBindTransform = true;
            channel.hasSourceGlobalBindTransform = true;
            channel.path = path;
            channel.interpolation = render::AnimationInterpolation::Linear;
            channel.times.reserve(keyCount);
            channel.values.reserve(keyCount);
            for (unsigned int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
            {
                const float time = static_cast<float>(keys[keyIndex].mTime / ticksPerSecond);
                channel.times.push_back(time);
                channel.values.push_back(glm::vec4(keys[keyIndex].mValue.x, keys[keyIndex].mValue.y, keys[keyIndex].mValue.z, 0.0f));
                clip.duration = std::max(clip.duration, time);
            }
            clip.channels.push_back(std::move(channel));
        }

        void AddAssimpRotationChannel(
            render::AnimationClip &clip,
            int nodeIndex,
            int sourceParentNodeIndex,
            int jointIndex,
            const std::string &targetName,
            const glm::mat4 &sourceLocalBindTransform,
            const glm::mat4 &sourceGlobalBindTransform,
            const aiQuatKey *keys,
            unsigned int keyCount,
            double ticksPerSecond)
        {
            if (!keys || keyCount == 0 || ticksPerSecond <= 0.0)
            {
                return;
            }

            render::AnimationChannel channel;
            channel.nodeIndex = nodeIndex;
            channel.sourceParentNodeIndex = sourceParentNodeIndex;
            channel.jointIndex = jointIndex;
            channel.targetName = targetName;
            channel.sourceLocalBindTransform = sourceLocalBindTransform;
            channel.sourceGlobalBindTransform = sourceGlobalBindTransform;
            channel.hasSourceLocalBindTransform = true;
            channel.hasSourceGlobalBindTransform = true;
            channel.path = render::AnimationTargetPath::Rotation;
            channel.interpolation = render::AnimationInterpolation::Linear;
            channel.times.reserve(keyCount);
            channel.values.reserve(keyCount);
            for (unsigned int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
            {
                const float time = static_cast<float>(keys[keyIndex].mTime / ticksPerSecond);
                channel.times.push_back(time);
                channel.values.push_back(glm::vec4(keys[keyIndex].mValue.x, keys[keyIndex].mValue.y, keys[keyIndex].mValue.z, keys[keyIndex].mValue.w));
                clip.duration = std::max(clip.duration, time);
            }
            clip.channels.push_back(std::move(channel));
        }

        std::vector<render::AnimationClip> ParseAssimpAnimations(
            const aiScene &scene,
            const std::vector<AssimpNodeInfo> &nodes,
            const std::unordered_map<std::string, int> &nameToNodeIndex,
            const std::unordered_map<std::string, int> &boneNameToJointIndex)
        {
            std::vector<render::AnimationClip> clips;
            clips.reserve(scene.mNumAnimations);
            for (unsigned int animationIndex = 0; animationIndex < scene.mNumAnimations; ++animationIndex)
            {
                const aiAnimation *animation = scene.mAnimations[animationIndex];
                if (!animation)
                {
                    continue;
                }

                const double ticksPerSecond = animation->mTicksPerSecond > 0.0 ? animation->mTicksPerSecond : 25.0;
                render::AnimationClip clip;
                clip.name = animation->mName.length > 0 ? ToStdString(animation->mName) : "Animation " + std::to_string(animationIndex);
                clip.duration = static_cast<float>(animation->mDuration / ticksPerSecond);

                for (unsigned int channelIndex = 0; channelIndex < animation->mNumChannels; ++channelIndex)
                {
                    const aiNodeAnim *sourceChannel = animation->mChannels[channelIndex];
                    if (!sourceChannel)
                    {
                        continue;
                    }

                    const std::string nodeName = ToStdString(sourceChannel->mNodeName);
                    const auto nodeIt = nameToNodeIndex.find(nodeName);
                    if (nodeIt == nameToNodeIndex.end())
                    {
                        continue;
                    }

                    const auto jointIt = boneNameToJointIndex.find(nodeName);
                    const int jointIndex = jointIt == boneNameToJointIndex.end() ? -1 : jointIt->second;
                    const glm::mat4 sourceLocalBindTransform = nodeIt->second >= 0 && nodeIt->second < static_cast<int>(nodes.size())
                                                                      ? nodes[static_cast<size_t>(nodeIt->second)].localTransform
                                                                      : glm::mat4(1.0f);
                    const glm::mat4 sourceGlobalBindTransform = nodeIt->second >= 0 && nodeIt->second < static_cast<int>(nodes.size())
                                                                       ? nodes[static_cast<size_t>(nodeIt->second)].globalTransform
                                                                       : sourceLocalBindTransform;
                    const int sourceParentNodeIndex = nodes[static_cast<size_t>(nodeIt->second)].parentNodeIndex;
                    AddAssimpVectorChannel(clip, nodeIt->second, sourceParentNodeIndex, jointIndex, nodeName, sourceLocalBindTransform, sourceGlobalBindTransform, render::AnimationTargetPath::Translation, sourceChannel->mPositionKeys, sourceChannel->mNumPositionKeys, ticksPerSecond);
                    AddAssimpRotationChannel(clip, nodeIt->second, sourceParentNodeIndex, jointIndex, nodeName, sourceLocalBindTransform, sourceGlobalBindTransform, sourceChannel->mRotationKeys, sourceChannel->mNumRotationKeys, ticksPerSecond);
                    AddAssimpVectorChannel(clip, nodeIt->second, sourceParentNodeIndex, jointIndex, nodeName, sourceLocalBindTransform, sourceGlobalBindTransform, render::AnimationTargetPath::Scale, sourceChannel->mScalingKeys, sourceChannel->mNumScalingKeys, ticksPerSecond);
                }

                clip.channelCount = static_cast<int>(clip.channels.size());
                clips.push_back(std::move(clip));
            }

            return clips;
        }

        ImportedMeshSourceAsset ParseAssimpMeshAsset(const std::string &filePath, const MeshCookOptions &cookOptions, MeshImportProfile *profile)
        {
            std::error_code fileError;
            const auto fileSize = std::filesystem::file_size(filePath, fileError);
            if (fileError)
            {
                throw std::runtime_error("Could not read FBX file size for '" + filePath + "': " + fileError.message());
            }
            if (fileSize == 0)
            {
                throw std::runtime_error("FBX file is empty: " + filePath);
            }

            Assimp::Importer importer;
            importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);
            unsigned int flags =
                aiProcess_Triangulate |
                aiProcess_FlipUVs |
                aiProcess_GlobalScale;
            if (cookOptions.assimpQualityPostProcess)
            {
                flags |= aiProcess_GenSmoothNormals |
                         aiProcess_CalcTangentSpace |
                         aiProcess_LimitBoneWeights |
                         aiProcess_ValidateDataStructure;
            }

            const auto readStart = ImportClock::now();
            const aiScene *scene = importer.ReadFile(filePath, flags);
            if (profile && profile->enabled)
            {
                profile->assimpReadMs = ElapsedMilliseconds(readStart);
                profile->loadMs = profile->assimpReadMs;
            }
            if (!scene)
            {
                const std::string assimpError = importer.GetErrorString();
                if (ToLower(assimpError).find("unexpected end of file") != std::string::npos)
                {
                    throw std::runtime_error("FBX parser reached an unexpected end of file while reading '" + filePath +
                                             "'. The file is likely incomplete, truncated, or not a valid FBX export. Try re-exporting the animation as binary FBX and import the new file.");
                }
                throw std::runtime_error(assimpError);
            }
            if (!scene->mRootNode)
            {
                throw std::runtime_error("FBX file does not contain a scene root.");
            }

            std::vector<AssimpNodeInfo> nodes;
            std::unordered_map<const aiNode *, int> nodeToIndex;
            std::unordered_map<std::string, int> nameToNodeIndex;
            CollectAssimpNodes(scene->mRootNode, -1, glm::mat4(1.0f), nodes, nodeToIndex, nameToNodeIndex);

            ImportedMeshSourceAsset asset;
            asset.animationNodes = BuildAssimpAnimationNodes(nodes);
            if (!nodes.empty()) asset.hierarchy.sceneRoots.push_back(0);
            asset.hierarchy.nodes.reserve(nodes.size());
            for (const auto &node : nodes)
                asset.hierarchy.nodes.push_back({node.name, node.parentNodeIndex, node.localTransform, node.globalTransform});
            asset.materials.reserve(scene->mNumMaterials + 1);
            std::vector<unsigned int> materialPrimaryUvChannels;
            materialPrimaryUvChannels.reserve(scene->mNumMaterials + 1);
            std::unordered_map<std::string, int> textureIndexByKey;
            const auto materialStart = ImportClock::now();
            for (unsigned int materialIndex = 0; materialIndex < scene->mNumMaterials; ++materialIndex)
            {
                unsigned int primaryUvChannel = 0;
                asset.materials.push_back(scene->mMaterials[materialIndex] ? ParseAssimpMaterial(*scene, *scene->mMaterials[materialIndex], filePath, textureIndexByKey, asset.textures, &primaryUvChannel) : ImportedMaterialData{});
                materialPrimaryUvChannels.push_back(primaryUvChannel);
            }
            asset.materials.push_back(ImportedMaterialData{});
            materialPrimaryUvChannels.push_back(0);
            if (profile && profile->enabled)
            {
                profile->assimpMaterialMs = ElapsedMilliseconds(materialStart);
                profile->materialStageMs = profile->assimpMaterialMs;
            }

            std::unordered_map<std::string, int> boneNameToJointIndex;
            const auto skeletonStart = ImportClock::now();
            asset.skeleton = BuildAssimpSkeleton(*scene, nodes, nameToNodeIndex, boneNameToJointIndex);
            if (profile && profile->enabled)
            {
                profile->assimpSkeletonMs = ElapsedMilliseconds(skeletonStart);
            }
            const auto animationStart = ImportClock::now();
            asset.animations = ParseAssimpAnimations(*scene, nodes, nameToNodeIndex, boneNameToJointIndex);
            if (profile && profile->enabled)
            {
                profile->assimpAnimationMs = ElapsedMilliseconds(animationStart);
            }

            const auto animatedNodeIndices = CollectAssimpAnimatedNodeIndices(*scene, nameToNodeIndex);
            const auto meshAssemblyStart = ImportClock::now();
            std::vector<AssimpMeshWorkItem> meshWorkItems;
            meshWorkItems.reserve(scene->mNumMeshes);
            CollectAssimpMeshWorkItems(*scene, nodes, nodeToIndex, 0, animatedNodeIndices, -1, materialPrimaryUvChannels, meshWorkItems);
            AssignAssimpMeshWorkItemStorage(meshWorkItems, asset);
            asset.hierarchy.bindings.reserve(meshWorkItems.size());
            for (const auto &item : meshWorkItems)
                asset.hierarchy.bindings.push_back({item.nodeIndex, static_cast<std::uint32_t>(item.slot),
                    item.transform, item.animatedNodeIndex, item.hasSkinning});

            std::vector<uint8_t> meshMissingNormalFallbacks(meshWorkItems.size(), 0);
            auto writeMesh = [&](const AssimpMeshWorkItem &workItem)
            {
                bool requiresMissingNormalFallback = false;
                WriteAssimpMesh(workItem, boneNameToJointIndex, asset.meshData, requiresMissingNormalFallback);
                meshMissingNormalFallbacks[workItem.slot] = requiresMissingNormalFallback ? 1u : 0u;
            };

            if (meshWorkItems.size() > 1)
            {
                std::for_each(std::execution::par, meshWorkItems.begin(), meshWorkItems.end(), writeMesh);
            }
            else
            {
                for (const auto &workItem : meshWorkItems)
                {
                    writeMesh(workItem);
                }
            }

            for (const uint8_t requiresMissingNormalFallback : meshMissingNormalFallbacks)
            {
                asset.requiresMissingNormalFallback = asset.requiresMissingNormalFallback || requiresMissingNormalFallback != 0;
            }
            if (profile && profile->enabled)
            {
                profile->assimpMeshAssemblyMs = ElapsedMilliseconds(meshAssemblyStart);
                profile->sceneTraversalMs = profile->assimpMeshAssemblyMs;
            }

            if (cookOptions.vegetationLods) ApplyVegetationMaterialDefaults(asset.materials);
            if (asset.meshData.vertices.empty() || asset.meshData.indices.empty())
            {
                return asset;
            }

            const auto missingNormalsStart = ImportClock::now();
            FinalizeMissingNormals(asset.meshData, asset.requiresMissingNormalFallback);
            if (profile && profile->enabled)
            {
                profile->missingNormalsMs = ElapsedMilliseconds(missingNormalsStart);
            }
            GenerateMissingTangents(asset.meshData);
            ApplyCookTriangleBudget(asset.meshData, asset.submeshes, asset.materials, cookOptions);
            ApplyGeneratedLightmapUvs(asset, cookOptions);
            const auto optimizeStart = ImportClock::now();
            OptimizeMeshData(asset.meshData, asset.submeshes, cookOptions.optimizeVertexCache, cookOptions.optimizeOverdraw, profile);
            if (profile && profile->enabled)
            {
                profile->optimizeMs = ElapsedMilliseconds(optimizeStart);
            }
            GenerateSubmeshLods(asset.meshData, asset.submeshes, cookOptions.generateLods,
                                cookOptions.vegetationLods ? LodProfile::Vegetation : LodProfile::Standard,
                                SubmeshSurfaces(asset.submeshes, asset.materials));
            OptimizeGeneratedLodRanges(asset.meshData, asset.submeshes, cookOptions.optimizeVertexCache, cookOptions.optimizeOverdraw);
            DeduplicateImportedMaterials(asset);
            return asset;
        }

        ImportedMeshSourceAsset ParseMeshAsset(const std::string &filePath, const MeshCookOptions &cookOptions, bool useLegacyCache = true)
        {
            const auto importStart = ImportClock::now();
            auto logProgress = [&](std::string_view stage)
            {
                std::clog << "[Mesh import] " << stage << " (" << ElapsedMilliseconds(importStart)
                          << " ms): " << filePath << std::endl;
            };

            logProgress("Starting");
            if (auto packaged = useLegacyCache ? TryLoadPackagedMeshAsset(filePath, cookOptions) : std::nullopt)
            {
                logProgress("Loaded cooked game import; finished");
                return std::move(*packaged);
            }
            // Native import libraries require a real source file. Packed direct
            // model references (including embedded GLBs) are materialized lazily.
            if (PlutoGE::content::IsMounted(filePath))
            {
                std::string error;
                if (!PlutoGE::content::Materialize(filePath, &error))
                    throw std::runtime_error("Cannot read packed model: " + error);
            }
            if (!MeshImporter().SupportsFileType(filePath))
            {
                throw std::runtime_error("Unsupported mesh format. Use glTF 2.0 (.glb or .gltf) or FBX (.fbx).");
            }

            if (auto cookedAsset = useLegacyCache ? TryLoadCookedMeshAsset(filePath, cookOptions) : std::nullopt)
            {
                logProgress("Loaded cooked cache; finished");
                return std::move(*cookedAsset);
            }

            const auto extension = ToLower(std::filesystem::path(filePath).extension().string());
            if (extension == ".fbx")
            {
                logProgress("Reading FBX with Assimp");
                MeshImportProfile profile;
                profile.enabled = IsMeshImportProfilingEnabled();
                profile.filePath = filePath;

                auto asset = ParseAssimpMeshAsset(filePath, cookOptions, &profile);
                logProgress("FBX parsed; writing cooked cache");
                for (const auto &texture : asset.textures)
                    if (!texture.sourcePath.empty()) asset.sourceDependencies.push_back(texture.sourcePath);
                if (useLegacyCache) StoreCookedMeshAsset(filePath, cookOptions, asset);
                logProgress("Finished");
                return asset;
            }

            MeshImportProfile profile;
            profile.enabled = IsMeshImportProfilingEnabled();
            profile.filePath = filePath;

            tinygltf::TinyGLTF loader;
            loader.SetImageLoader(LoadMeshImportImageData, nullptr);
            tinygltf::Model model;
            std::string warnings;
            std::string errors;

            const auto loadStart = ImportClock::now();
            logProgress("Reading and decoding glTF/GLB");
            const bool loaded = extension == ".glb"
                                    ? loader.LoadBinaryFromFile(&model, &errors, &warnings, filePath)
                                    : loader.LoadASCIIFromFile(&model, &errors, &warnings, filePath);
            profile.loadMs = ElapsedMilliseconds(loadStart);

            if (!warnings.empty())
            {
                std::cerr << "Mesh import warning for '" << filePath << "': " << warnings << std::endl;
            }

            if (!loaded)
            {
                throw std::runtime_error(errors.empty() ? "Failed to load glTF mesh." : errors);
            }

            logProgress("GLB decoded; parsing skeleton and animations");
            std::vector<glm::mat4> nodeGlobals;
            std::vector<int> nodeParents;
            std::vector<ImportedModelNode> sourceNodes(model.nodes.size());
            for (std::size_t index = 0; index < model.nodes.size(); ++index)
            {
                sourceNodes[index].name = model.nodes[index].name;
                sourceNodes[index].localTransform = ComposeNodeTransform(model.nodes[index]);
                for (const int child : model.nodes[index].children)
                {
                    if (child < 0 || child >= static_cast<int>(sourceNodes.size()) || sourceNodes[child].parentNodeIndex != -1)
                        throw std::runtime_error("glTF hierarchy contains an invalid or multiply-parented child.");
                    sourceNodes[child].parentNodeIndex = static_cast<int>(index);
                }
            }
            ImportedModelHierarchy sourceHierarchy;
            std::string hierarchyError;
            if (!BuildImportedModelHierarchy(std::move(sourceNodes), sourceHierarchy, &hierarchyError))
                throw std::runtime_error(hierarchyError);
            if (!model.scenes.empty())
            {
                const int selectedScene = model.defaultScene >= 0 ? model.defaultScene : 0;
                if (selectedScene >= static_cast<int>(model.scenes.size())) throw std::runtime_error("Invalid glTF default scene.");
                sourceHierarchy.sceneRoots = model.scenes[selectedScene].nodes;
                for (const int root : sourceHierarchy.sceneRoots)
                    if (root < 0 || root >= static_cast<int>(sourceHierarchy.nodes.size())) throw std::runtime_error("Invalid glTF scene root.");
            }
            ComputeNodeGlobals(model, nodeGlobals, nodeParents);

            ImportedMeshSourceAsset parsedMeshAsset;
            parsedMeshAsset.hierarchy = std::move(sourceHierarchy);

            for (const auto &buffer : model.buffers)
            {
                tinygltf::Image external;
                external.uri = buffer.uri;
                const auto dependency = ResolveImageSourcePath(filePath, external);
                if (!dependency.empty()) parsedMeshAsset.sourceDependencies.push_back(dependency);
            }
            parsedMeshAsset.skeleton = ParseSkeleton(model, FindPrimarySkinIndex(model), nodeGlobals, nodeParents);
            parsedMeshAsset.animationNodes = ParseAnimationNodes(model, nodeParents);
            parsedMeshAsset.animations = ParseAnimations(model, parsedMeshAsset.skeleton, nodeGlobals, nodeParents);

            logProgress("Skeleton and animations parsed; importing textures and materials");
            const auto textureStageStart = ImportClock::now();
            parsedMeshAsset.textures.resize(model.images.size());
            for (size_t imageIndex = 0; imageIndex < model.images.size(); ++imageIndex)
            {
                auto &image = model.images[imageIndex];
                auto &importedTexture = parsedMeshAsset.textures[imageIndex];
                importedTexture.baseCacheKey = BuildImageCacheKey(filePath, static_cast<int>(imageIndex));
                importedTexture.cacheKey = BuildImportedTextureCacheKey(importedTexture.baseCacheKey, ImportedTextureColorSpace::Unknown);
                importedTexture.sourcePath = ResolveImageSourcePath(filePath, image);
                importedTexture.name = !image.name.empty() || importedTexture.sourcePath.empty()
                                           ? image.name
                                           : std::filesystem::u8path(importedTexture.sourcePath).stem().string();
                importedTexture.colorSpace = ImportedTextureColorSpace::Unknown;
                importedTexture.width = image.width;
                importedTexture.height = image.height;
                importedTexture.channels = image.component;
                importedTexture.pixels = std::move(image.image);
            }
            profile.textureStageMs = ElapsedMilliseconds(textureStageStart);

            const auto materialStageStart = ImportClock::now();
            std::vector<std::optional<bool>> metallicChannelCache(model.images.size());
            std::unordered_map<std::string, int> textureVariantByCacheKey;
            parsedMeshAsset.materials.reserve(model.materials.size() + 1);
            std::vector<int> primaryUvSetByMaterial;
            primaryUvSetByMaterial.reserve(model.materials.size() + 1);
            for (const auto &material : model.materials)
            {
                primaryUvSetByMaterial.push_back(SelectGltfPrimaryUvSet(material));
                parsedMeshAsset.materials.push_back(ParseMaterial(
                    model,
                    material,
                    primaryUvSetByMaterial.back(),
                    filePath,
                    parsedMeshAsset.textures,
                    textureVariantByCacheKey,
                    metallicChannelCache,
                    &profile));
            }
            profile.materialStageMs = ElapsedMilliseconds(materialStageStart);

            const uint32_t defaultMaterialIndex = static_cast<uint32_t>(parsedMeshAsset.materials.size());
            parsedMeshAsset.materials.push_back(ImportedMaterialData{});
            primaryUvSetByMaterial.push_back(0);

            logProgress("Textures and materials imported; assembling mesh geometry");
            std::unordered_set<int> visitedNodes;
            const auto animatedNodeIndices = CollectAnimatedNodeIndices(model);
            const auto sceneTraversalStart = ImportClock::now();
            std::vector<PrimitiveWorkItem> primitiveWorkItems;

            if (!model.scenes.empty())
            {
                const int defaultSceneIndex = model.defaultScene >= 0 ? model.defaultScene : 0;
                const auto &scene = model.scenes[defaultSceneIndex];
                for (const int nodeIndex : scene.nodes)
                {
                    CollectPrimitiveWorkItems(model, nodeIndex, glm::mat4(1.0f), defaultMaterialIndex, primaryUvSetByMaterial, animatedNodeIndices, nodeGlobals, -1, visitedNodes, primitiveWorkItems);
                }
            }
            else
            {
                for (int nodeIndex = 0; nodeIndex < static_cast<int>(model.nodes.size()); ++nodeIndex)
                {
                    CollectPrimitiveWorkItems(model, nodeIndex, glm::mat4(1.0f), defaultMaterialIndex, primaryUvSetByMaterial, animatedNodeIndices, nodeGlobals, -1, visitedNodes, primitiveWorkItems);
                }
            }

            AssignPrimitiveWorkItemStorage(primitiveWorkItems, parsedMeshAsset);
            parsedMeshAsset.hierarchy.bindings.reserve(primitiveWorkItems.size());
            for (const auto &item : primitiveWorkItems)
                parsedMeshAsset.hierarchy.bindings.push_back({item.nodeIndex, static_cast<std::uint32_t>(item.slot),
                    item.worldTransform, item.animatedNodeIndex, item.jointsView.has_value() && item.weightsView.has_value()});

            std::vector<double> primitiveVertexAssemblyTimes(primitiveWorkItems.size(), 0.0);
            std::vector<double> primitiveIndexAssemblyTimes(primitiveWorkItems.size(), 0.0);
            std::vector<uint8_t> primitiveMissingNormalFallbacks(primitiveWorkItems.size(), 0);

            auto writePrimitive = [&](const PrimitiveWorkItem &workItem)
            {
                bool requiresMissingNormalFallback = false;
                double vertexAssemblyMs = 0.0;
                double indexAssemblyMs = 0.0;
                WritePrimitive(workItem, parsedMeshAsset.meshData, requiresMissingNormalFallback, vertexAssemblyMs, indexAssemblyMs);
                primitiveVertexAssemblyTimes[workItem.slot] = vertexAssemblyMs;
                primitiveIndexAssemblyTimes[workItem.slot] = indexAssemblyMs;
                primitiveMissingNormalFallbacks[workItem.slot] = requiresMissingNormalFallback ? 1u : 0u;
            };

            if (primitiveWorkItems.size() > 1)
            {
                std::for_each(std::execution::par, primitiveWorkItems.begin(), primitiveWorkItems.end(), writePrimitive);
            }
            else
            {
                for (const auto &workItem : primitiveWorkItems)
                {
                    writePrimitive(workItem);
                }
            }

            for (size_t index = 0; index < primitiveWorkItems.size(); ++index)
            {
                profile.sceneVertexAssemblyMs += primitiveVertexAssemblyTimes[index];
                profile.sceneIndexAssemblyMs += primitiveIndexAssemblyTimes[index];
                parsedMeshAsset.requiresMissingNormalFallback = parsedMeshAsset.requiresMissingNormalFallback || primitiveMissingNormalFallbacks[index] != 0;
            }

            profile.sceneTraversalMs = ElapsedMilliseconds(sceneTraversalStart);

            if (cookOptions.vegetationLods) ApplyVegetationMaterialDefaults(parsedMeshAsset.materials);
            if (parsedMeshAsset.meshData.vertices.empty() || parsedMeshAsset.meshData.indices.empty())
            {
                throw std::runtime_error("No triangle mesh data was found in the glTF file.");
            }

            const auto missingNormalsStart = ImportClock::now();
            FinalizeMissingNormals(parsedMeshAsset.meshData, parsedMeshAsset.requiresMissingNormalFallback);
            profile.missingNormalsMs = ElapsedMilliseconds(missingNormalsStart);

            profile.submeshMergeMs = 0.0;

            logProgress("Mesh assembled; generating LODs and optimizing");
            const auto optimizeStart = ImportClock::now();
            GenerateMissingTangents(parsedMeshAsset.meshData);
            ApplyCookTriangleBudget(parsedMeshAsset.meshData, parsedMeshAsset.submeshes, parsedMeshAsset.materials, cookOptions);
            ApplyGeneratedLightmapUvs(parsedMeshAsset, cookOptions);
            OptimizeMeshData(parsedMeshAsset.meshData, parsedMeshAsset.submeshes, cookOptions.optimizeVertexCache, cookOptions.optimizeOverdraw, &profile);
            GenerateSubmeshLods(parsedMeshAsset.meshData, parsedMeshAsset.submeshes, cookOptions.generateLods,
                                cookOptions.vegetationLods ? LodProfile::Vegetation : LodProfile::Standard,
                                SubmeshSurfaces(parsedMeshAsset.submeshes, parsedMeshAsset.materials));
            OptimizeGeneratedLodRanges(parsedMeshAsset.meshData, parsedMeshAsset.submeshes, cookOptions.optimizeVertexCache, cookOptions.optimizeOverdraw);
            DeduplicateImportedMaterials(parsedMeshAsset);
            profile.optimizeMs = ElapsedMilliseconds(optimizeStart);
            logProgress("Mesh optimized; writing cooked cache");
            for (const auto &texture : parsedMeshAsset.textures)
                if (!texture.sourcePath.empty()) parsedMeshAsset.sourceDependencies.push_back(texture.sourcePath);
            if (useLegacyCache) StoreCookedMeshAsset(filePath, cookOptions, parsedMeshAsset);
            logProgress("Finished");
            return parsedMeshAsset;
        }

        ImportedMeshSourceAsset ParseMeshAsset(const std::string &filePath)
        {
            return ParseMeshAsset(filePath, ResolveMeshCookOptions());
        }
    }

    bool MeshImporter::SupportsFileType(std::string_view filePath) const
    {
        const std::string extension = ToLower(std::filesystem::path(filePath).extension().string());
        return extension == ".glb" || extension == ".gltf" || extension == ".fbx";
    }

    ImportedMeshSourceAsset MeshImporter::ImportMeshSourceAsset(const std::string &filePath, const MeshImportOptions &options,
                                                                         MeshSourceCachePolicy cachePolicy) const
    {
        return ParseMeshAsset(filePath, ResolveMeshCookOptions(options), cachePolicy == MeshSourceCachePolicy::UseLegacyCache);
    }

    void MeshImporter::BuildMeshLods(render::MeshData &data, std::vector<render::Submesh> &submeshes)
    {
        for (const auto &submesh : submeshes)
        {
            if (submesh.indexOffset > data.indices.size() || submesh.indexCount > data.indices.size() - submesh.indexOffset)
                throw std::invalid_argument("LOD source range is outside the index buffer");
            for (size_t i = submesh.indexOffset; i < size_t(submesh.indexOffset) + submesh.indexCount; ++i)
                if (data.indices[i] >= data.vertices.size())
                    throw std::invalid_argument("LOD source index is outside the vertex buffer");
        }
        GenerateSubmeshLods(data, submeshes, true);
        OptimizeGeneratedLodRanges(data, submeshes, true, false);
    }

    ImportedMeshAsset MeshImporter::GenerateMeshLods(const std::string &filePath, const MeshImportOptions &options)
    {
        MeshImportOptions requested = options;
        requested.generateLods = true;
        return ImportMeshAsset(filePath, requested);
    }

    ImportedMeshAsset MeshImporter::FinalizeImportedMeshAsset(const std::string &filePath, ImportedMeshSourceAsset meshSourceAsset, const MeshImportOptions &options)
    {
        // Meshes and animation arrays are borrowed by scenes and prefab templates.
        // Keep them alive until this importer is destroyed, including superseded
        // generations. A fixed-size retirement queue leaves dangling scene pointers.
        const auto normalizedPath = NormalizePath(filePath);
        const auto cookOptions = ResolveMeshCookOptions(options);
        const auto cacheKey = normalizedPath + "|" + cookOptions.CacheKey();
        const auto cachedMesh = m_meshCache.find(cacheKey);
        if (cachedMesh != m_meshCache.end())
        {
            auto retiredNode = m_meshCache.extract(cachedMesh);
            m_retiredMeshCache.push_back(std::move(retiredNode));
        }
        CachedImportedMeshAsset cachedImportedMeshAsset;
        const bool hasMeshGeometry = !meshSourceAsset.meshData.vertices.empty() && !meshSourceAsset.meshData.indices.empty();
        if (hasMeshGeometry)
        {
            render::MeshConfig meshConfig;
            meshConfig.data = std::move(meshSourceAsset.meshData);
            meshConfig.submeshes = std::move(meshSourceAsset.submeshes);
            meshConfig.hasLightmapUvs = meshSourceAsset.hasLightmapUvs;
            meshConfig.skeleton = std::move(meshSourceAsset.skeleton);
            meshConfig.animationNodes = std::move(meshSourceAsset.animationNodes);
            meshConfig.animations = meshSourceAsset.animations;
            cachedImportedMeshAsset.mesh = std::unique_ptr<render::Mesh>(render::Mesh::FromConfig(std::move(meshConfig)));
        }
        cachedImportedMeshAsset.materials = std::move(meshSourceAsset.materials);
        cachedImportedMeshAsset.textures = std::move(meshSourceAsset.textures);
        cachedImportedMeshAsset.animations = std::move(meshSourceAsset.animations);
        if (const auto sourceStamp = ReadMeshSourceStamp(normalizedPath))
        {
            cachedImportedMeshAsset.sourceFileSize = sourceStamp->fileSize;
            cachedImportedMeshAsset.sourceWriteTime = sourceStamp->writeTime;
        }
        cachedImportedMeshAsset.importFlags = cookOptions.ToFlags();
        auto [iterator, inserted] = m_meshCache.emplace(cacheKey, std::move(cachedImportedMeshAsset));
        return iterator->second.ToImportedMeshAsset();
    }

    ImportedMeshAsset MeshImporter::ImportMeshAsset(const std::string &filePath, const MeshImportOptions &options)
    {
        const auto normalizedPath = NormalizePath(filePath);
        const auto cookOptions = ResolveMeshCookOptions(options);
        const auto cacheKey = normalizedPath + "|" + cookOptions.CacheKey();
        const auto cachedMesh = m_meshCache.find(cacheKey);
        if (cachedMesh != m_meshCache.end())
        {
            const auto sourceStamp = ReadMeshSourceStamp(normalizedPath);
            if (sourceStamp &&
                cachedMesh->second.sourceFileSize == sourceStamp->fileSize &&
                cachedMesh->second.sourceWriteTime == sourceStamp->writeTime &&
                cachedMesh->second.importFlags == cookOptions.ToFlags())
            {
                return cachedMesh->second.ToImportedMeshAsset();
            }

            auto retiredNode = m_meshCache.extract(cachedMesh);
            m_retiredMeshCache.push_back(std::move(retiredNode));
        }

        try
        {
            auto source = platform::LoadingWork::Prepare([normalizedPath, cookOptions]
            {
                return ParseMeshAsset(normalizedPath, cookOptions);
            });
            platform::LoadingWork::Checkpoint();
            return FinalizeImportedMeshAsset(normalizedPath, std::move(source), options);
        }
        catch (const std::exception &exception)
        {
            std::cerr << "Failed to import mesh '" << filePath << "': " << exception.what() << std::endl;
            return {};
        }
    }

    std::filesystem::path PackagedMeshPath(const std::filesystem::path &contentRoot, std::string_view relativeSource,
                                           const MeshImportOptions &options)
    {
        return PackagedMeshFile(contentRoot, relativeSource, PackagedCookOptions(options));
    }

    bool CookPackagedMesh(const std::filesystem::path &source, const std::filesystem::path &contentRoot,
                          std::string_view relativeSource, const MeshImportOptions &options, std::string *error)
    {
        try
        {
            const auto cookOptions = PackagedCookOptions(options);
            // Not through the editor cache: its key is this machine's path and time, and the game's is the content's.
            auto asset = ParseMeshAsset(source.string(), cookOptions, false);
            RebasePaths(asset, NormalizePath(contentRoot.string()), kContentRootToken);
            const auto path = PackagedMeshFile(contentRoot, relativeSource, cookOptions);
            std::filesystem::create_directories(path.parent_path());
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            WritePod(output, kPackagedMeshMagic);
            WritePod(output, kCookedMeshCacheVersion);
            WriteString(output, PackagedSourceIdentity(relativeSource));
            WritePod(output, cookOptions.ToFlags());
            WriteCookedMeshAsset(output, asset);
            output.close();
            if (!output)
                throw std::runtime_error("cannot write " + path.string());
            if (error) error->clear();
            return true;
        }
        catch (const std::exception &exception)
        {
            if (error) *error = "Cannot cook model '" + std::string(relativeSource) + "': " + exception.what();
            return false;
        }
    }

    std::vector<MeshImportOptions> CachedMeshImportVariants(const std::filesystem::path &source)
    {
        std::vector<MeshImportOptions> variants;
        // The editor keys its cache by the path as it spelled it: usually the file's true spelling, which canonical
        // gives (drive letter and directory case), but possibly another (an 8.3 short name). Both are tried.
        std::vector<std::string> prefixes{std::to_string(HashCacheKey(NormalizePath(source.string()))) + "-"};
        std::error_code canonicalError;
        if (const auto canonical = std::filesystem::canonical(source, canonicalError); !canonicalError)
            if (auto prefix = std::to_string(HashCacheKey(NormalizePath(canonical.string()))) + "-"; prefix != prefixes.front())
                prefixes.push_back(std::move(prefix));
        std::error_code error;
        for (std::filesystem::directory_iterator it(std::filesystem::path(NormalizePath(source.string())).parent_path() / ".plutoge-cache" / "meshes", error), end;
             !error && it != end; it.increment(error))
        {
            const auto name = it->path().filename().string();
            const auto prefix = std::find_if(prefixes.begin(), prefixes.end(), [&](const auto &candidate) { return name.starts_with(candidate); });
            if (prefix == prefixes.end() || it->path().extension() != ".pmesh")
                continue;
            // "<flags>[-b<budget>].pmesh" (MeshCookOptions::CacheKey).
            const auto key = name.substr(prefix->size(), name.size() - prefix->size() - 6);
            char *flagsEnd = nullptr;
            const auto flags = static_cast<uint32_t>(std::strtoul(key.c_str(), &flagsEnd, 10));
            if (flagsEnd == key.c_str())
                continue;
            // Developer environment flags (Assimp post-processing, tangents) are never a game's options.
            if (flags & (4u | 8u))
                continue;
            MeshImportOptions options;
            options.generateLods = (flags & 1u) != 0;
            options.optimizeOverdraw = (flags & 2u) != 0;
            options.optimizeVertexCache = (flags & 16u) != 0;
            options.vegetationLods = (flags & 32u) != 0;
            options.generateLightmapUvs = (flags & 64u) != 0;
            if (const auto budget = std::string_view(flagsEnd); budget.starts_with("-b"))
                options.triangleBudget = static_cast<uint32_t>(std::strtoul(budget.data() + 2, nullptr, 10));
            variants.push_back(options);
        }
        return variants;
    }
}
