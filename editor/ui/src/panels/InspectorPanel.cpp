#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/SequencerComponent.h"
#include "PlutoGE/scene/components/CameraRigComponent.h"
#include "PlutoGE/scene/components/IKComponent.h"
#include "PlutoGE/ui/EditorIcons.h"
#include "PlutoGE/ui/EditorTheme.h"
#include "PlutoGE/ui/TerrainLayerEditing.h"
#include "PlutoGE/ui/TerrainHeightEditing.h"
#include "PlutoGE/ui/WaterEditing.h"
#include "PlutoGE/ui/ComponentActions.h"
#include "PlutoGE/ui/EntityNaming.h"
#include "PlutoGE/ui/IKInspector.h"
#include "PlutoGE/ui/MultiEntityEdit.h"

#include "PlutoGE/ui/panels/InspectorPanel.h"
#include "PlutoGE/scene/ComponentRegistry.h"
#include "PlutoGE/ui/ComponentInspectors.h"
#include "PlutoGE/ui/WindInspectors.h"
#include "PlutoGE/ui/PropertyEditor.h"
#include "PlutoGE/ui/AssetReferencePicker.h"
#include "PlutoGE/ui/ListEditor.h"
#include "PlutoGE/ui/ScriptAssetFieldPicker.h"
#include "PlutoGE/ui/ScriptFieldEditor.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/panels/ContentBrowserPanel.h"
#include "PlutoGE/ui/postprocess/PostProcessPresetField.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/ActiveRagdollComponent.h"
#include "PlutoGE/scene/components/RagdollTuningComponent.h"
#include "PlutoGE/scene/components/ClothComponent.h"
#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/SkeletonAttachmentComponent.h"
#include "PlutoGE/scene/components/SplineComponent.h"
#include "PlutoGE/scene/RoadPlacement.h"
#include "PlutoGE/scene/RoadJunction.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/MaterialTextureSlots.h"
#include "PlutoGE/render/RenderTexture.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/DecalComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/render/LightCookieConfig.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/RigidbodyComponent.h"
#include "PlutoGE/scene/components/NavAgentComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/SoundListenerComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Prefab.h"
#include "PlutoGE/scene/Scene.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

namespace PlutoGE::ui
{
    namespace
    {
        // Light channels (docs/LIGHT_CHANNELS.md) as eight toggle boxes in one row, numbered 1 to 8. At least one stays
        // on: clearing the last returns to channel 1. Returns true when `mask` changed.
        bool RenderLightChannelMask(const char *label, std::uint8_t &mask, const char *tooltip)
        {
            bool changed = false;
            ImGui::PushID(label);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SetItemTooltip("%s", tooltip);
            for (int channel = 0; channel < 8; ++channel)
            {
                ImGui::SameLine(0.0f, channel == 0 ? ImGui::GetStyle().ItemInnerSpacing.x * 2.0f : 2.0f);
                const std::uint8_t bit = std::uint8_t(1u << channel);
                const bool on = (mask & bit) != 0;
                if (on)
                    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                char text[4];
                std::snprintf(text, sizeof(text), "%d", channel + 1);
                ImGui::PushID(channel);
                if (ImGui::Button(text, ImVec2(ImGui::GetFrameHeight(), 0.0f)))
                {
                    const std::uint8_t next = std::uint8_t(mask ^ bit);
                    mask = next == 0 ? std::uint8_t(1) : next;
                    changed = true;
                }
                ImGui::PopID();
                if (on)
                    ImGui::PopStyleColor();
                ImGui::SetItemTooltip("%s", tooltip);
            }
            ImGui::PopID();
            return changed;
        }

        constexpr std::size_t kInspectorPathBufferSize = 512;
        constexpr std::size_t kNewScriptNameBufferSize = 128;
        constexpr int kScriptCoreSearchAncestorLimit = 8;
        constexpr std::string_view kBuiltinExampleNamespace = "PlutoGE.ScriptCore.Examples.";

        struct TerrainSurfaceCandidate
        {
            glm::vec3 worldPosition{0.0f};
            float verticalDistance = 0.0f;
        };

        void CollectTerrainEntities(scene::Entity *entity, std::vector<scene::Entity *> &terrainEntities)
        {
            if (!entity)
            {
                return;
            }
            if (entity->GetComponent<scene::TerrainComponent>())
            {
                terrainEntities.push_back(entity);
            }
            for (auto *child : entity->GetChildren())
            {
                CollectTerrainEntities(child, terrainEntities);
            }
        }

        std::optional<TerrainSurfaceCandidate> FindTerrainBelowPoint(scene::Scene &scene,
                                                                     const glm::vec3 &worldPosition,
                                                                     float clearance)
        {
            std::vector<scene::Entity *> terrainEntities;
            for (auto *root : scene.GetRootEntities())
            {
                CollectTerrainEntities(root, terrainEntities);
            }

            std::optional<TerrainSurfaceCandidate> bestCandidate;
            for (auto *terrainEntity : terrainEntities)
            {
                auto *terrain = terrainEntity->GetComponent<scene::TerrainComponent>();
                const glm::mat4 terrainWorld = terrainEntity->GetWorldTransform();
                const glm::vec3 terrainLocal = glm::vec3(glm::inverse(terrainWorld) * glm::vec4(worldPosition, 1.0f));
                const float maxX = static_cast<float>(terrain->GetWidth() - 1) * terrain->GetCellSize();
                const float maxZ = static_cast<float>(terrain->GetDepth() - 1) * terrain->GetCellSize();
                if (terrainLocal.x < 0.0f || terrainLocal.z < 0.0f || terrainLocal.x > maxX || terrainLocal.z > maxZ)
                {
                    continue;
                }

                glm::vec3 surfaceLocal = terrainLocal;
                surfaceLocal.y = terrain->GetHeightAtLocalPosition(terrainLocal.x, terrainLocal.z) + clearance;
                const glm::vec3 surfaceWorld = glm::vec3(terrainWorld * glm::vec4(surfaceLocal, 1.0f));
                const float distance = std::abs(worldPosition.y - surfaceWorld.y);
                if (!bestCandidate || distance < bestCandidate->verticalDistance)
                {
                    bestCandidate = TerrainSurfaceCandidate{surfaceWorld, distance};
                }
            }
            return bestCandidate;
        }

        bool IsBuiltinExampleScript(std::string_view className)
        {
            return className.rfind(kBuiltinExampleNamespace, 0) == 0;
        }

        bool ContainsInsensitive(std::string_view text, std::string_view query)
        {
            if (query.empty())
            {
                return true;
            }
            return std::search(text.begin(), text.end(), query.begin(), query.end(),
                               [](char left, char right)
                               {
                                   return std::tolower(static_cast<unsigned char>(left)) ==
                                          std::tolower(static_cast<unsigned char>(right));
                               }) != text.end();
        }
        constexpr const char *kHierarchyEntityDragDropPayload = "PLUTOGE_SCENE_ENTITY";
        struct ScriptAssetOption
        {
            std::string reference;
            std::string displayName;
            std::string className;
            std::filesystem::path sourcePath;
            bool classLoaded = false;
            bool engineBuiltin = false;
        };

        struct ScriptAssetOptionsCacheEntry
        {
            const assets::Project *project = nullptr;
            const assets::ProjectAssetEntry *assetEntriesData = nullptr;
            std::size_t assetEntryCount = 0;
            std::string firstReference;
            std::string middleReference;
            std::string lastReference;
            std::vector<std::string> loadedClassNames;
            std::vector<ScriptAssetOption> options;
        };

        ScriptAssetOptionsCacheEntry &GetScriptAssetOptionsCache()
        {
            static ScriptAssetOptionsCacheEntry cache;
            return cache;
        }

        void InvalidateScriptAssetOptionsCache()
        {
            GetScriptAssetOptionsCache().project = nullptr;
        }

        std::string_view TrimWhitespace(std::string_view text)
        {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0)
            {
                text.remove_prefix(1);
            }

            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0)
            {
                text.remove_suffix(1);
            }

            return text;
        }

        std::string JoinTags(const std::vector<std::string> &tags)
        {
            std::string joined;
            for (const auto &tag : tags)
            {
                if (tag.empty())
                {
                    continue;
                }

                if (!joined.empty())
                {
                    joined += ", ";
                }
                joined += tag;
            }
            return joined;
        }

        std::vector<std::string> ParseTags(std::string_view text)
        {
            std::vector<std::string> tags;
            while (!text.empty())
            {
                const auto comma = text.find(',');
                auto token = TrimWhitespace(text.substr(0, comma));
                if (!token.empty())
                {
                    const std::string tag(token);
                    if (std::find(tags.begin(), tags.end(), tag) == tags.end())
                    {
                        tags.push_back(tag);
                    }
                }

                if (comma == std::string_view::npos)
                {
                    break;
                }
                text.remove_prefix(comma + 1);
            }
            return tags;
        }

        bool StartsWith(std::string_view text, std::string_view prefix)
        {
            return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
        }

        bool EndsWithInsensitive(std::string_view text, std::string_view suffix)
        {
            if (text.size() < suffix.size())
            {
                return false;
            }

            const auto offset = text.size() - suffix.size();
            for (std::size_t index = 0; index < suffix.size(); ++index)
            {
                const auto left = static_cast<unsigned char>(text[offset + index]);
                const auto right = static_cast<unsigned char>(suffix[index]);
                if (std::tolower(left) != std::tolower(right))
                {
                    return false;
                }
            }

            return true;
        }

        std::string ExtractClassName(std::string_view line)
        {
            const std::size_t classPos = line.find("class ");
            if (classPos == std::string_view::npos)
            {
                return {};
            }

            std::string_view remainder = line.substr(classPos + 6);
            remainder = TrimWhitespace(remainder);

            std::size_t length = 0;
            while (length < remainder.size())
            {
                const unsigned char character = static_cast<unsigned char>(remainder[length]);
                if (!std::isalnum(character) && character != '_')
                {
                    break;
                }

                ++length;
            }

            return std::string(remainder.substr(0, length));
        }

        std::optional<std::string> ParseScriptClassNameFromFile(const std::filesystem::path &filePath)
        {
            std::ifstream input(filePath);
            if (!input.is_open())
            {
                return std::nullopt;
            }

            std::string namespaceName;
            std::string firstClassName;
            std::string scriptClassName;
            std::string line;
            while (std::getline(input, line))
            {
                std::string_view trimmed = TrimWhitespace(line);
                if (trimmed.empty() || StartsWith(trimmed, "//"))
                {
                    continue;
                }

                if (namespaceName.empty() && StartsWith(trimmed, "namespace "))
                {
                    trimmed.remove_prefix(std::string_view("namespace ").size());
                    trimmed = TrimWhitespace(trimmed);
                    const std::size_t delimiterPos = trimmed.find_first_of("{;");
                    namespaceName = std::string(TrimWhitespace(trimmed.substr(0, delimiterPos)));
                }

                if (trimmed.find("class ") == std::string_view::npos)
                {
                    continue;
                }

                const std::string className = ExtractClassName(trimmed);
                if (className.empty())
                {
                    continue;
                }

                if (firstClassName.empty())
                {
                    firstClassName = className;
                }

                if (trimmed.find("ScriptBehaviour") != std::string_view::npos)
                {
                    scriptClassName = className;
                    break;
                }
            }

            const std::string &resolvedClassName = scriptClassName.empty() ? firstClassName : scriptClassName;
            if (resolvedClassName.empty())
            {
                return std::nullopt;
            }

            if (namespaceName.empty())
            {
                return resolvedClassName;
            }

            return namespaceName + "." + resolvedClassName;
        }

        std::filesystem::path FindScriptCoreProjectPath(const std::filesystem::path &searchRoot)
        {
            auto candidateRoot = searchRoot.lexically_normal();
            for (int depth = 0; depth < kScriptCoreSearchAncestorLimit && !candidateRoot.empty(); ++depth)
            {
                const std::array<std::filesystem::path, 2> candidates{
                    candidateRoot / "SDK" / "PlutoGE.ScriptCore" / "PlutoGE.ScriptCore.csproj",
                    candidateRoot / "engine" / "scripting" / "managed" / "PlutoGE.ScriptCore" / "PlutoGE.ScriptCore.csproj",
                };
                for (const auto &candidate : candidates)
                {
                    if (std::filesystem::exists(candidate))
                    {
                        return candidate.lexically_normal();
                    }
                }

                const auto parentRoot = candidateRoot.parent_path();
                if (parentRoot.empty() || parentRoot == candidateRoot)
                {
                    break;
                }

                candidateRoot = parentRoot;
            }

            return {};
        }

        std::filesystem::path FindScriptCoreExamplesDirectory()
        {
            const auto scriptCoreProjectPath = FindScriptCoreProjectPath(std::filesystem::current_path());
            if (scriptCoreProjectPath.empty())
            {
                return {};
            }

            const auto examplesDirectory = scriptCoreProjectPath.parent_path() / "Examples";
            return std::filesystem::exists(examplesDirectory) ? examplesDirectory.lexically_normal() : std::filesystem::path{};
        }

        std::string FindLoadedClassForShortName(const std::vector<std::string> &loadedClassNames, std::string_view shortName)
        {
            if (shortName.empty())
            {
                return {};
            }

            std::vector<std::string> suffixMatches;
            suffixMatches.reserve(loadedClassNames.size());
            for (const auto &className : loadedClassNames)
            {
                if (className == shortName)
                {
                    return className;
                }

                if (className.size() > shortName.size() &&
                    className.compare(className.size() - shortName.size(), shortName.size(), shortName) == 0 &&
                    className[className.size() - shortName.size() - 1] == '.')
                {
                    suffixMatches.push_back(className);
                }
            }

            return suffixMatches.size() == 1 ? suffixMatches.front() : std::string{};
        }

        std::string ResolveScriptClassName(const std::filesystem::path &filePath, const std::vector<std::string> &loadedClassNames)
        {
            const auto parsedClassName = ParseScriptClassNameFromFile(filePath);
            if (parsedClassName.has_value())
            {
                if (std::find(loadedClassNames.begin(), loadedClassNames.end(), *parsedClassName) != loadedClassNames.end())
                {
                    return *parsedClassName;
                }

                const auto shortName = filePath.stem().string();
                const auto loadedClassName = FindLoadedClassForShortName(loadedClassNames, shortName);
                if (!loadedClassName.empty())
                {
                    return loadedClassName;
                }

                return *parsedClassName;
            }

            const auto shortName = filePath.stem().string();
            const auto loadedClassName = FindLoadedClassForShortName(loadedClassNames, shortName);
            if (!loadedClassName.empty())
            {
                return loadedClassName;
            }

            return shortName;
        }

        std::vector<ScriptAssetOption> CollectProjectScriptAssetOptions(const assets::Project &project,
                                                                        const std::vector<std::string> &loadedClassNames)
        {
            std::vector<ScriptAssetOption> options;
            for (const auto &assetEntry : project.GetManifest().assetEntries)
            {
                if (!EndsWithInsensitive(assetEntry.reference, ".cs"))
                {
                    continue;
                }

                ScriptAssetOption option;
                option.reference = assetEntry.reference;
                option.displayName = assetEntry.reference;
                if (StartsWith(option.displayName, assets::Project::kProjectAssetScheme))
                {
                    option.displayName.erase(0, assets::Project::kProjectAssetScheme.size());
                }

                const auto assetPath = project.ResolveAssetReference(assetEntry.reference);
                option.sourcePath = assetPath;
                option.className = ResolveScriptClassName(assetPath, loadedClassNames);
                option.classLoaded = !option.className.empty() &&
                                     std::find(loadedClassNames.begin(), loadedClassNames.end(), option.className) != loadedClassNames.end();
                options.push_back(std::move(option));
            }

            std::sort(options.begin(), options.end(),
                      [](const ScriptAssetOption &left, const ScriptAssetOption &right)
                      {
                          return left.displayName < right.displayName;
                      });
            return options;
        }

        std::vector<ScriptAssetOption> CollectBuiltinScriptAssetOptions(const std::vector<std::string> &loadedClassNames)
        {
            std::vector<ScriptAssetOption> options;
            const auto examplesDirectory = FindScriptCoreExamplesDirectory();
            if (examplesDirectory.empty())
            {
                return options;
            }

            std::error_code errorCode;
            for (const auto &entry : std::filesystem::directory_iterator(examplesDirectory, errorCode))
            {
                if (errorCode || !entry.is_regular_file() || !EndsWithInsensitive(entry.path().filename().string(), ".cs"))
                {
                    continue;
                }

                ScriptAssetOption option;
                option.sourcePath = entry.path().lexically_normal();
                const auto filename = entry.path().filename().string();
                option.reference = "engine://builtin/script/examples/" + filename;
                option.displayName = "Examples/" + filename;
                option.className = ResolveScriptClassName(option.sourcePath, loadedClassNames);
                option.classLoaded = !option.className.empty() &&
                                     std::find(loadedClassNames.begin(), loadedClassNames.end(), option.className) != loadedClassNames.end();
                option.engineBuiltin = true;
                if (IsBuiltinExampleScript(option.className))
                {
                    options.push_back(std::move(option));
                }
            }

            std::sort(options.begin(), options.end(),
                      [](const ScriptAssetOption &left, const ScriptAssetOption &right)
                      {
                          return left.displayName < right.displayName;
                      });
            return options;
        }

        const std::vector<ScriptAssetOption> &GetCachedProjectScriptAssetOptions(
            const assets::Project &project,
            const std::vector<std::string> &loadedClassNames)
        {
            auto &cache = GetScriptAssetOptionsCache();
            const auto &assetEntries = project.GetManifest().assetEntries;
            const auto *assetEntriesData = assetEntries.data();
            const std::size_t assetEntryCount = assetEntries.size();
            const std::string_view firstReference = assetEntryCount > 0 ? assetEntries.front().reference : std::string_view{};
            const std::string_view middleReference = assetEntryCount > 0 ? assetEntries[assetEntryCount / 2].reference : std::string_view{};
            const std::string_view lastReference = assetEntryCount > 0 ? assetEntries.back().reference : std::string_view{};

            if (cache.project == &project &&
                cache.assetEntriesData == assetEntriesData &&
                cache.assetEntryCount == assetEntryCount &&
                cache.firstReference == firstReference &&
                cache.middleReference == middleReference &&
                cache.lastReference == lastReference &&
                cache.loadedClassNames == loadedClassNames)
            {
                return cache.options;
            }

            cache.options = CollectProjectScriptAssetOptions(project, loadedClassNames);
            cache.project = &project;
            cache.assetEntriesData = assetEntriesData;
            cache.assetEntryCount = assetEntryCount;
            cache.firstReference = firstReference;
            cache.middleReference = middleReference;
            cache.lastReference = lastReference;
            cache.loadedClassNames = loadedClassNames;
            return cache.options;
        }

        std::optional<std::string> AcceptDroppedMaterialAssetReference()
        {
            std::optional<std::string> droppedReference;
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(kContentBrowserAssetDragDropPayload))
                {
                    if (payload->Data && payload->DataSize > 0)
                    {
                        const auto *data = static_cast<const char *>(payload->Data);
                        const std::string reference(data, data + payload->DataSize - 1);
                        if (assets::Project::GetAssetTypeForReference(reference) == assets::ProjectAssetType::Material)
                        {
                            droppedReference = reference;
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            return droppedReference;
        }

        bool AssignMaterialAssetToSlot(scene::MeshComponent &meshComponent,
                                       size_t materialSlotIndex,
                                       const std::string &materialAssetReference,
                                       core::Engine &engine)
        {
            if (assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(
                    engine.GetAssetManager().GetAssetCatalog().get(), materialAssetReference)) != assets::ProjectAssetType::Material)
            {
                return false;
            }

            auto *materialAsset = engine.GetAssetManager().LoadMaterialAsset(materialAssetReference);
            if (!materialAsset)
            {
                return false;
            }

            if (meshComponent.GetSubmeshIndex() >= 0)
            {
                const auto submeshIndex = static_cast<std::size_t>(meshComponent.GetSubmeshIndex());
                meshComponent.SetMaterialForSubmesh(submeshIndex, materialAsset);
                meshComponent.SetMaterialAssetForSubmesh(submeshIndex, materialAssetReference);
            }
            else
            {
                meshComponent.SetMaterialForMaterialSlot(materialSlotIndex, materialAsset);
                meshComponent.SetMaterialAssetForMaterialSlot(materialSlotIndex, materialAssetReference);
            }
            return true;
        }

        bool AssignMeshAsset(scene::MeshComponent &meshComponent,
                             const std::string &meshAssetReference,
                             core::Engine &engine)
        {
            const auto &manager = engine.GetAssetManager();
            const auto catalog = manager.GetAssetCatalog();
            if (assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(catalog.get(), meshAssetReference)) != assets::ProjectAssetType::Mesh)
            {
                return false;
            }

            auto *mesh = engine.GetAssetManager().LoadMeshAsset(meshAssetReference);
            if (!mesh)
            {
                return false;
            }

            meshComponent.SetMesh(mesh);
            meshComponent.SetMeshAssetReference(meshAssetReference);
            if (assets::Project::IsEngineAssetReference(meshAssetReference))
            {
                meshComponent.SetModelObjectIdentity(meshAssetReference, 1);
            }
            else
            {
                const auto &metadata = engine.GetAssetManager().GetMeshAssetMetadata(meshAssetReference);
                if (!metadata.sourceAssetId.empty() && metadata.sourceObjectId != 0)
                    meshComponent.SetModelObjectIdentity(metadata.sourceAssetId, metadata.sourceObjectId);
                else
                    meshComponent.SetModelObjectIdentity({}, 0);
            }
            meshComponent.SetUseGeneratedLods(false);

            const auto &materialReferences = engine.GetAssetManager().GetMeshAssetMaterialReferences(meshAssetReference);
            std::vector<render::Material *> loadedMaterials;
            loadedMaterials.reserve((std::max<std::size_t>)(materialReferences.size(), 1));
            for (const auto &materialReference : materialReferences)
            {
                loadedMaterials.push_back(engine.GetAssetManager().LoadMaterialAsset(materialReference));
            }
            if (loadedMaterials.empty())
            {
                loadedMaterials.push_back(engine.GetAssetManager().LoadMaterialAsset(std::string(assets::Project::kBuiltinDefaultShadedMaterialReference)));
            }
            meshComponent.SetMaterials(loadedMaterials);
            for (size_t materialSlotIndex = 0; materialSlotIndex < materialReferences.size(); ++materialSlotIndex)
            {
                meshComponent.SetMaterialAssetForMaterialSlot(materialSlotIndex, materialReferences[materialSlotIndex]);
            }
            return true;
        }

        bool AssignAnimationAsset(scene::AnimationComponent &animationComponent,
                                  const std::string &animationAssetReference)
        {
            const auto assetType = assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(
                core::Engine::GetInstance().GetAssetManager().GetAssetCatalog().get(), animationAssetReference));
            if (assetType != assets::ProjectAssetType::Animation &&
                assetType != assets::ProjectAssetType::AnimationClip)
            {
                return false;
            }

            return animationComponent.SetAnimationAssetReference(animationAssetReference);
        }

        bool AssignAnimationGraphAsset(scene::AnimationComponent &animationComponent,
                                       const std::string &animationGraphAssetReference)
        {
            if (assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(
                    core::Engine::GetInstance().GetAssetManager().GetAssetCatalog().get(), animationGraphAssetReference)) != assets::ProjectAssetType::AnimationGraph)
            {
                return false;
            }

            return animationComponent.SetAnimationGraphAssetReference(animationGraphAssetReference);
        }

        bool AssignMaterialAssetToSubmesh(scene::MeshComponent &meshComponent,
                                          size_t submeshIndex,
                                          const std::string &materialAssetReference,
                                          core::Engine &engine)
        {
            if (assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(
                    engine.GetAssetManager().GetAssetCatalog().get(), materialAssetReference)) != assets::ProjectAssetType::Material)
            {
                return false;
            }

            auto *materialAsset = engine.GetAssetManager().LoadMaterialAsset(materialAssetReference);
            if (!materialAsset)
            {
                return false;
            }

            meshComponent.SetMaterialForSubmesh(submeshIndex, materialAsset);
            meshComponent.SetMaterialAssetForSubmesh(submeshIndex, materialAssetReference);
            return true;
        }

        bool AssignMaterialAssetToSpline(scene::SplineComponent &splineComponent,
                                         const std::string &materialAssetReference,
                                         core::Engine &engine)
        {
            if (assets::Project::GetAssetTypeForReference(ResolveAssetPickerReference(
                    engine.GetAssetManager().GetAssetCatalog().get(), materialAssetReference)) != assets::ProjectAssetType::Material)
            {
                return false;
            }

            auto *materialAsset = engine.GetAssetManager().LoadMaterialAsset(materialAssetReference);
            if (!materialAsset)
            {
                return false;
            }

            splineComponent.SetMaterial(materialAsset);
            splineComponent.SetMaterialAssetReference(materialAssetReference);
            return true;
        }

        std::vector<std::string> BuildMaterialSlotUsageSummaries(const scene::MeshComponent &meshComponent)
        {
            struct Usage
            {
                std::size_t count = 0;
                std::string examples;
            };

            std::vector<Usage> usage((std::max)(meshComponent.GetMaterials().size(), static_cast<std::size_t>(1)));
            const auto *mesh = meshComponent.GetMesh();
            if (mesh)
            {
                for (std::size_t submeshIndex = 0; submeshIndex < mesh->GetSubmeshCount(); ++submeshIndex)
                {
                    const auto &submesh = mesh->GetSubmesh(submeshIndex);
                    const auto slotIndex = static_cast<std::size_t>(submesh.materialIndex);
                    if (slotIndex >= usage.size())
                    {
                        usage.resize(slotIndex + 1);
                    }
                    auto &slotUsage = usage[slotIndex];
                    if (slotUsage.count < 3)
                    {
                        if (!slotUsage.examples.empty())
                        {
                            slotUsage.examples += ", ";
                        }
                        slotUsage.examples += submesh.name.empty() ? "Submesh " + std::to_string(submeshIndex) : submesh.name;
                    }
                    ++slotUsage.count;
                }
            }

            std::vector<std::string> summaries;
            summaries.reserve(usage.size());
            for (const auto &slotUsage : usage)
            {
                if (slotUsage.count == 0)
                {
                    summaries.emplace_back("Unused by this mesh");
                    continue;
                }
                std::string examples = slotUsage.examples;
                if (slotUsage.count > 3)
                {
                    examples += ", +" + std::to_string(slotUsage.count - 3) + " more";
                }
                summaries.push_back("Used by " + std::to_string(slotUsage.count) + " submesh" +
                                    (slotUsage.count == 1 ? ": " : "es: ") + examples);
            }
            return summaries;
        }

        const ScriptAssetOption *FindScriptAssetOptionForClassName(const std::vector<ScriptAssetOption> &options,
                                                                   std::string_view className)
        {
            for (const auto &option : options)
            {
                if (option.className == className)
                {
                    return &option;
                }
            }

            return nullptr;
        }

        std::string EscapeRegexText(std::string_view text)
        {
            std::string escaped;
            escaped.reserve(text.size() * 2);
            for (char character : text)
            {
                if (std::string_view(R"(\.^$|()[]{}*+?)").find(character) != std::string_view::npos)
                {
                    escaped.push_back('\\');
                }
                escaped.push_back(character);
            }
            return escaped;
        }

        std::string EscapeCSharpStringLiteral(std::string_view text)
        {
            std::string escaped = "\"";
            for (char character : text)
            {
                switch (character)
                {
                case '\\':
                    escaped += "\\\\";
                    break;
                case '"':
                    escaped += "\\\"";
                    break;
                case '\n':
                    escaped += "\\n";
                    break;
                case '\r':
                    escaped += "\\r";
                    break;
                case '\t':
                    escaped += "\\t";
                    break;
                default:
                    escaped.push_back(character);
                    break;
                }
            }
            escaped += '"';
            return escaped;
        }

        std::string FormatFloatLiteral(float value)
        {
            std::ostringstream stream;
            stream.imbue(std::locale::classic());
            stream.precision(9);
            stream << value;
            std::string literal = stream.str();
            if (literal.find_first_of(".eE") == std::string::npos)
            {
                literal += ".0";
            }
            literal += "f";
            return literal;
        }

        std::string FormatDoubleLiteral(double value)
        {
            std::ostringstream stream;
            stream.imbue(std::locale::classic());
            stream.precision(17);
            stream << value;
            std::string literal = stream.str();
            if (literal.find_first_of(".eE") == std::string::npos)
            {
                literal += ".0";
            }
            return literal;
        }

        // Asset fields always hold reference strings, but only string members can be initialised with one.
        bool IsStringBackedAssetField(const scripting::ScriptFieldDefinition &field)
        {
            switch (field.type)
            {
            case scripting::ScriptFieldType::MaterialAsset:
            case scripting::ScriptFieldType::InputMappingAsset:
                return true;
            case scripting::ScriptFieldType::Asset:
                return field.referenceTypeName == "System.String";
            default:
                return false;
            }
        }

        std::optional<std::string> ToCSharpDefaultLiteral(const scripting::ScriptFieldDefinition &field,
                                                          const scripting::ScriptFieldValue &value)
        {
            if (field.isArray)
            {
                // Collection expressions initialise both T[] and List<T>.
                const auto &references = std::get<scripting::ScriptReferenceArray>(value);
                if (references.empty())
                    return "[]";
                if (!IsStringBackedAssetField(field))
                    return std::nullopt;
                std::string literal = "[";
                for (std::size_t index = 0; index < references.size(); ++index)
                    literal += (index ? ", " : "") + EscapeCSharpStringLiteral(references[index]);
                return literal + "]";
            }

            if (scripting::IsAssetFieldType(field.type))
            {
                const auto &reference = std::get<std::string>(value);
                if (IsStringBackedAssetField(field))
                    return EscapeCSharpStringLiteral(reference);
                return reference.empty() ? std::optional<std::string>{"null"} : std::nullopt;
            }

            switch (field.type)
            {
            case scripting::ScriptFieldType::Boolean:
                return std::get<bool>(value) ? "true" : "false";
            case scripting::ScriptFieldType::Int32:
                return std::to_string(std::get<int32_t>(value));
            case scripting::ScriptFieldType::Float:
                return FormatFloatLiteral(std::get<float>(value));
            case scripting::ScriptFieldType::Double:
                return FormatDoubleLiteral(std::get<double>(value));
            case scripting::ScriptFieldType::String:
                return EscapeCSharpStringLiteral(std::get<std::string>(value));
            case scripting::ScriptFieldType::Vector2:
            {
                const auto vector = std::get<glm::vec2>(value);
                return "new Vector2(" + FormatFloatLiteral(vector.x) + ", " + FormatFloatLiteral(vector.y) + ")";
            }
            case scripting::ScriptFieldType::Vector3:
            {
                const auto vector = std::get<glm::vec3>(value);
                return "new Vector3(" + FormatFloatLiteral(vector.x) + ", " + FormatFloatLiteral(vector.y) + ", " + FormatFloatLiteral(vector.z) + ")";
            }
            case scripting::ScriptFieldType::Enum:
            {
                const auto &member = std::get<std::string>(value);
                if (field.referenceTypeName.empty() || member.empty())
                    return std::nullopt;
                std::string typeName = field.referenceTypeName;
                std::replace(typeName.begin(), typeName.end(), '+', '.');
                return "global::" + typeName + "." + member;
            }
            case scripting::ScriptFieldType::Color:
            case scripting::ScriptFieldType::Vector4:
            case scripting::ScriptFieldType::Quaternion:
            {
                const auto vector = std::get<glm::vec4>(value);
                const char *type = field.type == scripting::ScriptFieldType::Color ? "Color"
                                   : field.type == scripting::ScriptFieldType::Vector4 ? "Vector4" : "Quaternion";
                return std::string("new ") + type + "(" + FormatFloatLiteral(vector.x) + ", " + FormatFloatLiteral(vector.y) + ", " +
                       FormatFloatLiteral(vector.z) + ", " + FormatFloatLiteral(vector.w) + ")";
            }
            case scripting::ScriptFieldType::EntityId:
                return std::to_string(std::get<uint32_t>(value)) + "u";
            case scripting::ScriptFieldType::GameObject:
            case scripting::ScriptFieldType::MeshComponent:
            case scripting::ScriptFieldType::CameraComponent:
            case scripting::ScriptFieldType::LightComponent:
            case scripting::ScriptFieldType::RigidbodyComponent:
            case scripting::ScriptFieldType::ColliderComponent:
            case scripting::ScriptFieldType::AnimationComponent:
            case scripting::ScriptFieldType::CanvasComponent:
            case scripting::ScriptFieldType::RectTransformComponent:
            case scripting::ScriptFieldType::UIImageComponent:
            case scripting::ScriptFieldType::UITextComponent:
            case scripting::ScriptFieldType::UIButtonComponent:
            case scripting::ScriptFieldType::ParticleSystemComponent:
            case scripting::ScriptFieldType::SoundEmitterComponent:
                return std::get<uint32_t>(value) == 0 ? std::optional<std::string>{"null"} : std::nullopt;
            case scripting::ScriptFieldType::None:
            default:
                return std::nullopt;
            }
        }

        struct SaveScriptDefaultsResult
        {
            int updated = 0;
            int skipped = 0;
            std::string error;
        };

        SaveScriptDefaultsResult SaveScriptDefaultsToSource(
            const std::filesystem::path &sourcePath,
            const std::vector<scripting::ScriptFieldDefinition> &fields,
            const std::unordered_map<std::string, scripting::ScriptFieldValue> &fieldValues)
        {
            SaveScriptDefaultsResult result;
            if (sourcePath.empty() || !std::filesystem::exists(sourcePath))
            {
                result.error = "Could not find the script source file.";
                return result;
            }

            std::ifstream input(sourcePath);
            if (!input.is_open())
            {
                result.error = "Could not read the script source file.";
                return result;
            }

            std::ostringstream sourceStream;
            sourceStream << input.rdbuf();
            std::string source = sourceStream.str();
            std::string updatedSource = source;

            for (const auto &field : fields)
            {
                scripting::ScriptFieldValue fieldValue = scripting::ResolveFieldDefault(field);
                if (const auto iterator = fieldValues.find(field.name); iterator != fieldValues.end())
                {
                    fieldValue = scripting::NormalizeFieldValue(field, iterator->second);
                }
                if (!scripting::IsFieldValueCompatible(field, fieldValue))
                {
                    ++result.skipped;
                    continue;
                }

                const auto literal = ToCSharpDefaultLiteral(field, fieldValue);
                if (!literal)
                {
                    ++result.skipped;
                    continue;
                }

                const std::regex fieldPattern(
                    "(\\[SerializedField\\][^;]*?\\b" + EscapeRegexText(field.name) + "\\b[^;=]*)(\\s*=\\s*[^;]*)?(;)");
                const std::string replacement = "$1 = " + *literal + "$3";
                const std::string nextSource = std::regex_replace(
                    updatedSource,
                    fieldPattern,
                    replacement,
                    std::regex_constants::format_first_only);
                if (nextSource == updatedSource)
                {
                    ++result.skipped;
                    continue;
                }

                updatedSource = nextSource;
                ++result.updated;
            }

            if (updatedSource == source)
            {
                return result;
            }

            std::ofstream output(sourcePath, std::ios::trunc);
            if (!output.is_open())
            {
                result.error = "Could not write the script source file.";
                return result;
            }

            output << updatedSource;
            return result;
        }

        glm::vec3 ParseVec3Property(const std::string &value)
        {
            glm::vec3 parsedValue{0.0f};
            std::sscanf(value.c_str(), "%f,%f,%f", &parsedValue.x, &parsedValue.y, &parsedValue.z);
            return parsedValue;
        }

        std::string GetComponentDisplayName(const scene::Component &component)
        {
            return scene::ComponentRegistry::Get().GetDisplayName(component);
        }

        std::string GetComponentPrefabTypeName(const scene::Component &component)
        {
            return scene::ComponentRegistry::Get().GetTypeName(component);
        }

        void CollectEntitiesRecursive(scene::Entity *entity, std::vector<scene::Entity *> &entities)
        {
            if (!entity)
            {
                return;
            }

            entities.push_back(entity);
            for (auto *child : entity->GetChildren())
            {
                CollectEntitiesRecursive(child, entities);
            }
        }

        void SetSceneMainCamera(scene::Scene *scene, scene::CameraComponent *selectedCamera, bool isMainCamera)
        {
            if (!selectedCamera)
            {
                return;
            }

            if (!scene || !isMainCamera)
            {
                selectedCamera->SetMainCamera(isMainCamera);
                return;
            }

            std::vector<scene::Entity *> entities;
            for (auto *rootEntity : scene->GetRootEntities())
            {
                CollectEntitiesRecursive(rootEntity, entities);
            }

            for (auto *entity : entities)
            {
                if (!entity)
                {
                    continue;
                }

                if (auto *cameraComponent = entity->GetComponent<scene::CameraComponent>())
                {
                    cameraComponent->SetMainCamera(cameraComponent == selectedCamera);
                }
            }
        }

        struct AddComponentMenuNode
        {
            std::string label;
            const scene::ComponentMenuItem *item = nullptr;
            std::vector<AddComponentMenuNode> children;
        };

        // Groups the registry's slash-separated menu paths into nested menus,
        // keeping registration order. Rebuilt only when items are registered.
        const AddComponentMenuNode &GetAddComponentMenuTree()
        {
            static AddComponentMenuNode root;
            static std::size_t builtItemCount = 0;
            const auto &items = scene::ComponentRegistry::Get().GetMenuItems();
            if (builtItemCount == items.size())
                return root;

            root.children.clear();
            for (const auto &item : items)
            {
                AddComponentMenuNode *node = &root;
                std::string_view remaining = item.path;
                while (!remaining.empty())
                {
                    const auto separator = remaining.find('/');
                    const std::string_view segment = remaining.substr(0, separator);
                    remaining = separator == std::string_view::npos ? std::string_view{} : remaining.substr(separator + 1);
                    if (remaining.empty())
                    {
                        node->children.push_back({.label = std::string(segment), .item = &item});
                        break;
                    }
                    auto found = std::find_if(node->children.begin(), node->children.end(),
                                              [&](const AddComponentMenuNode &child)
                                              { return !child.item && child.label == segment; });
                    if (found == node->children.end())
                        found = node->children.insert(node->children.end(), {.label = std::string(segment)});
                    node = &*found;
                }
            }
            builtItemCount = items.size();
            return root;
        }

        void RenderAddComponentMenuNodes(const AddComponentMenuNode &node,
                                         const scene::Entity &entity,
                                         const ImGuiTextFilter &search,
                                         int &matches,
                                         const scene::ComponentMenuItem *&selected)
        {
            const auto &registry = scene::ComponentRegistry::Get();
            for (const auto &child : node.children)
            {
                if (child.item)
                {
                    if (!search.PassFilter(child.label.c_str()))
                        continue;
                    ++matches;
                    const auto *info = registry.Find(child.item->typeID);
                    if (ImGui::MenuItem(child.label.c_str(), nullptr, false, info && registry.CanAdd(entity, *info)))
                        selected = child.item;
                    continue;
                }
                // While searching, every match is listed flat instead of in submenus.
                if (search.IsActive())
                    RenderAddComponentMenuNodes(child, entity, search, matches, selected);
                else if (ImGui::BeginMenu(child.label.c_str()))
                {
                    RenderAddComponentMenuNodes(child, entity, search, matches, selected);
                    ImGui::EndMenu();
                }
            }
        }

        const scene::ComponentMenuItem *RenderAddComponentMenu(const scene::Entity &entity)
        {
            static ImGuiTextFilter search;
            if (ImGui::IsWindowAppearing())
            {
                search.Clear();
                ImGui::SetKeyboardFocusHere();
            }
            search.Draw("Search components", 260.0f);
            ImGui::Separator();
            int matches = 0;
            const scene::ComponentMenuItem *selected = nullptr;
            RenderAddComponentMenuNodes(GetAddComponentMenuTree(), entity, search, matches, selected);
            if (search.IsActive() && matches == 0)
                ImGui::TextDisabled("No matching components.");
            return selected;
        }
    }

    void InspectorPanel::Initialize()
    {
        // Initialization code for the InspectorPanel
    }

    void InspectorPanel::RenderSceneEnvironmentInspector(scene::Scene &scene) const
    {
        auto &engine = core::Engine::GetInstance();
        auto &editorShell = EditorShell::GetInstance();
        static std::array<char, kInspectorPathBufferSize> environmentPathBuffer{};
        static std::string cachedEnvironmentPath;

        if (cachedEnvironmentPath != scene.GetEnvironmentMapPath())
        {
            cachedEnvironmentPath = scene.GetEnvironmentMapPath();
            std::fill(environmentPathBuffer.begin(), environmentPathBuffer.end(), '\0');
            strncpy_s(environmentPathBuffer.data(), environmentPathBuffer.size(), cachedEnvironmentPath.c_str(), _TRUNCATE);
        }

        ImGui::TextUnformatted("Scene Settings");
        if (!ImGui::CollapsingHeader("Environment", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        ImGui::InputText("HDRI Path", environmentPathBuffer.data(), environmentPathBuffer.size());
        ImGui::SameLine();
        if (ImGui::Button("...##Environment"))
        {
#ifdef _WIN32
            OPENFILENAMEA ofn = {};
            char fileName[MAX_PATH] = "";
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = nullptr;
            ofn.lpstrFilter = "Environment Maps\0*.hdr;*.pfm;*.png;*.jpg;*.jpeg;*.tga;*.bmp\0All Files\0*.*\0";
            ofn.lpstrFile = fileName;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameA(&ofn))
            {
                strncpy_s(environmentPathBuffer.data(), environmentPathBuffer.size(), fileName, _TRUNCATE);
            }
#endif
        }

        ImGui::BeginDisabled(std::strlen(environmentPathBuffer.data()) == 0);
        if (ImGui::Button("Load HDRI"))
        {
            const std::string selectedPath(environmentPathBuffer.data());
            auto *environmentTexture = engine.GetTextureManager().LoadEnvironmentTextureFromFile(selectedPath.c_str());
            scene.SetEnvironmentMap(environmentTexture, selectedPath);
            cachedEnvironmentPath = scene.GetEnvironmentMapPath();
            editorShell.MarkSceneDirty();
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        if (ImGui::Button("Clear HDRI"))
        {
            scene.ClearEnvironmentMap();
            cachedEnvironmentPath.clear();
            std::fill(environmentPathBuffer.begin(), environmentPathBuffer.end(), '\0');
            editorShell.MarkSceneDirty();
        }

        float environmentIntensity = scene.GetEnvironmentIntensity();
        if (ImGui::DragFloat("Environment Intensity", &environmentIntensity, 0.01f, 0.0f, 32.0f))
        {
            scene.SetEnvironmentIntensity(environmentIntensity);
            editorShell.MarkSceneDirty();
        }

        ImGui::Text("Sky / IBL: %s", scene.HasEnvironmentMap() ? "loaded" : (scene.GetEnvironmentMapPath().empty() ? "not set" : "failed to load"));
    }

    bool InspectorPanel::RenderPropertyEditor(scene::Property &property) const
    {
        return ui::RenderPropertyEditor(property);
    }

    bool InspectorPanel::RenderScriptComponentEditor(scene::ScriptComponent &scriptComponent, scene::Entity &entity) const
    {
        (void)entity;

        auto &editorShell = EditorShell::GetInstance();
        auto *project = editorShell.GetProject();
        auto &scriptEngine = core::Engine::GetInstance().GetScriptEngine();
        const auto classNames = scriptEngine.GetClassNames();
        static const std::vector<ScriptAssetOption> noScriptAssetOptions;
        const auto &scriptAssetOptions = project != nullptr
                                             ? GetCachedProjectScriptAssetOptions(*project, classNames)
                                             : noScriptAssetOptions;
        const auto builtinScriptOptions = CollectBuiltinScriptAssetOptions(classNames);
        const std::string currentSource = scriptComponent.GetSource();
        std::string previewValue = currentSource.empty() ? "<None>" : currentSource;
        if (const auto *selectedAsset = FindScriptAssetOptionForClassName(scriptAssetOptions, currentSource))
        {
            previewValue = selectedAsset->displayName;
        }
        else if (const auto *selectedBuiltin = FindScriptAssetOptionForClassName(builtinScriptOptions, currentSource))
        {
            previewValue = selectedBuiltin->displayName;
        }

        bool changed = false;
        if (ImGui::BeginCombo("Source", previewValue.c_str()))
        {
            const bool isNoneSelected = currentSource.empty();
            if (ImGui::Selectable("<None>", isNoneSelected))
            {
                scriptComponent.SetSource({});
                changed = true;
            }
            if (isNoneSelected)
            {
                ImGui::SetItemDefaultFocus();
            }

            if (!scriptAssetOptions.empty())
            {
                ImGui::Separator();
                ImGui::TextDisabled("Scripts in Assets");
                for (const auto &option : scriptAssetOptions)
                {
                    const bool isSelected = option.className == currentSource;
                    std::string label = option.displayName;
                    if (!option.classLoaded)
                    {
                        label += " (not loaded)";
                    }
                    label += "##" + option.reference;

                    if (ImGui::Selectable(label.c_str(), isSelected))
                    {
                        scriptComponent.SetSource(option.className);
                        changed = true;
                    }
                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
            }

            if (!builtinScriptOptions.empty())
            {
                ImGui::Separator();
                ImGui::TextDisabled("Engine Builtin Scripts");
                for (const auto &option : builtinScriptOptions)
                {
                    const bool isSelected = option.className == currentSource;
                    std::string label = option.displayName;
                    if (!option.classLoaded)
                    {
                        label += " (not loaded)";
                    }
                    label += "##" + option.reference;

                    if (ImGui::Selectable(label.c_str(), isSelected))
                    {
                        scriptComponent.SetSource(option.className);
                        changed = true;
                    }
                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
            }

            std::unordered_set<std::string> assetClassNames;
            assetClassNames.reserve(scriptAssetOptions.size() + builtinScriptOptions.size());
            for (const auto &option : scriptAssetOptions)
            {
                assetClassNames.insert(option.className);
            }
            for (const auto &option : builtinScriptOptions)
            {
                assetClassNames.insert(option.className);
            }

            bool hasLooseLoadedClasses = false;
            for (const auto &className : classNames)
            {
                if (!assetClassNames.contains(className))
                {
                    hasLooseLoadedClasses = true;
                    break;
                }
            }

            if (hasLooseLoadedClasses)
            {
                ImGui::Separator();
                ImGui::TextDisabled("Other Loaded Classes");
                for (const auto &className : classNames)
                {
                    if (assetClassNames.contains(className))
                    {
                        continue;
                    }

                    const bool isSelected = className == currentSource;
                    if (ImGui::Selectable(className.c_str(), isSelected))
                    {
                        scriptComponent.SetSource(className);
                        changed = true;
                    }
                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
            }

            ImGui::EndCombo();
        }

        const ScriptAssetOption *selectedSourceOption = FindScriptAssetOptionForClassName(scriptAssetOptions, currentSource);
        if (!selectedSourceOption)
        {
            selectedSourceOption = FindScriptAssetOptionForClassName(builtinScriptOptions, currentSource);
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(!selectedSourceOption || selectedSourceOption->sourcePath.empty());
        if (ImGui::Button("Open##ScriptSource"))
        {
            editorShell.OpenScriptSource(selectedSourceOption->sourcePath);
        }
        ImGui::EndDisabled();
        if (selectedSourceOption && !selectedSourceOption->sourcePath.empty())
        {
            ImGui::SetItemTooltip("Open %s in your code editor", selectedSourceOption->sourcePath.filename().string().c_str());
        }
        else
        {
            ImGui::SetItemTooltip("No source file found for this script.");
        }

        if (project)
        {
            const bool scriptAuthoringDisabled = editorShell.IsRuntimeExportProject();
            ImGui::SameLine();
            if (ImGui::Button("Refresh##ScriptSources"))
            {
                project->RefreshAssetRegistry();
                InvalidateScriptAssetOptionsCache();
            }

            ImGui::SameLine();
            ImGui::BeginDisabled(scriptAuthoringDisabled);
            if (ImGui::Button("New##ScriptSource"))
            {
                ImGui::OpenPopup("Create Script");
            }
            ImGui::EndDisabled();

            static std::array<char, kNewScriptNameBufferSize> newScriptNameBuffer{};
            static std::string createScriptErrorMessage;
            if (ImGui::BeginPopupModal("Create Script", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::InputText("Name", newScriptNameBuffer.data(), newScriptNameBuffer.size());
                ImGui::TextDisabled("Creates Assets/Scripts/<Name>.cs");
                if (!createScriptErrorMessage.empty())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", createScriptErrorMessage.c_str());
                }

                if (ImGui::Button("Create"))
                {
                    std::string createdClassName;
                    if (editorShell.CreateScriptAsset(newScriptNameBuffer.data(), &createdClassName, &createScriptErrorMessage))
                    {
                        scriptComponent.SetSource(createdClassName);
                        changed = true;
                        editorShell.BuildProjectScripts();
                        std::fill(newScriptNameBuffer.begin(), newScriptNameBuffer.end(), '\0');
                        createScriptErrorMessage.clear();
                        ImGui::CloseCurrentPopup();
                    }
                }

                ImGui::SameLine();
                if (ImGui::Button("Cancel"))
                {
                    std::fill(newScriptNameBuffer.begin(), newScriptNameBuffer.end(), '\0');
                    createScriptErrorMessage.clear();
                    ImGui::CloseCurrentPopup();
                }

                ImGui::EndPopup();
            }

            if (scriptAuthoringDisabled)
            {
                ImGui::TextDisabled("Script authoring is disabled for exported runtime bundles.");
            }
        }

        const auto serializedFields = scriptComponent.GetSerializedFields();
        const auto fieldValues = scriptComponent.GetFieldValuesSnapshot();
        if (!currentSource.empty() && !serializedFields.empty())
        {
            if (ImGui::Button("Restore Script Defaults"))
            {
                if (scriptComponent.RestoreFieldValuesToDefaults())
                {
                    changed = true;
                    editorShell.SetStatusMessage("Restored script component values to script defaults.");
                }
                else
                {
                    editorShell.SetStatusMessage("Script component values already match the available defaults.");
                }
            }
        }

        if (!currentSource.empty() && selectedSourceOption && !serializedFields.empty())
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(selectedSourceOption->sourcePath.empty() || editorShell.IsRuntimeExportProject());
            if (ImGui::Button("Set Values As Script Defaults"))
            {
                const auto saveResult = SaveScriptDefaultsToSource(selectedSourceOption->sourcePath, serializedFields, fieldValues);
                if (!saveResult.error.empty())
                {
                    editorShell.SetStatusMessage(saveResult.error);
                    editorShell.Log(EditorShell::ConsoleSeverity::Error, saveResult.error);
                }
                else
                {
                    std::string message = "Updated " + std::to_string(saveResult.updated) + " script default" +
                                          (saveResult.updated == 1 ? "" : "s") + ".";
                    if (saveResult.skipped > 0)
                    {
                        message += " Skipped " + std::to_string(saveResult.skipped) + ".";
                    }
                    editorShell.SetStatusMessage(message);
                    editorShell.Log(EditorShell::ConsoleSeverity::Info, message);
                    changed = saveResult.updated > 0 || changed;
                }
            }
            ImGui::EndDisabled();
        }

        if (currentSource.empty() && scriptAssetOptions.empty() && builtinScriptOptions.empty() && classNames.empty())
        {
            ImGui::TextDisabled(project ? "No scripts were found in the asset directory or loaded assembly."
                                        : "Open a project to browse script assets.");
        }
        else if (!currentSource.empty() && !scriptEngine.HasClass(currentSource))
        {
            ImGui::TextDisabled("Selected script is not present in the loaded assembly yet. Build scripts to compile new or changed sources.");
        }
        else if (classNames.empty())
        {
            ImGui::TextDisabled("No script classes are loaded.");
        }

        std::optional<std::vector<scene::Entity *>> sceneEntities;
        ScriptFieldEditorContext fieldContext;
        fieldContext.project = editorShell.GetProject();
        fieldContext.drawEntityReference = [&](const char *label, const scripting::ScriptFieldDefinition &field, uint32_t &selectedEntityId)
        {
            scene::Scene *scene = entity.GetScene();
            if (!sceneEntities.has_value())
            {
                sceneEntities.emplace();
                if (scene)
                {
                    for (auto *rootEntity : scene->GetRootEntities())
                    {
                        CollectEntitiesRecursive(rootEntity, *sceneEntities);
                    }
                }
            }
            const auto &entities = *sceneEntities;

                auto isCompatibleEntity = [&field](const scene::Entity &candidate) -> bool
            {
                switch (field.type)
                {
                case scripting::ScriptFieldType::MeshComponent:
                    return candidate.HasComponent<scene::MeshComponent>();
                case scripting::ScriptFieldType::CameraComponent:
                    return candidate.HasComponent<scene::CameraComponent>();
                case scripting::ScriptFieldType::LightComponent:
                    return candidate.HasComponent<scene::LightComponent>();
                case scripting::ScriptFieldType::RigidbodyComponent:
                    return candidate.HasComponent<scene::RigidbodyComponent>();
                case scripting::ScriptFieldType::ColliderComponent:
                    return candidate.HasComponent<scene::ColliderComponent>();
                case scripting::ScriptFieldType::AnimationComponent:
                    return candidate.HasComponent<scene::AnimationComponent>();
                case scripting::ScriptFieldType::CanvasComponent:
                    return candidate.HasComponent<scene::CanvasComponent>();
                case scripting::ScriptFieldType::RectTransformComponent:
                    return candidate.HasComponent<scene::RectTransformComponent>();
                case scripting::ScriptFieldType::UIImageComponent:
                    return candidate.HasComponent<scene::UIImageComponent>();
                case scripting::ScriptFieldType::UITextComponent:
                    return candidate.HasComponent<scene::UITextComponent>();
                case scripting::ScriptFieldType::UIButtonComponent:
                    return candidate.HasComponent<scene::UIButtonComponent>();
                case scripting::ScriptFieldType::ParticleSystemComponent:
                    return candidate.HasComponent<scene::ParticleSystemComponent>();
                case scripting::ScriptFieldType::SoundEmitterComponent:
                    return candidate.HasComponent<scene::SoundEmitterComponent>();
                case scripting::ScriptFieldType::EntityId:
                case scripting::ScriptFieldType::GameObject:
                default:
                    return true;
                }
            };

            std::string previewLabel = "<None>";
            if (scene)
            {
                if (auto *selectedEntity = scene->FindEntityByID(selectedEntityId))
                {
                    previewLabel = selectedEntity->GetName().empty()
                                       ? ("Entity " + std::to_string(selectedEntityId))
                                       : selectedEntity->GetName();
                }
            }

            bool picked = false;
            if (ImGui::BeginCombo(label, previewLabel.c_str()))
            {
                const bool isNoneSelected = selectedEntityId == 0;
                if (ImGui::Selectable("<None>", isNoneSelected) && !isNoneSelected)
                {
                    selectedEntityId = 0;
                    picked = true;
                }
                for (auto *candidate : entities)
                {
                    if (!candidate || !isCompatibleEntity(*candidate))
                    {
                        continue;
                    }
                    const bool isSelected = candidate->GetID() == selectedEntityId;
                    const std::string candidateLabel = candidate->GetName().empty()
                                                           ? ("Entity " + std::to_string(candidate->GetID()))
                                                           : (candidate->GetName() + "##" + std::to_string(candidate->GetID()));
                    if (ImGui::Selectable(candidateLabel.c_str(), isSelected) && !isSelected)
                    {
                        selectedEntityId = candidate->GetID();
                        picked = true;
                    }
                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            return picked;
        };

        int fieldIndex = 0;
        for (const auto &field : serializedFields)
        {
            scripting::ScriptFieldValue fieldValue = scripting::ResolveFieldDefault(field);
            if (const auto fieldIterator = fieldValues.find(field.name); fieldIterator != fieldValues.end())
            {
                // A stored value of the wrong shape (for example after a field became an array) shows the default.
                auto stored = scripting::NormalizeFieldValue(field, fieldIterator->second);
                if (scripting::IsFieldValueCompatible(field, stored))
                {
                    fieldValue = std::move(stored);
                }
            }

            ImGui::PushID(fieldIndex++);
            if (DrawScriptField(field, fieldValue, fieldContext))
            {
                changed |= scriptComponent.SetFieldValue(field.name, fieldValue);
            }
            ImGui::PopID();
        }

        if (!currentSource.empty() && scriptComponent.GetSerializedFields().empty())
        {
            ImGui::TextDisabled("Selected script exposes no serialized fields.");
        }

        return changed;
    }

    namespace
    {
        // Cameras with a target texture render offscreen, like Unity's Camera.targetTexture.
        void RenderCameraTargetTextureEditor(scene::CameraComponent &camera)
        {
            auto &editorShell = EditorShell::GetInstance();
            const std::string &reference = camera.GetTargetTextureAssetReference();
            auto selection = reference;
            if (RenderProjectAssetPicker("Target Texture", editorShell.GetProject(), assets::ProjectAssetType::Texture, selection,
                                         {.noneLabel = "None (screen)",
                                          .filter = [](const AssetReferenceOption &option)
                                          { return render::RenderTexture::IsAssetPath(option.reference); }}))
            {
                if (camera.SetTargetTextureAssetReference(selection))
                    editorShell.MarkSceneDirty();
                else
                    editorShell.Log(EditorShell::ConsoleSeverity::Error, "Cannot load render texture: " + selection);
            }
            auto *texture = camera.GetTargetTexture();
            if (!reference.empty() && !texture)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Render texture asset is missing; this camera is idle.");
                return;
            }
            if (!texture)
                return;
            // Size belongs to the shared asset, so edits apply to every user.
            auto descriptor = texture->GetDescriptor();
            int size[2] = {descriptor.width, descriptor.height};
            ImGui::DragInt2("Texture Size", size, 1.0f, render::RenderTextureDescriptor::kMinSize,
                            render::RenderTextureDescriptor::kMaxSize);
            if (ImGui::IsItemDeactivatedAfterEdit() && !reference.empty())
            {
                descriptor.width = size[0];
                descriptor.height = size[1];
                const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(reference);
                std::string errorMessage;
                if (render::RenderTexture::SaveDescriptor(path, descriptor, &errorMessage))
                    texture->SetDescriptor(descriptor);
                else
                    editorShell.Log(EditorShell::ConsoleSeverity::Error, errorMessage);
            }
            ImGui::TextDisabled("Renders offscreen; show it with a material texture slot.");
        }

        // Open/closed component headers, keyed by component type (and script class),
        // saved with the project's editor layout. Components start collapsed.
        std::map<std::string, bool> componentHeaderOpenStates;

        // Copied with the component header's Copy Values; shared by every entity until replaced.
        std::optional<ComponentValues> &GetComponentClipboard()
        {
            static std::optional<ComponentValues> clipboard;
            return clipboard;
        }

        enum class ComponentAction
        {
            None,
            PasteValues,
            PasteAsNew,
            Reset,
            MoveUp,
            MoveDown,
        };

        // Each action is one undoable scene edit. Changed values become prefab overrides like Inspector edits do.
        void ApplyComponentAction(EditorShell &editorShell, scene::Entity &entity, scene::Component &component, ComponentAction action)
        {
            const auto scope = SceneEditScope::Entities({entity.GetID()});
            const auto typeName = GetComponentPrefabTypeName(component);
            const auto addOverrides = [&](const std::vector<std::string> &changed)
            {
                if (!typeName.empty())
                    for (const auto &name : changed)
                        entity.AddPrefabOverride("Component:" + typeName + ":" + name);
            };
            const auto clipboard = GetComponentClipboard();
            switch (action)
            {
            case ComponentAction::PasteValues:
                if (clipboard)
                    editorShell.ExecuteSceneEdit("Paste Component Values", [&] { addOverrides(PasteComponentValues(*clipboard, component)); }, scope);
                break;
            case ComponentAction::PasteAsNew:
                if (clipboard)
                    editorShell.ExecuteSceneEdit("Paste Component", [&] { AddComponentFromValues(*clipboard, entity); }, scope);
                break;
            case ComponentAction::Reset:
                editorShell.ExecuteSceneEdit("Reset Component", [&] { addOverrides(ResetComponentValues(component)); }, scope);
                break;
            case ComponentAction::MoveUp:
            case ComponentAction::MoveDown:
                editorShell.ExecuteSceneEdit("Move Component",
                                             [&] { entity.MoveComponentWithinType(&component, action == ComponentAction::MoveUp ? -1 : 1); }, scope);
                break;
            case ComponentAction::None:
                break;
            }
        }

        std::string GetScriptDisplayName(const scene::ScriptComponent &script)
        {
            std::string_view name = script.GetScriptClass();
            if (const auto slash = name.find_last_of("/\\"); slash != std::string_view::npos)
                name.remove_prefix(slash + 1);
            if (name.ends_with(".cs"))
                name.remove_suffix(3);
            if (const auto dot = name.rfind('.'); dot != std::string_view::npos)
                name.remove_prefix(dot + 1);
            return std::string(name);
        }

        std::string GetComponentHeaderLabel(const scene::Component &component)
        {
            if (const auto *script = dynamic_cast<const scene::ScriptComponent *>(&component))
                if (auto name = GetScriptDisplayName(*script); !name.empty())
                    return name + " (Script)";
            return GetComponentDisplayName(component);
        }

        std::string GetComponentHeaderStateKey(const scene::Component &component)
        {
            std::string key = GetComponentPrefabTypeName(component);
            if (key.empty())
                key = GetComponentDisplayName(component);
            if (const auto *script = dynamic_cast<const scene::ScriptComponent *>(&component))
                key += ":" + script->GetScriptClass();
            return key;
        }

        void SetInspectorTooltip(const char *text)
        {
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("%s", text);
        }

        // Basic setup only: what to play and how. States, parameters, transitions,
        // blend spaces and layers are authored in the Animation Graph Editor.
        void RenderAnimationComponentEditor(scene::AnimationComponent &animation, scene::Entity &entity)
        {
            auto &editorShell = EditorShell::GetInstance();
            const auto markChanged = [&](const char *propertyName)
            {
                entity.AddPrefabOverride(std::string("Component:AnimationComponent:") + propertyName);
                editorShell.MarkSceneDirty();
            };

            static constexpr std::array animationTypes{assets::ProjectAssetType::Animation, assets::ProjectAssetType::AnimationClip};
            if (auto selection = animation.GetSourceAnimationPath();
                RenderProjectAssetPicker("Animations", editorShell.GetProject(), animationTypes, selection,
                                         {.noneLabel = nullptr, .includeEngineAssets = true}) &&
                AssignAnimationAsset(animation, selection))
            {
                markChanged("SourceAnimation");
            }
            SetInspectorTooltip("Animation file or clip that provides the clips this entity can play.");

            if (auto selection = animation.GetAnimationGraphAssetReference();
                RenderProjectAssetPicker("Graph", editorShell.GetProject(), assets::ProjectAssetType::AnimationGraph, selection,
                                         {.emptyPreview = "None (play a single clip)", .includeEngineAssets = true}) &&
                (selection.empty() ? (animation.SetAnimationGraphAssetReference({}), true) : AssignAnimationGraphAsset(animation, selection)))
            {
                markChanged("AnimationGraph");
            }
            SetInspectorTooltip("Optional state machine that decides which clips play. Leave empty to play one clip.");

            const std::string &graphReference = animation.GetAnimationGraphAssetReference();
            const bool usesGraph = !graphReference.empty();
            const int clipCount = animation.GetClipCount();

            if (clipCount == 0)
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), animation.GetSourceAnimationPath().empty()
                                                                       ? "Assign an animation asset to play clips."
                                                                       : "The animation asset contains no clips.");

            if (usesGraph)
            {
                if (ImGui::Button("Open Graph Editor", ImVec2(-1.0f, 0.0f)))
                    editorShell.OpenAnimationGraphAsset(graphReference);
                SetInspectorTooltip("Edit states, parameters and transitions for this graph.");

                const auto &states = animation.GetGraphStates();
                const int stateIndex = animation.GetCurrentStateIndex();
                if (stateIndex >= 0 && stateIndex < static_cast<int>(states.size()))
                    ImGui::TextDisabled("Current state: %s", states[static_cast<size_t>(stateIndex)].name.c_str());
            }
            else if (clipCount > 0)
            {
                const auto &clips = animation.GetClips();
                const int currentClipIndex = animation.GetCurrentClipIndex();
                const auto clipLabel = [&](int index)
                { return clips[static_cast<size_t>(index)].name.empty() ? std::string("Clip ") + std::to_string(index) : clips[static_cast<size_t>(index)].name; };
                const std::string preview = currentClipIndex >= 0 && currentClipIndex < clipCount ? clipLabel(currentClipIndex) : "None";
                if (ImGui::BeginCombo("Clip", preview.c_str()))
                {
                    for (int clipIndex = 0; clipIndex < clipCount; ++clipIndex)
                    {
                        const bool selected = currentClipIndex == clipIndex;
                        const std::string label = clipLabel(clipIndex) + "##" + std::to_string(clipIndex);
                        if (ImGui::Selectable(label.c_str(), selected))
                        {
                            animation.SetCurrentClipIndex(clipIndex);
                            markChanged("CurrentClipIndex");
                        }
                        if (selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                SetInspectorTooltip("Clip played when no graph is assigned.");

                bool looping = animation.IsLooping();
                if (ImGui::Checkbox("Loop", &looping))
                {
                    animation.SetLooping(looping);
                    markChanged("Looping");
                }

                if (!animation.GetGraphStates().empty())
                    ImGui::TextDisabled("Uses %zu embedded states from an older scene. Assign a graph to edit them.",
                                        animation.GetGraphStates().size());
            }

            bool autoplay = animation.IsAutoplay();
            if (ImGui::Checkbox("Play On Start", &autoplay))
            {
                animation.SetAutoplay(autoplay);
                markChanged("Autoplay");
            }
            SetInspectorTooltip("Start playing automatically when the scene starts.");

            float speed = animation.GetSpeed();
            if (ImGui::DragFloat("Speed", &speed, 0.01f, 0.0f, 10.0f, "%.2fx"))
            {
                animation.SetSpeed((std::max)(speed, 0.0f));
                markChanged("Speed");
            }
            SetInspectorTooltip("Playback speed multiplier. 1 is normal speed.");

            if (ImGui::TreeNodeEx("Advanced", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                float poseUpdateRate = animation.GetPoseUpdateRate();
                if (ImGui::DragFloat("Pose Update Rate", &poseUpdateRate, 0.5f, 0.0f, scene::AnimationComponent::MaxPoseUpdateRate,
                                     poseUpdateRate <= 0.0f ? "Every frame" : "%.0f Hz"))
                {
                    animation.SetPoseUpdateRate(poseUpdateRate);
                    markChanged("PoseUpdateRate");
                }
                SetInspectorTooltip("How often the pose is sampled. Lower values save CPU on distant or background characters. 0 samples every frame.");

                bool stripRootMotion = animation.IsStrippingRootMotion();
                if (ImGui::Checkbox("Strip Root Motion", &stripRootMotion))
                {
                    animation.SetStripRootMotion(stripRootMotion);
                    markChanged("StripRootMotion");
                }
                SetInspectorTooltip("Keep the character in place so a controller or script owns movement and facing.");

                bool ragdollEnabled = animation.IsRagdollEnabled();
                if (ImGui::Checkbox("Ragdoll", &ragdollEnabled))
                {
                    animation.SetRagdollEnabled(ragdollEnabled);
                    markChanged("RagdollEnabled");
                }
                SetInspectorTooltip("Simulate the skeleton physically, starting from the current pose.");
                if (ragdollEnabled)
                {
                    float ragdollWeight = animation.GetRagdollWeight();
                    if (ImGui::SliderFloat("Ragdoll Weight", &ragdollWeight, 0.0f, 1.0f))
                    {
                        animation.SetRagdollWeight(ragdollWeight);
                        markChanged("RagdollWeight");
                    }
                    SetInspectorTooltip("Blend between animation (0) and physics (1).");
                }
                ImGui::TreePop();
            }
        }
    }

    void InspectorPanel::RenderCameraPostProcessEditor(scene::CameraComponent &cameraComponent) const
    {
        auto &shell = EditorShell::GetInstance();
        ImGui::SeparatorText("Post Processing");
        if (auto reference = cameraComponent.GetPostProcessPresetAssetReference();
            DrawPostProcessPresetField("##CameraPostProcess", reference, cameraComponent.GetPostProcessEffects()))
        {
            if (cameraComponent.SetPostProcessPresetAssetReference(reference))
                shell.MarkSceneDirty();
            else
                shell.Log(EditorShell::ConsoleSeverity::Warning, "Could not load post process preset: " + reference);
        }
    }

    void InspectorPanel::RenderEditorCameraInspector(EditorShell::EditorViewportCamera &camera) const
    {
        ImGui::TextUnformatted("Editor Camera");
        auto &editorShell = EditorShell::GetInstance();

        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::DragFloat3("Position", &camera.position.x, 0.05f);
            ImGui::DragFloat("Yaw", &camera.yawDegrees, 0.1f);
            ImGui::DragFloat("Pitch", &camera.pitchDegrees, 0.1f, -89.0f, 89.0f);
        }

        if (ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (ImGui::DragFloat("Move Speed", &camera.moveSpeed, 0.05f, 0.1f, 1000.0f, "%.2f"))
            {
                camera.moveSpeed = std::clamp(camera.moveSpeed, 0.1f, 1000.0f);
                editorShell.MarkProjectDirty();
            }

            ImGui::Text("Current Fly Speed: %.2f", camera.moveSpeed * camera.speedAdjustment);
            if (ImGui::Checkbox("Render Runtime UI", &camera.renderRuntimeUI))
                editorShell.MarkProjectDirty();

            float fov = camera.camera.GetFOV();
            if (ImGui::DragFloat("FOV", &fov, 0.1f, 1.0f, 179.0f))
            {
                camera.camera.SetFOV(fov);
                editorShell.MarkProjectDirty();
            }

            float nearPlane = camera.camera.GetNearPlane();
            if (ImGui::DragFloat("Near Plane", &nearPlane, 0.01f, 0.001f, camera.camera.GetFarPlane() - 0.001f))
            {
                camera.camera.SetNearPlane(nearPlane);
                editorShell.MarkProjectDirty();
            }

            float farPlane = camera.camera.GetFarPlane();
            const float minFarPlane = camera.camera.GetNearPlane() + 0.001f;
            // Large aerial and ocean scenes need intersections far beyond the
            // previous 10 km editor ceiling. Camera::SetFarPlane itself has no
            // such cap, so do not impose one in the inspector.
            if (ImGui::DragFloat("Far Plane", &farPlane, 10.0f, minFarPlane, 1000000.0f, "%.1f"))
            {
                camera.camera.SetFarPlane(farPlane);
                editorShell.MarkProjectDirty();
            }
        }

        RenderEditorCameraPostProcessEditor(camera);
    }

    void InspectorPanel::RenderEditorCameraPostProcessEditor(EditorShell::EditorViewportCamera &camera) const
    {
        if (!ImGui::CollapsingHeader("Post Processing", ImGuiTreeNodeFlags_DefaultOpen))
            return;
        auto &shell = EditorShell::GetInstance();
        if (auto reference = camera.GetPostProcessPresetAssetReference();
            DrawPostProcessPresetField("##EditorCameraPostProcess", reference, camera.GetPostProcessEffects()))
        {
            if (camera.SetPostProcessPresetAssetReference(reference))
                shell.MarkProjectDirty();
            else
                shell.Log(EditorShell::ConsoleSeverity::Warning, "Could not load post process preset: " + reference);
        }
    }

    void InspectorPanel::RenderMultiEntityInspector(const std::vector<scene::Entity *> &selection) const
    {
        auto &shell = EditorShell::GetInstance();
        ImGui::Text("%zu entities selected", selection.size());
        ImGui::TextDisabled("Mixed fields show the first entity's value. Editing applies to all.");
        char name[256];
        strncpy_s(name, sizeof(name), selection.front()->GetName().c_str(), _TRUNCATE);
        const bool nameMixed = std::any_of(selection.begin(), selection.end(), [&](auto *e)
                                           { return e->GetName() != selection.front()->GetName(); });
        if (ImGui::InputText(nameMixed ? "Name (mixed)###SelectionName" : "Name###SelectionName", name, sizeof(name)))
        {
            for (auto *e : selection)
            {
                e->SetName(name);
                e->AddPrefabOverride("Name");
            }
            shell.MarkSceneDirty();
        }
        bool active = selection.front()->IsSelfActive();
        const bool activeMixed = std::any_of(selection.begin(), selection.end(), [&](auto *e)
                                             { return e->IsSelfActive() != active; });
        if (ImGui::Checkbox(activeMixed ? "Active (mixed)###SelectionActive" : "Active###SelectionActive", &active))
        {
            for (auto *e : selection)
            {
                e->SetActive(active);
                e->AddPrefabOverride("Active");
            }
            shell.MarkSceneDirty();
        }
        if (ImGui::CollapsingHeader("Local Transform", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char *names[] = {"Position", "Rotation", "Scale"};
            const auto value = [](scene::Entity *e, int kind)
            { return kind == 0 ? e->GetPosition() : kind == 1 ? e->GetRotation()
                                                              : e->GetScale(); };
            for (int kind = 0; kind < 3; ++kind)
            {
                ImGui::PushID(kind);
                ImGui::TextUnformatted(names[kind]);
                for (int axis = 0; axis < 3; ++axis)
                {
                    ImGui::PushID(axis);
                    float component = value(selection.front(), kind)[axis];
                    const bool mixed = std::any_of(selection.begin(), selection.end(), [&](auto *e)
                                                   { return value(e, kind)[axis] != component; });
                    const char *axisNames[] = {"X", "Y", "Z"};
                    const std::string label = std::string(axisNames[axis]) + (mixed ? " (mixed)" : "") + "###Axis";
                    if (ImGui::DragFloat(label.c_str(), &component, kind == 1 ? 0.5f : 0.1f) && std::isfinite(component))
                    {
                        for (auto *e : selection)
                        {
                            auto updated = value(e, kind);
                            updated[axis] = component;
                            if (kind == 0)
                                e->SetPosition(updated);
                            else if (kind == 1)
                                e->SetRotation(updated);
                            else
                                e->SetScale(updated);
                            e->AddPrefabOverride(std::string("Transform.") + names[kind]);
                        }
                        shell.MarkSceneDirty();
                    }
                    ImGui::PopID();
                }
                ImGui::PopID();
            }
        }
        // Live runtime values change without an edit being reported, so only an editing scene can use the cached groups.
        if (shell.GetEngine().IsRuntimeRunning()) m_commonComponents.Invalidate();
        auto &groups = m_commonComponents.Get(selection, shell.GetSceneRevision(), shell.GetSceneEditRevision());
        ImGui::Separator();
        ImGui::TextUnformatted("Common Components");
        for (std::size_t index = 0; index < groups.size(); ++index)
        {
            auto &group = groups[index];
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::CollapsingHeader(group.name.c_str()))
            {
                bool enabled = group.instances.front()->IsEnabled();
                const bool mixed = std::any_of(group.instances.begin(), group.instances.end(), [&](auto *c)
                                               { return c->IsEnabled() != enabled; });
                if (ImGui::Checkbox(mixed ? "Enabled (mixed)###SelectionEnabled" : "Enabled###SelectionEnabled", &enabled))
                {
                    for (auto *c : group.instances)
                    {
                        c->SetEnabled(enabled);
                        c->GetOwner()->AddPrefabOverride("Component:" + group.name + ":Enabled");
                    }
                    shell.MarkSceneDirty();
                }
                const auto &mixedProperties = GetMixedProperties(group);
                for (auto property : group.properties)
                {
                    ImGui::PushID(property.name.c_str());
                    ImGui::TextDisabled("%s", mixedProperties.contains(property.name) ? "Mixed values" : "Shared value");
                    if (property.type == scene::PropertyType::Vec2 || property.type == scene::PropertyType::Vec3)
                    {
                        ImGui::TextUnformatted(property.name.c_str());
                        float values[3] = {};
                        std::sscanf(property.value.c_str(), "%f,%f,%f", &values[0], &values[1], &values[2]);
                        const char *axes[] = {"X", "Y", "Z"};
                        const int count = property.type == scene::PropertyType::Vec2 ? 2 : 3;
                        for (int axis = 0; axis < count; ++axis)
                        {
                            ImGui::PushID(axis);
                            if (ImGui::DragFloat(axes[axis], &values[axis], 0.1f) && std::isfinite(values[axis]))
                            {
                                auto scalar = property;
                                scalar.value = std::to_string(values[axis]);
                                SetCommonProperty(group, scalar, axis);
                                shell.MarkSceneDirty();
                            }
                            ImGui::PopID();
                        }
                    }
                    else if (RenderPropertyEditor(property))
                    {
                        SetCommonProperty(group, property);
                        shell.MarkSceneDirty();
                    }
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
        }
        if (groups.empty())
            ImGui::TextDisabled("No components shared by every selected entity.");
    }

    void InspectorPanel::Render()
    {
        auto &editorShell = EditorShell::GetInstance();
        editorShell.RenderExtensionInspectors();
        if (editorShell.IsEditorCameraSelected())
        {
            RenderEditorCameraInspector(editorShell.GetEditorCamera());
            return;
        }

        const auto selection = editorShell.GetSelectedEntities();
        if (selection.size() > 1)
        {
            EditorShell::SceneEditRegion selectionEdits(editorShell, SceneEditReach::Selection);
            RenderMultiEntityInspector(selection);
            return;
        }

        auto entity = editorShell.GetSelectedEntity();
        if (!entity)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene)
            {
                ImGui::Text("No entity selected.");
                return;
            }

            RenderSceneEnvironmentInspector(*scene);
            return;
        }

        editorShell.RenderModelInstanceInspector(*entity);
        // From here the controls edit this entity; the few that reach further pass SceneEditReach::Scene themselves.
        EditorShell::SceneEditRegion selectionEdits(editorShell, SceneEditReach::Selection);
        auto entityNameBuffer = std::array<char, 256>{};
        std::strncpy(entityNameBuffer.data(), entity->GetName().c_str(), entityNameBuffer.size() - 1);
        ImGui::Text("Entity Name: %s", entityNameBuffer.data());
        ImGui::SameLine();
        ImGui::TextDisabled("ID: %u", entity->GetID());
        auto isActive = entity->IsSelfActive();
        if (ImGui::Checkbox("Active", &isActive))
        {
            entity->SetActive(isActive);
            entity->AddPrefabOverride("Active");
            editorShell.MarkSceneDirty();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Hierarchy: %s", entity->IsActive() ? "Active" : "Inactive");

        {
            static std::unordered_map<scene::EntityID, std::array<char, 256>> tagBuffers;
            static std::unordered_map<scene::EntityID, std::string> cachedTagText;

            const auto entityId = entity->GetID();
            const std::string currentTagText = JoinTags(entity->GetTags());
            auto &cachedText = cachedTagText[entityId];
            auto &tagBuffer = tagBuffers[entityId];
            if (cachedText != currentTagText)
            {
                cachedText = currentTagText;
                std::fill(tagBuffer.begin(), tagBuffer.end(), '\0');
                strncpy_s(tagBuffer.data(), tagBuffer.size(), cachedText.c_str(), _TRUNCATE);
            }

            if (ImGui::InputText("Tags", tagBuffer.data(), tagBuffer.size(), ImGuiInputTextFlags_EnterReturnsTrue) ||
                ImGui::IsItemDeactivatedAfterEdit())
            {
                const std::string editedText(tagBuffer.data());
                if (editedText != currentTagText)
                {
                    entity->SetTags(ParseTags(editedText));
                    cachedText = JoinTags(entity->GetTags());
                    std::fill(tagBuffer.begin(), tagBuffer.end(), '\0');
                    strncpy_s(tagBuffer.data(), tagBuffer.size(), cachedText.c_str(), _TRUNCATE);
                    entity->AddPrefabOverride("Tags");
                    editorShell.MarkSceneDirty();
                }
            }
        }

        if (entity->IsTransientInHierarchy())
        {
            ImGui::Separator();
            ImGui::TextColored(GetEditorColor(EditorColor::Warning), "%s Generated: not saved", icons::Info);
            ImGui::SetItemTooltip("A component generated this entity (such as an Outfit putting on a worn item) and\n"
                                  "rebuilds it. Changes made here are lost: edit what generates it, or the prefab.");
        }

        if (!entity->GetPrefabSource().empty())
        {
            ImGui::Separator();
            ImGui::Text("Prefab: %s", entity->GetPrefabSource().c_str());
            ImGui::TextDisabled(entity->IsPrefabInstanceRoot() ? "Instance Root" : "Nested Prefab Entity");
            ImGui::TextDisabled("Overrides: %zu", entity->GetPrefabOverrides().size());
            const auto variantBase = scene::Prefab::GetVariantBase(entity->GetPrefabSource());
            if (!variantBase.empty())
                ImGui::TextWrapped("Variant base: %s", variantBase.c_str());
            ImGui::BeginDisabled(!entity->IsPrefabInstanceRoot());
            if (ImGui::Button("Create Variant"))
                ImGui::OpenPopup("Create Prefab Variant");
            if (ImGui::BeginPopupModal("Create Prefab Variant", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                static char variantName[128] = "Variant";
                ImGui::InputText("Name", variantName, sizeof(variantName));
                auto *project = editorShell.GetProject();
                const std::string name(variantName);
                const bool valid = project && !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos;
                ImGui::BeginDisabled(!valid);
                if (ImGui::Button("Create"))
                {
                    const auto path = project->GetAssetDirectoryPath() / "Prefabs" / (name + ".plutoprefab");
                    std::string error;
                    if (scene::Prefab::SaveVariant(*entity, path, &error))
                    {
                        const auto reference = project->MakeAssetReference(path);
                        editorShell.ExecuteSceneEdit("Create prefab variant", [&]
                                                     {
                            entity->SetPrefabLink(reference, entity->GetPrefabEntityID(), true);
                            scene::Prefab::RevertInstance(*entity, &error); });
                        project->RefreshAssetRegistry();
                        editorShell.MarkProjectDirty();
                        ImGui::CloseCurrentPopup();
                    }
                    if (!error.empty())
                        editorShell.Log(EditorShell::ConsoleSeverity::Error, error);
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Revert Instance Overrides"))
            {
                std::string error;
                editorShell.ExecuteSceneEdit("Revert prefab overrides", [&]
                                             { scene::Prefab::RevertInstance(*entity, &error); });
                if (!error.empty())
                    editorShell.Log(EditorShell::ConsoleSeverity::Error, error);
            }
            if (ImGui::Button("Update From Prefab"))
            {
                std::string errorMessage;
                if (scene::Prefab::UpdateInstance(*entity, &errorMessage))
                {
                    editorShell.MarkSceneDirty(SceneEditReach::Scene);
                    editorShell.Log(EditorShell::ConsoleSeverity::Info, "Updated prefab instance.");
                }
                else
                {
                    editorShell.Log(EditorShell::ConsoleSeverity::Error,
                                    errorMessage.empty() ? "Failed to update prefab instance." : errorMessage);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Apply To Prefab"))
            {
                std::string errorMessage;
                if (scene::Prefab::ApplyInstanceToPrefab(*entity, &errorMessage))
                {
                    if (auto *project = editorShell.GetProject())
                    {
                        project->RefreshAssetRegistry();
                    }
                    // Clear first: the refresh re-adds references to scene entities
                    // outside the instance, which the prefab cannot store.
                    entity->ClearPrefabOverridesRecursive();
                    if (auto *currentScene = core::Engine::GetInstance().GetScene())
                    {
                        scene::Prefab::UpdateInstances(*currentScene, entity->GetPrefabSource());
                    }
                    editorShell.MarkSceneDirty(SceneEditReach::Scene);
                    editorShell.MarkProjectDirty();
                    editorShell.Log(EditorShell::ConsoleSeverity::Info, "Applied instance overrides to prefab.");
                }
                else
                {
                    editorShell.Log(EditorShell::ConsoleSeverity::Error,
                                    errorMessage.empty() ? "Failed to apply prefab." : errorMessage);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Unpack"))
            {
                entity->ClearPrefabLinkRecursive();
                editorShell.MarkSceneDirty(SceneEditReach::Scene);
            }
            ImGui::EndDisabled();
        }

        {
            // Transform
            auto position = entity->GetPosition();
            auto rotation = entity->GetRotation();
            auto scale = entity->GetScale();
            const auto originalPosition = position;
            const auto originalRotation = rotation;
            const auto originalScale = scale;

            if (ImGui::CollapsingHeader("Transform"))
            {
                bool transformChanged = false;
                transformChanged |= ImGui::DragFloat3("Position", &position.x, 0.01f);
                transformChanged |= ImGui::DragFloat3("Rotation", &rotation.x, 0.1f);
                transformChanged |= ImGui::DragFloat3("Scale", &scale.x, 0.01f);

                entity->SetPosition(position);
                entity->SetRotation(rotation);
                entity->SetScale(scale);
                if (transformChanged)
                {
                    if (position != originalPosition)
                    {
                        entity->AddPrefabOverride("Transform.Position");
                    }
                    if (rotation != originalRotation)
                    {
                        entity->AddPrefabOverride("Transform.Rotation");
                    }
                    if (scale != originalScale)
                    {
                        entity->AddPrefabOverride("Transform.Scale");
                    }
                    editorShell.MarkSceneDirty();
                }
            }

            // Components
            if (ImGui::CollapsingHeader("Components", ImGuiTreeNodeFlags_DefaultOpen))
            {
                if (ImGui::Button("Add Component...", ImVec2(-1.0f, 0.0f)))
                {
                    ImGui::OpenPopup("AddComponentMenu");
                }

                if (ImGui::BeginPopup("AddComponentMenu"))
                {
                    if (const auto *menuItem = RenderAddComponentMenu(*entity))
                    {
                        const scene::EntityID entityId = entity->GetID();
                        editorShell.ExecuteSceneEdit("Add Component",
                                                     [entityId, menuItem = *menuItem]()
                                                     {
                                                         auto *currentScene = core::Engine::GetInstance().GetScene();
                                                         if (auto *target = currentScene ? currentScene->FindEntityByID(entityId) : nullptr)
                                                         {
                                                             scene::ComponentRegistry::Get().AddToEntity(*target, menuItem);
                                                         }
                                                     },
                                                     SceneEditScope::Entities({entityId}));
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndPopup();
                }

                static ImGuiTextFilter componentFilter;
                componentFilter.Draw("Search", -60.0f);
                ImGui::SetItemTooltip("Shows components whose name or property names match, e.g. \"shadow\".\n"
                                      "Components found by a property open with only the matching properties.");
                int componentExpansion = 0;
                if (ImGui::SmallButton("Expand all"))
                    componentExpansion = 1;
                ImGui::SameLine();
                if (ImGui::SmallButton("Collapse all"))
                    componentExpansion = -1;
                int componentIndex = 0;
                scene::Component *componentToRemove = nullptr;
                // Header menu actions run after the loop, which must not change the components it walks.
                ComponentAction pendingAction = ComponentAction::None;
                scene::Component *actionTarget = nullptr;
                const auto passesSearch = [&](const std::string &text) { return componentFilter.PassFilter(text.c_str()); };
                const auto propertyPassesSearch = [&](const std::string &name)
                { return passesSearch(name) || passesSearch(NicifyFieldName(name)); };
                for (const auto &component : entity->GetComponentBuckets())
                {
                    for (auto *componentPtr : component)
                    {
                        ++componentIndex;
                        const std::string headerLabel = GetComponentHeaderLabel(*componentPtr);
                        const bool nameMatches = !componentFilter.IsActive() || passesSearch(headerLabel) ||
                                                 passesSearch(GetComponentDisplayName(*componentPtr));
                        bool propertyMatches = false;
                        if (!nameMatches)
                            for (const auto &property : componentPtr->SerializeForInspector())
                                if (propertyMatches = propertyPassesSearch(property.name); propertyMatches)
                                    break;
                        if (!nameMatches && !propertyMatches)
                            continue;
                        ImGui::PushID(componentPtr);
                        ImGui::Separator();
                        bool isEnabled = componentPtr->IsEnabled();
                        if (ImGui::Checkbox("##Enabled", &isEnabled))
                        {
                            componentPtr->SetEnabled(isEnabled);
                            const auto typeName = GetComponentPrefabTypeName(*componentPtr);
                            if (!typeName.empty())
                                entity->AddPrefabOverride("Component:" + typeName + ":Enabled");
                            editorShell.MarkSceneDirty();
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Enable or disable this component");
                        ImGui::SameLine();
                        const std::string headerStateKey = GetComponentHeaderStateKey(*componentPtr);
                        const auto storedOpenState = componentHeaderOpenStates.find(headerStateKey);
                        const bool wasComponentOpen = storedOpenState != componentHeaderOpenStates.end() && storedOpenState->second;
                        // A component found by one of its properties opens for the search without remembering it.
                        ImGui::SetNextItemOpen(componentExpansion ? componentExpansion > 0 : (propertyMatches || wasComponentOpen));
                        // "###" keeps the ID stable when a script is renamed or reassigned.
                        // A component's body is a form, not a hierarchy: without opting out of the theme's tree lines, a
                        // vertical line would run from this header down to the last header or tree node in the body.
                        const bool isComponentOpen = ImGui::TreeNodeEx((headerLabel + "###ComponentHeader").c_str(),
                                                                       ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_DrawLinesNone);
                        if (isComponentOpen != wasComponentOpen && !propertyMatches)
                        {
                            componentHeaderOpenStates[headerStateKey] = isComponentOpen;
                            ImGui::MarkIniSettingsDirty();
                        }
                        if (ImGui::BeginPopupContextItem("ComponentActions"))
                        {
                            const auto &clipboard = GetComponentClipboard();
                            if (ImGui::MenuItem("Copy Values"))
                                GetComponentClipboard() = CopyComponentValues(*componentPtr);
                            const bool canPaste = clipboard && CanPasteComponentValues(*clipboard, *componentPtr);
                            if (ImGui::MenuItem("Paste Values", nullptr, false, canPaste))
                            {
                                pendingAction = ComponentAction::PasteValues;
                                actionTarget = componentPtr;
                            }
                            if (clipboard && !canPaste)
                                ImGui::SetItemTooltip("The copied values are from a %s.", clipboard->displayName.c_str());
                            if (ImGui::MenuItem("Paste as New Component", nullptr, false, clipboard.has_value()))
                            {
                                pendingAction = ComponentAction::PasteAsNew;
                                actionTarget = componentPtr;
                            }
                            if (ImGui::MenuItem("Reset", nullptr, false, CanResetComponent(*componentPtr)))
                            {
                                pendingAction = ComponentAction::Reset;
                                actionTarget = componentPtr;
                            }
                            if (!CanResetComponent(*componentPtr))
                                ImGui::SetItemTooltip("Scripts take their defaults from the script class.");
                            if (const auto slot = GetComponentSlot(*componentPtr); slot.count > 1)
                            {
                                ImGui::Separator();
                                if (ImGui::MenuItem("Move Up", nullptr, false, slot.index > 0))
                                {
                                    pendingAction = ComponentAction::MoveUp;
                                    actionTarget = componentPtr;
                                }
                                if (ImGui::MenuItem("Move Down", nullptr, false, slot.index + 1 < slot.count))
                                {
                                    pendingAction = ComponentAction::MoveDown;
                                    actionTarget = componentPtr;
                                }
                            }
                            ImGui::Separator();
                            if (ImGui::MenuItem("Remove Component"))
                                componentToRemove = componentPtr;
                            ImGui::EndPopup();
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Click to expand. Right-click for component actions.");
                        if (!isComponentOpen)
                        {
                            ImGui::PopID();
                            if (componentToRemove)
                                break;
                            continue;
                        }

                        std::vector<scene::Property> properties;
                        bool propertiesProvided = false;
                        bool propertiesChanged = false;

                        if (const auto inspector = FindComponentInspector(componentPtr->GetTypeID()))
                        {
                            // Registered inspectors draw their own controls and pass the rest on.
                            properties = componentPtr->SerializeForInspector();
                            ComponentInspectorContext inspectorContext{*entity, editorShell};
                            inspector(*componentPtr, inspectorContext, properties);
                            propertiesProvided = true;
                        }
                        else if (auto *cameraComponent = dynamic_cast<scene::CameraComponent *>(componentPtr))
                        {
                            bool isMainCamera = cameraComponent->IsMainCamera();
                            if (ImGui::Checkbox("Main Camera", &isMainCamera))
                            {
                                SetSceneMainCamera(entity->GetScene(), cameraComponent, isMainCamera);
                                // Choosing a main camera clears the flag on every other camera.
                                editorShell.MarkSceneDirty(SceneEditReach::Scene);
                            }
                            RenderCameraTargetTextureEditor(*cameraComponent);

                            RenderCameraPostProcessEditor(*cameraComponent);
                        }
                        else if (auto *meshComponent = dynamic_cast<scene::MeshComponent *>(componentPtr))
                        {
                            RenderMeshComponentEditor(*meshComponent, *entity);
                            propertiesProvided = true;
                        }
                        else if (auto *animationComponent = dynamic_cast<scene::AnimationComponent *>(componentPtr))
                        {
                            RenderAnimationComponentEditor(*animationComponent, *entity);
                            propertiesProvided = true;
                        }
                        else if (auto *scriptComponent = dynamic_cast<scene::ScriptComponent *>(componentPtr))
                        {
                            const std::string previousSource = scriptComponent->GetSource();
                            const auto previousValues = scriptComponent->GetFieldValuesSnapshot();
                            if (RenderScriptComponentEditor(*scriptComponent, *entity))
                            {
                                if (scriptComponent->GetSource() != previousSource)
                                    entity->AddPrefabOverride("Component:ScriptComponent:Source");
                                for (const auto &[name, value] : scriptComponent->GetFieldValuesSnapshot())
                                {
                                    const auto previous = previousValues.find(name);
                                    if (previous == previousValues.end() || previous->second != value)
                                        entity->AddPrefabOverride("Component:ScriptComponent:" + name);
                                }
                                editorShell.MarkSceneDirty();
                            }
                            // The script editor draws Source and every field itself; skip the generic property list.
                            propertiesProvided = true;
                        }
                        else if (dynamic_cast<scene::LightComponent *>(componentPtr))
                        {
                            ImGui::TextDisabled("Mode: Realtime is not baked. Mixed stays realtime and bakes its bounce\n"
                                                "(and the sun's static shadows). Baked moves all of it into the bake.");
                        }
                        else if (auto *volume = dynamic_cast<scene::AmbientLightVolumeComponent *>(componentPtr)) {
                            properties=volume->SerializeEditableProperties(); propertiesProvided=true;
                            ImGui::Text("Bake: %s",volume->HasUsableBake() ? "ready" : volume->GetBakedVolume().IsValid() ? "bounds changed; rebake" : "not baked");
                            ImGui::Text("Probe cells: %zu",volume->GetBakedVolume().irradiance.size());
                            if (volume->GetBakedVolume().IsValid()) {
                                const auto &baked=volume->GetBakedVolume();
                                const auto cell=baked.size/glm::vec3(baked.resolution);
                                ImGui::Text("Baked spacing X/Y/Z: %.3f / %.3f / %.3f",cell.x,cell.y,cell.z);
                                if ((std::max)({cell.x,cell.y,cell.z})>volume->GetProbeSpacing()*1.1f)
                                    ImGui::TextWrapped("The probe budget or axis limit increased spacing. Use a higher budget or a smaller volume for more detail.");
                                if (volume->SkyLightingNeedsRebake())
                                    ImGui::TextWrapped("Sky: rebake to apply the Sky Lighting mode and reflection occlusion.");
                                else if (baked.HasLiveSky())
                                    ImGui::TextWrapped("Sky: live. The volume follows the current sky and time of day.");
                                else if (volume->GetSkyLighting()==scene::AmbientSkyLighting::Live)
                                    ImGui::TextWrapped("Sky: baked. Live sky needs an active Physical Sky when baking.");
                                else
                                    ImGui::TextWrapped("Sky: baked as it was when baking.");
                            }
                            ImGui::TextWrapped("Use a smaller volume and spacing for stairs and narrow passages. Moving or resizing the volume requires rebaking.");
                            if (ImGui::Button("Bake Volume")) editorShell.RequestAmbientBake(entity->GetID());
                            ImGui::SameLine();
                            if (ImGui::Button("Clear Bake")) { volume->ClearBake(); editorShell.MarkSceneDirty(); }
                        }
                        else if (auto *adaptive = dynamic_cast<scene::AdaptiveProbeVolumeComponent *>(componentPtr)) {
                            properties = adaptive->SerializeEditableProperties(); propertiesProvided = true;
                            const auto &baked = adaptive->GetBakedVolume();
                            ImGui::Text("Bake: %s", adaptive->HasUsableBake() ? "ready" : baked ? "bounds changed; rebake"
                                : !adaptive->GetDataReference().empty() ? "file missing or unreadable" : "not baked");
                            if (baked) {
                                ImGui::Text("Probes: %zu in %zu brick(s), %d level(s)", baked->ProbeCount(), baked->bricks.size(), baked->levels);
                                ImGui::Text("Finest spacing: %.3f, coarsest: %.3f", baked->spacing,
                                            baked->spacing * std::pow(3.0f, float(baked->levels - 1)));
                                ImGui::Text("GPU memory: %.1f MB", double(baked->MemoryBytes()) / (1024.0 * 1024.0));
                                if (baked->spacing > adaptive->GetProbeSpacing() * 1.1f)
                                    ImGui::TextWrapped("The probe budget dropped the finest level. Raise Probe Budget or shrink the box for more detail.");
                                if (adaptive->GetDataReference().empty())
                                    ImGui::TextWrapped("Not saved yet: save the scene inside a project to keep this bake.");
                            }
                            ImGui::TextWrapped("Probes are dense near static geometry and sparse in open air. Ambient Light Volumes "
                                               "inside the box take precedence. Moving or resizing the box requires rebaking.");
                            if (ImGui::Button("Bake Probes")) editorShell.RequestAmbientBake(entity->GetID());
                            ImGui::SameLine();
                            if (ImGui::Button("Clear Bake")) { adaptive->ClearBake(); editorShell.MarkSceneDirty(); }
                        }
                        else if (auto *bakedLighting = dynamic_cast<scene::BakedLightingComponent *>(componentPtr))
                        {
                            properties = bakedLighting->SerializeEditableProperties();
                            // Streamed Sections is drawn below as a list of scene pickers.
                            std::erase_if(properties, [](const scene::Property &property) { return property.name == "Streamed Sections"; });
                            propertiesProvided = true;
                            const auto &bake = bakedLighting->GetBake();
                            if (bakedLighting->HasBake())
                            {
                                const auto megabytes = [](const render::LightmapAtlas &atlas) {
                                    return double(atlas.PageValues() * atlas.pages * atlas.layers.size() * 2u) / (1024.0 * 1024.0);
                                };
                                if (bake.atlas)
                                    ImGui::Text("Lightmaps: %zu draw(s) in %u page(s) of %ux%u (%.0f MB on the GPU)", bake.rects.size(),
                                                bake.atlas->pages, bake.atlas->width, bake.atlas->height, megabytes(*bake.atlas));
                                for (const auto &section : bake.sections)
                                {
                                    if (section.atlas)
                                        ImGui::Text("Section %s: %zu draw(s) in %u page(s) (%.0f MB while loaded)", section.scene.c_str(),
                                                    section.rects.size(), section.atlas->pages, megabytes(*section.atlas));
                                    else if (!section.rects.empty())
                                        ImGui::Text("Section %s: %zu draw(s), loaded with the section", section.scene.c_str(),
                                                    section.rects.size());
                                    if (!section.volumes.empty())
                                        ImGui::Text("Section %s: %zu ambient volume(s)", section.scene.c_str(), section.volumes.size());
                                }
                                ImGui::Text("Sun shadow mask: %s", bake.hasShadowMask ? "baked" : "none (no Mixed directional light)");
                                const bool unsaved = (bake.atlas && bake.atlasReference.empty()) ||
                                                     std::any_of(bake.sections.begin(), bake.sections.end(),
                                                                 [](const auto &section) { return section.atlas && section.atlasReference.empty(); });
                                if (unsaved)
                                    ImGui::TextWrapped("Not saved yet: save the scene inside a project to keep this bake.");
                            }
                            else if (!bake.atlasReference.empty())
                                ImGui::TextWrapped("Lightmap file missing or unreadable: %s. Rebake lighting.", bake.atlasReference.c_str());
                            else
                                ImGui::TextUnformatted("Lightmaps: not baked (Scene > Lighting > Bake Lighting)");
                            {
                                // Max Atlas Pages: what a page costs, and whether the last bake used every page allowed.
                                const auto &settings = bakedLighting->GetBakeSettings();
                                const bool full = bakedLighting->HasBake() && bake.atlas && int(bake.atlas->pages) >= settings.maxPages &&
                                                  int(bake.atlas->width) >= settings.maxAtlasSize;
                                if (full)
                                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Every allowed page is full.");
                                ImGui::TextWrapped("The bake adds pages of Max Atlas Size, up to Max Atlas Pages (%d now, about %d MB on the "
                                                   "GPU each), before it lowers Texels Per Unit.%s",
                                                   settings.maxPages, scene::LightmapPageMegabytes(settings),
                                                   full ? " If the bake report says Texels Per Unit was lowered, raise Max Atlas Pages "
                                                          "and rebake." : "");
                            }
                            ImGui::TextWrapped(bakedLighting->GetLightingMode() == scene::SceneLightingMode::Baked
                                ? "Baked: static meshes use their lightmaps and each light follows its Mode. Mixed lights keep realtime "
                                  "shadows for moving objects."
                                : "Realtime: lightmaps are ignored and every light is realtime.");
                            if (const auto *scene = entity->GetScene())
                            {
                                // Mixed Shadows: what it does now, or what it is waiting for.
                                const auto status = scene::DescribeMixedShadows(*scene);
                                ImGui::PushTextWrapPos(0.0f);
                                if (status.warning)
                                    ImGui::TextColored(GetEditorColor(EditorColor::Warning), "%s Mixed shadows: %s", icons::Info,
                                                       status.message.c_str());
                                else
                                    ImGui::Text("Mixed shadows: %s", status.message.c_str());
                                ImGui::PopTextWrapPos();
                            }
                            ImGui::TextWrapped("Static meshes need lightmap UVs: authored, or Generate lightmap UVs in the model's import settings.");
                            {
                                // Scenes streamed in at runtime: baked with this one, each into pages that load with it.
                                auto sections = bakedLighting->GetStreamedSections();
                                const bool changed = RenderVectorEditor<std::string>("Streamed Sections", sections,
                                    [&](std::size_t, std::string &reference) {
                                        return RenderProjectAssetPicker("##Section", editorShell.GetProject(),
                                                                        assets::ProjectAssetType::Scene, reference);
                                    }, {.addLabel = "Add Section", .emptyLabel = "No streamed sections", .defaultOpen = false});
                                ImGui::SetItemTooltip("Scenes this one loads at runtime (SceneManager.LoadAdditive). Bake Lighting lightmaps\n"
                                                      "their static meshes with this scene's lights and sky, in pages that load and unload\n"
                                                      "with each section.");
                                if (changed)
                                {
                                    bakedLighting->SetStreamedSections(std::move(sections));
                                    entity->AddPrefabOverride("Component:BakedLightingComponent:Streamed Sections");
                                    editorShell.MarkSceneDirty();
                                }
                            }
                            if (ImGui::Button("Clear Lightmaps")) { bakedLighting->ClearBake(); editorShell.MarkSceneDirty(); }
                        }
                        else if (auto *iblCaptureComponent = dynamic_cast<scene::IblCaptureComponent *>(componentPtr))
                        {
                            properties = iblCaptureComponent->SerializeEditableProperties();
                            propertiesProvided = true;
                            if (iblCaptureComponent->IsRealtime())
                            {
                                // Rendered by the renderer while the scene draws (RealtimeReflectionCaptures).
                                ImGui::TextWrapped("Realtime: re-rendered a few faces every frame; reflections only. "
                                                   "Resolution is rounded down to a power of two (32-512).");
                            }
                            else
                            {
                                const bool hasCapture = iblCaptureComponent->GetCaptureTexture() != nullptr;
                                ImGui::Text("Captured HDRI: %s", hasCapture ? "ready" : "not captured");
                                if (ImGui::Button("Capture Scene"))
                                {
                                    EditorShell::GetInstance().RequestIblCapture(iblCaptureComponent);
                                }

                                ImGui::SameLine();
                                if (ImGui::Button("Mark Dirty"))
                                {
                                    iblCaptureComponent->MarkDirty();
                                }
                            }
                            if (iblCaptureComponent->IsAutomaticallyPlaced())
                            {
                                ImGui::SeparatorText("Ambient Bake Placement");
                                const bool moved = iblCaptureComponent->HasMovedFromAutomaticPlacement();
                                if (iblCaptureComponent->KeepsPlacement())
                                    ImGui::TextWrapped(moved
                                        ? "Kept: you moved or resized this capture, so ambient bakes recapture it here instead of repositioning it."
                                        : "Kept: ambient bakes recapture this capture here instead of repositioning it.");
                                else
                                    ImGui::TextWrapped("Automatic: ambient bakes position and size this capture. Move or resize it to keep it in place.");
                                bool keep = iblCaptureComponent->KeepsPlacement();
                                ImGui::BeginDisabled(moved);
                                if (ImGui::Checkbox("Keep Placement", &keep))
                                {
                                    iblCaptureComponent->SetKeepPlacement(keep);
                                    editorShell.MarkSceneDirty();
                                }
                                ImGui::EndDisabled();
                                if (moved)
                                    ImGui::SetItemTooltip("Moved captures are always kept. Use Return to Automatic to let bakes place it again.");
                                ImGui::BeginDisabled(!iblCaptureComponent->KeepsPlacement() || !iblCaptureComponent->HasAutomaticPlacement());
                                if (ImGui::Button("Return to Automatic"))
                                {
                                    iblCaptureComponent->RestoreAutomaticPlacement();
                                    editorShell.RequestIblCapture(iblCaptureComponent);
                                    editorShell.MarkSceneDirty();
                                }
                                ImGui::EndDisabled();
                                ImGui::SetItemTooltip("Restores the last automatic position and size; later ambient bakes may move it again.");
                                ImGui::SameLine();
                                if (ImGui::Button("Convert to Manual"))
                                {
                                    iblCaptureComponent->SetAutomaticallyPlaced(false);
                                    editorShell.MarkSceneDirty();
                                }
                                ImGui::SetItemTooltip("Detaches this capture from ambient bakes. Manual captures are not recaptured or moved by them.");
                            }
                        }
                        else if (auto *navigationMesh = dynamic_cast<scene::NavigationMeshComponent *>(componentPtr))
                        {
                            properties = navigationMesh->Serialize();
                            std::erase_if(properties, [](const scene::Property &property)
                                          { return property.name == "Baked"; });
                            propertiesProvided = true;

                            const auto &navigation = navigationMesh->GetNavigation();
                            ImGui::Text("Status: %s", navigation.IsBaked() ? "Baked" : "Not baked");
                            ImGui::Text("Grid: %d x %d", navigation.GetWidth(), navigation.GetDepth());
                            ImGui::Text("Walkable cells: %zu", navigation.GetDebugWalkablePoints().size());
                            if (ImGui::Button("Bake"))
                            {
                                const bool baked = navigationMesh->Bake();
                                editorShell.SetStatusMessage(baked
                                                                 ? "Navigation mesh baked: " + std::to_string(navigationMesh->GetNavigation().GetDebugWalkablePoints().size()) + " walkable cells."
                                                                 : "Navigation mesh bake produced no walkable cells. Check its bounds and scene colliders.");
                                entity->AddPrefabOverride("Component:NavigationMeshComponent:Baked");
                                editorShell.MarkSceneDirty();
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Clear"))
                            {
                                navigationMesh->Clear();
                                editorShell.SetStatusMessage("Navigation mesh cleared.");
                                entity->AddPrefabOverride("Component:NavigationMeshComponent:Baked");
                                editorShell.MarkSceneDirty();
                            }
                            ImGui::SeparatorText("Bake Settings (World Space)");
                            ImGui::TextDisabled("Tags: comma-separated, case-sensitive; exclusions take priority.");
                            ImGui::TextDisabled("Empty Include Tags accepts all tags. Filters use collider-owner tags.");
                        }
                        else if (auto *canvas = dynamic_cast<scene::CanvasComponent *>(componentPtr))
                        {
                            properties = canvas->Serialize();
                            std::erase_if(properties, [canvas](const scene::Property &property)
                                          {
                                if (property.name == "DocumentPath" || property.name == "FaceCamera") return true;
                                if (canvas->GetBackend() != scene::UIRenderBackend::RmlUi && property.name == "ContentSource")
                                    return true;
                                const bool simpleText = canvas->GetBackend() == scene::UIRenderBackend::RmlUi &&
                                                        canvas->GetContentSource() == scene::RmlUiContentSource::Text;
                                if (simpleText &&
                                    (property.name == "RenderMode" || property.name == "ScaleMode" ||
                                     property.name == "ScaleFactor" || property.name == "ReferenceResolution" ||
                                     property.name == "MatchWidthOrHeight" || property.name == "ScreenMatchMode" ||
                                     property.name == "WorldSizeMode" || property.name == "SortingOrder"))
                                    return true;
                                const bool worldMode = canvas->GetRenderMode() == scene::CanvasRenderMode::WorldSpaceOverlay ||
                                                       canvas->GetRenderMode() == scene::CanvasRenderMode::WorldSpace;
                                if (!worldMode && property.name == "WorldSizeMode")
                                    return true;
                                return false; });
                            propertiesProvided = true;

                            if (canvas->GetBackend() == scene::UIRenderBackend::RmlUi)
                            {
                                ImGui::TextWrapped(canvas->GetContentSource() == scene::RmlUiContentSource::Text
                                                       ? "RmlUi text canvas. Text styling comes from UI Text."
                                                       : "RmlUi document canvas. Layout and controls are authored in the RML/RCSS asset.");
                                if (canvas->GetContentSource() == scene::RmlUiContentSource::Text)
                                {
                                    const auto currentMode = canvas->GetRenderMode();
                                    const char *preview = currentMode == scene::CanvasRenderMode::WorldSpace ? "World Space" : currentMode == scene::CanvasRenderMode::WorldSpaceOverlay ? "World Screen Space"
                                                                                                                                                                                         : "Screen Space";
                                    if (ImGui::BeginCombo("Display Space", preview))
                                    {
                                        struct DisplayMode
                                        {
                                            const char *name;
                                            scene::CanvasRenderMode mode;
                                        };
                                        constexpr DisplayMode modes[] = {
                                            {"Screen Space", scene::CanvasRenderMode::ScreenSpaceOverlay},
                                            {"World Space", scene::CanvasRenderMode::WorldSpace},
                                            {"World Screen Space", scene::CanvasRenderMode::WorldSpaceOverlay},
                                        };
                                        for (const auto &option : modes)
                                        {
                                            const bool selected = currentMode == option.mode;
                                            if (ImGui::Selectable(option.name, selected))
                                            {
                                                canvas->SetRenderMode(option.mode);
                                                entity->AddPrefabOverride("Component:CanvasComponent:RenderMode");
                                                editorShell.MarkSceneDirty();
                                            }
                                            if (selected)
                                                ImGui::SetItemDefaultFocus();
                                        }
                                        ImGui::EndCombo();
                                    }
                                }
                                if (canvas->GetContentSource() == scene::RmlUiContentSource::Document)
                                {
                                    if (auto selection = canvas->GetDocumentPath();
                                        RenderProjectAssetPicker("Document", editorShell.GetProject(), assets::ProjectAssetType::RmlDocument,
                                                                 selection, {.includeEngineAssets = true}))
                                    {
                                        canvas->SetDocumentPath(selection);
                                        entity->AddPrefabOverride("Component:CanvasComponent:DocumentPath");
                                        editorShell.MarkSceneDirty();
                                    }
                                }
                                else if (auto *text = entity->GetComponent<scene::UITextComponent>())
                                {
                                    ImGui::TextWrapped("Generated from this entity's UI Text component. Edit its text and styling below.");
                                    if (text->GetFontPath().empty())
                                        ImGui::TextDisabled("No Font Path: using the engine fallback font.");
                                }
                                else
                                {
                                    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                                                       "Text source requires a UI Text component.");
                                    if (ImGui::Button("Add UI Text"))
                                    {
                                        entity->CreateComponent<scene::UITextComponent>();
                                        editorShell.MarkSceneDirty();
                                    }
                                }
                                if (canvas->GetRenderMode() == scene::CanvasRenderMode::WorldSpace)
                                    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                                                       "RmlUi does not draw World Space canvases. Use World Screen Space for a projected document.");
                                else if (canvas->GetContentSource() == scene::RmlUiContentSource::Document &&
                                         canvas->GetRenderMode() == scene::CanvasRenderMode::WorldSpaceOverlay)
                                    ImGui::TextDisabled("World canvases use this entity's Rect Transform size and pivot.");
                            }
                            else
                            {
                                ImGui::TextWrapped("Legacy native UI canvas. Kept for existing scenes; use an RmlUi Canvas for new UI.");
                            }
                        }
                        else if (auto *rmlWidget = dynamic_cast<scene::RmlWidgetComponent *>(componentPtr))
                        {
                            const auto *ownCanvas = entity->GetComponent<scene::CanvasComponent>();
                            if (ownCanvas && ownCanvas->GetBackend() == scene::UIRenderBackend::RmlUi &&
                                !ownCanvas->GetDocumentPath().empty())
                                ImGui::TextWrapped("Ignored: this RmlUi Canvas owns a Document directly. Remove this deprecated RML Widget after confirming the migration.");
                            else
                                ImGui::TextWrapped("Deprecated: assign the document directly to an RmlUi Canvas. This component remains for existing scenes.");
                            properties = rmlWidget->Serialize();
                            std::erase_if(properties, [](const scene::Property &property)
                                          { return property.name == "Source"; });
                            propertiesProvided = true;

                            if (auto selection = rmlWidget->GetSource();
                                RenderProjectAssetPicker("Source", editorShell.GetProject(), assets::ProjectAssetType::RmlDocument,
                                                         selection, {.includeEngineAssets = true}))
                            {
                                rmlWidget->SetSource(selection);
                                entity->AddPrefabOverride("Component:RmlWidgetComponent:Source");
                                editorShell.MarkSceneDirty();
                            }
                        }
                        else if (auto *decalComponent = dynamic_cast<scene::DecalComponent *>(componentPtr))
                        {
                            properties = decalComponent->Serialize();
                            // The material picker and the decal buffer rows below are drawn here, with their help.
                            std::erase_if(properties, [](const scene::Property &property)
                                          { return property.name == "MaterialAsset" || property.name == "Affects Albedo" ||
                                                   property.name == "Affects Normal" || property.name == "Normal Strength" ||
                                                   property.name == "Affects Roughness Metallic"; });
                            propertiesProvided = true;

                            if (auto selection = decalComponent->GetMaterialAssetReference();
                                RenderProjectAssetPicker("Material Asset", editorShell.GetProject(), assets::ProjectAssetType::Material,
                                                         selection, {.noneLabel = nullptr, .includeEngineAssets = true}))
                            {
                                decalComponent->SetMaterialAssetReference(selection);
                                entity->AddPrefabOverride("Component:DecalComponent:MaterialAsset");
                                editorShell.MarkSceneDirty();
                            }
                            // What the decal paints into the decal buffer before the surface shades (docs/DECALS.md).
                            const auto decalChanged = [&](const char *propertyName)
                            {
                                entity->AddPrefabOverride(std::string("Component:DecalComponent:") + propertyName);
                                editorShell.MarkSceneDirty();
                            };
                            if (bool value = decalComponent->GetAffectsAlbedo(); ImGui::Checkbox("Affects Albedo", &value))
                            {
                                decalComponent->SetAffectsAlbedo(value);
                                decalChanged("Affects Albedo");
                            }
                            ImGui::SetItemTooltip("Paint the material's colour onto the surface. Off for decals that only\n"
                                                  "change bumps or shine, such as puddles or scratches.");
                            const auto *decalMaterial = decalComponent->GetMaterial();
                            const bool hasNormalTexture = decalMaterial && decalMaterial->ReadConfig().normalTexture;
                            if (bool value = decalComponent->GetAffectsNormal(); ImGui::Checkbox("Affects Normal", &value))
                            {
                                decalComponent->SetAffectsNormal(value);
                                decalChanged("Affects Normal");
                            }
                            ImGui::SetItemTooltip("Bend the surface's lighting with the material's normal texture\n"
                                                  "(cracks, bullet holes, embossed lettering).");
                            if (decalComponent->GetAffectsNormal())
                            {
                                if (!hasNormalTexture)
                                    ImGui::TextDisabled("The material has no normal texture: normals are unchanged.");
                                else if (float strength = decalComponent->GetNormalStrength();
                                         ImGui::SliderFloat("Normal Strength", &strength, 0.0f, 4.0f, "%.2f"))
                                {
                                    decalComponent->SetNormalStrength(strength);
                                    decalChanged("Normal Strength");
                                }
                                if (hasNormalTexture)
                                    ImGui::SetItemTooltip("How deep the normal texture's bumps look: 0 is flat, 1 as authored.");
                            }
                            if (bool value = decalComponent->GetAffectsSurface(); ImGui::Checkbox("Affects Roughness/Metallic", &value))
                            {
                                decalComponent->SetAffectsSurface(value);
                                decalChanged("Affects Roughness Metallic");
                            }
                            ImGui::SetItemTooltip("Replace the surface's roughness and metallic with the material's\n"
                                                  "factors: wet patches (low roughness) or exposed metal (metallic 1).");
                        }
                        else if (auto *sequencer = dynamic_cast<scene::SequencerComponent *>(componentPtr))
                        {
                            propertiesProvided = true;
                            properties = {{"Play On Start", scene::PropertyType::Bool, sequencer->GetPlayOnStart() ? "true" : "false"}};
                            if (ImGui::Button("Open Sequencer Editor"))
                                editorShell.OpenSequencerEditor();
                            ImGui::Text("%.3f seconds | %zu tracks", sequencer->GetTimeline().duration, sequencer->GetTimeline().tracks.size());
                            if (!sequencer->MissingBindings().empty())
                                ImGui::TextWrapped("Missing bindings: repair targets in the Sequencer Editor.");
                            if (entity->GetScene() && entity->GetScene()->IsRuntimeStarted())
                            {
                                if (ImGui::Button("Play Timeline"))
                                    sequencer->Play();
                                ImGui::SameLine();
                                if (ImGui::Button("Stop Timeline"))
                                    sequencer->Stop();
                                ImGui::Text("Time: %.3f", sequencer->GetTime());
                            }
                        }
                        else if (auto *splineComponent = dynamic_cast<scene::SplineComponent *>(componentPtr))
                        {
                            ImGui::TextWrapped("Select a point in the viewport to move or rotate it with the gizmo. Click a + handle to insert a point.");
                            propertiesProvided = true;
                            properties = {
                                {"Width", scene::PropertyType::Float, std::to_string(splineComponent->GetWidth())},
                                {"Thickness", scene::PropertyType::Float, std::to_string(splineComponent->GetThickness())},
                                {"GuardrailHeight", scene::PropertyType::Float, std::to_string(splineComponent->GetGuardrailHeight())},
                                {"LodCount", scene::PropertyType::Int, std::to_string(splineComponent->GetLodCount())},
                                {"SamplesPerSegment", scene::PropertyType::Int, std::to_string(splineComponent->GetSamplesPerSegment())},
                                {"CollisionSamplesPerSegment", scene::PropertyType::Int, std::to_string(splineComponent->GetCollisionSamplesPerSegment())},
                                {"MaxChordError", scene::PropertyType::Float, std::to_string(splineComponent->GetMaxChordError())},
                                {"MaxTangentAngleDegrees", scene::PropertyType::Float, std::to_string(splineComponent->GetMaxTangentAngleDegrees())},
                                {"UvMetersPerTile", scene::PropertyType::Float, std::to_string(splineComponent->GetUvMetersPerTile())},
                                {"Closed", scene::PropertyType::Bool, splineComponent->IsClosed() ? "true" : "false"},
                                {"GenerateMesh", scene::PropertyType::Bool, splineComponent->ShouldGenerateMesh() ? "true" : "false"},
                                {"GenerateCollision", scene::PropertyType::Bool, splineComponent->ShouldGenerateCollision() ? "true" : "false"},
                            };

                            if (auto selection = splineComponent->GetMaterialAssetReference();
                                RenderProjectAssetPicker("Material Asset", editorShell.GetProject(), assets::ProjectAssetType::Material, selection,
                                                         {.noneLabel = nullptr, .emptyPreview = "Default Shaded", .includeEngineAssets = true}) &&
                                AssignMaterialAssetToSpline(*splineComponent, selection, core::Engine::GetInstance()))
                            {
                                entity->AddPrefabOverride("Component:SplineComponent:MaterialAsset");
                                editorShell.MarkSceneDirty();
                            }

                            const auto &points = splineComponent->GetPoints();
                            static char roadExportPath[512] = "project://Meshes/Road.plutomesh";
                            static std::string roadExportStatus;
                            if (ImGui::TreeNode("Export road mesh"))
                            {
                                ImGui::InputText("Road Mesh Asset", roadExportPath, sizeof(roadExportPath));
                                if (ImGui::Button("Export Road Mesh"))
                                {
                                    roadExportStatus.clear();
                                    if (splineComponent->ExportMeshAsset(editorShell.GetEngine().GetAssetManager(), roadExportPath, &roadExportStatus))
                                        roadExportStatus = "Road mesh exported with materials and LODs.";
                                }
                                if (!roadExportStatus.empty())
                                    ImGui::TextWrapped("%s", roadExportStatus.c_str());
                                ImGui::TreePop();
                            }
                            static char roadsidePrefab[512] = "";
                            static float roadsideSpacing = 5, roadsideOffset = 1;
                            static bool roadsideBothSides = true;
                            static std::string roadsideStatus;
                            if (ImGui::TreeNode("Roadside objects"))
                            {
                                ImGui::InputText("Roadside Prefab", roadsidePrefab, sizeof(roadsidePrefab));
                                ImGui::DragFloat("Placement Spacing", &roadsideSpacing, 0.1f, 0.1f, 1000.0f);
                                ImGui::DragFloat("Offset From Edge", &roadsideOffset, 0.1f, 0.0f, 1000.0f);
                                ImGui::Checkbox("Both Road Sides", &roadsideBothSides);
                                ImGui::BeginDisabled(editorShell.GetEngine().IsRuntimeRunning());
                                if (ImGui::Button("Bake Roadside Prefabs"))
                                {
                                    editorShell.ExecuteSceneEdit("Bake Roadside Prefabs", [&]
                                                                 {
                                    if (scene::BakeRoadsidePrefabs(*entity, roadsidePrefab, roadsideSpacing, roadsideOffset, roadsideBothSides, roadsideStatus))
                                        roadsideStatus = "Created prefab children; undo with Ctrl+Z."; });
                                }
                                ImGui::EndDisabled();
                                if (!roadsideStatus.empty())
                                    ImGui::TextWrapped("%s", roadsideStatus.c_str());
                                ImGui::TreePop();
                            }
                            if (ImGui::TreeNode("Road Junction"))
                            {
                                static std::unordered_map<scene::EntityID, std::vector<scene::RoadJunctionEndpoint>> junctionEntrances;
                                auto &entrances = junctionEntrances[entity->GetID()];
                                ImGui::TextWrapped("Choose the roads meeting here and the start or end of each road. Then bake the junction.");
                                static char junctionPath[512] = "project://Meshes/Junction.plutomesh";
                                static std::string junctionStatus;
                                if (entrances.empty())
                                    entrances = {{entity->GetID(), true}, {0, false}};
                                for (std::size_t index = 0; index < entrances.size(); ++index)
                                {
                                    ImGui::PushID(static_cast<int>(index));
                                    scene::Property target{"Road", scene::PropertyType::Entity, std::to_string(entrances[index].entity)};
                                    if (RenderPropertyEditor(target))
                                        entrances[index].entity = static_cast<scene::EntityID>(std::stoul(target.value));
                                    int endpoint = entrances[index].atEnd ? 1 : 0;
                                    if (ImGui::Combo("Endpoint", &endpoint, "Start\0End\0"))
                                        entrances[index].atEnd = endpoint == 1;
                                    if (ImGui::Button("Remove Entrance") && entrances.size() > 2)
                                    {
                                        entrances.erase(entrances.begin() + index);
                                        ImGui::PopID();
                                        break;
                                    }
                                    ImGui::PopID();
                                }
                                ImGui::BeginDisabled(entrances.size() >= 8);
                                if (ImGui::Button("Add Entrance"))
                                    entrances.push_back({});
                                ImGui::EndDisabled();
                                ImGui::InputText("Junction Asset", junctionPath, sizeof(junctionPath));
                                std::string entranceError;
                                for (std::size_t i = 0; i < entrances.size(); ++i)
                                {
                                    auto *road = entity->GetScene() ? entity->GetScene()->FindEntityByID(entrances[i].entity) : nullptr;
                                    auto *spline = road ? road->GetComponent<scene::SplineComponent>() : nullptr;
                                    if (!spline || spline->IsClosed())
                                        entranceError = "Choose an open spline road for every entrance.";
                                    for (std::size_t j = 0; j < i; ++j)
                                        if (entrances[i].entity == entrances[j].entity && entrances[i].atEnd == entrances[j].atEnd)
                                            entranceError = "Each road endpoint can only be used once.";
                                }
                                if (!entranceError.empty())
                                    ImGui::TextWrapped("%s", entranceError.c_str());
                                ImGui::BeginDisabled(editorShell.GetEngine().IsRuntimeRunning() || !entranceError.empty());
                                if (ImGui::Button("Bake Junction Mesh"))
                                    editorShell.ExecuteSceneEdit("Bake Road Junction", [&]
                                                                 {
                                        if (scene::BakeRoadJunction(*entity, entrances, editorShell.GetEngine().GetAssetManager(), junctionPath, junctionStatus))
                                            junctionStatus = "Saved junction asset and created a collidable child. Undo removes the child."; });
                                ImGui::EndDisabled();
                                ImGui::TextWrapped("Entrances must form separate edges of a convex junction. Re-bake after editing roads.");
                                if (!junctionStatus.empty())
                                    ImGui::TextWrapped("%s", junctionStatus.c_str());
                                ImGui::TreePop();
                            }
                            ImGui::Text("Control Points: %zu", points.size());
                            for (std::size_t pointIndex = 0; pointIndex < points.size(); ++pointIndex)
                            {
                                ImGui::PushID(static_cast<int>(pointIndex));
                                glm::vec3 position = points[pointIndex].position;
                                const std::string pointLabel = "Point " + std::to_string(pointIndex);
                                if (ImGui::DragFloat3(pointLabel.c_str(), &position.x, 0.1f))
                                {
                                    splineComponent->SetPointPosition(pointIndex, position);
                                    entity->AddPrefabOverride("Component:SplineComponent:Points." + std::to_string(pointIndex));
                                    editorShell.MarkSceneDirty();
                                }
                                glm::vec3 rotation = points[pointIndex].rotation;
                                const std::string rotationLabel = "Rotation " + std::to_string(pointIndex);
                                if (ImGui::DragFloat3(rotationLabel.c_str(), &rotation.x, 0.1f))
                                {
                                    splineComponent->SetPointRotation(pointIndex, rotation);
                                    entity->AddPrefabOverride("Component:SplineComponent:PointRotations." + std::to_string(pointIndex));
                                    editorShell.MarkSceneDirty();
                                }
                                ImGui::SameLine();
                                ImGui::BeginDisabled(points.size() <= 2);
                                if (ImGui::Button("Remove"))
                                {
                                    splineComponent->RemovePoint(pointIndex);
                                    entity->AddPrefabOverride("Component:SplineComponent:PointCount");
                                    editorShell.MarkSceneDirty();
                                    ImGui::EndDisabled();
                                    ImGui::PopID();
                                    break;
                                }
                                ImGui::EndDisabled();
                                ImGui::PopID();
                            }

                            if (ImGui::Button("Add Point"))
                            {
                                const glm::vec3 newPoint = points.empty()
                                                               ? glm::vec3(0.0f)
                                                               : points.back().position + (points.size() > 1 ? points.back().position - points[points.size() - 2].position : glm::vec3(8.0f, 0.0f, 0.0f));
                                splineComponent->AddPoint(newPoint);
                                entity->AddPrefabOverride("Component:SplineComponent:PointCount");
                                editorShell.MarkSceneDirty();
                            }

                            static float terrainClearance = 0.08f;
                            ImGui::SetNextItemWidth(120.0f);
                            ImGui::DragFloat("Terrain Clearance", &terrainClearance, 0.01f, 0.0f, 5.0f, "%.2f m");
                            if (ImGui::IsItemHovered())
                            {
                                ImGui::SetTooltip("Raises the track slightly above the sampled terrain to prevent flickering.");
                            }

                            scene::Scene *splineScene = entity->GetScene();
                            ImGui::BeginDisabled(splineScene == nullptr);
                            if (ImGui::Button("Conform Track To Terrain", ImVec2(-1.0f, 0.0f)))
                            {
                                const scene::EntityID entityId = entity->GetID();
                                const float requestedClearance = terrainClearance > 0.0f ? terrainClearance : 0.0f;
                                editorShell.ExecuteSceneEdit("Conform Track To Terrain",
                                                             [entityId, requestedClearance]()
                                                             {
                                                                 auto *currentScene = core::Engine::GetInstance().GetScene();
                                                                 auto *trackEntity = currentScene ? currentScene->FindEntityByID(entityId) : nullptr;
                                                                 auto *trackSpline = trackEntity ? trackEntity->GetComponent<scene::SplineComponent>() : nullptr;
                                                                 if (!currentScene || !trackEntity || !trackSpline)
                                                                 {
                                                                     return;
                                                                 }

                                                                 const glm::mat4 trackWorld = trackEntity->GetWorldTransform();
                                                                 const glm::mat4 inverseTrackWorld = glm::inverse(trackWorld);
                                                                 // Project densely sampled points rather than only the original knots;
                                                                 // otherwise Catmull-Rom segments can cross through terrain between knots.
                                                                 // Cap the baked knot count so repeated conform operations cannot grow it indefinitely.
                                                                 const int pointCount = static_cast<int>(trackSpline->GetPoints().size());
                                                                 const int sampleLimit = pointCount > 0 ? (256 / pointCount) : 1;
                                                                 const int conformSamples = std::clamp(trackSpline->GetSamplesPerSegment(), 1,
                                                                                                       sampleLimit > 0 ? sampleLimit : 1);
                                                                 auto conformedPoints = trackSpline->SampleControlPoints(conformSamples);
                                                                 for (auto &point : conformedPoints)
                                                                 {
                                                                     const glm::vec3 worldPoint = glm::vec3(trackWorld * glm::vec4(point.position, 1.0f));
                                                                     if (const auto terrainHit = FindTerrainBelowPoint(*currentScene, worldPoint, requestedClearance))
                                                                     {
                                                                         point.position = glm::vec3(inverseTrackWorld * glm::vec4(terrainHit->worldPosition, 1.0f));
                                                                     }
                                                                 }
                                                                 trackSpline->SetPoints(std::move(conformedPoints));
                                                                 trackEntity->AddPrefabOverride("Component:SplineComponent:Points");
                                                             });
                                editorShell.MarkSceneDirty();
                            }
                            ImGui::EndDisabled();
                            if (ImGui::IsItemHovered())
                            {
                                ImGui::SetTooltip("Samples every control point against the terrain underneath it. Undo with Ctrl+Z.");
                            }
                        }
                        else if (auto *oceanComponent = dynamic_cast<scene::OceanComponent *>(componentPtr))
                        {
                            ImGui::BeginDisabled(editorShell.GetEngine().IsRuntimeRunning());
                            const auto applyOceanPreset = [&](const char *label, bool harbour)
                            {
                                if (!ImGui::Button(label))
                                    return;
                                editorShell.ExecuteSceneEdit(label, [&]
                                                             {
                                    const auto before = oceanComponent->Serialize();
                                    if (harbour) oceanComponent->ApplyHarbourPreset();
                                    else oceanComponent->ApplyStylizedSeaPreset();
                                    for (const auto &property : oceanComponent->Serialize())
                                    {
                                        const auto previous = std::find_if(before.begin(),before.end(),[&](const auto &value) { return value.name==property.name; });
                                        if (previous==before.end() || previous->value!=property.value)
                                            entity->AddPrefabOverride("Component:OceanComponent:"+property.name);
                                    } });
                            };
                            applyOceanPreset("Apply Harbour Preset", true);
                            applyOceanPreset("Apply Stylized Sea Preset", false);
                            RenderLakeTools(editorShell, *entity, *oceanComponent);
                            ImGui::EndDisabled();
                            ImGui::TextWrapped("Harbour: calm city water. Stylized Sea: exposed ocean swells. Both presets preserve masks and visibility depth.");
                            propertiesProvided = true;
                            properties = oceanComponent->Serialize();
                            std::erase_if(properties, [](const auto &property)
                                          { return property.name == "AreaCount" || property.name.starts_with("Areas."); });

                            const auto &areas = oceanComponent->GetAreas();
                            ImGui::SeparatorText("Area Masks");
                            ImGui::Text("Render full ocean by default. Areas carve holes unless Invert Area Mask is enabled.");
                            for (std::size_t areaIndex = 0; areaIndex < areas.size(); ++areaIndex)
                            {
                                ImGui::PushID(static_cast<int>(areaIndex));
                                const std::string header = "Area " + std::to_string(areaIndex);
                                if (ImGui::TreeNode(header.c_str()))
                                {
                                    const auto &points = areas[areaIndex].points;
                                    for (std::size_t pointIndex = 0; pointIndex < points.size(); ++pointIndex)
                                    {
                                        ImGui::PushID(static_cast<int>(pointIndex));
                                        glm::vec2 point = points[pointIndex];
                                        const std::string label = "Point " + std::to_string(pointIndex);
                                        if (ImGui::DragFloat2(label.c_str(), &point.x, 0.1f))
                                        {
                                            oceanComponent->SetAreaPoint(areaIndex, pointIndex, point);
                                            entity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(areaIndex) + ".Points." + std::to_string(pointIndex));
                                            editorShell.MarkSceneDirty();
                                        }
                                        ImGui::SameLine();
                                        ImGui::BeginDisabled(points.size() <= 3);
                                        if (ImGui::Button("Remove"))
                                        {
                                            oceanComponent->RemovePoint(areaIndex, pointIndex);
                                            entity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(areaIndex) + ".PointCount");
                                            editorShell.MarkSceneDirty();
                                            ImGui::EndDisabled();
                                            ImGui::PopID();
                                            break;
                                        }
                                        ImGui::EndDisabled();
                                        ImGui::PopID();
                                    }

                                    if (ImGui::Button("Add Point"))
                                    {
                                        const glm::vec2 newPoint = points.empty() ? glm::vec2(0.0f) : points.back() + glm::vec2(6.0f, 0.0f);
                                        oceanComponent->AddPoint(areaIndex, newPoint);
                                        entity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(areaIndex) + ".PointCount");
                                        editorShell.MarkSceneDirty();
                                    }
                                    ImGui::SameLine();
                                    if (ImGui::Button("Remove Area"))
                                    {
                                        oceanComponent->RemoveArea(areaIndex);
                                        entity->AddPrefabOverride("Component:OceanComponent:AreaCount");
                                        editorShell.MarkSceneDirty();
                                        ImGui::TreePop();
                                        ImGui::PopID();
                                        break;
                                    }

                                    ImGui::TreePop();
                                }
                                ImGui::PopID();
                            }

                            if (ImGui::Button("Add Area"))
                            {
                                oceanComponent->AddArea({
                                    {-12.0f, -12.0f},
                                    {12.0f, -12.0f},
                                    {12.0f, 12.0f},
                                    {-12.0f, 12.0f},
                                });
                                entity->AddPrefabOverride("Component:OceanComponent:AreaCount");
                                editorShell.MarkSceneDirty();
                            }
                        }

                        if (auto *particleSystemComponent = dynamic_cast<scene::ParticleSystemComponent *>(componentPtr))
                        {
                            const std::string currentReference = particleSystemComponent->GetParticleSystemAssetReference();
                            if (auto selection = currentReference;
                                RenderProjectAssetPicker("Particle System Asset", editorShell.GetProject(), assets::ProjectAssetType::ParticleSystem,
                                                         selection, {.includeEngineAssets = true}) &&
                                particleSystemComponent->SetParticleSystemAssetReference(selection))
                            {
                                entity->AddPrefabOverride("Component:ParticleSystemComponent:ParticleSystemAsset");
                                editorShell.MarkSceneDirty();
                            }
                            if (!currentReference.empty())
                            {
                                ImGui::SameLine();
                                if (ImGui::Button("Open"))
                                {
                                    editorShell.OpenParticleSystemAsset(currentReference);
                                }
                            }

                            propertiesProvided = true;
                            properties.clear();
                        }

                        if (auto *soundEmitterComponent = dynamic_cast<scene::SoundEmitterComponent *>(componentPtr))
                        {
                            if (auto selection = soundEmitterComponent->GetClipReference();
                                RenderProjectAssetPicker("Audio Clip", editorShell.GetProject(), assets::ProjectAssetType::Audio,
                                                         selection, {.includeEngineAssets = true}))
                            {
                                soundEmitterComponent->SetClipReference(selection);
                                entity->AddPrefabOverride("Component:SoundEmitterComponent:Clip");
                                editorShell.MarkSceneDirty();
                            }

                            ImGui::TextDisabled("WAV clips only in the current runtime.");
                        }

                        if (auto *imageComponent = dynamic_cast<scene::UIImageComponent *>(componentPtr))
                        {
                            if (auto selection = imageComponent->GetTexturePath();
                                RenderProjectAssetPicker("Texture", editorShell.GetProject(), assets::ProjectAssetType::Texture,
                                                         selection, {.includeEngineAssets = true}))
                            {
                                imageComponent->SetTexturePath(selection);
                                entity->AddPrefabOverride("Component:UIImageComponent:TexturePath");
                                editorShell.MarkSceneDirty();
                            }

                            properties = imageComponent->Serialize();
                            std::erase_if(properties, [](const scene::Property &property)
                                          { return property.name == "Enabled" || property.name == "TexturePath"; });
                            propertiesProvided = true;
                        }

                        if (auto *ik=dynamic_cast<scene::IKComponent *>(componentPtr))
                            RenderIKInspectorTools(*ik, editorShell);
                        if (auto *attachment=dynamic_cast<scene::SkeletonAttachmentComponent *>(componentPtr))
                            RenderAttachmentInspectorTools(*attachment);
                        if (!propertiesProvided)
                        {
                            properties = componentPtr->SerializeForInspector();
                        }

                        int propertyIndex = 0;
                        for (auto &property : properties)
                        {
                            if (propertyMatches && !propertyPassesSearch(property.name))
                                continue;
                            if (dynamic_cast<scene::IKComponent *>(componentPtr) && property.name=="ConstraintCount") continue;
                            if (dynamic_cast<scene::SkeletonAttachmentComponent *>(componentPtr) && property.name=="TargetNodeIndex") continue;
                            if (property.name == "PostProcessEffectCount" || property.name == "MainCamera" || property.name == "Primary" || property.name == "TargetTexture" || property.name.rfind("PostProcessEffects.", 0) == 0)
                            {
                                continue;
                            }
                            if (dynamic_cast<scene::TerrainComponent *>(componentPtr) &&
                                (property.name == "MaterialAsset" ||
                                 property.name == "HeightMap" ||
                                 property.name == "HeightData" ||
                                 property.name == "LodDistanceScale" ||
                                 property.name == "HeightSamples" ||
                                 property.name == "PaintMode" ||
                                 property.name == "BrushRadius" ||
                                 property.name == "BrushStrength" ||
                                 property.name == "FlattenHeight"))
                            {
                                continue;
                            }
                            if (auto *colliderComponent = dynamic_cast<scene::ColliderComponent *>(componentPtr))
                            {
                                if (property.name == "Surface Asset")
                                {
                                    if (auto selection = colliderComponent->GetSurfaceAssetReference();
                                        RenderProjectAssetPicker("Surface Asset", editorShell.GetProject(), assets::ProjectAssetType::SurfaceResponse,
                                                                 selection, {.emptyPreview = "None (rigidbody friction)", .includeEngineAssets = true}))
                                    {
                                        colliderComponent->SetSurfaceAssetReference(selection);
                                        entity->AddPrefabOverride("Component:ColliderComponent:Surface Asset");
                                        editorShell.MarkSceneDirty();
                                    }
                                    continue;
                                }
                                if ((colliderComponent->GetShape() == scene::ColliderShape::Terrain ||
                                     colliderComponent->GetShape() == scene::ColliderShape::Mesh ||
                                     colliderComponent->GetShape() == scene::ColliderShape::ConvexHull) &&
                                    (property.name == "Center" ||
                                     property.name == "Size" ||
                                     property.name == "Radius" ||
                                     property.name == "Height"))
                                {
                                    continue;
                                }
                            }
                            if (dynamic_cast<scene::SoundEmitterComponent *>(componentPtr) && property.name == "Clip")
                            {
                                continue;
                            }

                            ImGui::PushID(propertyIndex++);
                            bool renderedCustomLightProperty = false;
                            if (dynamic_cast<scene::LightComponent *>(componentPtr))
                            {
                                if (property.name == "Cookie")
                                {
                                    std::string selection = property.value;
                                    if (RenderProjectAssetPicker("Cookie", editorShell.GetProject(),
                                                                 assets::ProjectAssetType::Texture, selection))
                                    {
                                        property.value = std::move(selection);
                                        propertiesChanged = true;
                                    }
                                    ImGui::SetItemTooltip(
                                        "An image projected over the spot's cone that tints and masks its light:\n"
                                        "window frames, leaves, stage gobos. White passes the light, black blocks it.\n"
                                        "The image's right edge follows the light's X axis; rotate the light to turn it.\n"
                                        "Up to %d different cookies light a frame; further spots shine uncookied.",
                                        PLUTO_LIGHT_COOKIE_CAPACITY);
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Light Channels")
                                {
                                    auto channels = std::uint8_t(std::clamp(std::atoi(property.value.c_str()), 1, 255));
                                    if (RenderLightChannelMask("Light Channels", channels,
                                            "The meshes this light reaches: those sharing a highlighted channel\n"
                                            "(each mesh's Light Channels, channel 1 by default).\n"
                                            "Fog and particles ignore channels."))
                                    {
                                        property.value = std::to_string(channels);
                                        propertiesChanged = true;
                                    }
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "IES Profile")
                                {
                                    propertiesChanged |= RenderPropertyEditor(property);
                                    ImGui::SetItemTooltip("A photometric (.ies) file shaping the light by direction: its\n"
                                                          "path relative to the project. Empty shines evenly.");
                                    renderedCustomLightProperty = true;
                                }
                            }
                            if (dynamic_cast<scene::IKComponent *>(componentPtr))
                            {
                                auto display=property;
                                const auto separator=display.name.rfind('.');
                                if (separator!=std::string::npos)
                                {
                                    display.name=display.name.substr(separator+1);
                                    if (display.name=="Name") ImGui::SeparatorText(property.value.c_str());
                                }
                                if (display.name=="RootBone") display.name="Root Bone";
                                if (display.name=="MiddleBone") display.name="Middle Bone";
                                if (display.name=="TipBone") display.name="Tip Bone";
                                if (display.name=="PreviewInEditor") display.name="Preview In Editor";
                                if (display.name=="RotationWeight") display.name="Rotation Weight";
                                if (display.name=="Weight" || display.name=="Rotation Weight")
                                {
                                    float value=std::stof(display.value);
                                    if (ImGui::SliderFloat(display.name.c_str(),&value,0,1))
                                    { display.value=std::to_string(value); propertiesChanged=true; }
                                }
                                else propertiesChanged |= RenderPropertyEditor(display);
                                property.value=std::move(display.value);
                                renderedCustomLightProperty=true;
                            }
                            if (auto *lightComponent = dynamic_cast<scene::LightComponent *>(componentPtr);
                                lightComponent && lightComponent->GetLight().type == scene::LightType::Directional)
                            {
                                const auto showHelp = [](const char *text)
                                {
                                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                                    {
                                        ImGui::BeginTooltip();
                                        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
                                        ImGui::TextUnformatted(text);
                                        ImGui::PopTextWrapPos();
                                        ImGui::EndTooltip();
                                    }
                                };

                                if (property.name == "Shadow Cascade Count")
                                {
                                    ImGui::SeparatorText("Directional Shadow Coverage");
                                    int value = std::stoi(property.value);
                                    if (ImGui::SliderInt("Cascade Count", &value, 1, scene::kMaxDirectionalShadowCascades))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("More cascades preserve detail over a longer distance, but require more shadow-map work.");
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Shadow Distance (0 = Camera Far)")
                                {
                                    float value = std::stof(property.value);
                                    bool useCameraFarPlane = value <= 0.0f;
                                    if (ImGui::Checkbox("Use Camera Far Plane", &useCameraFarPlane))
                                    {
                                        value = useCameraFarPlane ? 0.0f : 150.0f;
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("When enabled, shadows extend to the active camera's far clipping plane.");
                                    ImGui::BeginDisabled(useCameraFarPlane);
                                    if (ImGui::DragFloat("Maximum Shadow Distance", &value, 1.0f, 0.1f, 100000.0f, "%.1f m"))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    ImGui::EndDisabled();
                                    showHelp("The far edge of the last cascade. Shorter distances give nearby shadows more texture detail.");
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Near Shadow Distance (0 = Auto)")
                                {
                                    float value = std::stof(property.value);
                                    bool automatic = value <= 0.0f;
                                    if (ImGui::Checkbox("Automatic First Cascade", &automatic))
                                    {
                                        value = automatic ? 0.0f : 8.0f;
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("Automatically places the first split using the cascade distribution setting.");
                                    ImGui::BeginDisabled(automatic);
                                    if (ImGui::DragFloat("First Cascade Ends At", &value, 0.25f, 0.1f, 100000.0f, "%.1f m"))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    ImGui::EndDisabled();
                                    showHelp("Keep this beyond the player and first-person weapon to give their nearby shadows maximum resolution.");
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Shadow Caster Distance (0 = Shadow Distance)")
                                {
                                    float value = std::stof(property.value);
                                    bool matchShadowDistance = value <= 0.0f;
                                    if (ImGui::Checkbox("Match Shadow Distance##CasterDistance", &matchShadowDistance))
                                    {
                                        value = matchShadowDistance ? 0.0f : 500.0f;
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("Controls how far each cascade searches toward the directional light for occluders.");
                                    ImGui::BeginDisabled(matchShadowDistance);
                                    if (ImGui::DragFloat("Maximum Caster Distance", &value, 1.0f, 0.1f, 100000.0f, "%.1f m"))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    ImGui::EndDisabled();
                                    showHelp("Increase this for tall or distant terrain casting into nearby cascades. Larger values reduce shadow-depth precision slightly.");
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Shadow Split Lambda")
                                {
                                    float value = std::stof(property.value);
                                    if (ImGui::SliderFloat("Cascade Distribution", &value, 0.0f, 1.0f, "%.2f"))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("0 spreads cascades evenly by distance. 1 concentrates them near the camera for sharper nearby shadows.");
                                    renderedCustomLightProperty = true;
                                }
                                else if (property.name == "Shadow Cascade Blend Distance")
                                {
                                    float value = std::stof(property.value);
                                    if (ImGui::DragFloat("Cascade Transition Width", &value, 0.1f, 0.0f, 1000.0f, "%.1f m"))
                                    {
                                        property.value = std::to_string(value);
                                        propertiesChanged = true;
                                    }
                                    showHelp("Width of the cross-fade around cascade boundaries. Increase it if transitions are visible.");
                                    renderedCustomLightProperty = true;
                                }
                            }
                            if (!renderedCustomLightProperty)
                            {
                                // Systems that drive a property (UI styles) mark it and may lock it.
                                ComponentInspectorContext annotationContext{*entity, editorShell};
                                const auto annotation = AnnotateProperty(*componentPtr, annotationContext, property);
                                ImGui::BeginDisabled(annotation && annotation->locked);
                                propertiesChanged |= RenderPropertyEditor(property);
                                ImGui::EndDisabled();
                                if (annotation)
                                    DrawPropertyAnnotation(*annotation);
                            }
                            ImGui::PopID();
                        }

                        if (propertiesChanged)
                        {
                            // `properties` leaves out heavy data, which must survive this.
                            componentPtr->DeserializeKeepingHeavyData(properties);
                            const auto componentTypeName = GetComponentPrefabTypeName(*componentPtr);
                            if (!componentTypeName.empty())
                            {
                                for (const auto &property : properties)
                                {
                                    entity->AddPrefabOverride("Component:" + componentTypeName + ":" + property.name);
                                }
                                // This list used to carry the heights, so any terrain edit overrode them. Prefab updates rely on that.
                                if (dynamic_cast<scene::TerrainComponent *>(componentPtr))
                                    entity->AddPrefabOverride("Component:TerrainComponent:HeightSamples");
                            }
                            editorShell.MarkSceneDirty();
                        }

                        ImGui::TreePop();
                        ImGui::PopID();

                        if (componentToRemove)
                        {
                            break;
                        }
                    }

                    if (componentToRemove)
                    {
                        break;
                    }
                }

                if (pendingAction != ComponentAction::None && actionTarget)
                    ApplyComponentAction(editorShell, *entity, *actionTarget, pendingAction);

                if (componentToRemove)
                {
                    const scene::EntityID entityId = entity->GetID();
                    editorShell.ExecuteSceneEdit("Remove Component",
                                                 [entityId, componentToRemove]()
                                                 {
                                                     auto *currentScene = core::Engine::GetInstance().GetScene();
                                                     if (auto *target = currentScene ? currentScene->FindEntityByID(entityId) : nullptr)
                                                     {
                                                         target->RemoveComponent(componentToRemove);
                                                     }
                                                 },
                                                 SceneEditScope::Entities({entityId}));
                }
            }
        }
    }

    void InspectorPanel::Shutdown()
    {
        // Cleanup code for the InspectorPanel
    }

    void RegisterInspectorComponentSettings()
    {
        componentHeaderOpenStates.clear();
        ImGuiSettingsHandler handler;
        handler.TypeName = "InspectorComponent";
        handler.TypeHash = ImHashStr(handler.TypeName);
        handler.ClearAllFn = [](ImGuiContext *, ImGuiSettingsHandler *) { componentHeaderOpenStates.clear(); };
        handler.ReadOpenFn = [](ImGuiContext *, ImGuiSettingsHandler *, const char *name) -> void *
        { return &componentHeaderOpenStates[name]; };
        handler.ReadLineFn = [](ImGuiContext *, ImGuiSettingsHandler *, void *entry, const char *line)
        {
            int open = 0;
            if (std::sscanf(line, "Open=%d", &open) == 1)
                *static_cast<bool *>(entry) = open != 0;
        };
        handler.WriteAllFn = [](ImGuiContext *, ImGuiSettingsHandler *, ImGuiTextBuffer *out)
        {
            for (const auto &[key, open] : componentHeaderOpenStates)
                if (open)
                    out->appendf("[InspectorComponent][%s]\nOpen=1\n\n", key.c_str());
        };
        ImGui::AddSettingsHandler(&handler);
    }

    void InspectorPanel::RefreshFilteredSubmeshIndices(const render::Mesh &mesh)
    {
        m_filteredSubmeshIndices.clear();
        m_filteredSubmeshIndices.reserve(mesh.GetSubmeshCount());

        const std::string_view filter(m_submeshFilter.data());
        for (std::size_t index = 0; index < mesh.GetSubmeshCount(); ++index)
        {
            const auto &candidate = mesh.GetSubmesh(index);
            const std::string candidateLabel = candidate.name.empty()
                                                   ? "Submesh " + std::to_string(index)
                                                   : candidate.name;
            if (ContainsInsensitive(candidateLabel, filter))
            {
                m_filteredSubmeshIndices.push_back(index);
            }
        }

        m_appliedSubmeshFilter.assign(filter.data(), filter.size());
    }

    void InspectorPanel::RenderMeshComponentEditor(scene::MeshComponent &meshComponent, scene::Entity &entity)
    {
        auto &editorShell = EditorShell::GetInstance();
        auto &engine = core::Engine::GetInstance();
        RefreshMaterialSlotUsageSummaries(meshComponent);
        const auto &materialSlotUsageSummaries = m_materialSlotUsageSummaries;

        const auto resetMaterialsToMeshDefaults = [&]()
        {
            if (AssignMeshAsset(meshComponent, meshComponent.GetMeshAssetReference(), engine))
                editorShell.MarkSceneDirty();
        };

        // Mesh (Unity's Mesh Filter): the asset, with details tucked behind a tooltip.
        if (auto selection = meshComponent.GetMeshAssetReference();
            RenderProjectAssetPicker("Mesh", editorShell.GetProject(), assets::ProjectAssetType::Mesh, selection,
                                     {.noneLabel = nullptr, .includeEngineAssets = true}) &&
            AssignMeshAsset(meshComponent, selection, engine))
            editorShell.MarkSceneDirty();
        const std::string meshAssetReference = meshComponent.GetMeshAssetReference();
        const bool meshAssetEditable = !meshAssetReference.empty() && !assets::Project::IsEngineAssetReference(meshAssetReference);
        if (ImGui::BeginPopupContextItem("MeshActions"))
        {
            if (ImGui::MenuItem("Open in Mesh Editor", nullptr, false, meshAssetEditable))
                editorShell.OpenMeshAsset(meshAssetReference);
            if (ImGui::MenuItem("Reset Materials To Mesh Defaults", nullptr, false, !meshAssetReference.empty()))
                resetMaterialsToMeshDefaults();
            ImGui::EndPopup();
        }

        const auto *mesh = meshComponent.GetMesh();
        if (mesh)
        {
            ImGui::TextDisabled("%zu submeshes, %zu material slots", mesh->GetSubmeshCount(), materialSlotUsageSummaries.size());
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::BeginItemTooltip())
            {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                if (meshAssetReference.empty())
                {
                    ImGui::TextUnformatted("Runtime mesh (not backed by an imported artifact)");
                }
                else
                {
                    ImGui::Text("Artifact: %s", meshAssetReference.c_str());
                    ImGui::Text("Model asset ID: %s", meshComponent.GetModelAssetId().c_str());
                    ImGui::Text("Local object ID: %llu", static_cast<unsigned long long>(meshComponent.GetModelObjectId()));
                    const auto &metadata = engine.GetAssetManager().GetMeshAssetMetadata(meshAssetReference);
                    if (!metadata.sourceAssetReference.empty())
                        ImGui::Text("Imported from: %s", metadata.sourceAssetReference.c_str());
                }
                ImGui::Separator();
                ImGui::TextDisabled("Right-click the Mesh field to open it or reset materials.");
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        else
        {
            ImGui::TextDisabled("Assign or drop a .plutomesh asset.");
        }

        // Rendering flags (Unity's Mesh Renderer).
        const auto renderFlag = [&](const char *label, bool value, auto &&apply, const char *propertyName)
        {
            if (ImGui::Checkbox(label, &value))
            {
                apply(value);
                entity.AddPrefabOverride(std::string("Component:MeshComponent:") + propertyName);
                editorShell.MarkSceneDirty();
            }
        };
        renderFlag("Static", meshComponent.IsStatic(), [&](bool value) { meshComponent.SetStatic(value); }, "Static");
        ImGui::SetItemTooltip("Static meshes contribute to baked lighting, navigation and DDGI's scene. Once a scene\n"
                              "has any Static mesh, DDGI's rays pass through meshes that are not Static: mark walls,\n"
                              "floors and roofs Static, or the sky lights the rooms they enclose.");
        ImGui::SameLine();
        renderFlag("Visible", meshComponent.IsVisible(), [&](bool value) { meshComponent.SetVisible(value); }, "Visible");
        ImGui::SameLine();
        renderFlag("Generated LODs", meshComponent.GetUseGeneratedLods(),
                   [&](bool value) { meshComponent.SetUseGeneratedLods(value); }, "UseGeneratedLods");
        if (meshComponent.IsStatic() && mesh && !mesh->HasLightmapUvs() && !meshComponent.GetMeshAssetReference().empty())
        {
            // Reload through the component's own data, so the source import runs with the new option.
            renderFlag("Generate Lightmap UVs", meshComponent.GetGenerateLightmapUvs(), [&](bool value) {
                meshComponent.SetGenerateLightmapUvs(value);
                meshComponent.Deserialize(meshComponent.Serialize());
            }, "GenerateLightmapUvs");
            ImGui::SetItemTooltip("This mesh has no lightmap UVs, so lighting bakes skip it. Generates them on import.\n"
                                  "For models imported through the model pipeline, use the model's import settings instead.");
        }
        else if (meshComponent.GetGenerateLightmapUvs())
            renderFlag("Generate Lightmap UVs", true, [&](bool value) {
                meshComponent.SetGenerateLightmapUvs(value);
                meshComponent.Deserialize(meshComponent.Serialize());
            }, "GenerateLightmapUvs");
        if (mesh && mesh->HasSkeleton())
        {
            renderFlag("Follow Parent Skeleton", meshComponent.GetFollowParentSkeleton(),
                       [&](bool value) { meshComponent.SetFollowParentSkeleton(value); }, "Follow Parent Skeleton");
            ImGui::SetItemTooltip("Pose this mesh with the nearest skinned parent's skeleton, matching joints by name.\n"
                                  "For clothing, armour or hair rigged to the character and exported separately:\n"
                                  "place it at the parent's origin.");
            if (meshComponent.GetFollowParentSkeleton() && !meshComponent.FindFollowedSkeletonMesh())
                ImGui::TextDisabled("No skinned parent: drawn in its bind pose.");
        }
        int minShadowLod = meshComponent.GetMinShadowLod();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
        if (ImGui::SliderInt("Min Shadow LOD", &minShadowLod, 0, scene::MeshComponent::MaxMinShadowLod))
        {
            meshComponent.SetMinShadowLod(minShadowLod);
            entity.AddPrefabOverride("Component:MeshComponent:MinShadowLod");
            editorShell.MarkSceneDirty();
        }
        ImGui::SetItemTooltip("Coarsest-first floor for shadow casters, clamped to the mesh's LOD count.\n"
                              "Use 1 on dense skinned characters to cut shadow-page rendering.");
        renderFlag("Cast Shadows", meshComponent.GetCastShadows(), [&](bool value) { meshComponent.SetCastShadows(value); },
                   "Cast Shadows");
        ImGui::SetItemTooltip("Turn off for parts whose shadow nobody sees, such as lamp lenses: each caster costs time every frame.");
        ImGui::SameLine();
        renderFlag("Receive Decals", meshComponent.GetReceivesDecals(),
                   [&](bool value) { meshComponent.SetReceivesDecals(value); }, "Receive Decals");
        ImGui::SetItemTooltip("Off keeps decals (blood, scorch marks, graffiti) off this mesh, for\n"
                              "characters, vehicles and pickups that move through decal-covered areas.");
        if (auto channels = meshComponent.GetLightChannels(); RenderLightChannelMask("Light Channels", channels,
                "The point, spot and rect lights that reach this mesh: those sharing a highlighted channel.\n"
                "Use it to light a character or a hero prop without lighting the room around it.\n"
                "The sun, sky and baked light reach every channel. Meshes off channel 1 alone\n"
                "shade in the forward pass, which costs a little more per pixel."))
        {
            meshComponent.SetLightChannels(channels);
            entity.AddPrefabOverride("Component:MeshComponent:Light Channels");
            editorShell.MarkSceneDirty();
        }
        const auto renderDistance = [&](const char *label, float value, auto &&apply, const char *tooltip)
        {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            if (ImGui::DragFloat(label, &value, 1.0f, 0.0f, 10000.0f, value > 0.0f ? "%.0f m" : "Unlimited"))
            {
                apply(value);
                entity.AddPrefabOverride(std::string("Component:MeshComponent:") + label);
                editorShell.MarkSceneDirty();
            }
            ImGui::SetItemTooltip("%s", tooltip);
        };
        renderDistance("Draw Distance", meshComponent.GetDrawDistance(), [&](float value) { meshComponent.SetDrawDistance(value); },
                       "Distance from the camera past which this mesh is not drawn. 0 is unlimited.\n"
                       "Quality tiers scale it. Its shadow has its own distance.");
        renderDistance("Shadow Distance", meshComponent.GetShadowDistance(), [&](float value) { meshComponent.SetShadowDistance(value); },
                       "Distance from the camera past which this mesh casts no shadow. 0 is unlimited.\n"
                       "Set it on small repeated props: distant shadows of bins and benches cost time and are not seen.");
        if (meshComponent.IsStatic())
        {
            float lightmapScale = meshComponent.GetLightmapScale();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            if (ImGui::DragFloat("Lightmap Scale", &lightmapScale, 0.01f, 0.0f, 8.0f, "%.2f"))
            {
                meshComponent.SetLightmapScale(lightmapScale);
                entity.AddPrefabOverride("Component:MeshComponent:Lightmap Scale");
                editorShell.MarkSceneDirty();
            }
            ImGui::SetItemTooltip("Lightmap texels per metre, relative to the scene's Texels Per Unit. Applies at the next bake.\n"
                                  "Lower it on large or distant scenery so the play space keeps its resolution.\n"
                                  "0 leaves the mesh out of the lightmap: it still blocks and bounces light in the bake\n"
                                  "and takes its baked light from ambient volumes. With shadowmask and no volume around it,\n"
                                  "it has no static shadows (realtime ones show only near moving objects).");
        }

        // Materials: one row per slot, like Unity's Materials list.
        const int isolatedSubmeshIndex = meshComponent.GetSubmeshIndex();
        const bool editingIsolatedSubmesh = isolatedSubmeshIndex >= 0 && mesh &&
                                            static_cast<size_t>(isolatedSubmeshIndex) < mesh->GetSubmeshCount();
        std::vector<size_t> materialSlotIndices;
        if (editingIsolatedSubmesh)
        {
            materialSlotIndices.push_back(mesh->GetSubmesh(static_cast<size_t>(isolatedSubmeshIndex)).materialIndex);
        }
        else
        {
            for (size_t materialSlotIndex = 0; materialSlotIndex < materialSlotUsageSummaries.size(); ++materialSlotIndex)
                materialSlotIndices.push_back(materialSlotIndex);
        }

        if (!materialSlotIndices.empty())
        {
            const bool materialsOpen = ImGui::TreeNodeEx("MeshMaterials", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth,
                                                         "Materials (%zu)", materialSlotIndices.size());
            if (ImGui::BeginPopupContextItem("MaterialsActions"))
            {
                if (ImGui::MenuItem("Reset Materials To Mesh Defaults", nullptr, false, !meshAssetReference.empty()))
                    resetMaterialsToMeshDefaults();
                ImGui::EndPopup();
            }
            if (materialsOpen)
            {
                if (editingIsolatedSubmesh)
                    ImGui::TextDisabled("Showing the slot used by submesh %d.", isolatedSubmeshIndex);

                const auto &meshDefaultMaterialReferences = engine.GetAssetManager().GetMeshAssetMaterialReferences(meshAssetReference);
                if (ImGui::BeginTable("MaterialSlots", 3, ImGuiTableFlags_SizingFixedFit))
                {
                    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed);
                    ImGui::TableSetupColumn("Material", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("Edit", ImGuiTableColumnFlags_WidthFixed);
                    for (const size_t materialSlotIndex : materialSlotIndices)
                    {
                        ImGui::PushID(static_cast<int>(materialSlotIndex));
                        ImGui::TableNextRow();

                        ImGui::TableSetColumnIndex(0);
                        ImGui::AlignTextToFramePadding();
                        ImGui::Text("Element %zu", materialSlotIndex);
                        if (materialSlotIndex < materialSlotUsageSummaries.size() && !materialSlotUsageSummaries[materialSlotIndex].empty())
                            ImGui::SetItemTooltip("%s", materialSlotUsageSummaries[materialSlotIndex].c_str());

                        ImGui::TableSetColumnIndex(1);
                        const std::string materialAssetReference = meshComponent.GetMaterialAssetForMaterialSlot(materialSlotIndex);
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        if (auto selection = materialAssetReference;
                            RenderProjectAssetPicker("##Material", editorShell.GetProject(), assets::ProjectAssetType::Material,
                                                     selection, {.noneLabel = nullptr, .emptyPreview = "Inline / Imported", .includeEngineAssets = true}) &&
                            AssignMaterialAssetToSlot(meshComponent, materialSlotIndex, selection, engine))
                            editorShell.MarkSceneDirty();
                        const bool hasMeshDefaultMaterial = materialSlotIndex < meshDefaultMaterialReferences.size() &&
                                                            !meshDefaultMaterialReferences[materialSlotIndex].empty();
                        if (ImGui::BeginPopupContextItem("SlotActions"))
                        {
                            if (ImGui::MenuItem("Use Mesh Default", nullptr, false,
                                                hasMeshDefaultMaterial && materialAssetReference != meshDefaultMaterialReferences[materialSlotIndex]) &&
                                AssignMaterialAssetToSlot(meshComponent, materialSlotIndex, meshDefaultMaterialReferences[materialSlotIndex], engine))
                                editorShell.MarkSceneDirty();
                            ImGui::EndPopup();
                        }

                        ImGui::TableSetColumnIndex(2);
                        ImGui::BeginDisabled(materialAssetReference.empty() ||
                                             assets::Project::IsEngineAssetReference(materialAssetReference));
                        if (ImGui::Button("Edit"))
                            editorShell.OpenMaterialAsset(materialAssetReference);
                        ImGui::EndDisabled();
                        ImGui::SetItemTooltip("Open in the Material Editor");

                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
        }

        // Wind: the same response foliage types use (docs/FOLIAGE_WIND.md), open while the mesh sways.
        if (ImGui::TreeNodeEx("MeshWind", ImGuiTreeNodeFlags_SpanAvailWidth |
                                              (meshComponent.GetWind().enabled ? ImGuiTreeNodeFlags_DefaultOpen : 0),
                              "Wind"))
        {
            const auto previous = meshComponent.GetWind();
            auto wind = previous;
            const bool sceneHasWind = !render::BuildSceneWind(entity.GetScene()).Calm();
            if (DrawFoliageWindSettings(wind, mesh, sceneHasWind))
            {
                meshComponent.SetWind(wind);
                const auto &applied = meshComponent.GetWind();
                const auto overrideIf = [&](bool changed, const char *propertyName)
                {
                    if (changed)
                        entity.AddPrefabOverride(std::string("Component:MeshComponent:") + propertyName);
                };
                overrideIf(applied.enabled != previous.enabled, "Wind");
                overrideIf(applied.stiffness != previous.stiffness, "Wind Stiffness");
                overrideIf(applied.flutter != previous.flutter, "Wind Flutter");
                overrideIf(applied.bendHeight != previous.bendHeight, "Wind Bend Height");
                overrideIf(applied.pivotHeight != previous.pivotHeight, "Wind Pivot Height");
                editorShell.MarkSceneDirty();
            }
            ImGui::TreePop();
        }

        // Rarely needed: offsets and per-submesh overrides.
        if (ImGui::TreeNodeEx("Advanced", ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            glm::vec3 meshPositionOffset = meshComponent.GetMeshPositionOffset();
            glm::vec3 meshRotationOffset = meshComponent.GetMeshRotationOffset();
            bool meshOffsetChanged = ImGui::DragFloat3("Position Offset", &meshPositionOffset.x, 0.01f);
            meshOffsetChanged |= ImGui::DragFloat3("Rotation Offset", &meshRotationOffset.x, 0.1f);
            if (meshOffsetChanged)
            {
                meshComponent.SetMeshPositionOffset(meshPositionOffset);
                meshComponent.SetMeshRotationOffset(meshRotationOffset);
                editorShell.MarkSceneDirty();
            }

            if (mesh && mesh->GetSubmeshCount() > 0 && ImGui::TreeNode("Submesh Offsets"))
            {
                ImGui::TextWrapped("Offsets are applied only to the selected draw submesh. "
                                   "Skinned submeshes continue to share this entity's animation.");
                for (size_t submeshIndex = 0; submeshIndex < mesh->GetSubmeshCount(); ++submeshIndex)
                {
                    const auto &submesh = mesh->GetSubmesh(submeshIndex);
                    const std::string label = submesh.name.empty()
                                                  ? "Submesh " + std::to_string(submeshIndex)
                                                  : std::to_string(submeshIndex) + " - " + submesh.name;
                    ImGui::PushID(static_cast<int>(submeshIndex));
                    if (ImGui::TreeNode(label.c_str()))
                    {
                        glm::vec3 position = meshComponent.GetSubmeshPositionOffset(submeshIndex);
                        glm::vec3 rotation = meshComponent.GetSubmeshRotationOffset(submeshIndex);
                        bool changed = ImGui::DragFloat3("Position", &position.x, 0.01f);
                        changed |= ImGui::DragFloat3("Rotation", &rotation.x, 0.1f);
                        if (changed)
                        {
                            meshComponent.SetSubmeshPositionOffset(submeshIndex, position);
                            meshComponent.SetSubmeshRotationOffset(submeshIndex, rotation);
                            editorShell.MarkSceneDirty();
                        }
                        if (ImGui::Button("Reset"))
                        {
                            meshComponent.SetSubmeshPositionOffset(submeshIndex, glm::vec3(0.0f));
                            meshComponent.SetSubmeshRotationOffset(submeshIndex, glm::vec3(0.0f));
                            editorShell.MarkSceneDirty();
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }

            if (mesh && mesh->GetSubmeshCount() > 1 &&
                ImGui::TreeNodeEx(editingIsolatedSubmesh ? "Submesh Material Override" : "Submesh Material Overrides",
                                  editingIsolatedSubmesh ? ImGuiTreeNodeFlags_DefaultOpen : 0))
            {
                RenderSubmeshMaterialOverrides(meshComponent, entity, editingIsolatedSubmesh ? isolatedSubmeshIndex : -1);
                ImGui::TreePop();
            }
            ImGui::TreePop();
        }
    }

    void InspectorPanel::RenderSubmeshMaterialOverrides(scene::MeshComponent &meshComponent, scene::Entity &entity, int isolatedSubmeshIndex)
    {
        auto &editorShell = EditorShell::GetInstance();
        auto &engine = core::Engine::GetInstance();
        const bool editingIsolatedSubmesh = isolatedSubmeshIndex >= 0;
        const auto *inspectedMesh = meshComponent.GetMesh();
        if (m_inspectedSubmeshList != inspectedMesh)
        {
            m_inspectedSubmeshList = inspectedMesh;
            m_selectedSubmeshIndex = inspectedMesh->GetSubmeshCount() > 0 ? 0 : -1;
            m_submeshFilter.fill('\0');
            m_appliedSubmeshFilter.clear();
            RefreshFilteredSubmeshIndices(*inspectedMesh);
        }

        if (editingIsolatedSubmesh)
        {
            m_selectedSubmeshIndex = isolatedSubmeshIndex;
        }
        else
        {
            const std::string_view filter(m_submeshFilter.data());
            const bool filterChanged = ImGui::InputTextWithHint("##SubmeshFilter", "Filter submeshes...", m_submeshFilter.data(), m_submeshFilter.size());
            if (filterChanged || m_appliedSubmeshFilter != filter)
            {
                RefreshFilteredSubmeshIndices(*inspectedMesh);
            }

            ImGui::BeginChild("SubmeshList", ImVec2(0.0f, 180.0f), ImGuiChildFlags_Borders);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(m_filteredSubmeshIndices.size()));
            while (clipper.Step())
            {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                {
                    const auto candidateIndex = m_filteredSubmeshIndices[static_cast<std::size_t>(row)];
                    const auto &candidate = inspectedMesh->GetSubmesh(candidateIndex);
                    const std::string candidateLabel = candidate.name.empty()
                                                           ? "Submesh " + std::to_string(candidateIndex)
                                                           : candidate.name;
                    ImGui::PushID(static_cast<int>(candidateIndex));
                    if (ImGui::Selectable(candidateLabel.c_str(), m_selectedSubmeshIndex == static_cast<int>(candidateIndex)))
                    {
                        m_selectedSubmeshIndex = static_cast<int>(candidateIndex);
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
        }

        if (m_selectedSubmeshIndex >= 0 &&
            static_cast<std::size_t>(m_selectedSubmeshIndex) < inspectedMesh->GetSubmeshCount())
        {
            const size_t submeshIndex = static_cast<std::size_t>(m_selectedSubmeshIndex);
            const auto &submesh = meshComponent.GetMesh()->GetSubmesh(submeshIndex);
            auto *material = meshComponent.GetMaterialForSubmesh(submeshIndex);

            ImGui::PushID(static_cast<int>(submeshIndex));
            const std::string submeshLabel = submesh.name.empty()
                                                 ? std::string("Submesh ") + std::to_string(submeshIndex)
                                                 : submesh.name;
            ImGui::SeparatorText(submeshLabel.c_str());
            {
                ImGui::Text("Material Slot: %u", submesh.materialIndex);
                ImGui::Text("Indices: %u", submesh.indexCount);

                if (material)
                {
                    const std::string submeshMaterialAssetReference = meshComponent.GetMaterialAssetForSubmesh(submeshIndex);
                    const std::string inheritedMaterialAssetReference = meshComponent.GetMaterialAssetForMaterialSlot(submesh.materialIndex);
                    const std::string activeMaterialAssetReference = submeshMaterialAssetReference.empty() ? inheritedMaterialAssetReference : submeshMaterialAssetReference;
                    if (auto selection = activeMaterialAssetReference;
                        RenderProjectAssetPicker("Material Asset", editorShell.GetProject(), assets::ProjectAssetType::Material, selection,
                                                 {.noneLabel = nullptr,
                                                  .emptyPreview = submeshMaterialAssetReference.empty() ? "Inherits Material Slot" : "Inline Override",
                                                  .includeEngineAssets = true}) &&
                        AssignMaterialAssetToSubmesh(meshComponent, submeshIndex, selection, engine))
                    {
                        editorShell.MarkSceneDirty();
                        material = meshComponent.GetMaterialForSubmesh(submeshIndex);
                    }
                    ImGui::BeginDisabled(activeMaterialAssetReference.empty() ||
                                         assets::Project::IsEngineAssetReference(activeMaterialAssetReference));
                    if (ImGui::Button("Open Material Editor"))
                    {
                        editorShell.OpenMaterialAsset(activeMaterialAssetReference);
                    }
                    ImGui::EndDisabled();

                    if (auto droppedMaterialReference = AcceptDroppedMaterialAssetReference())
                    {
                        if (AssignMaterialAssetToSubmesh(meshComponent, submeshIndex, *droppedMaterialReference, engine))
                        {
                            editorShell.MarkSceneDirty();
                            material = meshComponent.GetMaterialForSubmesh(submeshIndex);
                        }
                    }

                    const bool materialUsesAssetReference =
                        !meshComponent.GetMaterialAssetForSubmesh(submeshIndex).empty() ||
                        !meshComponent.GetMaterialAssetForMaterialSlot(submesh.materialIndex).empty();
                    if (materialUsesAssetReference)
                    {
                        ImGui::TextDisabled("Using shared material asset. Make it unique to edit inline values.");
                        ImGui::BeginDisabled();
                    }

                    const auto &materialConfig = material->GetConfig();
                    float color[4] = {
                        materialConfig.color.r,
                        materialConfig.color.g,
                        materialConfig.color.b,
                        materialConfig.color.a,
                    };
                    if (ImGui::ColorEdit4("Color", color))
                    {
                        material->SetColor(glm::vec4(color[0], color[1], color[2], color[3]));
                        editorShell.MarkSceneDirty();
                    }

                    float metallic = materialConfig.metallic;
                    if (ImGui::DragFloat("Metallic", &metallic, 0.01f, 0.0f, 1.0f))
                    {
                        material->SetMetallic(metallic);
                        editorShell.MarkSceneDirty();
                    }

                    float roughness = materialConfig.roughness;
                    if (ImGui::DragFloat("Roughness", &roughness, 0.01f, 0.04f, 1.0f))
                    {
                        material->SetRoughness(roughness);
                        editorShell.MarkSceneDirty();
                    }

                    float emission[3] = {
                        materialConfig.emission.r,
                        materialConfig.emission.g,
                        materialConfig.emission.b,
                    };
                    if (ImGui::ColorEdit3("Emission", emission, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float))
                    {
                        material->SetEmission(glm::vec3(
                            emission[0] > 0.0f ? emission[0] : 0.0f,
                            emission[1] > 0.0f ? emission[1] : 0.0f,
                            emission[2] > 0.0f ? emission[2] : 0.0f));
                        editorShell.MarkSceneDirty();
                    }

                    bool flipNormalY = materialConfig.flipNormalY;
                    if (ImGui::Checkbox("Flip Normal Y", &flipNormalY))
                    {
                        material->SetFlipNormalY(flipNormalY);
                        editorShell.MarkSceneDirty();
                    }

                    std::string textureSummary;
                    for (const auto &slot : render::MaterialTextureSlots())
                        if (materialConfig.*slot.texture)
                            textureSummary += (textureSummary.empty() ? "" : ", ") + std::string(slot.displayName);
                    ImGui::Text("Textures: %s", textureSummary.empty() ? "none" : textureSummary.c_str());

                    if (materialUsesAssetReference)
                    {
                        ImGui::EndDisabled();
                    }

                    if (ImGui::Button("Make Unique Override"))
                    {
                        auto *overrideMaterial = new render::Material(material->GetConfig());
                        meshComponent.SetMaterialForSubmesh(submeshIndex, overrideMaterial);
                        meshComponent.SetMaterialAssetForSubmesh(submeshIndex, {});
                        editorShell.MarkSceneDirty();
                    }
                }
                else
                {
                    ImGui::Text("No material assigned.");
                }
            }
            ImGui::PopID();
        }
    }

    void InspectorPanel::RefreshMaterialSlotUsageSummaries(const scene::MeshComponent &meshComponent)
    {
        const auto *mesh = meshComponent.GetMesh();
        const std::size_t materialCount = meshComponent.GetMaterials().size();
        if (m_materialUsageMesh == mesh && m_materialUsageMaterialCount == materialCount && !m_materialSlotUsageSummaries.empty())
        {
            return;
        }

        m_materialSlotUsageSummaries = BuildMaterialSlotUsageSummaries(meshComponent);
        m_materialUsageMesh = mesh;
        m_materialUsageMaterialCount = materialCount;
    }
}
