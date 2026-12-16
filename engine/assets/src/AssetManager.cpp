#include "PlutoGE/assets/AssetPathPolicy.h"
#include <unordered_set>
#include <cmath>
#include <functional>
#include "PlutoGE/platform/ContentPack.h"
#include <PlutoGE/assets/AssetManager.h>
#include "PlutoGE/platform/FilesystemPaths.h"
#include <PlutoGE/assets/ModelAsset.h>
#include "PlutoGE/assets/AssetCatalogSerialization.h"
#include "PlutoGE/assets/MaterialAssetSerialization.h"
#include "PlutoGE/assets/AnimationGraphSerialization.h"
#include <PlutoGE/render/Mesh.h>
#include <PlutoGE/render/Texture.h>
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/core/CpuTrace.h"
#include <PlutoGE/render/Material.h>
#include <PlutoGE/render/ShaderGraph.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

#include <glm/gtc/type_ptr.hpp>

namespace PlutoGE::assets
{
    struct AssetManager::OwnedResources
    {
        AssetManager *sharedAssets = nullptr;
        std::string sourceAssetId;
        render::TextureManager textureReader{true};
        std::vector<std::unique_ptr<render::Mesh>> meshes;
        std::vector<std::unique_ptr<render::Material>> materials;
        std::vector<std::weak_ptr<render::Material>> instanceMaterials;
        std::unordered_map<std::string, std::string> aliases;
    };

    AssetManager::AssetManager(ResourceLifetime lifetime, AssetManager *sharedAssets, std::string retainedSourceAssetId)
        : m_ownedResources(lifetime == ResourceLifetime::Scoped ? std::make_unique<OwnedResources>() : nullptr)
    {
        if (sharedAssets && (!m_ownedResources || retainedSourceAssetId.empty() || sharedAssets->m_ownedResources))
            throw std::invalid_argument("Shared assets require a scoped source reader and an application reader.");
        if (m_ownedResources)
        {
            m_ownedResources->sharedAssets = sharedAssets;
            m_ownedResources->sourceAssetId = std::move(retainedSourceAssetId);
            if (sharedAssets) sharedAssets->m_scopedReaders.insert(this);
        }
    }
    AssetManager::~AssetManager()
    {
        if (m_ownedResources && m_ownedResources->sharedAssets)
            m_ownedResources->sharedAssets->m_scopedReaders.erase(this);
        for (auto *reader : m_scopedReaders) reader->m_ownedResources->sharedAssets = nullptr;
    }

    namespace
    {
        std::string RetainedRouteKey(const std::string &reference)
        {
            auto result = std::filesystem::path(reference).lexically_normal().generic_string();
#ifdef _WIN32
            for (auto &value : result) if (value >= 'A' && value <= 'Z') value += 'a' - 'A';
#endif
            return result;
        }
        bool IsRetainedRoute(const std::string &reference)
        {
            const auto key = RetainedRouteKey(reference);
            return key.find(".pluto-generations/") != std::string::npos;
        }
    }

    void AssetManager::RebuildRetainedAliases()
    {
        if (!m_ownedResources) return;
        auto &aliases = m_ownedResources->aliases;
        aliases.clear();
        if (!m_catalog || m_ownedResources->sourceAssetId.empty()) return;
        const std::string prefix = "project://.pluto-generations/";
        const auto add = [&](const std::string &alias, const std::string &location)
        {
            auto [entry, inserted] = aliases.emplace(RetainedRouteKey(alias), location);
            if (!inserted && entry->second != location) entry->second.clear();
        };
        for (const auto &object : m_catalog->GetObjects())
        {
            if (object.identity.assetId != m_ownedResources->sourceAssetId || !object.location.starts_with(prefix)) continue;
            const auto suffix = object.location.substr(prefix.size());
            const auto slash = suffix.find('/');
            if (slash != 64 || !std::all_of(suffix.begin(), suffix.begin() + 64,
                    [](char value) { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); })) continue;
            const auto tail = suffix.substr(slash + 1);
            const auto relative = std::filesystem::path(tail);
            if (tail.empty() || relative.has_root_path() || relative.lexically_normal().generic_string() != tail ||
                std::any_of(relative.begin(), relative.end(), [](const auto &part) { return part == ".."; })) continue;
            add("project://" + tail, object.location);
            add(tail, object.location);
            add((std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory / relative).string(), object.location);
        }
    }

    const std::string *AssetManager::FindRetainedAlias(const std::string &reference) const
    {
        if (!m_ownedResources) return nullptr;
        const auto found = m_ownedResources->aliases.find(RetainedRouteKey(reference));
        return found == m_ownedResources->aliases.end() ? nullptr : &found->second;
    }

    bool AssetManager::IsUnresolvedRetainedReference(const std::string &reference) const
    {
        if (!m_ownedResources || reference.empty() || Project::IsEngineAssetReference(reference)) return false;
        if (const auto *alias = FindRetainedAlias(reference)) return alias->empty();
        AssetReference identity;
        if (ParseAssetReference(reference, identity))
            return identity.assetId == m_ownedResources->sourceAssetId &&
                (!m_catalog || !m_catalog->Find(identity) || identity.localObjectId == 0);
        if (m_storage && (m_storage->Find(reference) || m_storage->FindReferenceByPath(std::filesystem::path(reference)))) return false;
        if (IsRetainedRoute(reference)) return true;
        const auto *shared = m_ownedResources->sharedAssets;
        if (!shared || shared->GetProjectRootDirectory() != m_projectRootDirectory ||
                shared->GetProjectAssetDirectory() != m_projectAssetDirectory) return false;
        const auto currentReference = reference.find("://") == std::string::npos && !std::filesystem::path(reference).is_absolute()
            ? std::string(Project::kProjectAssetScheme) + std::filesystem::path(reference).generic_string() : reference;
        const auto current = shared->PersistAssetPath(currentReference);
        if (ParseAssetReference(current, identity) && identity.assetId == m_ownedResources->sourceAssetId) return true;
        if (!shared->m_catalog) return false;
        const auto location = Project::IsProjectAssetReference(current) || std::filesystem::path(current).is_absolute() ? current :
            std::string(Project::kProjectAssetScheme) + std::filesystem::path(current).generic_string();
        const auto key = RetainedRouteKey(location);
        const auto physical = RetainedRouteKey(shared->ResolveAssetPath(currentReference));
        for (const auto &object : shared->m_catalog->GetObjects())
            if (object.identity.assetId == m_ownedResources->sourceAssetId &&
                (RetainedRouteKey(object.location) == key || RetainedRouteKey(shared->ResolveAssetPath(object.location)) == physical)) return true;
        return false;
    }

    bool AssetManager::UsesSharedAssets(const std::string &reference) const
    {
        if (!m_ownedResources || !m_ownedResources->sharedAssets) return false;
        if (m_ownedResources->sharedAssets->GetProjectRootDirectory() != m_projectRootDirectory ||
            m_ownedResources->sharedAssets->GetProjectAssetDirectory() != m_projectAssetDirectory) return false;
        if (FindRetainedAlias(reference) || IsUnresolvedRetainedReference(reference)) return false;
        AssetReference identity;
        if (ParseAssetReference(reference, identity)) return identity.assetId != m_ownedResources->sourceAssetId;
        auto location = reference;
        if (m_storage)
            if (const auto stored = m_storage->FindReferenceByPath(std::filesystem::path(reference))) location = *stored;
        if (m_catalog)
            if (const auto found = m_catalog->FindIdentityByLocation(location)) return found->assetId != m_ownedResources->sourceAssetId;
        // Unrecognized retained routes must fail privately, never resolve against
        // another generation through the application reader.
        return location.find(".pluto-generations/") == std::string::npos &&
            location.find(".pluto-generations\\") == std::string::npos;
    }

    render::Texture *AssetManager::LoadTextureResource(const char *path)
    { return LoadTextureResource(path, render::TextureColorSpace::Linear); }

    void AssetManager::PrefetchTextures(std::span<const std::string> paths)
    {
        // The same reader LoadTextureResource will load each one through.
        std::vector<std::string> own;
        for (const auto &path : paths)
        {
            if (path.empty()) continue;
            if (UsesSharedAssets(path)) m_ownedResources->sharedAssets->PrefetchTextures(std::span(&path, 1));
            else own.push_back(path);
        }
        if (own.empty()) return;
        if (m_ownedResources) m_ownedResources->textureReader.PrefetchTextureFiles(own);
        else core::Engine::GetInstance().GetTextureManager().PrefetchTextureFiles(own);
    }

    void AssetManager::PrefetchMaterialTextures(std::string_view materialText)
    {
        std::vector<std::string> paths;
        std::size_t begin = 0;
        while (begin < materialText.size())
        {
            auto end = materialText.find('\n', begin);
            if (end == std::string_view::npos) end = materialText.size();
            auto line = materialText.substr(begin, end - begin);
            begin = end + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            const auto delimiter = line.find('=');
            if (delimiter == std::string_view::npos || delimiter + 1 == line.size()) continue;
            if (!render::FindMaterialTextureSlotByAssetKey(line.substr(0, delimiter))) continue;
            if (auto path = ResolveMaterialTexturePath(std::string(line.substr(delimiter + 1))); !path.empty())
                paths.push_back(std::move(path));
        }
        PrefetchTextures(paths);
    }

    render::Texture *AssetManager::LoadTextureResource(const char *path, render::TextureColorSpace colorSpace)
    {
        if (!path || !*path) return nullptr;
        const core::CpuScope scope("Texture load");
        if (UsesSharedAssets(path)) return m_ownedResources->sharedAssets->LoadTextureResource(path, colorSpace);
        return m_ownedResources ? m_ownedResources->textureReader.LoadTextureFromFile(path, colorSpace)
                                : render::Texture::LoadFromFile(path, colorSpace);
    }

    std::string AssetManager::GetStableAssetId(const std::string &assetReference) const
    {
        if (!Project::IsProjectAssetReference(assetReference) || m_projectRootDirectory.empty())
        {
            return {};
        }
        if (content::IsMounted(m_projectRootDirectory))
        {
            for (const auto &[id, reference] : m_stableIdReferenceCache) if (reference == assetReference) return id;
            return {};
        }
        const auto relative = assetReference.substr(Project::kProjectAssetScheme.size());
        const auto metadataPath = std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory /
                                  std::filesystem::path(relative + ".plutometa");
        PlutoGE::content::InputFile input(metadataPath);
        std::string line;
        while (std::getline(input, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("ID\t", 0) == 0)
                return line.substr(3);
        }
        return {};
    }

    std::string AssetManager::ResolveStableAssetId(const std::string &assetId, const std::string &fallbackReference) const
    {
        if (m_catalog)
        {
            const auto location = ResolveAssetReference({assetId, 0});
            return location.empty() ? fallbackReference : location;
        }
        if (assetId.empty() || m_projectRootDirectory.empty())
            return fallbackReference;
        if (content::IsMounted(m_projectRootDirectory))
        {
            const auto found = m_stableIdReferenceCache.find(assetId);
            return found == m_stableIdReferenceCache.end() ? fallbackReference : found->second;
        }
        if (const auto cached = m_stableIdReferenceCache.find(assetId); cached != m_stableIdReferenceCache.end())
        {
            // Validate the sidecar so renames and replaced identities still resolve.
            if (!IsAssetInfrastructurePath(m_projectRootDirectory, ResolveAssetPath(cached->second)) && GetStableAssetId(cached->second) == assetId)
                return cached->second;
            m_stableIdReferenceCache.erase(cached);
        }
        const auto assetRoot = std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory;
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator iterator(assetRoot, std::filesystem::directory_options::skip_permission_denied, error), end;
             iterator != end; iterator.increment(error))
        {
            if (IsAssetInfrastructurePath(m_projectRootDirectory, iterator->path()))
            {
                iterator.disable_recursion_pending();
                continue;
            }
            if (error || !iterator->is_regular_file() || iterator->path().extension() != ".plutometa")
            {
                error.clear();
                continue;
            }
            PlutoGE::content::InputFile input(iterator->path());
            std::string line;
            while (std::getline(input, line))
            {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line == "ID\t" + assetId)
                {
                    auto assetPath = iterator->path();
                    assetPath.replace_extension();
                    // Sidecar identity must remain resolvable when source bytes
                    // are absent; filesystem::relative can fail for that case.
                    const auto relative = assetPath.lexically_relative(assetRoot);
                    if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
                    {
                        auto reference = std::string(Project::kProjectAssetScheme) + relative.generic_string();
                        m_stableIdReferenceCache[assetId] = reference;
                        return reference;
                    }
                    break;
                }
            }
        }
        return fallbackReference;
    }

    void AssetManager::SetAssetSnapshot(std::shared_ptr<const AssetCatalog> catalog,
        std::shared_ptr<const AssetStorageMap> storage)
    {
        struct Route { render::Material *material; std::string oldPath; std::string location; };
        std::vector<Route> routes;
        if (m_catalog)
            for (const auto &object : m_catalog->GetObjects())
            {
                if (object.type != ProjectAssetType::Material) continue;
                auto oldPath = ResolveAssetPath(object.location);
                // A recovery snapshot disables reads without discarding the
                // last physical route of a material still borrowed by a scene.
                if (oldPath.empty() && m_storage)
                    if (const auto *entry = m_storage->Find(object.location)) oldPath = entry->path.string();
                const auto cached = m_materialCache.find(oldPath);
                if (cached == m_materialCache.end() || !cached->second) continue;
                const auto *replacement = catalog ? catalog->Find(object.identity) : nullptr;
                routes.push_back({cached->second, oldPath,
                    replacement && replacement->type == ProjectAssetType::Material ? replacement->location : std::string{}});
            }
        SetAssetCatalog(std::move(catalog));
        m_storage = std::move(storage);
        std::unordered_map<render::Material *, std::vector<std::string>> destinations;
        for (const auto &route : routes)
            destinations[route.material].push_back(route.location.empty() ? std::string{} : ResolveAssetPath(route.location));
        for (const auto &[material, paths] : destinations)
        {
            const auto &destination = paths.front();
            if (destination.empty() || std::any_of(paths.begin(), paths.end(),
                    [&](const auto &path) { return path != destination; })) continue;
            // Shared physical files can represent several identities. Only rebind
            // when every identity agrees, keeping ambiguous borrowers last-good.
            const auto existing = m_materialCache.find(destination);
            auto *other = existing == m_materialCache.end() ? nullptr : existing->second;
            m_materialCache[destination] = material;
            LoadMaterialAsset(destination, true);
            if (other && other != material) other->SetConfig(material->ReadConfig());
            for (const auto &route : routes)
                if (route.material == material && route.oldPath != destination)
                {
                    const auto old = m_materialCache.find(route.oldPath);
                    if (old != m_materialCache.end() && old->second == material) m_materialCache.erase(old);
                }
        }
    }

    void AssetManager::SetAssetCatalog(std::shared_ptr<const AssetCatalog> catalog)
    {
        m_catalog = std::move(catalog);
        RebuildRetainedAliases();
        m_modelResolutionCache.clear();
    }

    bool AssetManager::IsImportedAsset(const std::string &reference) const
    {
        if (!m_catalog || reference.empty()) return false;
        const auto normalize = [](const std::string &path)
        {
            auto normalized = std::filesystem::path(path).lexically_normal().generic_string();
#ifdef _WIN32
            for (auto &character : normalized)
                if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
#endif
            return normalized;
        };
        const auto location = ResolveAssetPath(reference);
        if (location.empty()) return false;
        const auto target = normalize(location);
        for (const auto &object : m_catalog->GetObjects())
            if (object.ownership == AssetOwnership::Imported &&
                normalize(ResolveAssetPath(object.location)) == target) return true;
        return false;
    }

    void AssetManager::SetLogicalReferenceTypes(const std::vector<ProjectAssetType> &types)
    {
        m_logicalReferenceTypes = std::unordered_set<ProjectAssetType>(types.begin(), types.end());
    }

    std::string AssetManager::PersistLogicalReference(const std::string &reference) const
    {
        if (!m_catalog || (m_logicalReferenceTypes.empty() && !m_ownedResources)) return reference;
        const auto identity = m_catalog->FindIdentityByLocation(reference);
        if (!identity) return reference;
        const auto *object = m_catalog->Find(*identity);
        if (!object || (!m_logicalReferenceTypes.contains(object->type) &&
                (!m_ownedResources || identity->assetId != m_ownedResources->sourceAssetId))) return reference;
        std::string encoded;
        return SerializeAssetReference(*identity, encoded) ? encoded : reference;
    }

    std::string AssetManager::PersistDependencyReference(const std::string &reference) const
    {
        if (Project::IsProjectAssetReference(reference) || std::filesystem::path(reference).is_absolute())
            return PersistAssetPath(reference);
        return reference;
    }

    bool AssetManager::LoadAssetCatalog(const std::string &path, std::string *errorMessage)
    {
        std::error_code error;
        const auto size = content::FileSize(path, error);
        if (error || size > 16 * 1024 * 1024)
        {
            if (errorMessage) *errorMessage = "Cannot read asset catalog or size limit exceeded: " + path;
            return false;
        }
        content::InputFile input(path, std::ios::binary);
        std::string bytes(static_cast<std::size_t>(size), '\0');
        if (!input.read(bytes.data(), static_cast<std::streamsize>(size)))
        {
            if (errorMessage) *errorMessage = "Cannot finish reading asset catalog: " + path;
            return false;
        }
        auto catalog = std::make_shared<AssetCatalog>();
        if (!ParseAssetCatalog(bytes, *catalog, errorMessage)) return false;
        SetAssetCatalog(std::move(catalog));
        m_storage.reset();
        return true;
    }

    std::string AssetManager::ResolveAssetReference(const AssetReference &reference) const
    {
        std::string encoded;
        if (SerializeAssetReference(reference, encoded) && UsesSharedAssets(encoded))
            return m_ownedResources->sharedAssets->ResolveAssetReference(reference);
        if (!m_catalog) return {};
        const auto *object = m_catalog->Find(reference);
        return object ? object->location : std::string{};
    }

    std::string AssetManager::ResolveModelObject(const std::string &modelAssetId, std::uint64_t localId) const
    {
        if (m_catalog) return ResolveAssetReference({modelAssetId, localId});
        // Direct meshes have no imported sub-object identity. In particular,
        // legacy generated prefabs stored a project URI here with localId=0;
        // searching every metadata sidecar for that URI can stall every clone.
        if (localId == 0) return {};
        const auto sourceReference = ResolveStableAssetId(modelAssetId);
        if (sourceReference.empty())
            return {};
        const auto sourceRelative = sourceReference.substr(Project::kProjectAssetScheme.size());
        const auto sourcePath = std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory / sourceRelative;
        auto manifestPath = sourcePath.parent_path() / (sourcePath.stem().string() + ".plutomodel");
        std::error_code manifestError;
        if (!content::IsRegularFile(manifestPath, manifestError))
        {
            // Compatibility for projects imported before model artifacts were
            // co-located with their source package.
            manifestPath = std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory / "Imported" /
                           sourcePath.stem() / (sourcePath.stem().string() + ".plutomodel");
        }
        const auto cacheKey = manifestPath.generic_string();
        const auto modified = content::LastWriteTime(manifestPath, manifestError);
        if (manifestError)
        {
            m_modelResolutionCache.erase(cacheKey);
            return {};
        }
        const auto size = content::FileSize(manifestPath, manifestError);
        if (manifestError)
            return {};
        if (const auto cached = m_modelResolutionCache.find(cacheKey);
            cached != m_modelResolutionCache.end() && cached->second.modified == modified && cached->second.size == size)
        {
            const auto object = cached->second.objects.find(localId);
            return object == cached->second.objects.end() ? std::string{} : object->second;
        }
        ModelAsset model;
        if (!LoadModelAsset(manifestPath.string(), model))
        {
            m_modelResolutionCache.erase(cacheKey);
            return {};
        }
        ModelResolutionCache cache{modified, size, {}};
        cache.objects.reserve(model.objects.size());
        for (const auto &object : model.objects)
        {
            cache.objects.try_emplace(object.localId, object.reference);
        }
        const auto &objects = m_modelResolutionCache.insert_or_assign(cacheKey, std::move(cache)).first->second.objects;
        const auto object = objects.find(localId);
        return object == objects.end() ? std::string{} : object->second;
    }

    namespace
    {
        std::string NormalizePath(const std::string &filePath)
        {
            if (filePath.empty())
            {
                return {};
            }

            const std::filesystem::path path(filePath);
            if (path.is_absolute())
            {
                return path.lexically_normal().string();
            }

            std::error_code errorCode;
            return std::filesystem::absolute(path, errorCode).lexically_normal().string();
        }

        bool TryMakeRelativePath(const std::filesystem::path &target,
                                 const std::filesystem::path &base,
                                 std::filesystem::path &relativePath)
        {
            std::error_code errorCode;
            relativePath = std::filesystem::relative(target, base, errorCode);
            if (errorCode || relativePath.empty())
            {
                return false;
            }

            const auto normalizedRelativePath = relativePath.lexically_normal();
            const auto genericRelativePath = normalizedRelativePath.generic_string();
            if (genericRelativePath == "." || genericRelativePath == ".." || genericRelativePath.rfind("../", 0) == 0)
            {
                return false;
            }

            relativePath = normalizedRelativePath;
            return true;
        }

        template <typename T>
        void WritePod(std::ostream &output, const T &value);

        template <typename T>
        T ReadPod(std::istream &input);

        void WriteAnimationClip(std::ostream &output, const render::AnimationClip &clip);
        render::AnimationClip ReadAnimationClip(std::istream &input, std::uint32_t version = 2);
        bool WriteGeneratedMeshAsset(std::ostream &output, const render::MeshConfig &config, const std::vector<std::string> &materialReferences, const MeshAssetMetadata &metadata);
        bool ReadGeneratedMeshAsset(std::istream &input, render::MeshConfig &config, std::vector<std::string> &materialReferences, MeshAssetMetadata &metadata);

        bool ParseBoolValue(const std::string &value)
        {
            return value == "true" || value == "1" || value == "True";
        }

        float ParseFloatValue(const std::string &value, float fallback)
        {
            float result = fallback;
            const auto *begin = value.data();
            const auto *end = value.data() + value.size();
            const auto parsed = std::from_chars(begin, end, result);
            return parsed.ec == std::errc{} ? result : fallback;
        }

        int ParseIntValue(const std::string &value, int fallback)
        {
            int result = fallback;
            const auto *begin = value.data();
            const auto *end = value.data() + value.size();
            const auto parsed = std::from_chars(begin, end, result);
            return parsed.ec == std::errc{} ? result : fallback;
        }

        glm::vec3 ParseVec3Value(const std::string &value, const glm::vec3 &fallback)
        {
            glm::vec3 result = fallback;
            std::sscanf(value.c_str(), "%f,%f,%f", &result.x, &result.y, &result.z);
            return result;
        }

        glm::vec4 ParseVec4Value(const std::string &value, const glm::vec4 &fallback)
        {
            glm::vec4 result = fallback;
            std::sscanf(value.c_str(), "%f,%f,%f,%f", &result.x, &result.y, &result.z, &result.w);
            return result;
        }

        const char *ToString(ParticleSimulationSpace simulationSpace)
        {
            switch (simulationSpace)
            {
            case ParticleSimulationSpace::World:
                return "World";
            case ParticleSimulationSpace::CameraVolume:
                return "CameraVolume";
            case ParticleSimulationSpace::Local:
            default:
                return "Local";
            }
        }

        const char *ToString(ParticleLighting lighting)
        {
            switch (lighting)
            {
            case ParticleLighting::Smoke:
                return "Smoke";
            case ParticleLighting::Scattering:
                return "Scattering";
            case ParticleLighting::Unlit:
            default:
                return "Unlit";
            }
        }

        ParticleLighting ParseParticleLighting(const std::string &value)
        {
            if (value == "Smoke" || value == "1")
                return ParticleLighting::Smoke;
            if (value == "Scattering" || value == "2")
                return ParticleLighting::Scattering;
            return ParticleLighting::Unlit;
        }

        const char *ToString(ParticleShape shape)
        {
            switch (shape)
            {
            case ParticleShape::Sphere:
                return "Sphere";
            case ParticleShape::Box:
                return "Box";
            case ParticleShape::Cone:
                return "Cone";
            case ParticleShape::Point:
            default:
                return "Point";
            }
        }

        const char *ToString(ParticleRenderShape shape)
        {
            return shape == ParticleRenderShape::Quad ? "Quad" : "Circle";
        }

        const char *ToString(ParticleRenderMode mode)
        {
            return mode == ParticleRenderMode::Volumetric ? "Volumetric" : "Billboard";
        }

        const char *ToString(ParticleCollisionMode mode)
        {
            switch (mode)
            {
            case ParticleCollisionMode::Bounce:
                return "Bounce";
            case ParticleCollisionMode::Stop:
                return "Stop";
            case ParticleCollisionMode::Kill:
            default:
                return "Kill";
            }
        }

        ParticleSimulationSpace ParseParticleSimulationSpace(const std::string &value)
        {
            if (value == "World" || value == "1")
                return ParticleSimulationSpace::World;
            if (value == "CameraVolume" || value == "2")
                return ParticleSimulationSpace::CameraVolume;
            return ParticleSimulationSpace::Local;
        }

        ParticleShape ParseParticleShape(const std::string &value)
        {
            if (value == "Sphere" || value == "1")
                return ParticleShape::Sphere;
            if (value == "Box" || value == "2")
                return ParticleShape::Box;
            if (value == "Cone" || value == "3")
                return ParticleShape::Cone;
            return ParticleShape::Point;
        }

        ParticleRenderShape ParseParticleRenderShape(const std::string &value)
        {
            return value == "Quad" || value == "1" ? ParticleRenderShape::Quad : ParticleRenderShape::Circle;
        }

        ParticleRenderMode ParseParticleRenderMode(const std::string &value)
        {
            return value == "Volumetric" || value == "1" ? ParticleRenderMode::Volumetric : ParticleRenderMode::Billboard;
        }

        ParticleCollisionMode ParseParticleCollisionMode(const std::string &value)
        {
            if (value == "Bounce" || value == "1")
                return ParticleCollisionMode::Bounce;
            if (value == "Stop" || value == "2")
                return ParticleCollisionMode::Stop;
            return ParticleCollisionMode::Kill;
        }
    }

    render::Texture *AssetManager::LoadTexture(const char *filePath)
    { return LoadTexture(filePath, render::TextureColorSpace::Linear); }

    render::Texture *AssetManager::LoadTexture(const char *filePath, render::TextureColorSpace colorSpace)
    {
        if (!filePath || !*filePath) return nullptr;
        if (UsesSharedAssets(filePath)) return m_ownedResources->sharedAssets->LoadTexture(filePath, colorSpace);
        const auto resolved = ResolveAssetPath(filePath);
        if (resolved.empty()) return nullptr;
        filePath = resolved.c_str();
        // Check if the texture is already loaded
        const auto cacheKey = std::string(colorSpace == render::TextureColorSpace::SRGB ? "srgb:" : "linear:") + resolved;
        auto it = m_textureCache.find(cacheKey);
        if (it != m_textureCache.end())
        {
            return it->second; // Return cached texture
        }

        // Load the texture from file
        render::Texture *texture = LoadTextureResource(filePath, colorSpace);
        if (texture)
        {
            m_textureCache[cacheKey] = texture; // Cache the loaded texture
        }
        return texture;
    }

    render::Mesh *AssetManager::LoadMeshAsset(const std::string &assetReference)
    {
        const core::CpuScope scope("Mesh asset load");
        if (const auto *alias = FindRetainedAlias(assetReference)) return alias->empty() ? nullptr : LoadMeshAsset(*alias);
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->LoadMeshAsset(assetReference);
        if (m_ownedResources && m_storage)
            if (const auto stored = m_storage->FindReferenceByPath(std::filesystem::path(assetReference))) return LoadMeshAsset(*stored);
        if (assetReference.starts_with("asset://"))
        {
            AssetReference identity;
            if (!ParseAssetReference(assetReference, identity)) return nullptr;
            const auto location = ResolveAssetReference(identity);
            if (location.empty() || location.starts_with("asset://")) return nullptr;
            return LoadMeshAsset(location);
        }
        if (assetReference.empty())
        {
            return nullptr;
        }

        auto it = m_meshCache.find(assetReference);
        if (it != m_meshCache.end())
        {
            return it->second;
        }

        render::Mesh *mesh = nullptr;
        if (assetReference == Project::kBuiltinCubeMeshReference)
        {
            mesh = render::Mesh::Cube();
        }
        else if (assetReference == Project::kBuiltinSphereMeshReference)
        {
            mesh = render::Mesh::Sphere();
        }
        else if (assetReference == Project::kBuiltinPlaneMeshReference)
        {
            mesh = render::Mesh::Plane();
        }
        else if (assetReference == Project::kBuiltinCylinderMeshReference)
        {
            mesh = render::Mesh::Cylinder();
        }
        else if (assetReference == Project::kBuiltinQuadMeshReference)
        {
            mesh = render::Mesh::Quad();
        }
        else
        {
            const std::string meshPath = ResolveAssetPath(assetReference);
            if (std::filesystem::path(meshPath).extension() == ".plutomesh")
            {
                PlutoGE::content::InputFile input(meshPath, std::ios::binary);
                if (input.is_open())
                {
                    render::MeshConfig config;
                    std::vector<std::string> materialReferences;
                    MeshAssetMetadata metadata;
                    if (ReadGeneratedMeshAsset(input, config, materialReferences, metadata))
                    {
                        const auto overridePath = GetMeshAssetMaterialOverridePath(assetReference);
                        PlutoGE::content::InputFile overrideInput(overridePath);
                        if (overrideInput.is_open())
                        {
                            std::vector<std::string> overrides;
                            std::string reference;
                            while (std::getline(overrideInput, reference))
                            {
                                if (!reference.empty() && reference.back() == '\r') reference.pop_back();
                                overrides.push_back(std::move(reference));
                            }
                            if (overrides.size() == materialReferences.size())
                                materialReferences = std::move(overrides);
                        }
                        mesh = render::Mesh::FromConfig(std::move(config));
                        m_meshMaterialReferenceCache[assetReference] = std::move(materialReferences);
                        m_meshMetadataCache[assetReference] = std::move(metadata);
                    }
                }
            }
        }

        if (mesh)
        {
            if (m_ownedResources)
            {
                const auto identity=m_catalog ? m_catalog->FindIdentityByLocation(assetReference) : std::nullopt;
                if (identity && identity->assetId == m_ownedResources->sourceAssetId && identity->localObjectId) mesh->FreezeGeometry();
                m_ownedResources->meshes.emplace_back(mesh);
            }
            m_meshCache[assetReference] = mesh;
            if (m_storage)
                if (const auto *storage = m_storage->Find(assetReference); storage && storage->generationLease)
                    m_meshGenerationLeases[mesh] = storage->generationLease;
        }
        return mesh;
    }

    const std::vector<std::string> &AssetManager::GetMeshAssetMaterialReferences(const std::string &assetReference)
    {
        static const std::vector<std::string> empty;
        if (const auto *alias = FindRetainedAlias(assetReference)) return alias->empty() ? empty : GetMeshAssetMaterialReferences(*alias);
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->GetMeshAssetMaterialReferences(assetReference);
        if (m_ownedResources && m_storage)
            if (const auto stored = m_storage->FindReferenceByPath(std::filesystem::path(assetReference))) return GetMeshAssetMaterialReferences(*stored);
        if (assetReference.starts_with("asset://"))
        {
            AssetReference identity;
            if (!ParseAssetReference(assetReference, identity)) return empty;
            const auto location = ResolveAssetReference(identity);
            if (location.empty() || location.starts_with("asset://")) return empty;
            return GetMeshAssetMaterialReferences(location);
        }
        if (assetReference.empty())
        {
            return empty;
        }

        if (m_meshMaterialReferenceCache.find(assetReference) == m_meshMaterialReferenceCache.end())
        {
            // Decode bindings without constructing a live mesh or GPU buffers.
            GetMeshAssetMetadata(assetReference);
        }

        const auto found = m_meshMaterialReferenceCache.find(assetReference);
        return found == m_meshMaterialReferenceCache.end() ? empty : found->second;
    }

    bool AssetManager::ReplaceMeshAssetMaterialReference(const std::string &meshAssetReference,
                                                         const std::string &oldMaterialReference,
                                                         const std::string &newMaterialReference,
                                                         std::string *errorMessage)
    {
        auto materialReferences = GetMeshAssetMaterialReferences(meshAssetReference);
        bool changed = false;
        for (auto &reference : materialReferences)
        {
            if (reference == oldMaterialReference)
            {
                reference = newMaterialReference;
                changed = true;
            }
        }
        if (!changed)
            return true;

        const auto overridePath = GetMeshAssetMaterialOverridePath(meshAssetReference);
        if (overridePath.empty())
        { if (errorMessage) *errorMessage = "Cannot resolve authored mesh material override location."; return false; }
        std::ofstream output(overridePath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
                *errorMessage = "Failed to write extracted material bindings: " + overridePath.string();
            return false;
        }
        for (const auto &reference : materialReferences)
            output << reference << '\n';
        if (!output.good())
        {
            if (errorMessage)
                *errorMessage = "Failed to save extracted material bindings.";
            return false;
        }
        m_meshMaterialReferenceCache[meshAssetReference] = std::move(materialReferences);
        return true;
    }

    const MeshAssetMetadata &AssetManager::GetMeshAssetMetadata(const std::string &assetReference)
    {
        static const MeshAssetMetadata empty;
        if (const auto *alias = FindRetainedAlias(assetReference)) return alias->empty() ? empty : GetMeshAssetMetadata(*alias);
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->GetMeshAssetMetadata(assetReference);
        if (m_ownedResources && m_storage)
            if (const auto stored = m_storage->FindReferenceByPath(std::filesystem::path(assetReference))) return GetMeshAssetMetadata(*stored);
        if (assetReference.starts_with("asset://"))
        {
            AssetReference identity;
            if (!ParseAssetReference(assetReference, identity)) return empty;
            const auto location = ResolveAssetReference(identity);
            if (location.empty() || location.starts_with("asset://")) return empty;
            return GetMeshAssetMetadata(location);
        }
        if (assetReference.empty())
        {
            return empty;
        }

        if (m_meshMetadataCache.find(assetReference) == m_meshMetadataCache.end())
        {
            const std::string meshPath = ResolveAssetPath(assetReference);
            PlutoGE::content::InputFile input(meshPath, std::ios::binary);
            if (input.is_open())
            {
                render::MeshConfig ignoredConfig;
                std::vector<std::string> ignoredMaterialReferences;
                MeshAssetMetadata metadata;
                if (ReadGeneratedMeshAsset(input, ignoredConfig, ignoredMaterialReferences, metadata))
                {
                    const auto overridePath = GetMeshAssetMaterialOverridePath(assetReference);
                    PlutoGE::content::InputFile overrideInput(overridePath);
                    if (overrideInput.is_open())
                    {
                        std::vector<std::string> overrides;
                        std::string reference;
                        while (std::getline(overrideInput, reference))
                        {
                            if (!reference.empty() && reference.back() == '\r') reference.pop_back();
                            overrides.push_back(std::move(reference));
                        }
                        if (overrides.size() == ignoredMaterialReferences.size())
                            ignoredMaterialReferences = std::move(overrides);
                    }
                    // Preserve the decoded material table as well as metadata. This
                    // keeps later scene serialization from seeing an empty default
                    // table when metadata happened to be queried first.
                    m_meshMaterialReferenceCache[assetReference] = std::move(ignoredMaterialReferences);
                    m_meshMetadataCache[assetReference] = std::move(metadata);
                }
            }
        }
        const auto found = m_meshMetadataCache.find(assetReference);
        return found == m_meshMetadataCache.end() ? empty : found->second;
    }

    bool AssetManager::LoadMeshAssetData(const std::string &reference, render::MeshConfig &config,
                                         std::vector<std::string> &materialReferences, MeshAssetMetadata &metadata,
                                         std::string *errorMessage) const
    {
        const auto path = ResolveAssetPath(reference);
        content::InputFile input(path, std::ios::binary);
        render::MeshConfig decodedConfig;
        std::vector<std::string> decodedMaterials;
        MeshAssetMetadata decodedMetadata;
        if (path.empty() || !input.is_open() ||
            !ReadGeneratedMeshAsset(input, decodedConfig, decodedMaterials, decodedMetadata))
        {
            if (errorMessage) *errorMessage = "Cannot decode native mesh asset: " + reference;
            return false;
        }
        config = std::move(decodedConfig);
        materialReferences = std::move(decodedMaterials);
        metadata = std::move(decodedMetadata);
        return true;
    }

    bool AssetManager::SaveMeshAsset(const std::string &assetReference,
                                     const render::MeshConfig &config,
                                     const std::vector<std::string> &materialReferences,
                                     std::string *errorMessage,
                                     const MeshAssetMetadata &metadata)
    {
        if (IsImportedAsset(assetReference))
        {
            if (errorMessage) *errorMessage = "Imported assets are read-only. Extract an authored copy or change the source import settings.";
            return false;
        }
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine mesh asset reference.";
            }
            return false;
        }

        const std::string meshPath = ResolveAssetPath(assetReference);
        if (meshPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not resolve mesh asset path.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(meshPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create mesh asset directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(meshPath, std::ios::binary | std::ios::trunc);
        auto persistedMaterials = materialReferences;
        for (auto &reference : persistedMaterials) reference = PersistDependencyReference(reference);
        if (!output.is_open() || !WriteGeneratedMeshAsset(output, config, persistedMaterials, metadata))
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write mesh asset.";
            }
            return false;
        }

        output.close();
        if (!output)
        {
            if (errorMessage) *errorMessage = "Failed to finish writing mesh asset.";
            return false;
        }
        m_meshCache.erase(assetReference);
        m_meshMaterialReferenceCache[assetReference] = std::move(persistedMaterials);
        m_meshMetadataCache[assetReference] = metadata;
        return true;
    }

    bool AssetManager::LoadAnimationAsset(const std::string &assetReference, std::vector<render::AnimationClip> &clips) const
    {
        clips.clear();
        const std::string animationPath = ResolveAssetPath(assetReference);
        const auto extension = std::filesystem::path(animationPath).extension();
        if (animationPath.empty() || (extension != ".plutoanim" && extension != ".plutoclip"))
        {
            return false;
        }

        if (extension == ".plutoclip")
        {
            render::AnimationClip clip;
            if (!LoadAnimationClipAsset(assetReference, clip))
            {
                return false;
            }
            clips.push_back(std::move(clip));
            return true;
        }

        PlutoGE::content::InputFile input(animationPath, std::ios::binary);
        if (!input.is_open())
        {
            return false;
        }

        constexpr std::uint32_t kMagic = 0x4147504c; // LPGA
        const auto magic = ReadPod<std::uint32_t>(input);
        if (magic != kMagic)
        {
            input.close();
            std::vector<std::string> clipReferences;
            if (!LoadAnimationClipReferences(assetReference, clipReferences))
            {
                return false;
            }

            clips.reserve(clipReferences.size());
            for (const auto &clipReference : clipReferences)
            {
                render::AnimationClip clip;
                if (LoadAnimationClipAsset(clipReference, clip))
                {
                    clips.push_back(std::move(clip));
                }
            }
            return !clips.empty() || clipReferences.empty();
        }

        const auto version = ReadPod<std::uint32_t>(input);
        if (magic != kMagic || version < 1 || version > 6)
        {
            return false;
        }

        const auto clipCount = ReadPod<std::uint64_t>(input);
        clips.reserve(static_cast<std::size_t>(clipCount));
        for (std::uint64_t index = 0; index < clipCount; ++index)
        {
            clips.push_back(ReadAnimationClip(input, version));
        }

        return input.good();
    }

    bool AssetManager::LoadAnimationClipAsset(const std::string &assetReference, render::AnimationClip &clip) const
    {
        const std::string clipPath = ResolveAssetPath(assetReference);
        if (clipPath.empty() || std::filesystem::path(clipPath).extension() != ".plutoclip")
        {
            return false;
        }

        std::error_code fileError;
        const bool looseFile = std::filesystem::is_regular_file(clipPath, fileError);
        const auto writeTime = looseFile ? std::filesystem::last_write_time(clipPath, fileError)
                                         : std::filesystem::file_time_type::min();
        const bool cacheable = !fileError;
        if (cacheable)
        {
            std::scoped_lock lock(m_animationClipCacheMutex);
            if (const auto cached = m_animationClipCache.find(clipPath);
                cached != m_animationClipCache.end() && cached->second.writeTime == writeTime)
            {
                clip = cached->second.clip;
                return true;
            }
        }

        PlutoGE::content::InputFile input(clipPath, std::ios::binary);
        if (!input.is_open())
        {
            return false;
        }

        constexpr std::uint32_t kMagic = 0x4347504c; // LPGC
        constexpr std::uint32_t kVersion = 5;
        const auto magic = ReadPod<std::uint32_t>(input);
        const auto version = ReadPod<std::uint32_t>(input);
        if (magic != kMagic || version < 1 || version > kVersion)
        {
            return false;
        }

        clip = ReadAnimationClip(input, version >= 5 ? 6 : version >= 4 ? 5
                                                       : version >= 3   ? 4
                                                       : version >= 2   ? 3
                                                                        : 2);
        if (!input.good())
        {
            return false;
        }
        if (cacheable)
        {
            std::scoped_lock lock(m_animationClipCacheMutex);
            m_animationClipCache[clipPath] = {writeTime, clip};
        }
        return true;
    }

    bool AssetManager::LoadAnimationClipReferences(const std::string &assetReference, std::vector<std::string> &clipReferences) const
    {
        clipReferences.clear();
        const std::string animationPath = ResolveAssetPath(assetReference);
        if (animationPath.empty() || std::filesystem::path(animationPath).extension() != ".plutoanim")
        {
            return false;
        }

        PlutoGE::content::InputFile input(animationPath);
        if (!input.is_open())
        {
            return false;
        }

        bool sawHeader = false;
        std::string line;
        while (std::getline(input, line))
        {
            const auto delimiter = line.find('=');
            if (delimiter == std::string::npos)
            {
                continue;
            }

            const std::string key = line.substr(0, delimiter);
            const std::string value = line.substr(delimiter + 1);
            if (key == "AnimationSetVersion")
            {
                sawHeader = true;
            }
            else if (key == "Clip")
            {
                clipReferences.push_back(value);
            }
        }

        return sawHeader;
    }

    bool AssetManager::SaveAnimationAssetReferences(const std::string &assetReference,
                                                    const std::vector<std::string> &clipReferences,
                                                    std::string *errorMessage)
    {

        if (IsImportedAsset(assetReference))
        {
            if (errorMessage) *errorMessage = "Imported assets are read-only. Extract an authored copy or change the source import settings.";
            return false;
        }
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine animation asset reference.";
            }
            return false;
        }

        const std::string animationPath = ResolveAssetPath(assetReference);
        if (animationPath.empty() || std::filesystem::path(animationPath).extension() != ".plutoanim")
        {
            if (errorMessage)
            {
                *errorMessage = "Animation reference assets must use the .plutoanim extension.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(animationPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create animation asset directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(animationPath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open animation asset for writing.";
            }
            return false;
        }

        output << "AnimationSetVersion=1\n";
        for (const auto &clipReference : clipReferences)
        {
            output << "Clip=" << PersistDependencyReference(clipReference) << "\n";
        }

        output.close();
        if (!output)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write animation asset.";
            }
            return false;
        }
        return true;
    }

    bool AssetManager::SaveAnimationClipAsset(const std::string &assetReference,
                                              const render::AnimationClip &clip,
                                              std::string *errorMessage)
    {

        if (IsImportedAsset(assetReference))
        {
            if (errorMessage) *errorMessage = "Imported assets are read-only. Extract an authored copy or change the source import settings.";
            return false;
        }
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine animation clip asset reference.";
            }
            return false;
        }

        const std::string clipPath = ResolveAssetPath(assetReference);
        if (clipPath.empty() || std::filesystem::path(clipPath).extension() != ".plutoclip")
        {
            if (errorMessage)
            {
                *errorMessage = "Animation clips must use the .plutoclip extension.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(clipPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create animation clip directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(clipPath, std::ios::binary | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open animation clip asset for writing.";
            }
            return false;
        }

        constexpr std::uint32_t kMagic = 0x4347504c; // LPGC
        constexpr std::uint32_t kVersion = 5;
        WritePod(output, kMagic);
        WritePod(output, kVersion);
        WriteAnimationClip(output, clip);

        output.close();
        if (!output)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write animation clip asset.";
            }
            return false;
        }
        return true;
    }

    render::Material *AssetManager::CreateDefaultMaterial()
    {
        // Create a default material with some basic properties
        render::MaterialConfig defaultConfig;
        defaultConfig.color = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f); // Default to white color
        defaultConfig.shaderGraphReference = std::string(Project::kBuiltinDefaultShaderGraphReference);
        ResolveMaterialShaderGraph(defaultConfig);
        render::Material *material = new render::Material(defaultConfig);
        return material;
    }

    render::Material *AssetManager::CreateDefaultShadedMaterial()
    {
        render::MaterialConfig defaultConfig;
        defaultConfig.color = glm::vec4(0.82f, 0.84f, 0.88f, 1.0f);
        defaultConfig.metallic = 0.0f;
        defaultConfig.roughness = 0.55f;
        defaultConfig.shaderGraphReference = std::string(Project::kBuiltinDefaultShaderGraphReference);
        ResolveMaterialShaderGraph(defaultConfig);
        return new render::Material(defaultConfig);
    }

    namespace
    {
        bool ParseFloat(std::string_view text, float &value)
        {
            try
            {
                value = std::stof(std::string(text));
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        bool ParseVec4(std::string_view text, glm::vec4 &value)
        {
            std::string copy(text);
            std::replace(copy.begin(), copy.end(), ',', ' ');
            std::istringstream input(copy);
            return (input >> value.r >> value.g >> value.b >> value.a) ? true : false;
        }

        bool ParseVec3(std::string_view text, glm::vec3 &value)
        {
            std::string copy(text);
            std::replace(copy.begin(), copy.end(), ',', ' ');
            std::istringstream input(copy);
            return (input >> value.r >> value.g >> value.b) ? true : false;
        }

        bool ParseVec2(std::string_view text, glm::vec2 &value)
        {
            std::string copy(text);
            std::replace(copy.begin(), copy.end(), ',', ' ');
            std::istringstream input(copy);
            return (input >> value.x >> value.y) ? true : false;
        }

        std::vector<std::string> SplitFields(std::string_view text, char delimiter = '|')
        {
            std::vector<std::string> fields;
            std::size_t start = 0;
            while (start <= text.size())
            {
                const std::size_t end = text.find(delimiter, start);
                if (end == std::string_view::npos)
                {
                    fields.emplace_back(text.substr(start));
                    break;
                }
                fields.emplace_back(text.substr(start, end - start));
                start = end + 1;
            }
            return fields;
        }

        int ParseIntOr(std::string_view text, int fallback)
        {
            try
            {
                return std::stoi(std::string(text));
            }
            catch (...)
            {
                return fallback;
            }
        }

        float ParseFloatOr(std::string_view text, float fallback)
        {
            try
            {
                return std::stof(std::string(text));
            }
            catch (...)
            {
                return fallback;
            }
        }

        glm::vec4 ParseVec4Or(std::string_view text, const glm::vec4 &fallback)
        {
            glm::vec4 value = fallback;
            ParseVec4(text, value);
            return value;
        }

        glm::vec2 ParseVec2Or(std::string_view text, const glm::vec2 &fallback)
        {
            glm::vec2 value = fallback;
            ParseVec2(text, value);
            return value;
        }

        render::MaterialSurfaceType ParseSurfaceType(std::string_view value)
        {
            return value == "Glass" || value == "glass" || value == "1"
                       ? render::MaterialSurfaceType::Glass
                       : render::MaterialSurfaceType::Standard;
        }

        const char *ToString(render::MaterialSurfaceType surfaceType)
        {
            return surfaceType == render::MaterialSurfaceType::Glass ? "Glass" : "Standard";
        }

        template <typename T>
        void WritePod(std::ostream &output, const T &value)
        {
            output.write(reinterpret_cast<const char *>(&value), sizeof(T));
        }

        template <typename T>
        T ReadPod(std::istream &input)
        {
            T value{};
            input.read(reinterpret_cast<char *>(&value), sizeof(T));
            return value;
        }

        void WriteString(std::ostream &output, const std::string &value)
        {
            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(value.size()));
            output.write(value.data(), static_cast<std::streamsize>(value.size()));
        }

        std::string ReadString(std::istream &input)
        {
            const auto size = ReadPod<std::uint64_t>(input);
            std::string value(static_cast<std::size_t>(size), '\0');
            if (size > 0)
            {
                input.read(value.data(), static_cast<std::streamsize>(size));
            }
            return value;
        }

        void WriteMat4(std::ostream &output, const glm::mat4 &value)
        {
            output.write(reinterpret_cast<const char *>(glm::value_ptr(value)), sizeof(float) * 16);
        }

        glm::mat4 ReadMat4(std::istream &input)
        {
            glm::mat4 value{1.0f};
            input.read(reinterpret_cast<char *>(glm::value_ptr(value)), sizeof(float) * 16);
            return value;
        }

        void WriteAnimationClip(std::ostream &output, const render::AnimationClip &clip)
        {
            WriteString(output, clip.name);
            WritePod(output, clip.duration);
            WritePod(output, clip.channelCount);
            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(clip.channels.size()));
            for (const auto &channel : clip.channels)
            {
                WritePod(output, channel.jointIndex);
                WritePod(output, channel.nodeIndex);
                WritePod(output, channel.sourceParentNodeIndex);
                WriteString(output, channel.targetName);
                WritePod<std::uint8_t>(output, channel.hasSourceLocalBindTransform ? 1 : 0);
                if (channel.hasSourceLocalBindTransform)
                {
                    WriteMat4(output, channel.sourceLocalBindTransform);
                }
                WritePod<std::uint8_t>(output, channel.hasSourceGlobalBindTransform ? 1 : 0);
                if (channel.hasSourceGlobalBindTransform)
                {
                    WriteMat4(output, channel.sourceGlobalBindTransform);
                }
                WritePod<std::uint32_t>(output, static_cast<std::uint32_t>(channel.path));
                WritePod<std::uint32_t>(output, static_cast<std::uint32_t>(channel.interpolation));
                WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(channel.times.size()));
                if (!channel.times.empty())
                {
                    output.write(reinterpret_cast<const char *>(channel.times.data()), static_cast<std::streamsize>(channel.times.size() * sizeof(float)));
                }
                WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(channel.values.size()));
                if (!channel.values.empty())
                {
                    output.write(reinterpret_cast<const char *>(channel.values.data()), static_cast<std::streamsize>(channel.values.size() * sizeof(glm::vec4)));
                }
            }
            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(clip.events.size()));
            for (const auto &event : clip.events)
            {
                WritePod(output, event.time);
                WriteString(output, event.name);
                WriteString(output, event.stringParameter);
                WritePod(output, event.floatParameter);
                WritePod(output, event.intParameter);
            }
        }

        render::AnimationClip ReadAnimationClip(std::istream &input, std::uint32_t version)
        {
            render::AnimationClip clip;
            clip.name = ReadString(input);
            clip.duration = ReadPod<float>(input);
            clip.channelCount = ReadPod<int>(input);
            const auto channelCount = ReadPod<std::uint64_t>(input);
            clip.channels.reserve(static_cast<std::size_t>(channelCount));
            for (std::uint64_t index = 0; index < channelCount; ++index)
            {
                render::AnimationChannel channel;
                channel.jointIndex = ReadPod<int>(input);
                channel.nodeIndex = ReadPod<int>(input);
                if (version >= 5)
                {
                    channel.sourceParentNodeIndex = ReadPod<int>(input);
                }
                if (version >= 2)
                {
                    channel.targetName = ReadString(input);
                }
                if (version >= 3)
                {
                    channel.hasSourceLocalBindTransform = ReadPod<std::uint8_t>(input) != 0;
                    if (channel.hasSourceLocalBindTransform)
                    {
                        channel.sourceLocalBindTransform = ReadMat4(input);
                    }
                }
                if (version >= 4)
                {
                    channel.hasSourceGlobalBindTransform = ReadPod<std::uint8_t>(input) != 0;
                    if (channel.hasSourceGlobalBindTransform)
                    {
                        channel.sourceGlobalBindTransform = ReadMat4(input);
                    }
                }
                channel.path = static_cast<render::AnimationTargetPath>(ReadPod<std::uint32_t>(input));
                channel.interpolation = static_cast<render::AnimationInterpolation>(ReadPod<std::uint32_t>(input));
                channel.times.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
                if (!channel.times.empty())
                {
                    input.read(reinterpret_cast<char *>(channel.times.data()), static_cast<std::streamsize>(channel.times.size() * sizeof(float)));
                }
                channel.values.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
                if (!channel.values.empty())
                {
                    input.read(reinterpret_cast<char *>(channel.values.data()), static_cast<std::streamsize>(channel.values.size() * sizeof(glm::vec4)));
                }
                clip.channels.push_back(std::move(channel));
            }
            if (version >= 6)
            {
                const auto eventCount = ReadPod<std::uint64_t>(input);
                clip.events.reserve(static_cast<std::size_t>(eventCount));
                for (std::uint64_t index = 0; index < eventCount; ++index)
                {
                    render::AnimationClip::Event event;
                    event.time = ReadPod<float>(input);
                    event.name = ReadString(input);
                    event.stringParameter = ReadString(input);
                    event.floatParameter = ReadPod<float>(input);
                    event.intParameter = ReadPod<int>(input);
                    clip.events.push_back(std::move(event));
                }
            }
            return clip;
        }

        bool WriteGeneratedMeshAsset(std::ostream &output, const render::MeshConfig &config, const std::vector<std::string> &materialReferences, const MeshAssetMetadata &metadata)
        {
            constexpr std::uint32_t kMagic = 0x4d47504c; // LPGM
            constexpr std::uint32_t kVersion = 7;        // 6: impostor block after the import options; 7: its surface atlas
            WritePod(output, kMagic);
            WritePod(output, kVersion);

            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.data.vertices.size()));
            if (!config.data.vertices.empty())
            {
                output.write(reinterpret_cast<const char *>(config.data.vertices.data()), static_cast<std::streamsize>(config.data.vertices.size() * sizeof(render::MeshVertexData)));
            }
            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.data.indices.size()));
            if (!config.data.indices.empty())
            {
                output.write(reinterpret_cast<const char *>(config.data.indices.data()), static_cast<std::streamsize>(config.data.indices.size() * sizeof(unsigned int)));
            }

            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.submeshes.size()));
            for (const auto &submesh : config.submeshes)
            {
                WritePod(output, submesh.indexOffset);
                WritePod(output, submesh.indexCount);
                WritePod(output, submesh.materialIndex);
                WritePod(output, submesh.animatedNodeIndex);
                WritePod(output, submesh.bounds.center);
                WritePod(output, submesh.bounds.radius);
                WriteString(output, submesh.name);
                WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(submesh.lods.size()));
                for (const auto &lod : submesh.lods)
                {
                    WritePod(output, lod.indexOffset);
                    WritePod(output, lod.indexCount);
                    WritePod(output, lod.minDistanceFactor);
                    WritePod(output, lod.maxScreenRadiusPixels);
                }
            }

            WritePod<std::uint8_t>(output, config.hasLightmapUvs ? 1 : 0);
            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.skeleton.joints.size()));
            for (const auto &joint : config.skeleton.joints)
            {
                WriteString(output, joint.name);
                WritePod(output, joint.nodeIndex);
                WritePod(output, joint.parentJointIndex);
                WriteMat4(output, joint.localBindTransform);
                WriteMat4(output, joint.inverseBindMatrix);
                WriteMat4(output, joint.inverseRootMatrix);
            }

            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.skeleton.humanoidBoneMappings.size()));
            for (const auto &mapping : config.skeleton.humanoidBoneMappings)
            {
                WritePod<std::uint8_t>(output, static_cast<std::uint8_t>(mapping.bone));
                WriteString(output, mapping.sourceBoneName);
                WritePod(output, mapping.targetJointIndex);
                WritePod(output, mapping.rotationOffsetDegrees);
                WritePod<std::uint8_t>(output, mapping.copyTranslation ? 1 : 0);
                WritePod(output, mapping.translationScale);
            }

            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(config.animationNodes.size()));
            for (const auto &node : config.animationNodes)
            {
                WriteString(output, node.name);
                WritePod(output, node.parentNodeIndex);
                WriteMat4(output, node.localBindTransform);
            }

            WritePod<std::uint64_t>(output, static_cast<std::uint64_t>(materialReferences.size()));
            for (const auto &materialReference : materialReferences)
            {
                WriteString(output, materialReference);
            }
            WriteString(output, metadata.sourceAssetReference);
            WriteString(output, metadata.sourceAssetId);
            WritePod(output, metadata.sourceObjectId);
            WritePod<std::uint8_t>(output, metadata.importOptions.generateLods ? 1 : 0);
            WritePod<std::uint8_t>(output, metadata.importOptions.optimizeVertexCache ? 1 : 0);
            WritePod<std::uint8_t>(output, metadata.importOptions.optimizeOverdraw ? 1 : 0);
            WritePod<std::uint8_t>(output, metadata.impostor ? 1 : 0);
            if (metadata.impostor)
            {
                const auto &parameters = metadata.impostor->parameters;
                WritePod(output, parameters.framesPerSide);
                WritePod(output, parameters.frameResolution);
                WritePod(output, parameters.boundsCenter);
                WritePod(output, parameters.boundsRadius);
                WritePod(output, parameters.maxScreenRadiusPixels);
                WriteString(output, metadata.impostor->albedoReference);
                WriteString(output, metadata.impostor->normalDepthReference);
                WriteString(output, metadata.impostor->surfaceReference);
            }
            return output.good();
        }

        bool ReadGeneratedMeshAsset(std::istream &input, render::MeshConfig &config, std::vector<std::string> &materialReferences, MeshAssetMetadata &metadata)
        {
            constexpr std::uint32_t kMagic = 0x4d47504c; // LPGM
            const auto magic = ReadPod<std::uint32_t>(input);
            const auto version = ReadPod<std::uint32_t>(input);
            if (magic != kMagic || version < 1 || version > 7)
            {
                return false;
            }

            config.data.vertices.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            if (!config.data.vertices.empty())
            {
                input.read(reinterpret_cast<char *>(config.data.vertices.data()), static_cast<std::streamsize>(config.data.vertices.size() * sizeof(render::MeshVertexData)));
            }
            config.data.indices.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            if (!config.data.indices.empty())
            {
                input.read(reinterpret_cast<char *>(config.data.indices.data()), static_cast<std::streamsize>(config.data.indices.size() * sizeof(unsigned int)));
            }

            config.submeshes.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            for (auto &submesh : config.submeshes)
            {
                submesh.indexOffset = ReadPod<std::uint32_t>(input);
                submesh.indexCount = ReadPod<std::uint32_t>(input);
                submesh.materialIndex = ReadPod<std::uint32_t>(input);
                submesh.animatedNodeIndex = ReadPod<int>(input);
                submesh.bounds.center = ReadPod<glm::vec3>(input);
                submesh.bounds.radius = ReadPod<float>(input);
                submesh.name = ReadString(input);
                submesh.lods.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
                for (auto &lod : submesh.lods)
                {
                    lod.indexOffset = ReadPod<std::uint32_t>(input);
                    lod.indexCount = ReadPod<std::uint32_t>(input);
                    lod.minDistanceFactor = ReadPod<float>(input);
                    lod.maxScreenRadiusPixels = ReadPod<float>(input);
                }
            }

            config.hasLightmapUvs = ReadPod<std::uint8_t>(input) != 0;
            config.skeleton.joints.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            for (auto &joint : config.skeleton.joints)
            {
                joint.name = ReadString(input);
                joint.nodeIndex = ReadPod<int>(input);
                joint.parentJointIndex = ReadPod<int>(input);
                joint.localBindTransform = ReadMat4(input);
                joint.inverseBindMatrix = ReadMat4(input);
                joint.inverseRootMatrix = ReadMat4(input);
            }

            if (version >= 3)
            {
                const auto mappingCount = ReadPod<std::uint64_t>(input);
                config.skeleton.humanoidBoneMappings.reserve(static_cast<std::size_t>(mappingCount));
                for (std::uint64_t index = 0; index < mappingCount; ++index)
                {
                    render::HumanoidBoneMapping mapping;
                    mapping.bone = static_cast<render::HumanoidBone>(ReadPod<std::uint8_t>(input));
                    mapping.sourceBoneName = ReadString(input);
                    mapping.targetJointIndex = ReadPod<int>(input);
                    mapping.rotationOffsetDegrees = ReadPod<glm::vec3>(input);
                    mapping.copyTranslation = ReadPod<std::uint8_t>(input) != 0;
                    mapping.translationScale = ReadPod<float>(input);
                    if (static_cast<std::size_t>(mapping.bone) < render::kHumanoidBoneCount)
                    {
                        config.skeleton.humanoidBoneMappings.push_back(std::move(mapping));
                    }
                }
            }

            config.animationNodes.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            for (auto &node : config.animationNodes)
            {
                if (version >= 2)
                {
                    node.name = ReadString(input);
                }
                node.parentNodeIndex = ReadPod<int>(input);
                node.localBindTransform = ReadMat4(input);
            }

            materialReferences.resize(static_cast<std::size_t>(ReadPod<std::uint64_t>(input)));
            for (auto &materialReference : materialReferences)
            {
                materialReference = ReadString(input);
            }
            if (version >= 4)
            {
                metadata.sourceAssetReference = ReadString(input);
                if (version >= 5)
                {
                    metadata.sourceAssetId = ReadString(input);
                    metadata.sourceObjectId = ReadPod<std::uint64_t>(input);
                }
                metadata.importOptions.generateLods = ReadPod<std::uint8_t>(input) != 0;
                metadata.importOptions.optimizeVertexCache = ReadPod<std::uint8_t>(input) != 0;
                metadata.importOptions.optimizeOverdraw = ReadPod<std::uint8_t>(input) != 0;
            }
            if (version >= 6 && ReadPod<std::uint8_t>(input) != 0)
            {
                MeshImpostorAsset impostor;
                impostor.parameters.framesPerSide = ReadPod<std::uint32_t>(input);
                impostor.parameters.frameResolution = ReadPod<std::uint32_t>(input);
                impostor.parameters.boundsCenter = ReadPod<glm::vec3>(input);
                impostor.parameters.boundsRadius = ReadPod<float>(input);
                impostor.parameters.maxScreenRadiusPixels = ReadPod<float>(input);
                impostor.albedoReference = ReadString(input);
                impostor.normalDepthReference = ReadString(input);
                if (version >= 7) impostor.surfaceReference = ReadString(input);
                if (impostor.parameters.Valid()) metadata.impostor = std::move(impostor);
            }
            return input.good();
        }
    }

    render::ShaderGraph AssetManager::LoadShaderGraphAsset(const std::string &assetReference, bool *loaded)
    {
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->LoadShaderGraphAsset(assetReference, loaded);
        static thread_local int graphLoadDepth=0;
        if(graphLoadDepth>=8){if(loaded)*loaded=false;return {};}
        struct DepthGuard { int &depth; DepthGuard(int &d):depth(d){++depth;} ~DepthGuard(){--depth;} } depthGuard(graphLoadDepth);
        if (loaded)
        {
            *loaded = false;
        }

        if (assetReference.empty() || assetReference == Project::kBuiltinDefaultShaderGraphReference)
        {
            if (loaded)
            {
                *loaded = true;
            }
            return render::CreateDefaultShaderGraph();
        }

        if (assetReference == Project::kBuiltinDefaultUnlitShaderGraphReference)
        {
            if (loaded)
            {
                *loaded = true;
            }
            return render::CreateDefaultUnlitShaderGraph();
        }

        if (auto cached = m_shaderGraphCache.find(assetReference); cached != m_shaderGraphCache.end())
        {
            if (loaded)
            {
                *loaded = true;
            }
            return cached->second;
        }

        const std::string graphPath = ResolveAssetPath(assetReference);
        PlutoGE::content::InputFile input(graphPath);
        if (!input.is_open())
        {
            return render::CreateDefaultShaderGraph();
        }

        render::ShaderGraph graph;
        graph.nodes.clear();
        graph.links.clear();
        graph.variables.clear();

        std::string line;
        while (std::getline(input, line))
        {
            const auto delimiter = line.find('=');
            if (delimiter == std::string::npos)
            {
                continue;
            }

            const std::string key = line.substr(0, delimiter);
            const std::string value = line.substr(delimiter + 1);
            if(key=="Pass")graph.passes.push_back(value);
            else if(key=="Tessellation")graph.tessellation=ParseIntOr(value,0);
            else if (key == "ShaderGraphVersion")
            {
                graph.version = ParseIntOr(value, 1);
            }
            else if (key == "Unlit")
                graph.unlit = value == "1";
            else if (key == "OutlineEnabled")
                graph.outline.enabled = value == "1";
            else if (key == "OutlineWidth")
                graph.outline.width = std::clamp(ParseFloatOr(value, 0.02f), 0.0f, 10.0f);
            else if (key == "OutlineColor")
                graph.outline.color = glm::vec3(ParseVec4Or(value, glm::vec4(0.0f)));
            else if (key == "Node")
            {
                const auto fields = SplitFields(value);
                if (fields.size() < 7)
                {
                    continue;
                }

                render::ShaderGraphNode node;
                node.id = ParseIntOr(fields[0], 0);
                node.kind = render::ParseShaderGraphNodeKind(fields[1]);
                node.name = fields[2];
                node.position = ParseVec2Or(fields[3], glm::vec2(0.0f));
                node.value = ParseVec4Or(fields[4], glm::vec4(1.0f));
                node.materialInput = render::ParseShaderGraphMaterialInput(fields[5]);
                node.collapsed = fields[6] == "1" || fields[6] == "true" || fields[6] == "True";
                if (fields.size() >= 8)
                {
                    node.size = ParseVec2Or(fields[7], glm::vec2(0.0f));
                }
                if (fields.size() >= 9)
                {
                    node.componentPins = fields[8] == "1" || fields[8] == "true" || fields[8] == "True";
                }
                if (fields.size() >= 10) node.parameter = fields[9];
                if (node.id != 0)
                {
                    graph.nodes.push_back(std::move(node));
                }
            }
            else if (key == "Link")
            {
                const auto fields = SplitFields(value);
                if (fields.size() < 5)
                {
                    continue;
                }

                graph.links.push_back(render::ShaderGraphLink{
                    .id = ParseIntOr(fields[0], 0),
                    .fromNodeId = ParseIntOr(fields[1], 0),
                    .fromPin = fields[2],
                    .toNodeId = ParseIntOr(fields[3], 0),
                    .toPin = fields[4],
                });
            }
            else if(key=="TextureParameter") {
                const auto fields=SplitFields(value);
                if(fields.size()>=4)graph.textures.push_back({fields[0],fields[1],ParseIntOr(fields[2],0)!=0,ParseIntOr(fields[3],0)!=0});
            }
            else if (key == "Variable")
            {
                const auto fields = SplitFields(value);
                if (fields.size() < 3)
                {
                    continue;
                }

                graph.variables.push_back(render::ShaderGraphVariable{
                    .name = fields[0],
                    .type = static_cast<render::ShaderGraphValueType>(std::clamp(ParseIntOr(fields[1], 0), 0, 3)),
                    .value = ParseVec4Or(fields[2], glm::vec4(0.0f)),
                });
            }
        }


        for(auto &node:graph.nodes)if(node.kind==render::ShaderGraphNodeKind::Subgraph) {
            bool childLoaded=false;
            auto child=LoadShaderGraphAsset(node.parameter,&childLoaded);
            if(childLoaded)node.subgraph=std::make_shared<const render::ShaderGraph>(std::move(child));
        }
        m_shaderGraphCache[assetReference] = graph;
        if (loaded)
        {
            *loaded = true;
        }
        return graph;
    }

    bool AssetManager::SaveShaderGraphAsset(const std::string &assetReference, const render::ShaderGraph &requestedGraph, std::string *errorMessage)
    {
        if (requestedGraph.version != 1)
        { if (errorMessage) *errorMessage = "Unsupported shader graph version."; return false; }
        render::ShaderGraph graph=requestedGraph;
        std::unordered_set<std::string> dependencies{assetReference};
        size_t dependencyCount=0;
        std::function<bool(render::ShaderGraph &)> resolve=[&](render::ShaderGraph &current){
            const auto child=[&](const std::string &reference,render::ShaderGraph &value){
                if(reference.empty() || !dependencies.insert(reference).second || ++dependencyCount>32)return false;
                bool loaded=false;value=LoadShaderGraphAsset(reference,&loaded);
                const bool valid=loaded&&resolve(value);dependencies.erase(reference);return valid;
            };
            for(auto &node:current.nodes)if(node.kind==render::ShaderGraphNodeKind::Subgraph){
                render::ShaderGraph value;if(!child(node.parameter,value))return false;
                node.subgraph=std::make_shared<const render::ShaderGraph>(std::move(value));
            }
            for(const auto &reference:current.passes){render::ShaderGraph value;if(!child(reference,value))return false;}
            return render::ValidateShaderGraph(current,errorMessage);
        };
        if(!resolve(graph)){if(errorMessage&&errorMessage->empty())*errorMessage="Missing, recursive or excessive shader dependencies.";return false;}
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine shader graph asset reference.";
            }
            return false;
        }

        if (!render::ValidateShaderGraph(graph, errorMessage)) return false;

        // Persist only dependency fields. Node parameters also contain expressions
        // and variable names, so ordinary parameters must remain unchanged.
        for (auto &pass : graph.passes) pass = PersistDependencyReference(pass);
        for (auto &texture : graph.textures) texture.reference = PersistDependencyReference(texture.reference);
        for (auto &node : graph.nodes)
            if (node.kind == render::ShaderGraphNodeKind::Subgraph)
                node.parameter = PersistDependencyReference(node.parameter);

        const std::string graphPath = ResolveAssetPath(assetReference);
        if (graphPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not resolve shader graph asset path.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(graphPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create shader graph directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(graphPath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open shader graph asset for writing.";
            }
            return false;
        }

        output.imbue(std::locale::classic());
        output << std::setprecision(std::numeric_limits<float>::max_digits10);
        output << "ShaderGraphVersion=1\n";
        output << "Tessellation=" << graph.tessellation << "\n";
        for(const auto &pass:graph.passes)output<<"Pass="<<pass<<"\n";
        for(const auto &t:graph.textures)output<<"TextureParameter="<<t.name<<'|'<<t.reference<<'|'<<int(t.nearest)<<'|'<<int(t.clamp)<<'\n';
        output << "Unlit=" << (graph.unlit ? 1 : 0) << "\n";
        output << "OutlineEnabled=" << (graph.outline.enabled ? 1 : 0) << "\n";
        output << "OutlineWidth=" << graph.outline.width << "\n";
        output << "OutlineColor=" << graph.outline.color.x << ',' << graph.outline.color.y << ',' << graph.outline.color.z << ",1\n";
        for (const auto &node : graph.nodes)
        {
            output << "Node=" << node.id << '|'
                   << render::ToString(node.kind) << '|'
                   << node.name << '|'
                   << node.position.x << ',' << node.position.y << '|'
                   << node.value.x << ',' << node.value.y << ',' << node.value.z << ',' << node.value.w << '|'
                   << render::ToString(node.materialInput) << '|'
                   << (node.collapsed ? "1" : "0") << '|'
                   << node.size.x << ',' << node.size.y << '|'
                   << (node.componentPins ? "1" : "0") << '|' << node.parameter << "\n";
        }
        for (const auto &link : graph.links)
        {
            output << "Link=" << link.id << '|'
                   << link.fromNodeId << '|'
                   << link.fromPin << '|'
                   << link.toNodeId << '|'
                   << link.toPin << "\n";
        }
        for (const auto &variable : graph.variables)
        {
            output << "Variable=" << variable.name << '|'
                   << static_cast<int>(variable.type) << '|'
                   << variable.value.x << ',' << variable.value.y << ',' << variable.value.z << ',' << variable.value.w << "\n";
        }

        if (!output.good())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write shader graph asset.";
            }
            return false;
        }

        output.close();
        if (!output.good())
        {
            if (errorMessage) *errorMessage = "Failed to finish writing shader graph asset.";
            return false;
        }
        m_shaderGraphCache[assetReference] = graph;
        RefreshCachedMaterialsForShaderGraph(assetReference);
        return true;
    }

    AnimationGraphAsset AssetManager::LoadAnimationGraphAsset(const std::string &assetReference, bool *loaded)
    {
        if (loaded)
        {
            *loaded = false;
        }

        if (assetReference.empty())
        {
            return CreateDefaultAnimationGraphAsset();
        }

        if (auto cached = m_animationGraphCache.find(assetReference); cached != m_animationGraphCache.end())
        {
            if (loaded)
            {
                *loaded = true;
            }
            return cached->second;
        }

        const std::string graphPath = ResolveAssetPath(assetReference);
        PlutoGE::content::InputFile input(graphPath);
        if (!input.is_open())
        {
            return CreateDefaultAnimationGraphAsset();
        }

        AnimationGraphAsset graph = ParseAnimationGraph(input);
        if (graph.states.empty())
        {
            graph = CreateDefaultAnimationGraphAsset();
        }

        m_animationGraphCache[assetReference] = graph;
        m_animationGraphCache[graphPath] = graph;
        if (loaded)
        {
            *loaded = true;
        }
        return graph;
    }

    bool AssetManager::SaveAnimationGraphAsset(const std::string &assetReference, const AnimationGraphAsset &requestedGraph, std::string *errorMessage)
    {
        auto graph = requestedGraph;
        for (auto &state : graph.states)
        {
            state.clipReference = PersistDependencyReference(state.clipReference);
            for (auto &point : state.blendSpacePoints) point.clipReference = PersistDependencyReference(point.clipReference);
        }
        for (auto &layer : graph.layers)
        {
            layer.clipReference = PersistDependencyReference(layer.clipReference);
            layer.graphReference = PersistDependencyReference(layer.graphReference);
        }
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine animation graph asset reference.";
            }
            return false;
        }

        const std::string graphPath = ResolveAssetPath(assetReference);
        if (graphPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not resolve animation graph asset path.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(graphPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create animation graph directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(graphPath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open animation graph asset for writing.";
            }
            return false;
        }

        WriteAnimationGraph(output, graph);
        output.close();
        if (!output)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write animation graph asset.";
            }
            return false;
        }

        m_animationGraphCache[assetReference] = graph;
        m_animationGraphCache[graphPath] = graph;
        return true;
    }

    void AssetManager::RefreshCachedMaterialsForShaderGraph(const std::string &shaderGraphReference)
    {
        // Parents embed resolved subgraphs. Reload dependencies before refreshing materials.
        m_shaderGraphCache.clear();
        for (auto &[materialReference, material] : m_materialCache)
        {
            (void)materialReference;
            if (!material)
            {
                continue;
            }

            auto config = material->ReadConfig();
            const std::string effectiveReference = config.shaderGraphReference.empty()
                                                       ? std::string(Project::kBuiltinDefaultShaderGraphReference)
                                                       : config.shaderGraphReference;
            if (effectiveReference == shaderGraphReference || effectiveReference != Project::kBuiltinDefaultShaderGraphReference)
            {
                config.shaderGraphReference = effectiveReference;
                ResolveMaterialShaderGraph(config);
                material->SetConfig(std::move(config));
            }
        }
        RefreshInstanceMaterialShaders();
        for (auto *reader : m_scopedReaders) reader->RefreshCachedMaterialsForShaderGraph(shaderGraphReference);
    }

    void AssetManager::RegisterInstanceMaterial(const std::shared_ptr<render::Material> &material)
    {
        if (m_ownedResources && material) m_ownedResources->instanceMaterials.push_back(material);
    }

    void AssetManager::RefreshInstanceMaterialShaders()
    {
        if (!m_ownedResources) return;
        std::erase_if(m_ownedResources->instanceMaterials, [](const auto &material) { return material.expired(); });
        for (const auto &registered : m_ownedResources->instanceMaterials)
            if (auto material = registered.lock())
            {
                auto config = material->ReadConfig();
                if (ResolveMaterialShaderGraph(config)) material->SetConfig(std::move(config));
            }
    }

    bool AssetManager::ResolveMaterialShaderGraph(render::MaterialConfig &config, std::string *errorMessage)
    {
        static thread_local int passDepth=0,passCount=0;
        if(passDepth==0)passCount=0;
        if(passDepth>=8 || ++passCount>32){if(errorMessage)*errorMessage="Recursive material passes or more than eight levels.";return false;}
        struct Guard { int &depth;Guard(int &d):depth(d){++depth;}~Guard(){--depth;} } guard(passDepth);
        render::MaterialConfig resolved=config;
        resolved.graphPassOrder = static_cast<unsigned>(passCount - 1);

        bool loaded=false;
        auto graph = LoadShaderGraphAsset(resolved.shaderGraphReference, &loaded);
        if (!loaded) { if(errorMessage) *errorMessage="Shader asset could not be loaded: " + resolved.shaderGraphReference; return false; }
        auto program = render::BuildShaderGraphProgram(graph, resolved.shaderGraphVariables, errorMessage);
        if (!program) return false;
        resolved.outline = graph.outline;
        resolved.shaderGraphProgram = program;
        if(program->requiresSceneTextures)resolved.alphaMode=render::AlphaMode::Blend;
        resolved.graphTextures.fill(nullptr);resolved.graphSamplers.fill(0);
        for(size_t i=0;i<program->textures.size();++i){
            auto texture=program->textures[i];
            const auto replacement=std::find_if(resolved.shaderGraphTextures.begin(),resolved.shaderGraphTextures.end(),[&](const auto &t){return t.name==texture.name;});
            if(replacement!=resolved.shaderGraphTextures.end())texture.reference=replacement->reference;
            if(!texture.reference.empty())resolved.graphTextures[i]=LoadTexture(ResolveAssetPath(texture.reference).c_str());
            resolved.graphSamplers[i]=(texture.nearest?1u:0u)|(texture.clamp?2u:0u);
        }
        if (resolved.shaderGraphReference.empty() || resolved.shaderGraphReference == Project::kBuiltinDefaultShaderGraphReference)
            resolved.shaderGraphProgram.reset(); // Ordinary materials keep the direct surface path.
        resolved.additionalPasses.clear();
        for(const auto &reference:graph.passes){
            render::MaterialConfig pass=resolved;pass.additionalPasses.clear();pass.shaderGraphReference=reference;
            if(!ResolveMaterialShaderGraph(pass,errorMessage))return false;
            pass.alphaMode=render::AlphaMode::Blend;pass.castsShadow=false;
            resolved.additionalPasses.push_back(std::make_shared<render::Material>(pass));
        }
        config=std::move(resolved);
        if(errorMessage)errorMessage->clear();
        return true;
    }

    render::Material *AssetManager::FindLoadedMaterialAsset(const std::string &assetReference) const
    {
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->FindLoadedMaterialAsset(assetReference);
        const auto key = Project::IsEngineAssetReference(assetReference) ? assetReference : ResolveAssetPath(assetReference);
        const auto found = m_materialCache.find(key);
        return found == m_materialCache.end() ? nullptr : found->second;
    }

    render::Material *AssetManager::LoadMaterialAsset(const std::string &assetReference)
    {
        return LoadMaterialAsset(assetReference, false);
    }

    void AssetManager::ReloadMaterialAssets()
    {
        // Loading can grow the cache. Keep a stable list, and retain built-in
        // materials that have no file to reread.
        std::vector<std::string> references;
        references.reserve(m_materialCache.size());
        for (const auto &[reference, material] : m_materialCache)
            if (material && !Project::IsEngineAssetReference(reference))
                references.push_back(reference);
        for (const auto &reference : references)
            LoadMaterialAsset(reference, true);
        RefreshInstanceMaterialShaders();
        for (auto *reader : m_scopedReaders) reader->ReloadMaterialAssets();
    }

    void AssetManager::RefreshImportedAssets(const std::vector<std::string> &references)
    {
        std::unordered_set<std::string> paths;
        for (const auto &reference : references)
        {
            const auto path = ResolveAssetPath(reference);
            if (!path.empty() && !Project::IsEngineAssetReference(path)) paths.insert(path);
        }
        if (!m_ownedResources)
            for (const auto &path : paths) core::Engine::GetInstance().GetTextureManager().ReloadFileTexture(path);
        auto changed = [&](const auto &entry) { return paths.contains(ResolveAssetPath(entry.first)); };
        // Mesh and texture pointers are borrowed by live components. Eviction
        // changes future lookups without deleting those resources, matching the
        // existing SaveMeshAsset lifetime contract.
        std::erase_if(m_meshCache, changed);
        std::erase_if(m_textureCache, [&](const auto &entry)
        { return entry.second && paths.contains(ResolveAssetPath(entry.second->GetFilePath())); });
        std::erase_if(m_meshMetadataCache, changed);
        std::erase_if(m_meshMaterialReferenceCache, changed);
        std::vector<std::string> materials;
        for (const auto &[reference, material] : m_materialCache)
            if (material && paths.contains(ResolveAssetPath(reference))) materials.push_back(reference);
        // Material reload preserves each existing Material pointer and refreshes
        // its texture bindings after the texture lookup cache was invalidated.
        for (const auto &reference : materials) LoadMaterialAsset(reference, true);
        for (auto *reader : m_scopedReaders) reader->ReloadMaterialAssets();
    }

    render::Material *AssetManager::LoadMaterialAsset(const std::string &assetReference, bool reload)
    {
        const core::CpuScope scope("Material load");
        if (UsesSharedAssets(assetReference)) return m_ownedResources->sharedAssets->LoadMaterialAsset(assetReference, reload);
        if (assetReference.empty())
        {
            return nullptr;
        }

        // Scene deserialization resolves project asset references to absolute paths,
        // while editor panels generally retain their project:// references. Both
        // forms must resolve to the same cached Material so edits remain visible to
        // every component using the asset.
        const std::string cacheKey = Project::IsEngineAssetReference(assetReference)
                                         ? assetReference
                                         : ResolveAssetPath(assetReference);
        if (cacheKey.empty())
        {
            return nullptr;
        }

        auto it = m_materialCache.find(cacheKey);
        if (it != m_materialCache.end() && !reload)
        {
            return it->second;
        }
        render::Material *cachedMaterial = it != m_materialCache.end() ? it->second : nullptr;

        render::Material *material = nullptr;
        if (assetReference == Project::kBuiltinDefaultMaterialReference)
        {
            material = CreateDefaultMaterial();
        }
        else if (assetReference == Project::kBuiltinDefaultShadedMaterialReference)
        {
            material = CreateDefaultShadedMaterial();
        }
        else
        {
            const std::string materialPath = ResolveAssetPath(assetReference);
            std::string materialText;
            if (PlutoGE::content::ReadFile(materialPath, materialText))
            {
                // Its textures start decoding side by side on workers; the parse below then takes each one.
                PrefetchMaterialTextures(materialText);
                std::istringstream input(materialText);
                render::MaterialConfig config;
                std::string line;
                while (std::getline(input, line))
                {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    const auto delimiter = line.find('=');
                    if (delimiter == std::string::npos)
                    {
                        continue;
                    }

                    const std::string key = line.substr(0, delimiter);
                    const std::string value = line.substr(delimiter + 1);
                    if (key == "Color")
                    {
                        ParseVec4(value, config.color);
                    }
                    else if (key == "SurfaceType")
                    {
                        config.surfaceType = ParseSurfaceType(value);
                    }
                    else if (key == "AlphaMode")
                    {
                        config.alphaMode = value == "Blend" || value == "blend" || value == "2"
                                               ? render::AlphaMode::Blend
                                           : value == "Mask" || value == "mask" || value == "1"
                                               ? render::AlphaMode::Mask
                                               : render::AlphaMode::Opaque;
                    }
                    else if (key == "AlphaCutoff")
                    {
                        ParseFloat(value, config.alphaCutoff);
                    }
                    else if (key == "CastsShadow")
                    {
                        config.castsShadow = value == "true" || value == "1";
                    }
                    else if (key == "TwoSided")
                    {
                        config.twoSided = value == "true" || value == "1";
                    }
                    else if (key == "SeeThrough")
                    {
                        config.seeThrough = value == "true" || value == "1";
                    }
                    else if (key == "UvScale")
                    {
                        ParseVec2(value, config.uvScale);
                    }
                    else if (key == "Metallic")
                    {
                        ParseFloat(value, config.metallic);
                    }
                    else if (key == "Roughness")
                    {
                        ParseFloat(value, config.roughness);
                    }
                    else if (key == "Emission")
                    {
                        ParseVec3(value, config.emission);
                    }
                    else if (key == "Subsurface")
                    {
                        ParseFloat(value, config.subsurface);
                    }
                    else if (key == "SubsurfaceColor")
                    {
                        ParseVec3(value, config.subsurfaceColor);
                    }
                    else if (key == "SubsurfaceRadius")
                    {
                        ParseFloat(value, config.subsurfaceRadius);
                    }
                    else if (key == "DiffuseTransmission")
                    {
                        ParseFloat(value, config.diffuseTransmission);
                    }
                    else if (key == "DiffuseTransmissionColor")
                    {
                        ParseVec3(value, config.diffuseTransmissionColor);
                    }
                    else if (key == "DiffuseTransmissionAlbedoTint")
                    {
                        ParseFloat(value, config.diffuseTransmissionAlbedoTint);
                    }
                    else if (key == "Transmission")
                    {
                        ParseFloat(value, config.transmission);
                    }
                    else if (key == "Ior")
                    {
                        ParseFloat(value, config.ior);
                    }
                    else if (key == "Thickness")
                    {
                        ParseFloat(value, config.thickness);
                    }
                    else if (key == "AttenuationColor")
                    {
                        ParseVec3(value, config.attenuationColor);
                    }
                    else if (key == "AttenuationDistance")
                    {
                        ParseFloat(value, config.attenuationDistance);
                    }
                    else if (key == "FlipNormalY")
                    {
                        config.flipNormalY = value == "true" || value == "1";
                    }
                    else if (const auto *slot = render::FindMaterialTextureSlotByAssetKey(key))
                    {
                        // Emission is reloaded below in linear space when its channels turn out to be masks.
                        const std::string texturePath = ResolveMaterialTexturePath(value);
                        config.*slot->texture = texturePath.empty() ? nullptr : LoadTextureResource(texturePath.c_str(), slot->colorSpace);
                    }
                    else if (const auto *channelSlot = render::FindMaterialTextureSlotByChannelKey(key))
                    {
                        try
                        {
                            config.*channelSlot->channel = static_cast<render::TextureChannel>(std::clamp(std::stoi(value), 0, 3));
                        }
                        catch (...)
                        {
                        }
                    }
                    else if (key == "OcclusionStrength")
                    {
                        ParseFloat(value, config.occlusionStrength);
                        config.occlusionStrength = std::clamp(config.occlusionStrength, 0.0f, 1.0f);
                    }
                    else if (key == "ClearCoat")
                    {
                        ParseFloat(value, config.clearCoat);
                        config.clearCoat = std::clamp(config.clearCoat, 0.0f, 1.0f);
                    }
                    else if (key == "ClearCoatRoughness")
                    {
                        ParseFloat(value, config.clearCoatRoughness);
                        config.clearCoatRoughness = std::clamp(config.clearCoatRoughness, 0.0f, 1.0f);
                    }
                    else if (key == "Anisotropy")
                    {
                        ParseFloat(value, config.anisotropy);
                        config.anisotropy = std::clamp(config.anisotropy, 0.0f, 1.0f);
                    }
                    else if (key == "AnisotropyRotation")
                    {
                        ParseFloat(value, config.anisotropyRotation);
                        if (!std::isfinite(config.anisotropyRotation))
                            config.anisotropyRotation = 0.0f;
                    }
                    else if (key == "SheenColor")
                    {
                        ParseVec3(value, config.sheenColor);
                        config.sheenColor = glm::clamp(config.sheenColor, glm::vec3(0.0f), glm::vec3(1.0f));
                    }
                    else if (key == "SheenRoughness")
                    {
                        ParseFloat(value, config.sheenRoughness);
                        config.sheenRoughness = std::clamp(config.sheenRoughness, 0.0f, 1.0f);
                    }
                    else if (key == "EmissionChannelMask")
                        config.emissionChannelMask = value == "true" || value == "1";
                    else if (key == "EmissionRed" || key == "EmissionGreen" || key == "EmissionBlue")
                    {
                        const int channel = key == "EmissionRed" ? 0 : key == "EmissionGreen" ? 1 : 2;
                        config.emissionChannels[channel] = glm::max(ParseVec4Or(value, config.emissionChannels[channel]), glm::vec4(0));
                    }
                    else if (key == "EmissionTexCoord")
                    {
                        config.emissionTexCoord = value == "1" ? 1 : 0;
                    }
                    else if (key == "ShaderGraph")
                    {
                        config.shaderGraphReference = value;
                    }
                    else if(key=="ShaderGraphTexture") {
                        const auto fields=SplitFields(value);
                        if(fields.size()>=2)config.shaderGraphTextures.push_back({fields[0],fields[1]});
                    }
                    else if (key == "ShaderGraphVariable")
                    {
                        const auto fields = SplitFields(value);
                        if (fields.size() >= 3)
                        {
                            config.shaderGraphVariables.push_back(render::ShaderGraphVariable{
                                .name = fields[0],
                                .type = static_cast<render::ShaderGraphValueType>(std::clamp(ParseIntOr(fields[1], 0), 0, 3)),
                                .value = ParseVec4Or(fields[2], glm::vec4(0.0f)),
                            });
                        }
                    }
                }
                if (config.shaderGraphReference.empty())
                {
                    config.shaderGraphReference = std::string(Project::kBuiltinDefaultShaderGraphReference);
                }
                ResolveMaterialShaderGraph(config);
                if (config.emissionTexture && config.emissionChannelMask)
                    config.emissionTexture = LoadTextureResource(config.emissionTexture->GetFilePath().c_str(), render::TextureColorSpace::Linear);
                material = new render::Material(config);
            }
        }

        if (material)
        {
            if (cachedMaterial)
            {
                // Components and render-command caches share this pointer.
                // Replace its saved configuration, not the object itself.
                cachedMaterial->SetConfig(material->ReadConfig());
                delete material;
                material = cachedMaterial;
            }
            if (!cachedMaterial && m_ownedResources) m_ownedResources->materials.emplace_back(material);
            m_materialCache[cacheKey] = material;
        }
        else if (cachedMaterial)
        {
            // A temporarily missing file must not invalidate live scene data.
            material = cachedMaterial;
        }
        return material;
    }

    bool AssetManager::SaveMaterialAsset(const std::string &assetReference, const render::MaterialConfig &config, std::string *errorMessage)
    {

        if (IsImportedAsset(assetReference))
        {
            if (errorMessage) *errorMessage = "Imported assets are read-only. Extract an authored copy or change the source import settings.";
            return false;
        }
        std::unordered_set<std::string> textureNames;
        for (const auto &texture : config.shaderGraphTextures)
            if (texture.name.empty() || !textureNames.insert(texture.name).second ||
                texture.name.find_first_of("|\r\n") != std::string::npos || texture.reference.find_first_of("|\r\n") != std::string::npos)
            {
                if (errorMessage) *errorMessage = "Invalid or duplicate shader texture override.";
                return false;
            }
        auto resolvedConfig = config;
        if (!ResolveMaterialShaderGraph(resolvedConfig, errorMessage)) return false;
        bool graphLoaded=false;
        auto materialGraph=LoadShaderGraphAsset(config.shaderGraphReference,&graphLoaded);
        if(!graphLoaded) { if(errorMessage) *errorMessage="Shader asset could not be loaded: " + config.shaderGraphReference; return false; }
        if (!render::BuildShaderGraphProgram(materialGraph, config.shaderGraphVariables, errorMessage)) return false;

        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine material asset reference.";
            }
            return false;
        }

        const std::string materialPath = ResolveAssetPath(assetReference);
        if (materialPath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not resolve material asset path.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(materialPath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create material directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(materialPath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open material asset for writing.";
            }
            return false;
        }

        auto textureReference = [&](render::Texture *texture)
        {
            return texture ? PersistMaterialTexturePath(texture->GetFilePath()) : std::string{};
        };
        MaterialTextureReferences textures;
        for (const auto &slot : render::MaterialTextureSlots())
            textures[slot.slot] = textureReference(config.*slot.texture);
        auto persistedConfig = config;
        persistedConfig.shaderGraphReference = PersistDependencyReference(persistedConfig.shaderGraphReference);
        for (auto &texture : persistedConfig.shaderGraphTextures)
            texture.reference = PersistDependencyReference(texture.reference);
        if (!WriteMaterialAsset(output, persistedConfig, textures, errorMessage)) return false;
        output.close();
        if (!output)
        {
            if (errorMessage) *errorMessage = "Failed to finish material asset.";
            return false;
        }

        const std::string cacheKey = ResolveAssetPath(assetReference);
        if (auto cachedMaterial = m_materialCache.find(cacheKey); cachedMaterial != m_materialCache.end() && cachedMaterial->second)
        {
            render::MaterialConfig cachedConfig = config;
            std::unordered_map<std::string, render::Texture *> reloadedTextures;
            auto reloadTexture = [&](render::Texture *texture, render::TextureColorSpace colorSpace) -> render::Texture *
            {
                if (!texture)
                {
                    return nullptr;
                }

                const std::string persistedPath = PersistMaterialTexturePath(texture->GetFilePath());
                const std::string resolvedPath = ResolveMaterialTexturePath(persistedPath);
                if (resolvedPath.empty())
                {
                    return nullptr;
                }

                const std::string cacheKey = resolvedPath + (colorSpace == render::TextureColorSpace::SRGB ? "#srgb" : "#linear");
                auto [textureIt, inserted] = reloadedTextures.emplace(cacheKey, nullptr);
                if (inserted)
                {
                    textureIt->second = LoadTextureResource(resolvedPath.c_str(), colorSpace);
                }
                return textureIt->second;
            };

            for (const auto &slot : render::MaterialTextureSlots())
                cachedConfig.*slot.texture = reloadTexture(config.*slot.texture, render::GetMaterialTextureColorSpace(config, slot.slot));
            if (cachedConfig.shaderGraphReference.empty())
            {
                cachedConfig.shaderGraphReference = std::string(Project::kBuiltinDefaultShaderGraphReference);
            }
            ResolveMaterialShaderGraph(cachedConfig);
            cachedMaterial->second->SetConfig(cachedConfig);
        }

        return true;
    }

    ParticleSystemAsset AssetManager::LoadParticleSystemAsset(const std::string &assetReference, bool *loaded)
    {
        if (loaded)
        {
            *loaded = false;
        }

        if (assetReference.empty())
        {
            return CreateDefaultParticleSystemAsset();
        }

        if (auto cached = m_particleSystemCache.find(assetReference); cached != m_particleSystemCache.end())
        {
            if (loaded)
            {
                *loaded = true;
            }
            return cached->second;
        }

        // Built into the engine: no file to read.
        if (auto builtin = FindBuiltinParticleSystemAsset(assetReference))
        {
            if (loaded)
            {
                *loaded = true;
            }
            m_particleSystemCache.emplace(assetReference, *builtin);
            return *builtin;
        }

        const std::string particlePath = ResolveAssetPath(assetReference);
        if (particlePath.empty() || std::filesystem::path(particlePath).extension() != ".plutoparticles")
        {
            return CreateDefaultParticleSystemAsset();
        }

        PlutoGE::content::InputFile input(particlePath);
        if (!input.is_open())
        {
            return CreateDefaultParticleSystemAsset();
        }

        ParticleSystemAsset asset = CreateDefaultParticleSystemAsset();
        bool sawHeader = false;
        bool sawLighting = false;
        std::string line;
        while (std::getline(input, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto delimiter = line.find('=');
            if (delimiter == std::string::npos)
            {
                continue;
            }

            const std::string key = line.substr(0, delimiter);
            const std::string value = line.substr(delimiter + 1);
            if (key == "ParticleSystemVersion")
                sawHeader = true;
            else if (key == "PlayOnAwake")
                asset.playOnAwake = ParseBoolValue(value);
            else if (key == "Looping")
                asset.looping = ParseBoolValue(value);
            else if (key == "Prewarm")
                asset.prewarm = ParseBoolValue(value);
            else if (key == "Duration")
                asset.duration = std::max(ParseFloatValue(value, asset.duration), 0.0001f);
            else if (key == "MaxParticles")
                asset.maxParticles = std::clamp(ParseIntValue(value, asset.maxParticles), 1, 200000);
            else if (key == "StartLifetime")
                asset.startLifetime = std::max(ParseFloatValue(value, asset.startLifetime), 0.0001f);
            else if (key == "LifetimeVariation")
                asset.lifetimeVariation = std::clamp(ParseFloatValue(value, asset.lifetimeVariation), 0.0f, 1.0f);
            else if (key == "StartSpeed")
                asset.startSpeed = std::max(ParseFloatValue(value, asset.startSpeed), 0.0f);
            else if (key == "SpeedVariation")
                asset.speedVariation = std::clamp(ParseFloatValue(value, asset.speedVariation), 0.0f, 1.0f);
            else if (key == "StartSize")
                asset.startSize = std::max(ParseFloatValue(value, asset.startSize), 0.0f);
            else if (key == "SizeVariation")
                asset.sizeVariation = std::clamp(ParseFloatValue(value, asset.sizeVariation), 0.0f, 1.0f);
            else if (key == "StartColor")
                asset.startColor = glm::clamp(ParseVec4Value(value, asset.startColor), glm::vec4(0.0f), glm::vec4(1.0f));
            else if (key == "ColorOverLifetimeEnabled")
                asset.colorOverLifetimeEnabled = ParseBoolValue(value);
            else if (key == "EndColor")
                asset.endColor = glm::clamp(ParseVec4Value(value, asset.endColor), glm::vec4(0.0f), glm::vec4(1.0f));
            else if (key == "SizeOverLifetimeEnabled")
                asset.sizeOverLifetimeEnabled = ParseBoolValue(value);
            else if (key == "EndSize")
                asset.endSize = std::max(ParseFloatValue(value, asset.endSize), 0.0f);
            else if (key == "GravityModifier")
                asset.gravityModifier = ParseFloatValue(value, asset.gravityModifier);
            else if (key == "Drag")
                asset.drag = std::max(ParseFloatValue(value, asset.drag), 0.0f);
            else if (key == "Buoyancy")
                asset.buoyancy = ParseFloatValue(value, asset.buoyancy);
            else if (key == "WindVelocity")
                asset.windVelocity = ParseVec3Value(value, asset.windVelocity);
            else if (key == "SceneWindDrag")
                asset.sceneWindDrag = std::max(ParseFloatValue(value, asset.sceneWindDrag), 0.0f);
            else if (key == "SceneWindScale")
                asset.sceneWindScale = SanitizedSceneWindScale(ParseFloatValue(value, asset.sceneWindScale));
            else if (key == "VelocityStretch")
                asset.velocityStretch = std::max(ParseFloatValue(value, asset.velocityStretch), 0.0f);
            else if (key == "TurbulenceStrength")
                asset.turbulenceStrength = std::max(ParseFloatValue(value, asset.turbulenceStrength), 0.0f);
            else if (key == "TurbulenceFrequency")
                asset.turbulenceFrequency = std::max(ParseFloatValue(value, asset.turbulenceFrequency), 0.0001f);
            else if (key == "RotationSpeed")
                asset.rotationSpeed = ParseFloatValue(value, asset.rotationSpeed);
            else if (key == "RotationSpeedVariation")
                asset.rotationSpeedVariation = std::clamp(ParseFloatValue(value, asset.rotationSpeedVariation), 0.0f, 1.0f);
            else if (key == "StartRotation")
                asset.startRotation = ParseFloatValue(value, asset.startRotation);
            else if (key == "StartRotationVariation")
                asset.startRotationVariation = std::clamp(ParseFloatValue(value, asset.startRotationVariation), 0.0f, 180.0f);
            else if (key == "FadeInFraction")
                asset.fadeInFraction = std::clamp(ParseFloatValue(value, asset.fadeInFraction), 0.0f, 1.0f);
            else if (key == "FadeOutFraction")
                asset.fadeOutFraction = std::clamp(ParseFloatValue(value, asset.fadeOutFraction), 0.0f, 1.0f);
            else if (key == "EmissionRateOverTime")
                asset.emissionRateOverTime = std::max(ParseFloatValue(value, asset.emissionRateOverTime), 0.0f);
            else if (key == "BurstTime")
                asset.burstTime = std::max(ParseFloatValue(value, asset.burstTime), 0.0f);
            else if (key == "BurstCount")
                asset.burstCount = std::max(ParseIntValue(value, asset.burstCount), 0);
            else if (key == "SimulationSpace")
                asset.simulationSpace = ParseParticleSimulationSpace(value);
            else if (key == "Shape")
                asset.shape = ParseParticleShape(value);
            else if (key == "ShapeSize")
                asset.shapeSize = glm::max(ParseVec3Value(value, asset.shapeSize), glm::vec3(0.0f));
            else if (key == "ShapeRadius")
                asset.shapeRadius = std::max(ParseFloatValue(value, asset.shapeRadius), 0.0f);
            else if (key == "ConeAngle")
                asset.coneAngle = std::clamp(ParseFloatValue(value, asset.coneAngle), 0.0f, 89.0f);
            else if (key == "RenderShape")
                asset.renderShape = ParseParticleRenderShape(value);
            else if (key == "RenderMode")
                asset.renderMode = ParseParticleRenderMode(value);
            else if (key == "MaterialAsset")
                asset.materialAssetReference = value;
            else if (key == "FlipbookColumns")
                asset.flipbookColumns = std::clamp(ParseIntValue(value, asset.flipbookColumns), 1, 64);
            else if (key == "FlipbookRows")
                asset.flipbookRows = std::clamp(ParseIntValue(value, asset.flipbookRows), 1, 64);
            else if (key == "FlipbookFramesPerSecond")
                asset.flipbookFramesPerSecond = std::max(ParseFloatValue(value, asset.flipbookFramesPerSecond), 0.0f);
            else if (key == "FlipbookLooping")
                asset.flipbookLooping = ParseBoolValue(value);
            else if (key == "FlipbookRandomStart")
                asset.flipbookRandomStart = ParseBoolValue(value);
            else if (key == "SoftParticlesEnabled")
                asset.softParticlesEnabled = ParseBoolValue(value);
            else if (key == "SoftParticleDistance")
                asset.softParticleDistance = std::max(ParseFloatValue(value, asset.softParticleDistance), 0.0001f);
            else if (key == "Lighting")
            {
                asset.lighting = ParseParticleLighting(value);
                sawLighting = true;
            }
            else if (key == "SmokeLightingEnabled")
            {
                // Written before Lighting replaced it; a Lighting line, wherever it stands, takes precedence.
                if (ParseBoolValue(value) && !sawLighting)
                    asset.lighting = ParticleLighting::Smoke;
            }
            else if (key == "SmokeLightingStrength")
                asset.smokeLightingStrength = std::clamp(ParseFloatValue(value, asset.smokeLightingStrength), 0.0f, 1.0f);
            else if (key == "SmokeAmbient")
                asset.smokeAmbient = std::clamp(ParseFloatValue(value, asset.smokeAmbient), 0.0f, 1.0f);
            else if (key == "VolumeDensity")
                asset.volumeDensity = std::max(ParseFloatValue(value, asset.volumeDensity), 0.0f);
            else if (key == "VolumeNoiseStrength")
                asset.volumeNoiseStrength = std::clamp(ParseFloatValue(value, asset.volumeNoiseStrength), 0.0f, 1.0f);
            else if (key == "VolumeNoiseFrequency")
                asset.volumeNoiseFrequency = std::max(ParseFloatValue(value, asset.volumeNoiseFrequency), 0.0001f);
            else if (key == "VolumeEdgeSoftness")
                asset.volumeEdgeSoftness = std::max(ParseFloatValue(value, asset.volumeEdgeSoftness), 0.01f);
            else if (key == "VolumeSelfShadow")
                asset.volumeSelfShadow = std::clamp(ParseFloatValue(value, asset.volumeSelfShadow), 0.0f, 4.0f);
            else if (key == "VolumeConserveMass")
                asset.volumeConserveMass = ParseBoolValue(value);
            else if (key == "ScatteringAnisotropy")
                asset.scattering.anisotropy = ParseFloatValue(value, asset.scattering.anisotropy);
            else if (key == "ScatteringSunStrength")
                asset.scattering.sunStrength = ParseFloatValue(value, asset.scattering.sunStrength);
            else if (key == "ScatteringAmbientStrength")
                asset.scattering.ambientStrength = ParseFloatValue(value, asset.scattering.ambientStrength);
            else if (key == "ScatteringSunShadows")
                asset.scattering.sunShadows = ParseBoolValue(value);
            else if (key == "CameraVolumeSize")
                asset.cameraVolume.size = ParseVec3Value(value, asset.cameraVolume.size);
            else if (key == "CameraVolumeEdgeFade")
                asset.cameraVolume.edgeFade = ParseFloatValue(value, asset.cameraVolume.edgeFade);
            else if (key == "NearFadeDistance")
                asset.viewFade.nearDistance = ParseFloatValue(value, asset.viewFade.nearDistance);
            else if (key == "MinScreenSize")
                asset.viewFade.minScreenSize = ParseFloatValue(value, asset.viewFade.minScreenSize);
            else if (key == "WetWeatherFade")
                asset.wetWeatherFade = SanitizedWetWeatherFade(ParseFloatValue(value, asset.wetWeatherFade));
            else if (key == "CollisionEnabled")
                asset.collisionEnabled = ParseBoolValue(value);
            else if (key == "CollisionMode")
                asset.collisionMode = ParseParticleCollisionMode(value);
            else if (key == "CollisionDampening")
                asset.collisionDampening = std::clamp(ParseFloatValue(value, asset.collisionDampening), 0.0f, 1.0f);
            else if (key == "CollisionBounce")
                asset.collisionBounce = std::max(ParseFloatValue(value, asset.collisionBounce), 0.0f);
            else if (key == "CollisionLifetimeLoss")
                asset.collisionLifetimeLoss = std::clamp(ParseFloatValue(value, asset.collisionLifetimeLoss), 0.0f, 1.0f);
            else if (key == "CollisionRadius")
                asset.collisionRadius = std::max(ParseFloatValue(value, asset.collisionRadius), 0.0f);
            else if (key == "CollisionMaxChecksPerFrame")
                asset.collisionMaxChecksPerFrame = std::clamp(ParseIntValue(value, asset.collisionMaxChecksPerFrame), 0, 200000);
            else if (key == "TrailsEnabled")
                asset.trailsEnabled = ParseBoolValue(value);
            else if (key == "TrailLifetime")
                asset.trailLifetime = std::max(ParseFloatValue(value, asset.trailLifetime), 0.0f);
            else if (key == "TrailWidth")
                asset.trailWidth = std::max(ParseFloatValue(value, asset.trailWidth), 0.0f);
            else if (key == "TrailInheritParticleColor")
                asset.trailInheritParticleColor = ParseBoolValue(value);
            else if (key == "TrailMaterialAsset")
                asset.trailMaterialAssetReference = value;
            else if (key == "CollisionSubEmitterAsset")
                asset.collisionSubEmitterAssetReference = value;
            else if (key == "CollisionSubEmitterCount")
                asset.collisionSubEmitterCount = std::max(ParseIntValue(value, asset.collisionSubEmitterCount), 0);
            else if (key == "DeathSubEmitterAsset")
                asset.deathSubEmitterAssetReference = value;
            else if (key == "DeathSubEmitterCount")
                asset.deathSubEmitterCount = std::max(ParseIntValue(value, asset.deathSubEmitterCount), 0);
        }

        if (!sawHeader)
        {
            return CreateDefaultParticleSystemAsset();
        }
        asset.scattering = Sanitized(asset.scattering);
        asset.cameraVolume = Sanitized(asset.cameraVolume);
        asset.viewFade = Sanitized(asset.viewFade);

        m_particleSystemCache[assetReference] = asset;
        if (loaded)
        {
            *loaded = true;
        }
        return asset;
    }

    bool AssetManager::SaveParticleSystemAsset(const std::string &assetReference, const ParticleSystemAsset &asset, std::string *errorMessage)
    {
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
            {
                *errorMessage = "Cannot save an empty or engine particle system asset reference.";
            }
            return false;
        }

        const std::string particlePath = ResolveAssetPath(assetReference);
        if (particlePath.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Could not resolve particle system asset path.";
            }
            return false;
        }

        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(particlePath).parent_path(), errorCode);
        if (errorCode)
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to create particle system asset directory: " + errorCode.message();
            }
            return false;
        }

        std::ofstream output(particlePath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to open particle system asset for writing.";
            }
            return false;
        }

        output << "ParticleSystemVersion=2\n";
        output << "PlayOnAwake=" << (asset.playOnAwake ? "true" : "false") << "\n";
        output << "Looping=" << (asset.looping ? "true" : "false") << "\n";
        output << "Prewarm=" << (asset.prewarm ? "true" : "false") << "\n";
        output << "Duration=" << asset.duration << "\n";
        output << "MaxParticles=" << asset.maxParticles << "\n";
        output << "StartLifetime=" << asset.startLifetime << "\n";
        output << "LifetimeVariation=" << asset.lifetimeVariation << "\n";
        output << "StartSpeed=" << asset.startSpeed << "\n";
        output << "SpeedVariation=" << asset.speedVariation << "\n";
        output << "StartSize=" << asset.startSize << "\n";
        output << "SizeVariation=" << asset.sizeVariation << "\n";
        output << "StartColor=" << asset.startColor.r << "," << asset.startColor.g << "," << asset.startColor.b << "," << asset.startColor.a << "\n";
        output << "ColorOverLifetimeEnabled=" << (asset.colorOverLifetimeEnabled ? "true" : "false") << "\n";
        output << "EndColor=" << asset.endColor.r << "," << asset.endColor.g << "," << asset.endColor.b << "," << asset.endColor.a << "\n";
        output << "SizeOverLifetimeEnabled=" << (asset.sizeOverLifetimeEnabled ? "true" : "false") << "\n";
        output << "EndSize=" << asset.endSize << "\n";
        output << "GravityModifier=" << asset.gravityModifier << "\n";
        output << "Drag=" << asset.drag << "\n";
        output << "Buoyancy=" << asset.buoyancy << "\n";
        output << "WindVelocity=" << asset.windVelocity.x << "," << asset.windVelocity.y << "," << asset.windVelocity.z << "\n";
        output << "SceneWindDrag=" << asset.sceneWindDrag << "\n";
        output << "SceneWindScale=" << asset.sceneWindScale << "\n";
        output << "VelocityStretch=" << asset.velocityStretch << "\n";
        output << "TurbulenceStrength=" << asset.turbulenceStrength << "\n";
        output << "TurbulenceFrequency=" << asset.turbulenceFrequency << "\n";
        output << "RotationSpeed=" << asset.rotationSpeed << "\n";
        output << "RotationSpeedVariation=" << asset.rotationSpeedVariation << "\n";
        output << "StartRotation=" << asset.startRotation << "\n";
        output << "StartRotationVariation=" << asset.startRotationVariation << "\n";
        output << "FadeInFraction=" << asset.fadeInFraction << "\n";
        output << "FadeOutFraction=" << asset.fadeOutFraction << "\n";
        output << "EmissionRateOverTime=" << asset.emissionRateOverTime << "\n";
        output << "BurstTime=" << asset.burstTime << "\n";
        output << "BurstCount=" << asset.burstCount << "\n";
        output << "SimulationSpace=" << ToString(asset.simulationSpace) << "\n";
        output << "Shape=" << ToString(asset.shape) << "\n";
        output << "ShapeSize=" << asset.shapeSize.x << "," << asset.shapeSize.y << "," << asset.shapeSize.z << "\n";
        output << "ShapeRadius=" << asset.shapeRadius << "\n";
        output << "ConeAngle=" << asset.coneAngle << "\n";
        output << "RenderShape=" << ToString(asset.renderShape) << "\n";
        output << "RenderMode=" << ToString(asset.renderMode) << "\n";
        output << "MaterialAsset=" << asset.materialAssetReference << "\n";
        output << "FlipbookColumns=" << asset.flipbookColumns << "\n";
        output << "FlipbookRows=" << asset.flipbookRows << "\n";
        output << "FlipbookFramesPerSecond=" << asset.flipbookFramesPerSecond << "\n";
        output << "FlipbookLooping=" << (asset.flipbookLooping ? "true" : "false") << "\n";
        output << "FlipbookRandomStart=" << (asset.flipbookRandomStart ? "true" : "false") << "\n";
        output << "SoftParticlesEnabled=" << (asset.softParticlesEnabled ? "true" : "false") << "\n";
        output << "SoftParticleDistance=" << asset.softParticleDistance << "\n";
        output << "Lighting=" << ToString(asset.lighting) << "\n";
        output << "SmokeLightingStrength=" << asset.smokeLightingStrength << "\n";
        output << "SmokeAmbient=" << asset.smokeAmbient << "\n";
        output << "VolumeDensity=" << asset.volumeDensity << "\n";
        output << "VolumeNoiseStrength=" << asset.volumeNoiseStrength << "\n";
        output << "VolumeNoiseFrequency=" << asset.volumeNoiseFrequency << "\n";
        output << "VolumeEdgeSoftness=" << asset.volumeEdgeSoftness << "\n";
        output << "VolumeSelfShadow=" << asset.volumeSelfShadow << "\n";
        output << "VolumeConserveMass=" << (asset.volumeConserveMass ? "true" : "false") << "\n";
        output << "ScatteringAnisotropy=" << asset.scattering.anisotropy << "\n";
        output << "ScatteringSunStrength=" << asset.scattering.sunStrength << "\n";
        output << "ScatteringAmbientStrength=" << asset.scattering.ambientStrength << "\n";
        output << "ScatteringSunShadows=" << (asset.scattering.sunShadows ? "true" : "false") << "\n";
        output << "CameraVolumeSize=" << asset.cameraVolume.size.x << "," << asset.cameraVolume.size.y << ","
               << asset.cameraVolume.size.z << "\n";
        output << "CameraVolumeEdgeFade=" << asset.cameraVolume.edgeFade << "\n";
        output << "NearFadeDistance=" << asset.viewFade.nearDistance << "\n";
        output << "MinScreenSize=" << asset.viewFade.minScreenSize << "\n";
        output << "WetWeatherFade=" << asset.wetWeatherFade << "\n";
        output << "CollisionEnabled=" << (asset.collisionEnabled ? "true" : "false") << "\n";
        output << "CollisionMode=" << ToString(asset.collisionMode) << "\n";
        output << "CollisionDampening=" << asset.collisionDampening << "\n";
        output << "CollisionBounce=" << asset.collisionBounce << "\n";
        output << "CollisionLifetimeLoss=" << asset.collisionLifetimeLoss << "\n";
        output << "CollisionRadius=" << asset.collisionRadius << "\n";
        output << "CollisionMaxChecksPerFrame=" << asset.collisionMaxChecksPerFrame << "\n";
        output << "TrailsEnabled=" << (asset.trailsEnabled ? "true" : "false") << "\n";
        output << "TrailLifetime=" << asset.trailLifetime << "\n";
        output << "TrailWidth=" << asset.trailWidth << "\n";
        output << "TrailInheritParticleColor=" << (asset.trailInheritParticleColor ? "true" : "false") << "\n";
        output << "TrailMaterialAsset=" << asset.trailMaterialAssetReference << "\n";
        output << "CollisionSubEmitterAsset=" << asset.collisionSubEmitterAssetReference << "\n";
        output << "CollisionSubEmitterCount=" << asset.collisionSubEmitterCount << "\n";
        output << "DeathSubEmitterAsset=" << asset.deathSubEmitterAssetReference << "\n";
        output << "DeathSubEmitterCount=" << asset.deathSubEmitterCount << "\n";

        if (!output.good())
        {
            if (errorMessage)
            {
                *errorMessage = "Failed to write particle system asset.";
            }
            return false;
        }

        m_particleSystemCache[assetReference] = asset;
        return true;
    }

    PostProcessPresetAsset AssetManager::LoadPostProcessPresetAsset(const std::string &assetReference, bool *loaded)
    {
        if (loaded)
            *loaded = false;
        if (assetReference.empty())
            return {};
        if (auto preview = m_postProcessPresetPreviews.find(assetReference); preview != m_postProcessPresetPreviews.end())
        {
            if (loaded)
                *loaded = true;
            return preview->second;
        }
        if (auto cached = m_postProcessPresetCache.find(assetReference); cached != m_postProcessPresetCache.end())
        {
            if (loaded)
                *loaded = true;
            return cached->second;
        }

        const std::string path = ResolveAssetPath(assetReference);
        if (path.empty() || std::filesystem::path(path).extension() != ".plutopostprocess")
            return {};
        PlutoGE::content::InputFile input(path);
        std::string header;
        int version = 0;
        std::size_t effectCount = 0;
        if (!(input >> header >> version >> effectCount) || header != "PostProcessPresetVersion" || version != 1)
            return {};

        PostProcessPresetAsset asset;
        for (std::size_t effectIndex = 0; effectIndex < effectCount; ++effectIndex)
        {
            std::string record;
            PostProcessEffectAsset effect;
            std::size_t parameterCount = 0;
            if (!(input >> record >> std::quoted(effect.typeName) >> effect.enabled >> parameterCount) || record != "Effect")
                return {};
            for (std::size_t parameterIndex = 0; parameterIndex < parameterCount; ++parameterIndex)
            {
                render::PostProcessParameter parameter;
                int type = 0;
                std::size_t enumOptionCount = 0;
                if (!(input >> record >> type >> std::quoted(parameter.name) >> std::quoted(parameter.value) >> enumOptionCount) || record != "Parameter")
                    return {};
                parameter.type = static_cast<render::PostProcessParameterType>(type);
                for (std::size_t optionIndex = 0; optionIndex < enumOptionCount; ++optionIndex)
                {
                    std::string option;
                    if (!(input >> std::quoted(option)))
                        return {};
                    parameter.enumOptions.push_back(std::move(option));
                }
                effect.parameters.push_back(std::move(parameter));
            }
            asset.effects.push_back(std::move(effect));
        }
        MigrateRetiredPostProcessEffects(asset.effects, "Post-process preset '" + assetReference + "'");
        m_postProcessPresetCache[assetReference] = asset;
        if (loaded)
            *loaded = true;
        return asset;
    }

    bool AssetManager::SavePostProcessPresetAsset(const std::string &assetReference, const PostProcessPresetAsset &asset, std::string *errorMessage)
    {
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference))
        {
            if (errorMessage)
                *errorMessage = "Cannot save an empty or engine post process preset reference.";
            return false;
        }
        const std::string path = ResolveAssetPath(assetReference);
        if (path.empty() || std::filesystem::path(path).extension() != ".plutopostprocess")
        {
            if (errorMessage)
                *errorMessage = "Could not resolve post process preset path.";
            return false;
        }
        std::error_code errorCode;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), errorCode);
        std::ofstream output(path, std::ios::trunc);
        if (errorCode || !output.is_open())
        {
            if (errorMessage)
                *errorMessage = "Failed to open post process preset for writing.";
            return false;
        }
        output << "PostProcessPresetVersion 1 " << asset.effects.size() << '\n';
        for (const auto &effect : asset.effects)
        {
            output << "Effect " << std::quoted(effect.typeName) << ' ' << effect.enabled << ' ' << effect.parameters.size() << '\n';
            for (const auto &parameter : effect.parameters)
            {
                output << "Parameter " << static_cast<int>(parameter.type) << ' ' << std::quoted(parameter.name) << ' '
                       << std::quoted(parameter.value) << ' ' << parameter.enumOptions.size();
                for (const auto &option : parameter.enumOptions)
                    output << ' ' << std::quoted(option);
                output << '\n';
            }
        }
        if (!output.good())
        {
            if (errorMessage)
                *errorMessage = "Failed to write post process preset.";
            return false;
        }
        m_postProcessPresetCache[assetReference] = asset;
        m_postProcessPresetPreviews.erase(assetReference);
        BumpPostProcessPresetRevision(assetReference);
        return true;
    }

    std::uint64_t AssetManager::GetPostProcessPresetRevision(const std::string &assetReference) const
    {
        const auto found = m_postProcessPresetRevisions.find(assetReference);
        return found == m_postProcessPresetRevisions.end() ? 0 : found->second;
    }

    void AssetManager::SetPostProcessPresetPreview(const std::string &assetReference, PostProcessPresetAsset asset)
    {
        if (assetReference.empty())
            return;
        if (const auto existing = m_postProcessPresetPreviews.find(assetReference);
            existing != m_postProcessPresetPreviews.end() && existing->second == asset)
            return;
        m_postProcessPresetPreviews[assetReference] = std::move(asset);
        BumpPostProcessPresetRevision(assetReference);
    }

    void AssetManager::ClearPostProcessPresetPreview(const std::string &assetReference)
    {
        if (m_postProcessPresetPreviews.erase(assetReference) > 0)
            BumpPostProcessPresetRevision(assetReference);
    }

    void AssetManager::BumpPostProcessPresetRevision(const std::string &assetReference)
    {
        m_postProcessPresetRevisions[assetReference] = ++m_lastPostProcessPresetRevision;
    }

    std::string AssetManager::GetAssetPath(const std::string &relativePath) const
    {
        return (std::filesystem::path(m_assetDirectory) / std::filesystem::path(relativePath)).lexically_normal().string();
    }

    std::string AssetManager::ResolveAssetPath(const std::string &assetPath) const
    {
        if (const auto *alias = FindRetainedAlias(assetPath))
            return alias->empty() ? std::string{} : ResolveAssetPath(*alias);
        if (IsUnresolvedRetainedReference(assetPath)) return {};
        if (UsesSharedAssets(assetPath)) return m_ownedResources->sharedAssets->ResolveAssetPath(assetPath);
        if (assetPath.starts_with("asset://"))
        {
            AssetReference identity;
            if (!ParseAssetReference(assetPath, identity)) return {};
            const auto location = ResolveAssetReference(identity);
            // Catalog locations describe storage, never another identity alias.
            if (location.empty() || location.starts_with("asset://")) return {};
            return ResolveAssetPath(location);
        }

        if (assetPath.empty() || Project::IsEngineAssetReference(assetPath))
        {
            return assetPath;
        }

        if (Project::IsProjectAssetReference(assetPath))
        {
            if (m_projectRootDirectory.empty())
            {
                return {};
            }

            if (m_storage)
                if (const auto *storage = m_storage->Find(assetPath)) return storage->available ? NormalizePath(storage->path.string()) : std::string{};
            const auto relativePath = std::filesystem::path(std::string(assetPath.substr(Project::kProjectAssetScheme.size())));
            return NormalizePath(((std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory) / relativePath).string());
        }

        return NormalizePath(assetPath);
    }

    std::string AssetManager::ResolveMeshAssetSourcePath(const std::string &assetReference)
    {
        const std::string meshAssetPath = ResolveAssetPath(assetReference);
        if (meshAssetPath.empty() || std::filesystem::path(meshAssetPath).extension() != ".plutomesh")
        {
            return meshAssetPath;
        }

        const auto &metadata = GetMeshAssetMetadata(assetReference);
        if (!metadata.sourceAssetReference.empty())
        {
            if (Project::IsProjectAssetReference(metadata.sourceAssetReference) ||
                Project::IsEngineAssetReference(metadata.sourceAssetReference))
            {
                return ResolveAssetPath(metadata.sourceAssetReference);
            }

            const auto sourcePath = std::filesystem::path(metadata.sourceAssetReference);
            return sourcePath.is_absolute()
                       ? sourcePath.lexically_normal().string()
                       : (std::filesystem::path(meshAssetPath).parent_path() / sourcePath).lexically_normal().string();
        }

        // Legacy text assets stored Source= directly. Binary versions 1-3 did
        // not persist source metadata and fall through to the editor's stem lookup.
        PlutoGE::content::InputFile input(meshAssetPath);
        if (!input.is_open())
        {
            return {};
        }

        std::string line;
        while (std::getline(input, line))
        {
            constexpr std::string_view kSourcePrefix = "Source=";
            if (line.rfind(kSourcePrefix, 0) != 0)
            {
                continue;
            }

            const std::string sourceReference = line.substr(kSourcePrefix.size());
            if (Project::IsProjectAssetReference(sourceReference) || Project::IsEngineAssetReference(sourceReference))
            {
                return ResolveAssetPath(sourceReference);
            }

            const auto sourcePath = std::filesystem::path(sourceReference);
            if (sourcePath.is_absolute())
            {
                return sourcePath.lexically_normal().string();
            }

            return (std::filesystem::path(meshAssetPath).parent_path() / sourcePath).lexically_normal().string();
        }

        return {};
    }

    std::filesystem::path AssetManager::GetMeshAssetMaterialOverridePath(const std::string &assetReference) const
    {
        if (assetReference.empty() || Project::IsEngineAssetReference(assetReference)) return {};
        if (assetReference.starts_with("asset://"))
        {
            AssetReference identity;
            if (!ParseAssetReference(assetReference, identity)) return {};
            const auto location = ResolveAssetReference(identity);
            if (location.empty() || location.starts_with("asset://")) return {};
            return GetMeshAssetMaterialOverridePath(location);
        }
        if (Project::IsProjectAssetReference(assetReference))
        {
            if (m_projectRootDirectory.empty()) return {};
            std::filesystem::path root;
            if (!content::ResolveDirectoryForCreation(std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory, root)) return {};
            const auto relative = std::filesystem::path(assetReference.substr(Project::kProjectAssetScheme.size()));
            if (relative.empty() || relative.has_root_path()) return {};
            const auto path = (root / relative).lexically_normal();
            if (!content::IsPathWithinDirectory(path, root)) return {};
            std::filesystem::path parent;
            if (!content::ResolveDirectoryForCreation(path.parent_path(), parent) ||
                !content::IsPathWithinDirectory(parent, root, true)) return {};
            return std::filesystem::path(parent / path.filename()).concat(".materials");
        }
        const auto resolved = ResolveAssetPath(assetReference);
        if (resolved.empty()) return {};
        const auto physical = std::filesystem::absolute(resolved).lexically_normal();
        if (m_storage)
        {
            if (const auto reference = m_storage->FindReferenceByPath(physical)) return GetMeshAssetMaterialOverridePath(*reference);
            const auto library = std::filesystem::absolute(std::filesystem::path(m_projectRootDirectory) / "Library").lexically_normal();
            if (content::IsPathWithinDirectory(physical, library)) return {};
        }
        return physical.empty() ? std::filesystem::path{} : std::filesystem::path(physical).concat(".materials");
    }

    std::string AssetManager::PersistAssetPath(const std::string &filePath) const
    {
        if (const auto *alias = FindRetainedAlias(filePath)) return alias->empty() ? std::string{} : PersistLogicalReference(*alias);
        if (IsUnresolvedRetainedReference(filePath)) return {};
        if (UsesSharedAssets(filePath)) return m_ownedResources->sharedAssets->PersistAssetPath(filePath);
        if (filePath.empty() || filePath.starts_with("asset://") || Project::IsEngineAssetReference(filePath))
        {
            return filePath;
        }

        if (Project::IsProjectAssetReference(filePath)) return PersistLogicalReference(filePath);

        if (m_projectRootDirectory.empty())
        {
            return NormalizePath(filePath);
        }

        const auto normalizedPath = std::filesystem::path(NormalizePath(filePath));
        if (m_storage)
            if (const auto reference = m_storage->FindReferenceByPath(normalizedPath)) return PersistLogicalReference(*reference);
        const auto assetDirectory = (std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory).lexically_normal();
        std::filesystem::path relativePath;
        if (TryMakeRelativePath(normalizedPath, assetDirectory, relativePath))
        {
            return PersistLogicalReference(std::string(Project::kProjectAssetScheme) + relativePath.generic_string());
        }

        return normalizedPath.string();
    }

    std::string AssetManager::ResolveMaterialTexturePath(const std::string &texturePath) const
    {
        if (const auto *alias = FindRetainedAlias(texturePath)) return alias->empty() ? std::string{} : ResolveAssetPath(*alias);
        if (IsUnresolvedRetainedReference(texturePath)) return {};
        if (texturePath.empty() || texturePath.starts_with("asset://") || Project::IsEngineAssetReference(texturePath) ||
            Project::IsProjectAssetReference(texturePath) || std::filesystem::path(texturePath).is_absolute())
        {
            return ResolveAssetPath(texturePath);
        }

        if (m_projectRootDirectory.empty())
            return NormalizePath(texturePath);
        return NormalizePath(((std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory) /
                              std::filesystem::path(texturePath))
                                 .string());
    }

    std::string AssetManager::PersistMaterialTexturePath(const std::string &texturePath) const
    {
        if (const auto *alias = FindRetainedAlias(texturePath)) return alias->empty() ? std::string{} : PersistLogicalReference(*alias);
        if (IsUnresolvedRetainedReference(texturePath)) return {};
        if (UsesSharedAssets(texturePath)) return m_ownedResources->sharedAssets->PersistMaterialTexturePath(texturePath);
        if (texturePath.empty() || texturePath.starts_with("asset://") || Project::IsEngineAssetReference(texturePath))
            return texturePath;

        if (Project::IsProjectAssetReference(texturePath))
        {
            const auto logical = PersistLogicalReference(texturePath);
            if (logical.starts_with("asset://")) return logical;
            return std::filesystem::path(std::string(texturePath.substr(Project::kProjectAssetScheme.size()))).generic_string();
        }

        if (m_projectRootDirectory.empty())
            return std::filesystem::path(texturePath).generic_string();

        const auto assetDirectory = (std::filesystem::path(m_projectRootDirectory) / m_projectAssetDirectory).lexically_normal();
        const auto path = std::filesystem::path(texturePath);
        if (m_storage && path.is_absolute())
            if (const auto reference = m_storage->FindReferenceByPath(path)) return PersistLogicalReference(*reference);
        const auto normalizedPath = path.is_absolute() ? path.lexically_normal() : (assetDirectory / path).lexically_normal();
        std::filesystem::path relativePath;
        if (TryMakeRelativePath(normalizedPath, assetDirectory, relativePath))
        {
            const auto logical = PersistLogicalReference(std::string(Project::kProjectAssetScheme) + relativePath.generic_string());
            return logical.starts_with("asset://") ? logical : relativePath.generic_string();
        }

        // External textures remain absolute because no valid asset-relative
        // reference exists. Importing them into Assets will make subsequent saves relative.
        return normalizedPath.generic_string();
    }

    void AssetManager::SetProjectContext(const std::string &projectRootDirectory, const std::string &projectAssetDirectory, std::uint32_t assetPipelineVersion)
    {
        m_catalog.reset();
        if (m_ownedResources) m_ownedResources->aliases.clear();
        m_storage.reset();
        m_logicalReferenceTypes.clear();
        m_assetPipelineVersion = assetPipelineVersion;
        m_stableIdReferenceCache.clear();
        m_modelResolutionCache.clear();
        m_surfaceResponseCache.clear();
        m_projectRootDirectory = NormalizePath(projectRootDirectory);
        m_projectAssetDirectory = projectAssetDirectory.empty() ? "Assets" : projectAssetDirectory;
        if (content::IsMounted(m_projectRootDirectory))
        {
            content::InputFile identities(std::filesystem::path(m_projectRootDirectory) / "PlutoAssetIds.manifest");
            std::string line;
            while (std::getline(identities, line))
            {
                const auto tab = line.find('\t');
                if (tab != std::string::npos) m_stableIdReferenceCache[line.substr(0, tab)] = line.substr(tab + 1);
            }
        }
    }

    void AssetManager::ClearProjectContext()
    {
        m_catalog.reset();
        if (m_ownedResources) m_ownedResources->aliases.clear();
        m_storage.reset();
        m_logicalReferenceTypes.clear();
        m_assetPipelineVersion = 1;
        m_stableIdReferenceCache.clear();
        m_modelResolutionCache.clear();
        m_surfaceResponseCache.clear();
        // project:// references name different files in the next project.
        m_postProcessPresetCache.clear();
        m_postProcessPresetPreviews.clear();
        {
            std::scoped_lock lock(m_animationClipCacheMutex);
            m_animationClipCache.clear();
        }
        m_projectRootDirectory.clear();
        m_projectAssetDirectory = "Assets";
    }
}
