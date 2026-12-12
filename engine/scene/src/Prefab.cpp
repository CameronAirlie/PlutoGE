#include "PlutoGE/assets/SceneFormat.h"
#include "PlutoGE/scene/components/SequencerComponent.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/FilesystemPaths.h"
#include "PlutoGE/scene/components/CameraRigComponent.h"
#include "PlutoGE/scene/components/IKComponent.h"
#include "PlutoGE/scene/Prefab.h"
#include "PlutoGE/scene/ComponentRegistry.h"

#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/ActiveRagdollComponent.h"
#include "PlutoGE/scene/components/RagdollTuningComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/ClothComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/RigidbodyComponent.h"
#include "PlutoGE/scene/components/NavAgentComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/SkeletonAttachmentComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/SoundListenerComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/render/Camera.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <stdexcept>
#include "PlutoGE/assets/AssetDatabase.h"
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace PlutoGE::scene
{
    namespace
    {
        std::filesystem::path ResolvePrefabComparisonPath(const std::filesystem::path &path)
        {
            // Virtual mount keys retain their lexical root (including Windows aliases).
            if (content::IsMounted(path)) return std::filesystem::absolute(path).lexically_normal();
            if (std::filesystem::exists(path)) return std::filesystem::canonical(path);
            std::filesystem::path parent;
            std::string error;
            const auto absolute = std::filesystem::absolute(path);
            if (!content::ResolveDirectoryForCreation(absolute.parent_path(), parent, &error))
                throw std::runtime_error(error);
            return (parent / absolute.filename()).lexically_normal();
        }

        using ProfileClock = std::chrono::steady_clock;
        double ElapsedMs(ProfileClock::time_point start)
        {
            return std::chrono::duration<double, std::milli>(ProfileClock::now() - start).count();
        }

        unsigned PrefabFormatPolicy()
        {
            const auto &context = core::Engine::GetInstance().GetAssetManager();
            return context.GetProjectRootDirectory().empty() ? assets::kAffineSceneProjectVersion : context.GetAssetPipelineVersion();
        }

        struct CachedPrefab
        {
            std::filesystem::file_time_type lastWriteTime{};
            bool hasLastWriteTime = false;
            unsigned projectFormatVersion = 1;
            std::unique_ptr<Scene> scene;
            std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> dependencies;
            std::uint64_t fingerprint = 0;
        };

        // Order-independent mix of every dependency file's content hash.
        std::uint64_t ComputeFingerprint(
            const std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> &dependencies)
        {
            std::vector<std::pair<std::string, std::uint64_t>> sorted;
            sorted.reserve(dependencies.size());
            for (const auto &[path, stamp] : dependencies)
                sorted.emplace_back(path, stamp.second);
            std::sort(sorted.begin(), sorted.end());
            std::uint64_t hash = 0xcbf29ce484222325ull;
            for (const auto &[path, contentHash] : sorted)
            {
                hash ^= contentHash + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
                hash *= 0x100000001b3ull;
            }
            return hash == 0 ? 1 : hash;
        }

        std::unordered_map<std::string, CachedPrefab> &PrefabCache()
        {
            static std::unordered_map<std::string, CachedPrefab> cache;
            return cache;
        }

        std::mutex &PrefabStateMutex()
        {
            static std::mutex mutex;
            return mutex;
        }

        PrefabInstantiationProfile g_latestProfile;
        PrefabInstantiationProfile g_maximumProfile;
        thread_local PrefabInstantiationProfile *g_activeProfile = nullptr;

        std::string ResolvePrefabPath(std::string_view reference)
        {
            auto &assetManager = core::Engine::GetInstance().GetAssetManager();
            const std::string resolved = assetManager.ResolveAssetPath(std::string(reference));
            if (!resolved.empty())
            {
                return resolved;
            }

            return std::string(reference);
        }

        std::string ResolveComponentTypeName(const Component &component)
        {
            return ComponentRegistry::Get().GetTypeName(component);
        }

        std::unique_ptr<Component> CreateComponentForType(std::string_view componentType)
        {
            return ComponentRegistry::Get().Create(componentType);
        }

        void RemoveAllComponents(Entity &entity)
        {
            std::vector<Component *> components;
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                components.insert(components.end(), bucket.begin(), bucket.end());
            }

            for (auto *component : components)
            {
                entity.RemoveComponent(component);
            }
        }

        void CopyComponent(Component &destination, const Component &source)
        {
            destination.SetEnabled(source.IsEnabled());
            auto properties = source.Serialize();
            const auto *sourceMesh = dynamic_cast<const MeshComponent *>(&source);
            if (auto *mesh = dynamic_cast<MeshComponent *>(&destination); mesh && sourceMesh && sourceMesh->GetRetainedAssetReader())
                mesh->DeserializeWithAssetManager(properties, sourceMesh->GetRetainedAssetReader());
            else destination.Deserialize(properties);
        }

        void CopyEntityFields(Entity &destination, const Entity &source)
        {
            destination.SetName(source.GetName());
            destination.SetTags(source.GetTags());
            destination.SetActive(source.IsSelfActive());
            destination.SetPosition(source.GetPosition());
            destination.SetRotation(source.GetRotation());
            destination.SetScale(source.GetScale());
            destination.SetLocalTransformCorrection(source.GetLocalTransformCorrection());

            RemoveAllComponents(destination);
            for (const auto &bucket : source.GetComponentBuckets())
            {
                for (const auto *sourceComponent : bucket)
                {
                    if (!sourceComponent)
                    {
                        continue;
                    }

                    auto typeName = ResolveComponentTypeName(*sourceComponent);
                    const auto constructionStart = ProfileClock::now();
                    auto component = CreateComponentForType(typeName);
                    const double constructionMs = ElapsedMs(constructionStart);
                    if (g_activeProfile)
                        g_activeProfile->componentConstructionMs += constructionMs;
                    if (!component)
                    {
                        continue;
                    }

                    auto *destinationComponent = destination.AddComponent(component.release());
                    const auto deserializeStart = ProfileClock::now();
                    CopyComponent(*destinationComponent, *sourceComponent);
                    const double componentMs = constructionMs + ElapsedMs(deserializeStart);
                    if (g_activeProfile)
                    {
                        g_activeProfile->componentDeserializationMs += componentMs - constructionMs;
                        g_activeProfile->componentTypeTotalsMs[typeName] += componentMs;
                        if (componentMs > g_activeProfile->slowestComponentMs)
                        {
                            g_activeProfile->slowestComponentMs = componentMs;
                            g_activeProfile->slowestComponentType = typeName;
                        }
                    }
                }
            }
        }

        std::unique_ptr<Entity> CloneEntityRecursive(const Entity &source,
                                                     const std::string &prefabReference,
                                                     bool isRoot)
        {
            auto clone = std::make_unique<Entity>(EntityConfig{.name = source.GetName()});
            clone->SetActive(source.IsSelfActive());
            clone->SetPosition(source.GetPosition());
            clone->SetRotation(source.GetRotation());
            clone->SetScale(source.GetScale());
            clone->SetLocalTransformCorrection(source.GetLocalTransformCorrection());
            clone->SetPrefabLink(prefabReference, source.GetID(), isRoot);

            for (const auto &bucket : source.GetComponentBuckets())
            {
                for (const auto *sourceComponent : bucket)
                {
                    if (!sourceComponent)
                    {
                        continue;
                    }

                    auto component = CreateComponentForType(ResolveComponentTypeName(*sourceComponent));
                    if (!component)
                    {
                        continue;
                    }

                    auto *cloneComponent = clone->AddComponent(component.release());
                    CopyComponent(*cloneComponent, *sourceComponent);
                }
            }

            for (auto *sourceChild : source.GetChildren())
            {
                if (!sourceChild)
                {
                    continue;
                }

                auto child = CloneEntityRecursive(*sourceChild, prefabReference, false);
                auto *childPtr = child.get();
                clone->AddChild(childPtr);
                child.release();
            }

            return clone;
        }

        // `preferredIds` maps prefab entity IDs to the scene IDs their previous clones had: reusing them keeps scene
        // files stable and keeps references from outside the instance valid when an instance is rebuilt.
        Entity *CloneEntityTreeIntoScene(Scene &scene,
                                         const Entity &source,
                                         const std::string &prefabReference,
                                         Entity *parent,
                                         bool isRoot,
                                         const std::unordered_map<EntityID, EntityID> *preferredIds = nullptr)
        {
            EntityID id = 0;
            if (preferredIds)
                if (const auto preferred = preferredIds->find(source.GetID());
                    preferred != preferredIds->end() && !scene.FindEntityByID(preferred->second))
                    id = preferred->second;
            auto clone = std::make_unique<Entity>(id, EntityConfig{.name = source.GetName()});
            auto *clonePtr = clone.get();
            scene.AddEntity(std::move(clone), parent);
            CopyEntityFields(*clonePtr, source);
            clonePtr->SetPrefabLink(prefabReference, source.GetID(), isRoot);

            for (auto *sourceChild : source.GetChildren())
            {
                if (sourceChild)
                {
                    CloneEntityTreeIntoScene(scene, *sourceChild, prefabReference, clonePtr, false, preferredIds);
                }
            }

            return clonePtr;
        }

        Entity *CloneEntityTreeIntoScenePreservingIds(Scene &scene, const Entity &source, Entity *parent)
        {
            const EntityID serializedId = source.GetPrefabEntityID() != 0 ? source.GetPrefabEntityID() : source.GetID();
            auto clone = std::make_unique<Entity>(serializedId, EntityConfig{.name = source.GetName()});
            auto *clonePtr = clone.get();
            scene.AddEntity(std::move(clone), parent);
            CopyEntityFields(*clonePtr, source);
            clonePtr->SetPrefabLink(source.GetPrefabSource(), source.GetPrefabEntityID(), source.IsPrefabInstanceRoot());
            for (const auto &overridePath : source.GetPrefabOverrides())
            {
                clonePtr->AddPrefabOverride(overridePath);
            }

            for (auto *sourceChild : source.GetChildren())
            {
                // Transient children (generated content) never reach a prefab.
                if (sourceChild && !sourceChild->IsTransient())
                {
                    CloneEntityTreeIntoScenePreservingIds(scene, *sourceChild, clonePtr);
                }
            }

            return clonePtr;
        }

        Entity *DuplicateEntityTreeIntoScene(Scene &scene, const Entity &source, Entity *parent, bool preservePrefabLink)
        {
            auto clone = std::make_unique<Entity>(EntityConfig{.name = source.GetName()});
            auto *clonePtr = clone.get();
            scene.AddEntity(std::move(clone), parent);
            CopyEntityFields(*clonePtr, source);
            if (preservePrefabLink && !source.GetPrefabSource().empty())
            {
                clonePtr->SetPrefabLink(source.GetPrefabSource(), source.GetPrefabEntityID(), source.IsPrefabInstanceRoot());
                for (const auto &overridePath : source.GetPrefabOverrides())
                {
                    clonePtr->AddPrefabOverride(overridePath);
                }
            }

            for (auto *sourceChild : source.GetChildren())
            {
                // A duplicate regenerates its own transient children; copying them would double them.
                if (sourceChild && !sourceChild->IsTransient())
                {
                    DuplicateEntityTreeIntoScene(scene, *sourceChild, clonePtr, preservePrefabLink);
                }
            }

            return clonePtr;
        }

        void BuildEntityIdRemap(const Entity &source,
                                const Entity &clone,
                                std::unordered_map<EntityID, EntityID> &entityIdRemap)
        {
            entityIdRemap[source.GetID()] = clone.GetID();

            const auto &sourceChildren = source.GetChildren();
            const auto &cloneChildren = clone.GetChildren();
            const std::size_t childCount = std::min(sourceChildren.size(), cloneChildren.size());
            for (std::size_t childIndex = 0; childIndex < childCount; ++childIndex)
            {
                if (sourceChildren[childIndex] && cloneChildren[childIndex])
                {
                    BuildEntityIdRemap(*sourceChildren[childIndex], *cloneChildren[childIndex], entityIdRemap);
                }
            }
        }

        void RemapScriptEntityReferences(Entity &entity,
                                         const std::unordered_map<EntityID, EntityID> &entityIdRemap)
        {
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                for (auto *component : bucket)
                {
                    if (auto *sequencer = dynamic_cast<SequencerComponent *>(component)) sequencer->RemapBindings(entityIdRemap);
                    auto *navAgent = dynamic_cast<NavAgentComponent *>(component);
                    auto *cameraRig = dynamic_cast<CameraRigComponent *>(component);
                    if (!navAgent && !cameraRig && !dynamic_cast<IKComponent *>(component))
                    {
                        continue;
                    }

                    auto properties = component->Serialize();
                    for (auto &property : properties)
                    {
                        if (property.type != PropertyType::Entity && property.name != "Target Entity")
                        {
                            continue;
                        }

                        try
                        {
                            const auto sourceId = static_cast<EntityID>(std::stoul(property.value));
                            if (const auto remapped = entityIdRemap.find(sourceId);
                                remapped != entityIdRemap.end())
                            {
                                property.value = std::to_string(remapped->second);
                            }
                        }
                        catch (...)
                        {
                        }
                    }
                    component->Deserialize(properties);
                }
            }

            for (auto *scriptComponent : entity.GetComponents<ScriptComponent>())
            {
                if (scriptComponent)
                {
                    scriptComponent->RemapEntityReferences(entityIdRemap);
                }
            }

            for (auto *child : entity.GetChildren())
            {
                if (child)
                {
                    RemapScriptEntityReferences(*child, entityIdRemap);
                }
            }
        }

        void RemapClonedScriptEntityReferences(const Entity &source, Entity &clone)
        {
            std::unordered_map<EntityID, EntityID> entityIdRemap;
            BuildEntityIdRemap(source, clone, entityIdRemap);
            RemapScriptEntityReferences(clone, entityIdRemap);
        }

        std::optional<std::string> CaptureOverrideValue(const Entity &, std::string_view);
        void ApplyOverrideValue(Entity &, std::string_view, std::string_view);
        bool IsRetiredOverride(const Entity &, std::string_view);

        struct VariantPatch { EntityID entity; std::string path, value; };
        struct VariantData { std::string base; std::vector<VariantPatch> patches; };
        std::string EscapeVariant(std::string_view value)
        {
            std::string out;
            for (char c : value)
            {
                if (c == '\\') out += "\\\\";
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else if (c == '\t') out += "\\t";
                else out += c;
            }
            return out;
        }
        std::string UnescapeVariant(std::string_view value)
        {
            std::string out;
            for (size_t i = 0; i < value.size(); ++i)
            {
                char c = value[i];
                if (c == '\\' && i + 1 < value.size())
                {
                    c = value[++i];
                    if (c == 'n') c = '\n'; else if (c == 'r') c = '\r'; else if (c == 't') c = '\t';
                }
                out += c;
            }
            return out;
        }
        bool ReadVariant(const std::string &path, VariantData &data)
        {
            PlutoGE::content::InputFile input(path);
            std::string header;
            std::getline(input, header);
            if (!header.empty() && header.back() == '\r') header.pop_back();
            if (header != "VARIANT\t1") return false;
            std::string record;
            if (!(input >> record >> std::quoted(data.base)) || record != "BASE" || data.base.empty())
                throw std::runtime_error("Invalid variant base: " + path);
            std::set<std::pair<EntityID, std::string>> seen;
            while (input >> record)
            {
                VariantPatch patch;
                if (record != "OVERRIDE" || !(input >> patch.entity >> std::quoted(patch.path) >> std::quoted(patch.value)) ||
                    !patch.entity || !seen.emplace(patch.entity, patch.path).second || seen.size() > 100000)
                    throw std::runtime_error("Invalid variant override: " + path);
                patch.path = UnescapeVariant(patch.path);
                patch.value = UnescapeVariant(patch.value);
                data.patches.push_back(std::move(patch));
            }
            if (!input.eof()) throw std::runtime_error("Cannot read variant: " + path);
            return true;
        }
        std::unique_ptr<Scene> ResolvePrefab(std::string_view reference, std::set<std::string> &stack,
            std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> &dependencies, bool geometryPreview = false)
        {
            const auto path = ResolvePrefabComparisonPath(ResolvePrefabPath(reference)).string();
            if (stack.size() >= 64 || !stack.insert(path).second)
                throw std::runtime_error("Prefab dependency cycle: " + path);
            std::error_code timestampError;
            const auto modified = content::LastWriteTime(path, timestampError);
            if (timestampError)
                throw std::runtime_error("Cannot read prefab " + path + ": " + timestampError.message());
            dependencies[path] = {modified, assets::AssetDatabase::HashFile(path)};
            VariantData variant;
            std::unique_ptr<Scene> scene;
            if (ReadVariant(path, variant))
            {
                scene = ResolvePrefab(variant.base, stack, dependencies, geometryPreview);
                for (const auto &patch : variant.patches)
                {
                    if (geometryPreview && patch.path.starts_with("Component:") &&
                        !patch.path.starts_with("Component:MeshComponent:") &&
                        !patch.path.starts_with("Component:ColliderComponent:")) continue;
                    auto *entity = scene->FindEntityByID(patch.entity);
                    if (entity && IsRetiredOverride(*entity, patch.path)) continue;
                    if (!entity || !CaptureOverrideValue(*entity, patch.path))
                        throw std::runtime_error("Variant override target no longer exists: " + patch.path + " in " + path);
                    ApplyOverrideValue(*entity, patch.path, patch.value);
                }
            }
            else
            {
                std::string error;
                scene = geometryPreview ? SceneSerializer::LoadGeometryPreview(path, &error)
                                        : SceneSerializer::Load(path, &error);
                if (!scene || !error.empty()) throw std::runtime_error("Cannot load prefab " + path + ": " + error);
            }
            stack.erase(path);
            return scene;
        }
        std::unique_ptr<Scene> LoadPrefabScene(std::string_view reference, std::string *error,
            std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> *dependenciesOut = nullptr)
        {
            if (error) error->clear();
            try
            {
                std::set<std::string> stack;
                std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> dependencies;
                auto scene = ResolvePrefab(reference, stack, dependencies);
                if (dependenciesOut) *dependenciesOut = std::move(dependencies);
                return scene;
            }
            catch (const std::exception &exception) { if (error) *error = exception.what(); return nullptr; }
        }
        bool DependenciesCurrent(const CachedPrefab &cached)
        {
            if (cached.projectFormatVersion != PrefabFormatPolicy()) return false;
            for (const auto &[path, timestamp] : cached.dependencies)
            {
                std::error_code error;
                const auto current = content::LastWriteTime(path, error);
                if (error || current != timestamp.first || assets::AssetDatabase::HashFile(path) != timestamp.second) return false;
            }
            return true;
        }
        bool DependsOn(std::string_view reference, std::string_view target)
        {
            std::set<std::string> seen;
            try
            {
                const auto targetPath = ResolvePrefabComparisonPath(ResolvePrefabPath(target));
                std::string next(reference);
                while (seen.size() < 64)
                {
                    auto path = ResolvePrefabComparisonPath(ResolvePrefabPath(next));
                    if (path == targetPath) return true;
                    if (!seen.insert(path.string()).second) return false;
                    VariantData variant;
                    if (!ReadVariant(path.string(), variant)) return false;
                    next = variant.base;
                }
            }
            catch (...) {}
            return false;
        }

        Scene *LoadCachedPrefabScene(std::string_view prefabReference, std::string *errorMessage,
                                     bool *cacheHit = nullptr, double *resolutionMs = nullptr,
                                     double *parsingMs = nullptr, std::string *resolvedPathOut = nullptr,
                                     std::uint64_t *fingerprintOut = nullptr)
        {
            const auto resolutionStart = ProfileClock::now();
            const std::string resolvedPath = ResolvePrefabPath(prefabReference);
            if (resolutionMs) *resolutionMs = ElapsedMs(resolutionStart);
            if (resolvedPathOut) *resolvedPathOut = resolvedPath;
            std::error_code timestampError;
            const auto lastWriteTime = content::LastWriteTime(resolvedPath, timestampError);
            const bool hasLastWriteTime = !timestampError;

            std::scoped_lock lock(PrefabStateMutex());
            auto &cache = PrefabCache();
            auto cached = cache.find(resolvedPath);
            if (cached != cache.end() &&
                DependenciesCurrent(cached->second) && cached->second.hasLastWriteTime == hasLastWriteTime &&
                (!hasLastWriteTime || cached->second.lastWriteTime == lastWriteTime))
            {
                if (cacheHit) *cacheHit = true;
                if (parsingMs) *parsingMs = 0.0;
                if (fingerprintOut) *fingerprintOut = cached->second.fingerprint;
                return cached->second.scene.get();
            }

            if (cacheHit) *cacheHit = false;
            const auto parsingStart = ProfileClock::now();
            std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> dependencies;
            auto loadedScene = LoadPrefabScene(prefabReference, errorMessage, &dependencies);
            if (parsingMs) *parsingMs = ElapsedMs(parsingStart);
            if (!loadedScene)
            {
                return nullptr;
            }

            CachedPrefab entry{
                .lastWriteTime = lastWriteTime,
                .hasLastWriteTime = hasLastWriteTime,
                .projectFormatVersion = PrefabFormatPolicy(),
                .scene = std::move(loadedScene),
                .dependencies = std::move(dependencies),
            };
            entry.fingerprint = ComputeFingerprint(entry.dependencies);
            auto [iterator, inserted] = cache.insert_or_assign(resolvedPath, std::move(entry));
            (void)inserted;
            if (fingerprintOut) *fingerprintOut = iterator->second.fingerprint;
            return iterator->second.scene.get();
        }

        Entity *FindPrefabEntity(Scene &prefabScene, EntityID prefabEntityId)
        {
            if (prefabEntityId != 0)
            {
                if (auto *entity = prefabScene.FindEntityByID(prefabEntityId))
                {
                    return entity;
                }
            }

            const auto roots = prefabScene.GetRootEntities();
            return roots.empty() ? nullptr : roots.front();
        }

        Component *FindFirstComponentByType(Entity &entity, std::string_view componentType)
        {
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                for (auto *component : bucket)
                {
                    if (component && ResolveComponentTypeName(*component) == componentType)
                    {
                        return component;
                    }
                }
            }

            return nullptr;
        }

        const Component *FindFirstComponentByType(const Entity &entity, std::string_view componentType)
        {
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                for (auto *component : bucket)
                {
                    if (component && ResolveComponentTypeName(*component) == componentType)
                    {
                        return component;
                    }
                }
            }

            return nullptr;
        }

        // Whether `path` overrides a component property that files may still name but the component no longer has.
        bool IsRetiredOverride(const Entity &entity, std::string_view path)
        {
            constexpr std::string_view prefix = "Component:";
            if (!path.starts_with(prefix)) return false;
            const auto remainder = path.substr(prefix.size());
            const auto separator = remainder.find(':');
            if (separator == std::string_view::npos) return false;
            const auto *component = FindFirstComponentByType(entity, remainder.substr(0, separator));
            return component && component->IsRetiredProperty(remainder.substr(separator + 1));
        }

        std::optional<std::string> CaptureOverrideValue(const Entity &entity, std::string_view path)
        {
            if (path == "Name")
                return entity.GetName();
            if (path == "Tags")
            {
                std::string tags;
                for (const auto &tag : entity.GetTags())
                {
                    if (!tags.empty())
                    {
                        tags += "\n";
                    }
                    tags += tag;
                }
                return tags;
            }
            if (path == "Active")
                return entity.IsSelfActive() ? "1" : "0";
            if (path == "Transform.LinearCorrection")
            {
                const auto &context = core::Engine::GetInstance().GetAssetManager();
                if (!context.GetProjectRootDirectory().empty() && context.GetAssetPipelineVersion() < assets::kAffineSceneProjectVersion)
                    return std::nullopt;
                return SerializeLinearTransformCorrection(entity.GetLocalTransformCorrection());
            }
            if (path == "Transform.Position")
            {
                const auto value = entity.GetPosition();
                return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
            }
            if (path == "Transform.Rotation")
            {
                const auto value = entity.GetRotation();
                return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
            }
            if (path == "Transform.Scale")
            {
                const auto value = entity.GetScale();
                return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
            }

            constexpr std::string_view prefix = "Component:";
            if (path.rfind(prefix, 0) != 0)
            {
                return std::nullopt;
            }

            const auto remainder = path.substr(prefix.size());
            const auto separator = remainder.find(':');
            if (separator == std::string_view::npos)
            {
                return std::nullopt;
            }

            const auto componentType = remainder.substr(0, separator);
            const auto propertyName = remainder.substr(separator + 1);
            const auto *component = FindFirstComponentByType(entity, componentType);
            if (!component)
            {
                return std::nullopt;
            }

            if (propertyName == "Enabled")
            {
                return component->IsEnabled() ? "1" : "0";
            }

            for (const auto &property : component->Serialize())
            {
                if (property.name == propertyName)
                {
                    return property.value;
                }
            }

            return std::nullopt;
        }

        void ApplyOverrideValue(Entity &entity, std::string_view path, std::string_view value)
        {
            if (path == "Name")
            {
                entity.SetName(std::string(value));
                return;
            }
            if (path == "Tags")
            {
                std::vector<std::string> tags;
                std::string text(value);
                std::size_t start = 0;
                while (start <= text.size())
                {
                    const auto end = text.find('\n', start);
                    auto tag = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                    if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) == tags.end())
                    {
                        tags.push_back(std::move(tag));
                    }
                    if (end == std::string::npos)
                    {
                        break;
                    }
                    start = end + 1;
                }
                entity.SetTags(std::move(tags));
                return;
            }
            if (path == "Active")
            {
                entity.SetActive(value == "1" || value == "true" || value == "True");
                return;
            }
            if (path == "Transform.LinearCorrection")
            {
                const auto &context = core::Engine::GetInstance().GetAssetManager();
                if (!context.GetProjectRootDirectory().empty() && context.GetAssetPipelineVersion() < assets::kAffineSceneProjectVersion)
                    throw std::runtime_error("Affine prefab overrides require project version 4.");
                glm::mat4 correction;
                if (!ParseLinearTransformCorrection(value, correction) || !entity.SetLocalTransformCorrection(correction))
                    throw std::runtime_error("Invalid affine transform override.");
                return;
            }
            if (path == "Transform.Position" || path == "Transform.Rotation" || path == "Transform.Scale")
            {
                glm::vec3 parsed{0.0f};
                std::sscanf(std::string(value).c_str(), "%f,%f,%f", &parsed.x, &parsed.y, &parsed.z);
                if (path == "Transform.Position")
                    entity.SetPosition(parsed);
                else if (path == "Transform.Rotation")
                    entity.SetRotation(parsed);
                else
                    entity.SetScale(parsed);
                return;
            }

            constexpr std::string_view prefix = "Component:";
            if (path.rfind(prefix, 0) != 0)
            {
                return;
            }

            const auto remainder = path.substr(prefix.size());
            const auto separator = remainder.find(':');
            if (separator == std::string_view::npos)
            {
                return;
            }

            const auto componentType = remainder.substr(0, separator);
            const auto propertyName = remainder.substr(separator + 1);
            auto *component = FindFirstComponentByType(entity, componentType);
            if (!component)
            {
                return;
            }

            if (propertyName == "Enabled")
            {
                component->SetEnabled(value == "1" || value == "true" || value == "True");
                return;
            }

            auto properties = component->Serialize();
            for (auto &property : properties)
            {
                if (property.name == propertyName)
                {
                    property.value = std::string(value);
                    component->Deserialize(properties);
                    return;
                }
            }
            // Components leave out properties at their default (a mesh's material slot showing the model's own material,
            // for one), so the prefab may not list what its instance overrides. The instance had it when the value was
            // captured: add it.
            properties.push_back({std::string(propertyName), PropertyType::String, std::string(value)});
            component->Deserialize(properties);
        }

        void CollectPrefabRoots(Entity *entity, std::vector<Entity *> &roots, std::string_view prefabReference)
        {
            if (!entity)
            {
                return;
            }

            if (entity->IsPrefabInstanceRoot() &&
                (prefabReference.empty() || DependsOn(entity->GetPrefabSource(), prefabReference)))
            {
                roots.push_back(entity);
                return;
            }

            for (auto *child : entity->GetChildren())
            {
                CollectPrefabRoots(child, roots, prefabReference);
            }
        }

        void CollectEntitiesRecursive(Entity *entity, std::vector<Entity *> &entities)
        {
            if (!entity || entity->IsTransient())
            {
                return;
            }

            entities.push_back(entity);
            for (auto *child : entity->GetChildren())
            {
                CollectEntitiesRecursive(child, entities);
            }
        }

        Entity *FindEntityByPrefabId(Entity *entity, EntityID prefabEntityId)
        {
            if (!entity)
            {
                return nullptr;
            }

            if (entity->GetPrefabEntityID() == prefabEntityId)
            {
                return entity;
            }

            for (auto *child : entity->GetChildren())
            {
                if (auto *match = FindEntityByPrefabId(child, prefabEntityId))
                {
                    return match;
                }
            }

            return nullptr;
        }

        // Entity-typed properties hold scene IDs. A prefab cannot own a reference
        // to an entity outside its hierarchy; such values belong to the instance.
        bool CanReferenceEntities(const Component &component)
        {
            return dynamic_cast<const ScriptComponent *>(&component) || dynamic_cast<const NavAgentComponent *>(&component) ||
                   dynamic_cast<const CameraRigComponent *>(&component) || dynamic_cast<const IKComponent *>(&component);
        }

        std::optional<EntityID> ParseEntityReference(const Property &property)
        {
            if (property.type != PropertyType::Entity)
                return std::nullopt;
            try
            {
                const auto id = static_cast<EntityID>(std::stoul(property.value));
                return id == 0 ? std::nullopt : std::optional<EntityID>(id);
            }
            catch (...)
            {
                return std::nullopt;
            }
        }

        bool IsWithin(const Entity *entity, const Entity &root)
        {
            for (; entity; entity = entity->GetParent())
                if (entity == &root)
                    return true;
            return false;
        }

        // Keeps references from an instance to scene entities outside it, such as
        // a HUD's player, across refresh, revert and apply. Paths address the
        // first component of a type, matching CaptureOverrideValue.
        void CollectExternalReferenceOverrides(const Entity &entity, const Entity &instanceRoot, const Scene &scene,
                                               std::vector<std::pair<std::string, std::string>> &overrides)
        {
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                for (const auto *component : bucket)
                {
                    if (!component || !CanReferenceEntities(*component))
                        continue;
                    const auto typeName = ResolveComponentTypeName(*component);
                    if (typeName.empty() || FindFirstComponentByType(entity, typeName) != component)
                        continue;
                    for (const auto &property : component->Serialize())
                    {
                        const auto id = ParseEntityReference(property);
                        const auto *target = id ? scene.FindEntityByID(*id) : nullptr;
                        if (!target || IsWithin(target, instanceRoot))
                            continue;
                        auto path = "Component:" + typeName + ":" + property.name;
                        if (std::none_of(overrides.begin(), overrides.end(), [&](const auto &entry) { return entry.first == path; }))
                            overrides.emplace_back(std::move(path), property.value);
                    }
                }
            }
        }

        void ClearExternalEntityReferences(Entity &entity, const Scene &prefabScene)
        {
            for (const auto &bucket : entity.GetComponentBuckets())
            {
                for (auto *component : bucket)
                {
                    if (!component || !CanReferenceEntities(*component))
                        continue;
                    auto properties = component->Serialize();
                    bool changed = false;
                    for (auto &property : properties)
                    {
                        if (const auto id = ParseEntityReference(property); id && !prefabScene.FindEntityByID(*id))
                        {
                            property.value = "0";
                            changed = true;
                        }
                    }
                    if (changed)
                        component->Deserialize(properties);
                }
            }
            for (auto *child : entity.GetChildren())
                if (child)
                    ClearExternalEntityReferences(*child, prefabScene);
        }

        bool IsExternalReferenceOverride(const Entity &entity, std::string_view path, const Scene &prefabScene)
        {
            constexpr std::string_view prefix = "Component:";
            if (!path.starts_with(prefix))
                return false;
            const auto remainder = path.substr(prefix.size());
            const auto separator = remainder.find(':');
            if (separator == std::string_view::npos)
                return false;
            const auto *component = FindFirstComponentByType(entity, remainder.substr(0, separator));
            if (!component || !CanReferenceEntities(*component))
                return false;
            for (const auto &property : component->Serialize())
            {
                if (property.name == remainder.substr(separator + 1))
                {
                    const auto id = ParseEntityReference(property);
                    return id && !prefabScene.FindEntityByID(*id);
                }
            }
            return false;
        }

        bool SaveSingleEntityScene(const Entity &entity,
                                   const std::filesystem::path &filePath,
                                   bool clearPrefabLink,
                                   std::string *errorMessage)
        {
            std::error_code errorCode;
            std::filesystem::create_directories(filePath.parent_path(), errorCode);
            if (errorCode)
            {
                if (errorMessage)
                {
                    *errorMessage = "Failed to create prefab directory: " + filePath.parent_path().string();
                }
                return false;
            }

            Scene prefabScene;
            auto *clonedRoot = CloneEntityTreeIntoScenePreservingIds(prefabScene, entity, nullptr);
            if (clonedRoot)
            {
                RemapClonedScriptEntityReferences(entity, *clonedRoot);
                ClearExternalEntityReferences(*clonedRoot, prefabScene);
                if (!CopyStaticModelInstanceLinks(entity, *clonedRoot, errorMessage)) return false;
            }
            if (auto roots = prefabScene.GetRootEntities(); !roots.empty() && clearPrefabLink)
            {
                roots.front()->ClearPrefabLinkRecursive();
            }

            return SceneSerializer::Save(prefabScene, filePath.string(), errorMessage);
        }
    }

    std::unique_ptr<Scene> Prefab::LoadGeometryPreview(std::string_view reference, std::string *error)
    {
        if (error) error->clear();
        try
        {
            std::set<std::string> stack;
            std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> dependencies;
            return ResolvePrefab(reference, stack, dependencies, true);
        }
        catch (const std::exception &exception)
        {
            if (error) *error = exception.what();
            return nullptr;
        }
    }

    PrefabPreloadResult Prefab::Preload(std::string_view prefabReference)
    {
        PrefabPreloadResult result;
        const auto start = ProfileClock::now();
        result.ready = LoadCachedPrefabScene(prefabReference, &result.error, &result.cacheHit,
                                             nullptr, nullptr, &result.resolvedPath) != nullptr;
        result.durationMs = ElapsedMs(start);
        return result;
    }

    bool Prefab::IsReady(std::string_view prefabReference)
    {
        const std::string resolvedPath = ResolvePrefabPath(prefabReference);
        std::error_code timestampError;
        const auto lastWriteTime = content::LastWriteTime(resolvedPath, timestampError);
        const bool hasLastWriteTime = !timestampError;
        std::scoped_lock lock(PrefabStateMutex());
        const auto cached = PrefabCache().find(resolvedPath);
        return cached != PrefabCache().end() && cached->second.scene &&
               DependenciesCurrent(cached->second) && cached->second.hasLastWriteTime == hasLastWriteTime &&
               (!hasLastWriteTime || cached->second.lastWriteTime == lastWriteTime);
    }

    PrefabInstantiationProfile Prefab::GetLatestInstantiationProfile()
    {
        std::scoped_lock lock(PrefabStateMutex());
        return g_latestProfile;
    }

    PrefabInstantiationProfile Prefab::GetMaximumInstantiationProfile()
    {
        std::scoped_lock lock(PrefabStateMutex());
        return g_maximumProfile;
    }

    void Prefab::ResetInstantiationProfiles()
    {
        std::scoped_lock lock(PrefabStateMutex());
        g_latestProfile = {};
        g_maximumProfile = {};
    }

    std::string Prefab::GetVariantBase(std::string_view reference)
    {
        try { VariantData data; return ReadVariant(ResolvePrefabPath(reference), data) ? data.base : std::string{}; }
        catch (...) { return {}; }
    }

    bool Prefab::SaveVariant(const Entity &instance, const std::filesystem::path &destination, std::string *error)
    {
        if (error) error->clear();
        try
        {
            if (!instance.IsPrefabInstanceRoot() || instance.GetPrefabSource().empty())
                throw std::runtime_error("Create a variant from a prefab instance root.");
            if (destination.extension() != kFileExtension) throw std::runtime_error("Variants require .plutoprefab files.");
            VariantData data;
            const auto sourcePath = ResolvePrefabComparisonPath(ResolvePrefabPath(instance.GetPrefabSource()));
            const auto targetPath = ResolvePrefabComparisonPath(destination);
            const bool applying = sourcePath == targetPath;
            if (applying)
            {
                if (!ReadVariant(sourcePath.string(), data)) throw std::runtime_error("The source is not a variant.");
            }
            else
            {
                if (std::filesystem::exists(destination)) throw std::runtime_error("The destination already exists.");
                if (DependsOn(instance.GetPrefabSource(), destination.string())) throw std::runtime_error("Variant would create a cycle.");
                data.base = instance.GetPrefabSource();
            }
            std::string loadError;
            auto base = LoadPrefabScene(data.base, &loadError);
            if (!base) throw std::runtime_error(loadError);
            if (!base->GetStaticModelInstances().empty())
                throw std::runtime_error("Linked model variants require coordinated generation overrides; save an authored prefab instead.");
            Scene normalized;
            auto *root = CloneEntityTreeIntoScenePreservingIds(normalized, instance, nullptr);
            RemapClonedScriptEntityReferences(instance, *root);
            if (!CopyStaticModelInstanceLinks(instance, *root, error)) return false;
            std::vector<Entity *> entities, inherited;
            CollectEntitiesRecursive(root, entities);
            for (auto *baseRoot : base->GetRootEntities()) CollectEntitiesRecursive(baseRoot, inherited);
            if (entities.size() != inherited.size()) throw std::runtime_error("Variants currently support property overrides; hierarchy changes must be made in the base prefab.");
            for (auto *entity : entities)
            {
                auto *original = base->FindEntityByID(entity->GetID());
                if (!original || (entity->GetParent() ? entity->GetParent()->GetID() : 0) != (original->GetParent() ? original->GetParent()->GetID() : 0))
                    throw std::runtime_error("Variant hierarchy differs from its base.");
                std::multiset<std::string> componentTypes, originalTypes;
                for (const auto &bucket : entity->GetComponentBuckets()) for (auto *component : bucket) if (component) componentTypes.insert(ResolveComponentTypeName(*component));
                for (const auto &bucket : original->GetComponentBuckets()) for (auto *component : bucket) if (component) originalTypes.insert(ResolveComponentTypeName(*component));
                if (componentTypes != originalTypes) throw std::runtime_error("Component additions/removals must be made in the base prefab.");
                for (const auto &path : entity->GetPrefabOverrides())
                {
                    // Scene references stay on the instance; see CollectExternalReferenceOverrides.
                    if (IsExternalReferenceOverride(*entity, path, normalized) || IsRetiredOverride(*entity, path))
                        continue;
                    const auto value = CaptureOverrideValue(*entity, path);
                    if (!value || !CaptureOverrideValue(*original, path)) throw std::runtime_error("Unsupported variant override: " + path);
                    if (path.starts_with("Component:"))
                    {
                        auto end = path.find(':', 10);
                        if (componentTypes.count(path.substr(10, end - 10)) > 1)
                            throw std::runtime_error("Overrides of repeated component types are ambiguous.");
                    }
                    auto found = std::find_if(data.patches.begin(), data.patches.end(), [&](const auto &patch) { return patch.entity == entity->GetID() && patch.path == path; });
                    if (found == data.patches.end()) data.patches.push_back({entity->GetID(), path, *value});
                    else found->value = *value;
                }
            }
            for (const auto &patch : data.patches)
            {
                auto *entity = base->FindEntityByID(patch.entity);
                if (!entity || !CaptureOverrideValue(*entity, patch.path)) throw std::runtime_error("A saved override target is missing from the base.");
            }
            std::filesystem::create_directories(destination.parent_path());
            auto temporary = destination;
            temporary += "." + std::to_string(ProfileClock::now().time_since_epoch().count()) + ".tmp";
            std::ofstream output(temporary);
            output << "VARIANT\t1\nBASE\t" << std::quoted(data.base) << '\n';
            for (const auto &patch : data.patches)
                output << "OVERRIDE\t" << patch.entity << '\t' << std::quoted(EscapeVariant(patch.path)) << '\t' << std::quoted(EscapeVariant(patch.value)) << '\n';
            output.close();
            std::error_code ec;
            if (output) std::filesystem::rename(temporary, destination, ec);
            if (!output || ec)
            {
                std::filesystem::remove(temporary, ec);
                throw std::runtime_error("Could not write variant asset.");
            }
            return true;
        }
        catch (const std::exception &exception) { if (error) *error = exception.what(); return false; }
    }

    bool Prefab::RevertInstance(Entity &instance, std::string *error)
    {
        // Resolve first so a broken dependency cannot destroy local overrides.
        if (!LoadPrefabScene(instance.GetPrefabSource(), error)) return false;
        std::vector<Entity *> entities;
        CollectEntitiesRecursive(&instance, entities);
        std::unordered_map<EntityID, std::vector<std::string>> overrides;
        for (auto *entity : entities) overrides[entity->GetID()] = entity->GetPrefabOverrides();
        instance.ClearPrefabOverridesRecursive();
        if (UpdateInstance(instance, error, false)) return true;
        for (auto *entity : entities) for (const auto &path : overrides[entity->GetID()]) entity->AddPrefabOverride(path);
        return false;
    }

    bool Prefab::SaveFromEntity(const Entity &entity,
                                const std::filesystem::path &filePath,
                                std::string *errorMessage)
    {
        return SaveSingleEntityScene(entity, filePath, true, errorMessage);
    }

    Entity *Prefab::Instantiate(Scene &scene,
                                std::string prefabReference,
                                Entity *parent,
                                std::string *errorMessage)
    {
        PrefabInstantiationProfile profile;
        core::CpuScope instantiateScope("Prefab instantiation", core::CpuCategory::Other);
        const auto totalStart = ProfileClock::now();
        bool cacheHit = false;
        std::uint64_t fingerprint = 0;
        core::CpuScope loadScope("Prefab asset resolution", core::CpuCategory::Other);
        auto *prefabScene = LoadCachedPrefabScene(prefabReference, errorMessage, &cacheHit,
                                                  &profile.fileResolutionMs, &profile.parsingMs,
                                                  &profile.prefabPath, &fingerprint);
        profile.parsedPrefabCacheMiss = !cacheHit;
        loadScope.End();
        profile.synchronousLoadCount = cacheHit ? 0u : 1u;
        if (!prefabScene)
        {
            return nullptr;
        }

        const auto roots = prefabScene->GetRootEntities();
        if (roots.empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Prefab has no root entity.";
            }
            return nullptr;
        }

        g_activeProfile = &profile;
        const auto hierarchyStart = ProfileClock::now();
        core::CpuScope hierarchyScope("Prefab hierarchy and components", core::CpuCategory::Other);
        auto *instanceRoot = CloneEntityTreeIntoScene(scene, *roots.front(), prefabReference, parent, true);
        if (instanceRoot && !CopyStaticModelInstanceLinks(*roots.front(), *instanceRoot, errorMessage))
        { scene.RemoveEntity(instanceRoot); instanceRoot = nullptr; }
        hierarchyScope.End();
        profile.hierarchyAllocationMs = std::max(0.0, ElapsedMs(hierarchyStart) -
                                                       profile.componentConstructionMs -
                                                       profile.componentDeserializationMs);
        if (instanceRoot)
        {
            const auto remapStart = ProfileClock::now();
            RemapClonedScriptEntityReferences(*roots.front(), *instanceRoot);
            instanceRoot->SetPrefabFingerprint(fingerprint);
            profile.referenceRemappingMs = ElapsedMs(remapStart);
            profile.rootEntityName = instanceRoot->GetName();
            profile.rootEntityId = instanceRoot->GetID();
        }
        g_activeProfile = nullptr;
        profile.totalMs = ElapsedMs(totalStart);
        {
            std::scoped_lock lock(PrefabStateMutex());
            g_latestProfile = profile;
            if (profile.totalMs >= g_maximumProfile.totalMs)
                g_maximumProfile = profile;
        }
        return instanceRoot;
    }

    Entity *Prefab::DuplicateEntity(Scene &scene,
                                    const Entity &source,
                                    Entity *parent,
                                    bool preservePrefabLink)
    {
        auto *duplicateRoot = DuplicateEntityTreeIntoScene(scene, source, parent, preservePrefabLink);
        if (duplicateRoot)
        {
            RemapClonedScriptEntityReferences(source, *duplicateRoot);
            if (!CopyStaticModelInstanceLinks(source, *duplicateRoot))
            { scene.RemoveEntity(duplicateRoot); return nullptr; }
        }
        return duplicateRoot;
    }

    bool Prefab::UpdateInstance(Entity &instanceRoot, std::string *errorMessage, bool preserveAddedChildren)
    {
        if (!instanceRoot.IsPrefabInstanceRoot() || instanceRoot.GetPrefabSource().empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Selected entity is not a prefab instance root.";
            }
            return false;
        }

        auto *scene = instanceRoot.GetScene();
        if (!scene)
        {
            if (errorMessage)
            {
                *errorMessage = "Prefab instance is not in a scene.";
            }
            return false;
        }

        const std::string prefabReference = instanceRoot.GetPrefabSource();
        std::unordered_map<std::string, std::pair<std::filesystem::file_time_type, std::uint64_t>> dependencies;
        auto prefabScene = LoadPrefabScene(prefabReference, errorMessage, &dependencies);
        if (!prefabScene)
        {
            return false;
        }

        bool linked = !prefabScene->GetStaticModelInstances().empty();
        std::vector<const Entity *> inspected{&instanceRoot};
        while (!inspected.empty())
        {
            const auto *entity = inspected.back(); inspected.pop_back();
            linked = linked || scene->GetStaticModelInstances().contains(entity->GetID());
            for (const auto *child : entity->GetChildren()) inspected.push_back(child);
        }
        if (linked)
        {
            if (errorMessage) *errorMessage = "Linked model hierarchy updates require coordinated instance reconciliation.";
            return false;
        }
        auto *prefabRoot = FindPrefabEntity(*prefabScene, instanceRoot.GetPrefabEntityID());
        if (!prefabRoot)
        {
            if (errorMessage)
            {
                *errorMessage = "Prefab root entity was not found.";
            }
            return false;
        }

        std::unordered_map<EntityID, std::vector<std::pair<std::string, std::string>>> overrideValues;
        std::unordered_map<EntityID, EntityID> previousInstanceToPrefabId;
        std::vector<Entity *> existingEntities;
        std::vector<Entity *> addedChildren;
        std::vector<std::pair<EntityID, EntityID>> parentOverrides;
        const auto isInherited = [&](const Entity *entity)
        {
            return entity == &instanceRoot || (entity && !entity->IsPrefabInstanceRoot() &&
                entity->GetPrefabSource() == prefabReference && entity->GetPrefabEntityID() != 0);
        };
        // Local parents can contain reparented inherited children. Traverse
        // through them, but treat nested prefab instances as separate trees.
        const auto collectInherited = [&](auto &&self, Entity *entity) -> void
        {
            if (isInherited(entity))
            {
                existingEntities.push_back(entity);
                if (entity != &instanceRoot)
                {
                    const auto *source = FindPrefabEntity(*prefabScene, entity->GetPrefabEntityID());
                    const auto *parent = entity->GetParent();
                    if (!source || !source->GetParent() || !isInherited(parent) ||
                        parent->GetPrefabEntityID() != source->GetParent()->GetID())
                        parentOverrides.emplace_back(entity->GetID(), parent->GetID());
                }
            }
            else
            {
                addedChildren.push_back(entity);
                parentOverrides.emplace_back(entity->GetID(), entity->GetParent()->GetID());
                if (entity->IsPrefabInstanceRoot()) return;
            }
            for (auto *child : entity->GetChildren())
            {
                if (child) self(self, child);
            }
        };
        collectInherited(collectInherited, &instanceRoot);
        for (auto *entity : existingEntities)
        {
            if (!entity || entity->GetPrefabEntityID() == 0)
            {
                continue;
            }

            previousInstanceToPrefabId[entity->GetID()] = entity->GetPrefabEntityID();

            auto &values = overrideValues[entity->GetPrefabEntityID()];
            for (const auto &path : entity->GetPrefabOverrides())
            {
                if (auto value = CaptureOverrideValue(*entity, path))
                {
                    values.push_back({path, *value});
                }
            }
            CollectExternalReferenceOverrides(*entity, instanceRoot, *scene, values);
        }

        if (preserveAddedChildren)
        {
            // Separate every inherited node from retained local nodes before
            // deleting it, including inherited nodes below a local wrapper.
            for (auto *child : addedChildren)
                child->SetParent(nullptr);
            for (auto *entity : existingEntities)
                if (entity != &instanceRoot) entity->SetParent(nullptr);
            for (auto *entity : existingEntities)
                if (entity != &instanceRoot) scene->RemoveEntity(entity);
        }
        else
        {
            const auto previousChildren = instanceRoot.GetChildren();
            for (auto *child : previousChildren) scene->RemoveEntity(child);
        }

        CopyEntityFields(instanceRoot, *prefabRoot);
        instanceRoot.SetPrefabLink(prefabReference, prefabRoot->GetID(), true);
        instanceRoot.ClearPrefabOverrides();

        // Rebuilt children keep their previous scene IDs.
        std::unordered_map<EntityID, EntityID> preferredIds;
        for (const auto &[previousEntityId, prefabEntityId] : previousInstanceToPrefabId)
            preferredIds.emplace(prefabEntityId, previousEntityId);
        for (auto *sourceChild : prefabRoot->GetChildren())
        {
            if (sourceChild)
            {
                CloneEntityTreeIntoScene(*scene, *sourceChild, prefabReference, &instanceRoot, false, &preferredIds);
            }
        }

        RemapClonedScriptEntityReferences(*prefabRoot, instanceRoot);

        for (const auto &[prefabEntityId, values] : overrideValues)
        {
            auto *target = FindEntityByPrefabId(&instanceRoot, prefabEntityId);
            if (!target)
            {
                continue;
            }

            for (const auto &[path, value] : values)
            {
                ApplyOverrideValue(*target, path, value);
                target->AddPrefabOverride(path);
            }
        }

        // Overrides are captured before the old children are replaced, so their
        // entity-reference values still contain the previous instance IDs.
        std::unordered_map<EntityID, EntityID> previousToUpdatedEntityId;
        for (const auto &[previousEntityId, prefabEntityId] : previousInstanceToPrefabId)
        {
            if (auto *updatedEntity = FindEntityByPrefabId(&instanceRoot, prefabEntityId))
            {
                previousToUpdatedEntityId[previousEntityId] = updatedEntity->GetID();
            }
        }
        // Resolve identities before changing the cloned hierarchy. Parent
        // overrides refer to scene IDs, so local and nested-prefab IDs cannot
        // accidentally match a source-prefab ID.
        if (preserveAddedChildren)
        {
            const auto resolveEntity = [&](EntityID previousId) -> Entity *
            {
                const auto found = previousToUpdatedEntityId.find(previousId);
                return scene->FindEntityByID(found == previousToUpdatedEntityId.end() ? previousId : found->second);
            };
            std::vector<std::pair<Entity *, Entity *>> parents;
            for (const auto &[childId, parentId] : parentOverrides)
                if (auto *child = resolveEntity(childId))
                    parents.emplace_back(child, resolveEntity(parentId));
            // Detach first so valid parent/child reversals are not rejected
            // as cycles against the prefab's original hierarchy.
            for (const auto &[child, parent] : parents) child->SetParent(nullptr);
            for (const auto &[child, parent] : parents)
                child->SetParent(parent ? parent : &instanceRoot);
        }
        std::erase_if(previousToUpdatedEntityId, [](const auto &entry) { return entry.first == entry.second; });
        if (!previousToUpdatedEntityId.empty())
            for (auto *root : scene->GetRootEntities())
                if (root)
                    RemapScriptEntityReferences(*root, previousToUpdatedEntityId);
        instanceRoot.SetPrefabFingerprint(ComputeFingerprint(dependencies));

        return true;
    }

    uint64_t Prefab::GetFingerprint(std::string_view prefabReference, std::string *errorMessage)
    {
        std::uint64_t fingerprint = 0;
        return LoadCachedPrefabScene(prefabReference, errorMessage, nullptr, nullptr, nullptr, nullptr, &fingerprint) ? fingerprint : 0;
    }

    namespace
    {
        std::vector<EntityID> CollectInstanceRoots(Scene &scene)
        {
            std::vector<EntityID> roots;
            const auto collect = [&](Entity &entity, const auto &self) -> void
            {
                if (entity.IsPrefabInstanceRoot() && !entity.GetPrefabSource().empty())
                    roots.push_back(entity.GetID());
                for (auto *child : entity.GetChildren())
                    if (child)
                        self(*child, self);
            };
            for (auto *root : scene.GetRootEntities())
                if (root)
                    collect(*root, collect);
            return roots;
        }
    }

    int Prefab::AdoptFingerprints(Scene &scene)
    {
        int adopted = 0;
        std::unordered_map<std::string, std::uint64_t> current;
        for (const auto rootId : CollectInstanceRoots(scene))
        {
            auto *root = scene.FindEntityByID(rootId);
            if (!root || root->GetPrefabFingerprint() != 0)
                continue;
            auto found = current.find(root->GetPrefabSource());
            if (found == current.end())
                found = current.emplace(root->GetPrefabSource(), GetFingerprint(root->GetPrefabSource())).first;
            if (found->second == 0)
                continue;
            root->SetPrefabFingerprint(found->second);
            ++adopted;
        }
        return adopted;
    }

    std::vector<EntityID> Prefab::FindOutdatedInstances(Scene &scene)
    {
        std::vector<EntityID> outdated;
        std::unordered_map<std::string, std::uint64_t> current;
        for (const auto rootId : CollectInstanceRoots(scene))
        {
            const auto *root = scene.FindEntityByID(rootId);
            if (!root || root->GetPrefabFingerprint() == 0)
                continue;
            auto found = current.find(root->GetPrefabSource());
            if (found == current.end())
                found = current.emplace(root->GetPrefabSource(), GetFingerprint(root->GetPrefabSource())).first;
            if (found->second != 0 && found->second != root->GetPrefabFingerprint())
                outdated.push_back(rootId);
        }
        return outdated;
    }

    Prefab::InstanceSyncResult Prefab::UpdateOutdatedInstances(Scene &scene, const std::vector<EntityID> &instanceRoots)
    {
        InstanceSyncResult result;
        if (scene.IsRuntimeStarted())
            return result;
        // IDs, not pointers: updating an outer instance rebuilds its children, including nested instance roots.
        for (const auto rootId : instanceRoots)
        {
            auto *root = scene.FindEntityByID(rootId);
            if (!root || !root->IsPrefabInstanceRoot())
                continue;
            const std::string name = root->GetName();
            const std::string reference = root->GetPrefabSource();
            std::string error;
            if (UpdateInstance(*root, &error))
                ++result.updated;
            else
                result.errors.push_back(name + " (" + reference + "): " + error);
        }
        return result;
    }

    Prefab::InstanceSyncResult Prefab::SyncInstances(Scene &scene)
    {
        if (scene.IsRuntimeStarted())
            return {};
        const int adopted = AdoptFingerprints(scene);
        auto result = UpdateOutdatedInstances(scene, FindOutdatedInstances(scene));
        result.adopted = adopted;
        return result;
    }

    int Prefab::UpdateInstances(Scene &scene,
                                std::string_view prefabReference,
                                std::string *errorMessage)
    {
        std::vector<Entity *> roots;
        for (auto *rootEntity : scene.GetRootEntities())
        {
            CollectPrefabRoots(rootEntity, roots, prefabReference);
        }

        int updatedCount = 0;
        for (auto *root : roots)
        {
            if (root && UpdateInstance(*root, errorMessage))
            {
                ++updatedCount;
            }
        }

        return updatedCount;
    }

    bool Prefab::ApplyInstanceToPrefab(const Entity &instanceRoot, std::string *errorMessage)
    {
        if (!instanceRoot.IsPrefabInstanceRoot() || instanceRoot.GetPrefabSource().empty())
        {
            if (errorMessage)
            {
                *errorMessage = "Selected entity is not a prefab instance root.";
            }
            return false;
        }

        if (!LoadPrefabScene(instanceRoot.GetPrefabSource(), errorMessage)) return false;
        if (!GetVariantBase(instanceRoot.GetPrefabSource()).empty())
            return SaveVariant(instanceRoot, ResolvePrefabPath(instanceRoot.GetPrefabSource()), errorMessage);
        return SaveSingleEntityScene(instanceRoot, ResolvePrefabPath(instanceRoot.GetPrefabSource()), true, errorMessage);
    }
}
