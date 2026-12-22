#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/CameraTagFilter.h"
#include "PlutoGE/scene/JointHiding.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/SkeletonAttachmentComponent.h"
#include "PlutoGE/scene/SkinCoverage.h"

#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/MaterialTextureSlots.h"
#include "PlutoGE/render/Texture.h"

#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/TextureManager.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <charconv>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>

namespace PlutoGE::scene
{
    namespace
    {
        // The wind response as properties ("Wind", "Wind Stiffness", ...), in the order the inspector shows them.
        void AppendWindProperties(std::vector<Property> &properties, const render::FoliageWindResponse &wind)
        {
            properties.push_back({"Wind", PropertyType::Bool, wind.enabled ? "true" : "false"});
            properties.push_back({"Wind Stiffness", PropertyType::Float, std::to_string(wind.stiffness)});
            properties.push_back({"Wind Flutter", PropertyType::Float, std::to_string(wind.flutter)});
            properties.push_back({"Wind Bend Height", PropertyType::Float, std::to_string(wind.bendHeight)});
            properties.push_back({"Wind Pivot Height", PropertyType::Float, std::to_string(wind.pivotHeight)});
        }

        // Reads one of AppendWindProperties' properties into `wind`; false for another name or an unreadable value.
        bool ReadWindProperty(const Property &property, render::FoliageWindResponse &wind)
        {
            if (property.name == "Wind")
            {
                wind.enabled = property.value == "true" || property.value == "1";
                return true;
            }
            float *field = property.name == "Wind Stiffness"      ? &wind.stiffness
                           : property.name == "Wind Flutter"      ? &wind.flutter
                           : property.name == "Wind Bend Height"  ? &wind.bendHeight
                           : property.name == "Wind Pivot Height" ? &wind.pivotHeight
                                                                  : nullptr;
            if (!field) return false;
            char *end = nullptr;
            const float value = std::strtof(property.value.c_str(), &end);
            if (end == property.value.c_str() || !std::isfinite(value)) return false;
            *field = value;
            return true;
        }

        constexpr const char *kMaterialSlotPrefix = "MaterialSlots.";
        constexpr const char *kSubmeshOverridePrefix = "SubmeshOverrides.";
        constexpr const char *kSubmeshTransformPrefix = "SubmeshTransforms.";

        render::MeshBounds ComputeWorldBounds(const render::Mesh &mesh, std::size_t submeshIndex, const glm::mat4 &modelMatrix)
        {
            const auto &bounds = submeshIndex < mesh.GetSubmeshCount()
                                     ? mesh.GetSubmesh(submeshIndex).bounds
                                     : mesh.GetBounds();
            const glm::vec3 worldCenter = glm::vec3(modelMatrix * glm::vec4(bounds.center, 1.0f));
            const float scaleX = glm::length(glm::vec3(modelMatrix[0]));
            const float scaleY = glm::length(glm::vec3(modelMatrix[1]));
            const float scaleZ = glm::length(glm::vec3(modelMatrix[2]));

            return render::MeshBounds{
                .center = worldCenter,
                .radius = bounds.radius * std::max(scaleX, std::max(scaleY, scaleZ)),
            };
        }

        std::string BuildSkeletonAttachmentEntityName(const render::SkeletonJoint &joint, size_t jointIndex)
        {
            std::string childName = "Joint " + std::to_string(jointIndex);
            if (!joint.name.empty())
            {
                childName += " - " + joint.name;
            }
            return childName;
        }

        bool AreMatricesApproximatelyEqual(const glm::mat4 &a, const glm::mat4 &b)
        {
            constexpr float epsilon = 0.0001f;
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    if (std::abs(a[column][row] - b[column][row]) > epsilon)
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        bool CompareRenderCommandKeys(const render::RenderCommand &a, const render::RenderCommand &b)
        {
            if (a.material != b.material)
            {
                return a.material < b.material;
            }

            if (a.mesh != b.mesh)
            {
                return a.mesh < b.mesh;
            }

            const auto aRange = a.mesh ? a.mesh->GetSubmeshLodRange(a.submeshIndex, a.lodIndex) : render::Submesh::LodRange{};
            const auto bRange = b.mesh ? b.mesh->GetSubmeshLodRange(b.submeshIndex, b.lodIndex) : render::Submesh::LodRange{};
            if (aRange.indexOffset != bRange.indexOffset)
            {
                return aRange.indexOffset < bRange.indexOffset;
            }

            if (aRange.indexCount != bRange.indexCount)
            {
                return aRange.indexCount < bRange.indexCount;
            }

            if (a.submeshIndex != b.submeshIndex)
            {
                return a.submeshIndex < b.submeshIndex;
            }

            return false;
        }

        AnimationComponent *FindAnimationComponent(Entity *entity)
        {
            for (auto *current = entity; current != nullptr; current = current->GetParent())
            {
                if (auto *animationComponent = current->GetComponent<AnimationComponent>())
                {
                    return animationComponent;
                }
            }

            return nullptr;
        }

        glm::mat4 ComputeAnimationNodeBindMatrix(const std::vector<render::AnimationNode> &nodes, int nodeIndex)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
            {
                return glm::mat4(1.0f);
            }

            std::vector<int> chain;
            for (int currentNodeIndex = nodeIndex;
                 currentNodeIndex >= 0 && currentNodeIndex < static_cast<int>(nodes.size());
                 currentNodeIndex = nodes[static_cast<size_t>(currentNodeIndex)].parentNodeIndex)
            {
                chain.push_back(currentNodeIndex);
            }

            glm::mat4 transform(1.0f);
            for (auto iterator = chain.rbegin(); iterator != chain.rend(); ++iterator)
            {
                transform *= nodes[static_cast<size_t>(*iterator)].localBindTransform;
            }
            return transform;
        }

        std::string SerializeVec4(const glm::vec4 &value)
        {
            return std::to_string(value.r) + "," + std::to_string(value.g) + "," + std::to_string(value.b) + "," + std::to_string(value.a);
        }

        std::string SerializeVec3(const glm::vec3 &value)
        {
            return std::to_string(value.r) + "," + std::to_string(value.g) + "," + std::to_string(value.b);
        }

        std::string SerializeVec2(const glm::vec2 &value)
        {
            return std::to_string(value.x) + "," + std::to_string(value.y);
        }

        glm::vec4 ParseVec4(const std::string &value, const glm::vec4 &fallback = glm::vec4(1.0f))
        {
            glm::vec4 parsedValue = fallback;
            std::sscanf(value.c_str(), "%f,%f,%f,%f", &parsedValue.r, &parsedValue.g, &parsedValue.b, &parsedValue.a);
            return parsedValue;
        }

        glm::vec3 ParseVec3(const std::string &value, const glm::vec3 &fallback = glm::vec3(1.0f))
        {
            glm::vec3 parsedValue = fallback;
            std::sscanf(value.c_str(), "%f,%f,%f", &parsedValue.r, &parsedValue.g, &parsedValue.b);
            return parsedValue;
        }

        glm::vec2 ParseVec2(const std::string &value, const glm::vec2 &fallback = glm::vec2(1.0f))
        {
            glm::vec2 parsedValue = fallback;
            std::sscanf(value.c_str(), "%f,%f", &parsedValue.x, &parsedValue.y);
            return parsedValue;
        }

        const char *ToString(render::MaterialSurfaceType surfaceType)
        {
            return surfaceType == render::MaterialSurfaceType::Glass ? "Glass" : "Standard";
        }

        render::MaterialSurfaceType ParseSurfaceType(const std::string &value)
        {
            return value == "Glass" || value == "glass" || value == "1"
                       ? render::MaterialSurfaceType::Glass
                       : render::MaterialSurfaceType::Standard;
        }

        struct SerializedMaterialData
        {
            bool hasInlineProperties = false;
            bool hasExtendedVersion = false;
            std::optional<std::string> materialAsset;
            std::optional<std::string> albedoPath;
            // Version 2 texture slots ("<slot>Path", "<slot>Channel"); albedo and emission predate it and have their
            // own fields.
            std::array<std::optional<std::string>, render::MaterialTextureSlotCount> slotPaths;
            std::array<std::optional<render::TextureChannel>, render::MaterialTextureSlotCount> slotChannels;

            bool HasSlotFields() const
            {
                return std::ranges::any_of(slotPaths, [](const auto &path) { return path.has_value(); }) ||
                       std::ranges::any_of(slotChannels, [](const auto &channel) { return channel.has_value(); });
            }
            std::optional<std::string> shaderGraphPath;
            std::optional<std::size_t> graphVariableCount, graphTextureCount;
            std::map<std::size_t, render::ShaderGraphVariable> graphVariables;
            std::map<std::size_t, render::ShaderGraphTextureParameter> graphTextures;
            std::optional<glm::vec4> color;
            std::optional<render::MaterialSurfaceType> surfaceType;
            std::optional<render::AlphaMode> alphaMode;
            std::optional<float> alphaCutoff;
            std::optional<bool> castsShadow;
            std::optional<bool> twoSided;
            std::optional<bool> seeThrough;
            std::optional<glm::vec2> uvScale;
            std::optional<float> metallic;
            std::optional<float> roughness;
            std::optional<glm::vec3> emission;
            std::optional<std::string> emissionPath;
            std::optional<int> emissionTexCoord;
            std::optional<bool> emissionChannelMask;
            std::array<std::optional<glm::vec4>,3> emissionChannels;
            std::optional<float> subsurface;
            std::optional<float> occlusionStrength;
            std::optional<float> clearCoat, clearCoatRoughness, sheenRoughness, anisotropy, anisotropyRotation;
            std::optional<glm::vec3> sheenColor;
            std::optional<glm::vec3> subsurfaceColor;
            std::optional<float> subsurfaceRadius;
            std::optional<float> diffuseTransmission, diffuseTransmissionAlbedoTint;
            std::optional<glm::vec3> diffuseTransmissionColor;
            std::optional<float> transmission;
            std::optional<float> ior;
            std::optional<float> thickness;
            std::optional<glm::vec3> attenuationColor;
            std::optional<float> attenuationDistance;
            std::optional<bool> flipNormalY;
        };

        bool IsExtendedInlineTextureSlot(render::MaterialTextureSlot slot)
        {
            return slot != render::MaterialTextureSlot::Albedo && slot != render::MaterialTextureSlot::Emission;
        }

        // The version 2 slot whose path (or, setting `channel`, whose channel) property is `fieldName`.
        const render::MaterialTextureSlotInfo *FindInlineTextureSlot(std::string_view fieldName, bool &channel)
        {
            for (const auto &slot : render::MaterialTextureSlots())
            {
                if (!IsExtendedInlineTextureSlot(slot.slot) || !fieldName.starts_with(slot.propertyName)) continue;
                const auto suffix = fieldName.substr(slot.propertyName.size());
                if (suffix == "Path") { channel = false; return &slot; }
                if (suffix == "Channel" && slot.channel) { channel = true; return &slot; }
            }
            return nullptr;
        }

        void SerializeInlineMaterialProperties(std::vector<Property> &properties, const std::string &prefix, const render::MaterialConfig &config, bool extended)
        {
            properties.push_back({prefix + "Color", PropertyType::String, SerializeVec4(config.color)});
            properties.push_back({prefix + "AlbedoPath", PropertyType::String, config.albedoTexture ? config.albedoTexture->GetFilePath() : std::string{}});
            if (extended)
            {
                properties.push_back({prefix + "InlineMaterialVersion", PropertyType::String, "2"});
                for (const auto &slot : render::MaterialTextureSlots())
                {
                    if (!IsExtendedInlineTextureSlot(slot.slot)) continue;
                    const auto *texture = config.*slot.texture;
                    properties.push_back({prefix + std::string(slot.propertyName) + "Path", PropertyType::String,
                                          texture ? texture->GetFilePath() : std::string{}});
                }
                for (const auto &slot : render::MaterialTextureSlots())
                    if (IsExtendedInlineTextureSlot(slot.slot) && slot.channel)
                        properties.push_back({prefix + std::string(slot.propertyName) + "Channel", PropertyType::String,
                                              std::to_string(static_cast<int>(config.*slot.channel))});
                properties.push_back({prefix + "ShaderGraphPath", PropertyType::String, config.shaderGraphReference});
                properties.push_back({prefix + "OcclusionStrength", PropertyType::Float, std::to_string(config.occlusionStrength)});
                properties.push_back({prefix + "ClearCoat", PropertyType::Float, std::to_string(config.clearCoat)});
                properties.push_back({prefix + "ClearCoatRoughness", PropertyType::Float, std::to_string(config.clearCoatRoughness)});
                // Only when set, so scenes saved before anisotropy keep their bytes.
                if (config.anisotropy != 0.0f)
                    properties.push_back({prefix + "Anisotropy", PropertyType::Float, std::to_string(config.anisotropy)});
                if (config.anisotropyRotation != 0.0f)
                    properties.push_back({prefix + "AnisotropyRotation", PropertyType::Float, std::to_string(config.anisotropyRotation)});
                properties.push_back({prefix + "SheenColor", PropertyType::String, SerializeVec3(config.sheenColor)});
                properties.push_back({prefix + "SheenRoughness", PropertyType::Float, std::to_string(config.sheenRoughness)});
                properties.push_back({prefix + "GraphVariableCount", PropertyType::String, std::to_string(config.shaderGraphVariables.size())});
                properties.push_back({prefix + "GraphTextureCount", PropertyType::String, std::to_string(config.shaderGraphTextures.size())});
                for (std::size_t i = 0; i < config.shaderGraphVariables.size(); ++i)
                {
                    const auto key = prefix + "GraphVariables." + std::to_string(i) + ".";
                    const auto &variable = config.shaderGraphVariables[i];
                    properties.push_back({key + "Name", PropertyType::String, variable.name});
                    properties.push_back({key + "Type", PropertyType::String, std::to_string(static_cast<int>(variable.type))});
                    properties.push_back({key + "Value", PropertyType::String, SerializeVec4(variable.value)});
                }
                for (std::size_t i = 0; i < config.shaderGraphTextures.size(); ++i)
                {
                    const auto key = prefix + "GraphTextures." + std::to_string(i) + ".";
                    const auto &texture = config.shaderGraphTextures[i];
                    properties.push_back({key + "Name", PropertyType::String, texture.name});
                    properties.push_back({key + "Path", PropertyType::String, texture.reference});
                    properties.push_back({key + "Nearest", PropertyType::Bool, texture.nearest ? "true" : "false"});
                    properties.push_back({key + "Clamp", PropertyType::Bool, texture.clamp ? "true" : "false"});
                }
            }
            properties.push_back({prefix + "SurfaceType", PropertyType::String, ToString(config.surfaceType)});
            properties.push_back({prefix + "AlphaMode", PropertyType::String, config.alphaMode == render::AlphaMode::Blend ? "Blend" : config.alphaMode == render::AlphaMode::Mask ? "Mask" : "Opaque"});
            properties.push_back({prefix + "AlphaCutoff", PropertyType::Float, std::to_string(config.alphaCutoff)});
            properties.push_back({prefix + "CastsShadow", PropertyType::Bool, config.castsShadow ? "true" : "false"});
            properties.push_back({prefix + "TwoSided", PropertyType::Bool, config.twoSided ? "true" : "false"});
            if (config.seeThrough)
                properties.push_back({prefix + "SeeThrough", PropertyType::Bool, "true"});
            properties.push_back({prefix + "UvScale", PropertyType::String, SerializeVec2(config.uvScale)});
            properties.push_back({prefix + "Metallic", PropertyType::Float, std::to_string(config.metallic)});
            properties.push_back({prefix + "Roughness", PropertyType::Float, std::to_string(config.roughness)});
            properties.push_back({prefix + "EmissionPath", PropertyType::String, config.emissionTexture ? config.emissionTexture->GetFilePath() : std::string{}});
            properties.push_back({prefix + "EmissionChannelMask", PropertyType::Bool, config.emissionChannelMask ? "true" : "false"});
            const char *names[]{"EmissionRed", "EmissionGreen", "EmissionBlue"};
            for (int i=0;i<3;++i) properties.push_back({prefix + names[i], PropertyType::String, SerializeVec4(config.emissionChannels[i])});
            properties.push_back({prefix + "EmissionTexCoord", PropertyType::String, std::to_string(config.emissionTexCoord)});
            properties.push_back({prefix + "Emission", PropertyType::String, SerializeVec3(config.emission)});
            properties.push_back({prefix + "Subsurface", PropertyType::Float, std::to_string(config.subsurface)});
            properties.push_back({prefix + "SubsurfaceColor", PropertyType::String, SerializeVec3(config.subsurfaceColor)});
            properties.push_back({prefix + "SubsurfaceRadius", PropertyType::Float, std::to_string(config.subsurfaceRadius)});
            properties.push_back({prefix + "DiffuseTransmission", PropertyType::Float, std::to_string(config.diffuseTransmission)});
            properties.push_back({prefix + "DiffuseTransmissionColor", PropertyType::String, SerializeVec3(config.diffuseTransmissionColor)});
            properties.push_back({prefix + "DiffuseTransmissionAlbedoTint", PropertyType::Float, std::to_string(config.diffuseTransmissionAlbedoTint)});
            properties.push_back({prefix + "Transmission", PropertyType::Float, std::to_string(config.transmission)});
            properties.push_back({prefix + "Ior", PropertyType::Float, std::to_string(config.ior)});
            properties.push_back({prefix + "Thickness", PropertyType::Float, std::to_string(config.thickness)});
            properties.push_back({prefix + "AttenuationColor", PropertyType::String, SerializeVec3(config.attenuationColor)});
            properties.push_back({prefix + "AttenuationDistance", PropertyType::Float, std::to_string(config.attenuationDistance)});
            properties.push_back({prefix + "FlipNormalY", PropertyType::Bool, config.flipNormalY ? "true" : "false"});
        }

        std::size_t ParseMaterialIndex(std::string_view value, std::size_t maximum)
        {
            std::size_t parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || parsed > maximum)
                throw std::invalid_argument("Invalid inline material index or count.");
            return parsed;
        }

        void DeserializeInlineMaterialField(SerializedMaterialData &serializedMaterial, const std::string &fieldName, const std::string &value)
        {
            if (fieldName != "MaterialAsset") serializedMaterial.hasInlineProperties = true;
            if (fieldName == "MaterialAsset")
            {
                serializedMaterial.materialAsset = value;
            }
            else if (fieldName == "InlineMaterialVersion")
            {
                if (value != "2" || serializedMaterial.hasExtendedVersion) throw std::invalid_argument("Unsupported or duplicate inline material version.");
                serializedMaterial.hasExtendedVersion=true;
            }
            else if (fieldName == "AlbedoPath")
            {
                serializedMaterial.albedoPath = value;
            }
            else if (bool channel = false; const auto *slot = FindInlineTextureSlot(fieldName, channel))
            {
                const auto index = static_cast<std::size_t>(slot->slot);
                if (channel) serializedMaterial.slotChannels[index] = static_cast<render::TextureChannel>(ParseMaterialIndex(value, 3));
                else serializedMaterial.slotPaths[index] = value;
            }
            else if (fieldName == "ShaderGraphPath") serializedMaterial.shaderGraphPath = value;
            else if (fieldName == "GraphVariableCount") serializedMaterial.graphVariableCount = ParseMaterialIndex(value, 4096);
            else if (fieldName == "GraphTextureCount") serializedMaterial.graphTextureCount = ParseMaterialIndex(value, 4096);
            else if (fieldName.starts_with("GraphVariables.") || fieldName.starts_with("GraphTextures."))
            {
                const bool variable = fieldName.starts_with("GraphVariables.");
                const auto group = variable ? std::string_view("GraphVariables.") : std::string_view("GraphTextures.");
                const auto remaining = std::string_view(fieldName).substr(group.size());
                const auto separator = remaining.find('.');
                if (separator == std::string_view::npos) throw std::invalid_argument("Malformed inline graph property.");
                const auto index = ParseMaterialIndex(remaining.substr(0, separator), 4095);
                const auto field = remaining.substr(separator + 1);
                if (variable)
                {
                    auto &entry = serializedMaterial.graphVariables[index];
                    if (field == "Name") entry.name = value;
                    else if (field == "Type") entry.type = static_cast<render::ShaderGraphValueType>(ParseMaterialIndex(value, 3));
                    else if (field == "Value") entry.value = ParseVec4(value);
                    else throw std::invalid_argument("Unsupported inline graph variable field.");
                }
                else
                {
                    auto &entry = serializedMaterial.graphTextures[index];
                    if (field == "Name") entry.name = value;
                    else if (field == "Path") entry.reference = value;
                    else if (field == "Nearest") entry.nearest = value == "true" || value == "1";
                    else if (field == "Clamp") entry.clamp = value == "true" || value == "1";
                    else throw std::invalid_argument("Unsupported inline graph texture field.");
                }
            }
            else if (fieldName == "Color")
            {
                serializedMaterial.color = ParseVec4(value);
            }
            else if (fieldName == "SurfaceType")
            {
                serializedMaterial.surfaceType = ParseSurfaceType(value);
            }
            else if (fieldName == "AlphaMode")
            {
                serializedMaterial.alphaMode = value == "Blend" || value == "blend" || value == "2"
                                                   ? render::AlphaMode::Blend
                                                   : value == "Mask" || value == "mask" || value == "1"
                                                         ? render::AlphaMode::Mask
                                                         : render::AlphaMode::Opaque;
            }
            else if (fieldName == "AlphaCutoff")
            {
                serializedMaterial.alphaCutoff = std::stof(value);
            }
            else if (fieldName == "CastsShadow")
            {
                serializedMaterial.castsShadow = (value == "true" || value == "1");
            }
            else if (fieldName == "TwoSided")
            {
                serializedMaterial.twoSided = (value == "true" || value == "1");
            }
            else if (fieldName == "SeeThrough")
            {
                serializedMaterial.seeThrough = (value == "true" || value == "1");
            }
            else if (fieldName == "UvScale")
            {
                serializedMaterial.uvScale = ParseVec2(value);
            }
            else if (fieldName == "Metallic")
            {
                serializedMaterial.metallic = std::stof(value);
            }
            else if (fieldName == "Roughness")
            {
                serializedMaterial.roughness = std::stof(value);
            }
            else if (fieldName == "EmissionPath")
                serializedMaterial.emissionPath = value;
            else if (fieldName == "EmissionChannelMask")
                serializedMaterial.emissionChannelMask = value == "true" || value == "1";
            else if (fieldName == "EmissionRed" || fieldName == "EmissionGreen" || fieldName == "EmissionBlue")
                serializedMaterial.emissionChannels[fieldName == "EmissionRed" ? 0 : fieldName == "EmissionGreen" ? 1 : 2] = glm::max(ParseVec4(value), glm::vec4(0));
            else if (fieldName == "EmissionTexCoord")
                serializedMaterial.emissionTexCoord = value == "1" ? 1 : 0;
            else if (fieldName == "Emission")
            {
                serializedMaterial.emission = ParseVec3(value);
            }
            else if (fieldName == "OcclusionStrength")
                serializedMaterial.occlusionStrength = std::clamp(std::stof(value), 0.0f, 1.0f);
            else if (fieldName == "ClearCoat")
                serializedMaterial.clearCoat = std::clamp(std::stof(value), 0.0f, 1.0f);
            else if (fieldName == "ClearCoatRoughness")
                serializedMaterial.clearCoatRoughness = std::clamp(std::stof(value), 0.0f, 1.0f);
            else if (fieldName == "Anisotropy")
                serializedMaterial.anisotropy = std::clamp(std::stof(value), 0.0f, 1.0f);
            else if (fieldName == "AnisotropyRotation")
                serializedMaterial.anisotropyRotation = std::stof(value);
            else if (fieldName == "SheenColor")
                serializedMaterial.sheenColor = glm::clamp(ParseVec3(value), glm::vec3(0.0f), glm::vec3(1.0f));
            else if (fieldName == "SheenRoughness")
                serializedMaterial.sheenRoughness = std::clamp(std::stof(value), 0.0f, 1.0f);
            else if (fieldName == "Subsurface")
            {
                serializedMaterial.subsurface = std::stof(value);
            }
            else if (fieldName == "SubsurfaceColor")
            {
                serializedMaterial.subsurfaceColor = ParseVec3(value);
            }
            else if (fieldName == "SubsurfaceRadius")
            {
                serializedMaterial.subsurfaceRadius = std::stof(value);
            }
            else if (fieldName == "DiffuseTransmission")
            {
                serializedMaterial.diffuseTransmission = std::stof(value);
            }
            else if (fieldName == "DiffuseTransmissionColor")
            {
                serializedMaterial.diffuseTransmissionColor = ParseVec3(value);
            }
            else if (fieldName == "DiffuseTransmissionAlbedoTint")
            {
                serializedMaterial.diffuseTransmissionAlbedoTint = std::stof(value);
            }
            else if (fieldName == "Transmission")
            {
                serializedMaterial.transmission = std::stof(value);
            }
            else if (fieldName == "Ior")
            {
                serializedMaterial.ior = std::stof(value);
            }
            else if (fieldName == "Thickness")
            {
                serializedMaterial.thickness = std::stof(value);
            }
            else if (fieldName == "AttenuationColor")
            {
                serializedMaterial.attenuationColor = ParseVec3(value);
            }
            else if (fieldName == "AttenuationDistance")
            {
                serializedMaterial.attenuationDistance = std::stof(value);
            }
            else if (fieldName == "FlipNormalY")
            {
                serializedMaterial.flipNormalY = (value == "true");
            }
        }

        void ApplySerializedMaterialData(render::Material &material, const SerializedMaterialData &serializedMaterial, assets::AssetManager &manager)
        {
            if (serializedMaterial.albedoPath.has_value())
            {
                const auto resolvedPath = manager.ResolveAssetPath(*serializedMaterial.albedoPath);
                material.SetAlbedoTexture(serializedMaterial.albedoPath->empty()
                                              ? nullptr
                                              : manager.LoadTexture(resolvedPath.c_str(), render::TextureColorSpace::SRGB));
            }
            const auto texture = [&](const std::optional<std::string> &reference)
            {
                if (!reference || reference->empty()) return static_cast<render::Texture *>(nullptr);
                const auto path = manager.ResolveAssetPath(*reference);
                return manager.LoadTexture(path.c_str(), render::TextureColorSpace::Linear);
            };
            if (serializedMaterial.HasSlotFields())
            {
                auto config = material.ReadConfig();
                for (const auto &slot : render::MaterialTextureSlots())
                {
                    const auto index = static_cast<std::size_t>(slot.slot);
                    if (serializedMaterial.slotPaths[index]) config.*slot.texture = texture(serializedMaterial.slotPaths[index]);
                    if (serializedMaterial.slotChannels[index]) config.*slot.channel = *serializedMaterial.slotChannels[index];
                }
                material.SetConfig(std::move(config));
            }
            if (serializedMaterial.color.has_value())
            {
                material.SetColor(*serializedMaterial.color);
            }
            if (serializedMaterial.surfaceType.has_value())
            {
                material.SetSurfaceType(*serializedMaterial.surfaceType);
            }
            if (serializedMaterial.alphaMode.has_value())
            {
                material.SetAlphaMode(*serializedMaterial.alphaMode);
            }
            if (serializedMaterial.alphaCutoff.has_value())
            {
                material.SetAlphaCutoff(*serializedMaterial.alphaCutoff);
            }
            if (serializedMaterial.castsShadow.has_value())
            {
                material.SetCastsShadow(*serializedMaterial.castsShadow);
            }
            if (serializedMaterial.twoSided.has_value())
            {
                material.SetTwoSided(*serializedMaterial.twoSided);
            }
            if (serializedMaterial.seeThrough.has_value())
            {
                material.SetSeeThrough(*serializedMaterial.seeThrough);
            }
            if (serializedMaterial.uvScale.has_value())
            {
                material.SetUvScale(*serializedMaterial.uvScale);
            }
            if (serializedMaterial.metallic.has_value())
            {
                material.SetMetallic(*serializedMaterial.metallic);
            }
            if (serializedMaterial.roughness.has_value())
            {
                material.SetRoughness(*serializedMaterial.roughness);
            }
            if (serializedMaterial.emissionChannelMask.has_value()) material.GetConfig().emissionChannelMask = *serializedMaterial.emissionChannelMask;
            for (int i=0;i<3;++i) if (serializedMaterial.emissionChannels[i].has_value()) material.GetConfig().emissionChannels[i] = *serializedMaterial.emissionChannels[i];
            if (serializedMaterial.emissionPath.has_value())
            {
                const auto path = manager.ResolveAssetPath(*serializedMaterial.emissionPath);
                material.SetEmissionTexture(serializedMaterial.emissionPath->empty() ? nullptr : manager.LoadTexture(path.c_str(), material.ReadConfig().emissionChannelMask ? render::TextureColorSpace::Linear : render::TextureColorSpace::SRGB));
            }
            if (serializedMaterial.emissionTexCoord.has_value())
                material.SetEmissionTexCoord(*serializedMaterial.emissionTexCoord);
            if (serializedMaterial.emission.has_value())
            {
                material.SetEmission(*serializedMaterial.emission);
            }
            if (serializedMaterial.occlusionStrength.has_value())
                material.SetOcclusionStrength(*serializedMaterial.occlusionStrength);
            if (serializedMaterial.clearCoat) material.SetClearCoat(*serializedMaterial.clearCoat);
            if (serializedMaterial.clearCoatRoughness) material.SetClearCoatRoughness(*serializedMaterial.clearCoatRoughness);
            if (serializedMaterial.anisotropy) material.SetAnisotropy(*serializedMaterial.anisotropy);
            if (serializedMaterial.anisotropyRotation) material.SetAnisotropyRotation(*serializedMaterial.anisotropyRotation);
            if (serializedMaterial.sheenColor) material.SetSheenColor(*serializedMaterial.sheenColor);
            if (serializedMaterial.sheenRoughness) material.SetSheenRoughness(*serializedMaterial.sheenRoughness);
            if (serializedMaterial.subsurface.has_value())
            {
                material.SetSubsurface(*serializedMaterial.subsurface);
            }
            if (serializedMaterial.subsurfaceColor.has_value())
            {
                material.SetSubsurfaceColor(*serializedMaterial.subsurfaceColor);
            }
            if (serializedMaterial.subsurfaceRadius.has_value())
            {
                material.SetSubsurfaceRadius(*serializedMaterial.subsurfaceRadius);
            }
            if (serializedMaterial.diffuseTransmission) material.SetDiffuseTransmission(*serializedMaterial.diffuseTransmission);
            if (serializedMaterial.diffuseTransmissionColor) material.SetDiffuseTransmissionColor(*serializedMaterial.diffuseTransmissionColor);
            if (serializedMaterial.diffuseTransmissionAlbedoTint) material.SetDiffuseTransmissionAlbedoTint(*serializedMaterial.diffuseTransmissionAlbedoTint);
            if (serializedMaterial.transmission.has_value())
            {
                material.SetTransmission(*serializedMaterial.transmission);
            }
            if (serializedMaterial.ior.has_value())
            {
                material.SetIor(*serializedMaterial.ior);
            }
            if (serializedMaterial.thickness.has_value())
            {
                material.SetThickness(*serializedMaterial.thickness);
            }
            if (serializedMaterial.attenuationColor.has_value())
            {
                material.SetAttenuationColor(*serializedMaterial.attenuationColor);
            }
            if (serializedMaterial.attenuationDistance.has_value())
            {
                material.SetAttenuationDistance(*serializedMaterial.attenuationDistance);
            }
            if (serializedMaterial.flipNormalY.has_value())
            {
                material.SetFlipNormalY(*serializedMaterial.flipNormalY);
            }
            if (serializedMaterial.shaderGraphPath || serializedMaterial.graphVariableCount || serializedMaterial.graphTextureCount ||
                !serializedMaterial.graphVariables.empty() || !serializedMaterial.graphTextures.empty())
            {
                auto config = material.ReadConfig();
                if (serializedMaterial.shaderGraphPath) config.shaderGraphReference = *serializedMaterial.shaderGraphPath;
                const auto replace = [](const auto &count, const auto &values, auto &destination)
                {
                    if (!count) { if (!values.empty()) throw std::invalid_argument("Inline graph parameters have no count."); return; }
                    if (values.size() != *count) throw std::invalid_argument("Incomplete inline graph parameters.");
                    destination.clear(); destination.reserve(*count);
                    std::unordered_set<std::string> names;
                    for (std::size_t i = 0; i < *count; ++i)
                    {
                        const auto found = values.find(i);
                        if (found == values.end() || found->second.name.empty() || !names.insert(found->second.name).second)
                            throw std::invalid_argument("Invalid or duplicate inline graph parameter.");
                        destination.push_back(found->second);
                    }
                };
                replace(serializedMaterial.graphVariableCount, serializedMaterial.graphVariables, config.shaderGraphVariables);
                replace(serializedMaterial.graphTextureCount, serializedMaterial.graphTextures, config.shaderGraphTextures);
                std::string error;
                if (!manager.ResolveMaterialShaderGraph(config, &error)) throw std::invalid_argument(error);
                material.SetConfig(std::move(config));
            }
        }
    }

    void MeshComponent::SetMesh(render::Mesh *mesh)
    {
        if (m_mesh == mesh)
        {
            return;
        }

        m_mesh = mesh;
        m_previousSubmeshModels.clear();
        RefreshMeshDerivedState();
        MarkRenderCommandsDirty();

        if (auto *owner = GetOwner())
        {
            if (auto *scene = owner->GetScene())
            {
                scene->MarkShadowLightsDirty();
            }
        }
    }

    void MeshComponent::SetWind(const render::FoliageWindResponse &wind)
    {
        const auto sanitized = wind.Sanitized();
        if (sanitized == m_wind) return;
        m_wind = sanitized;
        MarkRenderCommandsDirty();
    }

    void MeshComponent::MarkRenderCommandsDirty()
    {
        if (auto *owner = GetOwner(); owner && owner->GetScene()) owner->GetScene()->QueueMeshRenderUpdate(this);
        m_renderCommandCacheDirty = true;
        m_hasCachedRenderCommandModel = false;
        m_cachedRenderCommands.clear();
    }

    void MeshComponent::RefreshMeshDerivedState()
    {
        m_hasAnimatedNodeSubmeshes = false;
        if (!m_mesh)
        {
            return;
        }

        for (size_t submeshIndex = 0; submeshIndex < m_mesh->GetSubmeshCount(); ++submeshIndex)
        {
            if (m_mesh->GetSubmesh(submeshIndex).animatedNodeIndex >= 0)
            {
                m_hasAnimatedNodeSubmeshes = true;
                break;
            }
        }
    }

    void MeshComponent::UpdateCachedPreviousModels()
    {
        for (auto &command : m_cachedRenderCommands)
        {
            if (command.previousModel != command.model)
            {
                command.sourceRevision = ++m_renderSourceRevision;
                if (auto *owner = GetOwner(); owner && owner->GetScene()) owner->GetScene()->QueueMeshRenderUpdate(this);
            }
            command.previousModel = command.model;
            command.previousWorldBounds = command.worldBounds;
        }
    }

    render::Material *MeshComponent::CloneInstanceMaterial(render::Material *source)
    {
        if (!m_privateResources) return source ? new render::Material(source->ReadConfig()) : new render::Material();
        // A replaced inline clone can still be borrowed by retained commands.
        // Keep the exact reader supplying its textures/shaders until it dies.
        auto material = std::shared_ptr<render::Material>(
            source ? new render::Material(source->ReadConfig()) : new render::Material(),
            [resources = m_privateResources](render::Material *value) mutable { delete value; resources.reset(); });
        auto *result = material.get();
        m_privateResources->RegisterInstanceMaterial(material);
        m_privateMaterials.push_back(std::move(material));
        return result;
    }

    render::Material *MeshComponent::CreateUniqueMaterialForMaterialSlot(size_t materialSlotIndex)
    {
        auto *sourceMaterial = GetMaterialForMaterialSlot(materialSlotIndex);
        auto *uniqueMaterial = CloneInstanceMaterial(sourceMaterial);
        SetMaterialForMaterialSlot(materialSlotIndex, uniqueMaterial);
        SetMaterialAssetForMaterialSlot(materialSlotIndex, {});
        return uniqueMaterial;
    }

    std::vector<render::Material *> MeshComponent::GetDrawnMaterials(bool makeInstanceOwned)
    {
        std::vector<render::Material *> drawn;
        const auto addUnique = [&drawn](render::Material *material)
        {
            if (material && std::find(drawn.begin(), drawn.end(), material) == drawn.end())
                drawn.push_back(material);
        };

        const size_t meshSubmeshCount = m_mesh ? std::max<size_t>(m_mesh->GetSubmeshCount(), 1) : 1;
        const size_t submeshBegin = m_submeshIndex >= 0 ? static_cast<size_t>(m_submeshIndex) : 0;
        const size_t submeshEnd = m_submeshIndex >= 0
                                      ? std::min(submeshBegin + static_cast<size_t>(std::max(1, m_submeshCount)), meshSubmeshCount)
                                      : meshSubmeshCount;
        // Slots already made instance-owned in this call: two submeshes sharing a slot share its copy.
        std::vector<size_t> ownedSlots;
        for (size_t submeshIndex = submeshBegin; submeshIndex < submeshEnd; ++submeshIndex)
        {
            if (HasMaterialOverrideForSubmesh(submeshIndex))
            {
                if (makeInstanceOwned && !GetMaterialAssetForSubmesh(submeshIndex).empty())
                    CreateUniqueMaterialForSubmesh(submeshIndex);
                addUnique(GetMaterialForSubmesh(submeshIndex));
                continue;
            }

            const size_t slot = m_mesh && submeshIndex < m_mesh->GetSubmeshCount() ? m_mesh->GetSubmesh(submeshIndex).materialIndex : 0;
            if (makeInstanceOwned && std::find(ownedSlots.begin(), ownedSlots.end(), slot) == ownedSlots.end())
            {
                if (!GetMaterialForMaterialSlot(slot) || !GetMaterialAssetForMaterialSlot(slot).empty())
                    CreateUniqueMaterialForMaterialSlot(slot);
                ownedSlots.push_back(slot);
            }
            addUnique(GetMaterialForMaterialSlot(slot));
        }
        return drawn;
    }

    const std::string &MeshComponent::GetMaterialAssetForMaterialSlot(size_t materialSlotIndex) const
    {
        if (m_privateResources && materialSlotIndex < m_materialAssetReferences.size())
            return m_materialAssetReferences[materialSlotIndex];
        if (materialSlotIndex < m_materialAssetReferences.size() &&
            !m_materialAssetReferences[materialSlotIndex].empty())
        {
            return m_materialAssetReferences[materialSlotIndex];
        }

        if (m_submeshIndex >= 0 && !m_sourceMeshPath.empty())
        {
            const auto &defaults = ResourceManager().GetMeshAssetMaterialReferences(m_sourceMeshPath);
            if (materialSlotIndex < defaults.size())
            {
                return defaults[materialSlotIndex];
            }
        }

        static const std::string empty;
        return empty;
    }

    render::Material *MeshComponent::CreateUniqueMaterialForSubmesh(size_t submeshIndex)
    {
        auto *sourceMaterial = GetMaterialForSubmesh(submeshIndex);
        auto *uniqueMaterial = CloneInstanceMaterial(sourceMaterial);
        SetMaterialForSubmesh(submeshIndex, uniqueMaterial);
        SetMaterialAssetForSubmesh(submeshIndex, {});
        return uniqueMaterial;
    }

    bool MeshComponent::RefreshMaterialAsset(const std::string &materialAssetReference, render::Material *material)
    {
        if (materialAssetReference.empty() || !material)
        {
            return false;
        }

        bool changed = false;
        for (std::size_t slotIndex = 0; slotIndex < m_materialAssetReferences.size(); ++slotIndex)
        {
            if (m_materialAssetReferences[slotIndex] == materialAssetReference)
            {
                if (slotIndex >= m_materials.size())
                    m_materials.resize(slotIndex + 1, nullptr);
                m_materials[slotIndex] = material;
                if (slotIndex == 0 || !m_material)
                    m_material = material;
                changed = true;
            }
        }

        for (std::size_t submeshIndex = 0; submeshIndex < m_submeshMaterialAssetReferences.size(); ++submeshIndex)
        {
            if (m_submeshMaterialAssetReferences[submeshIndex] == materialAssetReference)
            {
                if (submeshIndex >= m_submeshMaterials.size())
                    m_submeshMaterials.resize(submeshIndex + 1, nullptr);
                m_submeshMaterials[submeshIndex] = material;
                changed = true;
            }
        }

        // Compact imported children do not retain a private copy of the model's
        // material-reference table. Resolve their one inherited slot on demand.
        if (m_submeshIndex >= 0 && m_mesh && static_cast<std::size_t>(m_submeshIndex) < m_mesh->GetSubmeshCount())
        {
            const std::size_t slotIndex = m_mesh->GetSubmesh(static_cast<std::size_t>(m_submeshIndex)).materialIndex;
            if (GetMaterialAssetForMaterialSlot(slotIndex) == materialAssetReference)
            {
                if (m_materials.empty())
                    m_materials.push_back(material);
                else
                    m_materials[0] = material;
                m_material = material;
                changed = true;
            }
        }

        if (changed)
        {
            MarkRenderCommandsDirty();
        }
        return changed;
    }

    bool MeshComponent::RemapMaterialAsset(const std::string &oldMaterialAssetReference,
                                           const std::string &newMaterialAssetReference,
                                           render::Material *material)
    {
        bool changed = false;
        for (std::size_t slotIndex = 0; slotIndex < m_materialAssetReferences.size(); ++slotIndex)
        {
            if (m_materialAssetReferences[slotIndex] == oldMaterialAssetReference)
            {
                m_materialAssetReferences[slotIndex] = newMaterialAssetReference;
                if (material)
                {
                    if (slotIndex >= m_materials.size()) m_materials.resize(slotIndex + 1, nullptr);
                    m_materials[slotIndex] = material;
                    if (slotIndex == 0 || !m_material) m_material = material;
                }
                changed = true;
            }
        }
        for (std::size_t submeshIndex = 0; submeshIndex < m_submeshMaterialAssetReferences.size(); ++submeshIndex)
        {
            if (m_submeshMaterialAssetReferences[submeshIndex] == oldMaterialAssetReference)
            {
                m_submeshMaterialAssetReferences[submeshIndex] = newMaterialAssetReference;
                if (material)
                {
                    if (submeshIndex >= m_submeshMaterials.size()) m_submeshMaterials.resize(submeshIndex + 1, nullptr);
                    m_submeshMaterials[submeshIndex] = material;
                }
                changed = true;
            }
        }

        // The generated mesh binding has already been updated by the extractor,
        // so this also catches compact isolated children without local slot arrays.
        if (RefreshMaterialAsset(newMaterialAssetReference, material))
            changed = true;
        if (changed) MarkRenderCommandsDirty();
        return changed;
    }

    Entity *MeshComponent::CreateSkeletonAttachmentEntity(std::size_t jointIndex)
    {
        auto *owner = GetOwner();
        auto *scene = owner ? owner->GetScene() : nullptr;
        if (!owner || !scene || !m_mesh || !m_mesh->HasSkeleton())
        {
            return nullptr;
        }

        const auto &skeleton = m_mesh->GetSkeleton();
        if (jointIndex >= skeleton.joints.size())
        {
            return nullptr;
        }

        for (auto *child : owner->GetChildren())
        {
            const auto *attachment = child ? child->GetComponent<SkeletonAttachmentComponent>() : nullptr;
            if (attachment && attachment->GetTargetNodeIndex() == skeleton.joints[jointIndex].nodeIndex)
            {
                return child;
            }
        }

        const auto &joint = skeleton.joints[jointIndex];
        auto child = std::make_unique<Entity>(EntityConfig{
            .name = BuildSkeletonAttachmentEntityName(joint, jointIndex),
            .tags = {"SkeletonAttachment"},
        });
        auto *attachment = child->CreateComponent<SkeletonAttachmentComponent>(joint.nodeIndex, joint.name);
        attachment->BindSource(this, static_cast<int>(jointIndex));
        return scene->AddEntity(std::move(child), owner);
    }

    std::size_t MeshComponent::CompactSkeletonAttachmentEntities()
    {
        auto *owner = GetOwner();
        auto *scene = owner ? owner->GetScene() : nullptr;
        if (!owner || !scene)
        {
            return 0;
        }

        std::vector<Entity *> attachments;
        const auto collectAttachments = [&](Entity *entity, const auto &self) -> void
        {
            if (!entity || !entity->GetComponent<SkeletonAttachmentComponent>())
            {
                return;
            }
            attachments.push_back(entity);
            const auto children = entity->GetChildren();
            for (auto *child : children)
            {
                if (child && child->GetComponent<SkeletonAttachmentComponent>())
                {
                    self(child, self);
                }
            }
        };
        const auto ownerChildren = owner->GetChildren();
        for (auto *child : ownerChildren)
        {
            collectAttachments(child, collectAttachments);
        }

        std::vector<Entity *> retained;
        for (auto *attachmentEntity : attachments)
        {
            const bool hasGameplayChild = std::any_of(
                attachmentEntity->GetChildren().begin(), attachmentEntity->GetChildren().end(),
                [](const Entity *child)
                {
                    return child && !child->GetComponent<SkeletonAttachmentComponent>();
                });
            if (hasGameplayChild)
            {
                retained.push_back(attachmentEntity);
            }
        }

        // A retained attachment evaluates its full mesh-space joint transform,
        // so it does not need the materialized chain of ancestor bone entities.
        for (auto *attachmentEntity : retained)
        {
            attachmentEntity->SetParent(owner);
        }

        const std::unordered_set<Entity *> retainedSet(retained.begin(), retained.end());
        std::vector<Entity *> removableRoots;
        for (auto *attachmentEntity : attachments)
        {
            if (retainedSet.contains(attachmentEntity))
            {
                continue;
            }
            auto *parent = attachmentEntity->GetParent();
            if (!parent || !parent->GetComponent<SkeletonAttachmentComponent>() || retainedSet.contains(parent))
            {
                removableRoots.push_back(attachmentEntity);
            }
        }
        for (auto *root : removableRoots)
        {
            scene->RemoveEntity(root);
        }
        return attachments.size() - retained.size();
    }

    std::size_t MeshComponent::SerializedMaterialSlotCount() const
    {
        // An isolated submesh entity inherits the model asset's material table.
        // Its editable per-part material belongs in SubmeshOverrides, not in a
        // private copy of every model material slot.
        return m_submeshIndex >= 0 && !m_privateResources ? 0 : m_materials.size();
    }

    bool MeshComponent::IsMaterialSlotAssetBacked(std::size_t materialSlotIndex, const render::Material *material) const
    {
        const auto &reference = GetMaterialAssetForMaterialSlot(materialSlotIndex);
        return !reference.empty() && ResourceManager().FindLoadedMaterialAsset(reference) == material;
    }

    bool MeshComponent::HasInlineMaterialVersion() const
    {
        if (ResourceManager().GetAssetPipelineVersion() < 5) return false;
        for (std::size_t slot = 0; slot < SerializedMaterialSlotCount(); ++slot)
            if (const auto *material = GetMaterialForMaterialSlot(slot); material && !IsMaterialSlotAssetBacked(slot, material))
                return true;
        for (std::size_t submesh = 0; submesh < m_submeshMaterials.size(); ++submesh)
            if (m_submeshMaterials[submesh] && GetMaterialAssetForSubmesh(submesh).empty())
                return true;
        return false;
    }

    std::vector<Property> MeshComponent::SerializeForInspector() const
    {
        // The wind settings show even while off, so the inspector can turn them on.
        auto properties = Serialize();
        if (!m_wind.enabled)
            AppendWindProperties(properties, m_wind);
        return properties;
    }

    std::vector<Property> MeshComponent::Serialize() const
    {
        std::vector<Property> properties{
            {"Static", PropertyType::Bool, m_isStatic ? "true" : "false"},
            {"Visible", PropertyType::Bool, m_visible ? "true" : "false"},
            {"SubmeshIndex", PropertyType::Int, std::to_string(m_submeshIndex)},
            {"SubmeshCount", PropertyType::Int, std::to_string(m_submeshCount)},
            {"ModelAssetId", PropertyType::String, m_modelAssetId},
            {"ModelObjectId", PropertyType::String, std::to_string(m_modelObjectId)},
            {"MeshAssetReference", PropertyType::String, m_sourceMeshPath},
            {"UseGeneratedLods", PropertyType::Bool, m_useGeneratedLods ? "true" : "false"},
            {"MinShadowLod", PropertyType::Int, std::to_string(m_minShadowLod)},
            {"Cast Shadows", PropertyType::Bool, m_castShadows ? "true" : "false"},
            {"Draw Distance", PropertyType::Float, std::to_string(m_drawDistance)},
            {"Shadow Distance", PropertyType::Float, std::to_string(m_shadowDistance)},
            {"MeshPositionOffset", PropertyType::Vec3, SerializeVec3(m_meshPositionOffset)},
            {"PivotOffset", PropertyType::Vec3, SerializeVec3(m_pivotOffset)},
            {"MeshRotationOffset", PropertyType::Vec3, SerializeVec3(m_meshRotationOffset)},
        };
        // Written only when set, so scenes without it are unchanged.
        if (m_generateLightmapUvs)
            properties.push_back({"GenerateLightmapUvs", PropertyType::Bool, "true"});
        if (m_lightmapScale != 1.0f)
            properties.push_back({"Lightmap Scale", PropertyType::Float, std::to_string(m_lightmapScale)});
        if (m_lightChannels != 1)
            properties.push_back({"Light Channels", PropertyType::Int, std::to_string(m_lightChannels)});
        if (!m_receivesDecals)
            properties.push_back({"Receive Decals", PropertyType::Bool, "false"});
        // Written only when set, so ordinary meshes serialize as before.
        if (!m_cameraHiddenJoints.empty())
            properties.push_back({"Camera Hidden Joints", PropertyType::String, CameraTagFilter::FormatTagList(m_cameraHiddenJoints)});
        if (m_followParentSkeleton)
            properties.push_back({"Follow Parent Skeleton", PropertyType::Bool, "true"});
        if (m_wind.enabled)
            AppendWindProperties(properties, m_wind);

        const auto *assetMaterialReferences = m_sourceMeshPath.empty()
                                                  ? nullptr
                                                  : &ResourceManager().GetMeshAssetMaterialReferences(m_sourceMeshPath);
        const size_t materialSlotCountToSerialize = SerializedMaterialSlotCount();
        for (size_t materialSlotIndex = 0; materialSlotIndex < materialSlotCountToSerialize; ++materialSlotIndex)
        {
            auto *material = GetMaterialForMaterialSlot(materialSlotIndex);
            if (!material)
            {
                continue;
            }

            const auto &config = material->ReadConfig();
            const std::string prefix = std::string(kMaterialSlotPrefix) + std::to_string(materialSlotIndex) + ".";
            const auto &materialAssetReference = GetMaterialAssetForMaterialSlot(materialSlotIndex);
            auto &assetManager = ResourceManager();
            if (IsMaterialSlotAssetBacked(materialSlotIndex, material))
            {
                // Mesh assets already own their default material table. Repeating that
                // table on every submesh entity made large imported hierarchies grow
                // quadratically. Only persist an actual per-component override.
                if (assetMaterialReferences && materialSlotIndex < assetMaterialReferences->size() &&
                    (materialAssetReference == (*assetMaterialReferences)[materialSlotIndex] ||
                     (!assetManager.ResolveAssetPath(materialAssetReference).empty() &&
                      assetManager.ResolveAssetPath(materialAssetReference) == assetManager.ResolveAssetPath((*assetMaterialReferences)[materialSlotIndex]))))
                {
                    continue;
                }
                properties.push_back({prefix + "MaterialAsset", PropertyType::String, materialAssetReference});
                continue;
            }
            SerializeInlineMaterialProperties(properties, prefix, config, ResourceManager().GetAssetPipelineVersion() >= 5);
        }

        for (size_t submeshIndex = 0; submeshIndex < m_submeshMaterials.size(); ++submeshIndex)
        {
            auto *material = m_submeshMaterials[submeshIndex];
            if (!material)
            {
                continue;
            }

            const auto &config = material->ReadConfig();
            const std::string prefix = std::string(kSubmeshOverridePrefix) + std::to_string(submeshIndex) + ".";
            const auto &materialAssetReference = GetMaterialAssetForSubmesh(submeshIndex);
            if (!materialAssetReference.empty())
            {
                properties.push_back({prefix + "MaterialAsset", PropertyType::String, materialAssetReference});
                continue;
            }
            SerializeInlineMaterialProperties(properties, prefix, config, ResourceManager().GetAssetPipelineVersion() >= 5);
        }

        const size_t submeshTransformCount = std::max(m_submeshPositionOffsets.size(), m_submeshRotationOffsets.size());
        for (size_t submeshIndex = 0; submeshIndex < submeshTransformCount; ++submeshIndex)
        {
            const glm::vec3 position = GetSubmeshPositionOffset(submeshIndex);
            const glm::vec3 rotation = GetSubmeshRotationOffset(submeshIndex);
            if (position == glm::vec3(0.0f) && rotation == glm::vec3(0.0f))
            {
                continue;
            }

            const std::string prefix = std::string(kSubmeshTransformPrefix) + std::to_string(submeshIndex) + ".";
            properties.push_back({prefix + "Position", PropertyType::Vec3, SerializeVec3(position)});
            properties.push_back({prefix + "Rotation", PropertyType::Vec3, SerializeVec3(rotation)});
        }

        return properties;
    }

    void MeshComponent::Deserialize(const std::vector<Property> &properties)
    { m_privateResources.reset(); DeserializeUsingAssets(properties, core::Engine::GetInstance().GetAssetManager(), true); }

    void MeshComponent::DeserializeWithAssetManager(const std::vector<Property> &properties, std::shared_ptr<assets::AssetManager> manager)
    {
        if (!manager) throw std::invalid_argument("Linked mesh requires a private asset reader.");
        m_privateResources = std::move(manager);
        DeserializeUsingAssets(properties, *m_privateResources, false);
    }

    assets::AssetManager &MeshComponent::ResourceManager() const
    { return m_privateResources ? *m_privateResources : core::Engine::GetInstance().GetAssetManager(); }

    void MeshComponent::DeserializeUsingAssets(const std::vector<Property> &properties, assets::AssetManager &manager, bool allowSourceImport)
    {
        std::map<size_t, SerializedMaterialData> serializedMaterials;
        std::map<size_t, SerializedMaterialData> serializedSubmeshMaterials;
        std::string sourceMeshPath;
        std::string modelAssetId;
        std::uint64_t modelObjectId = 0;
        bool useGeneratedLods = m_useGeneratedLods;
        std::vector<std::string> assetMaterialReferences;
        const std::vector<std::string> *serializedAssetMaterialReferences = nullptr;

        for (const auto &property : properties)
        {
            if (property.name == "Static")
            {
                m_isStatic = (property.value == "true");
            }
            else if (property.name == "Visible")
            {
                m_visible = (property.value == "true");
            }
            else if (property.name == "Camera Hidden Joints")
            {
                SetCameraHiddenJoints(CameraTagFilter::ParseTagList(property.value));
            }
            else if (property.name == "Follow Parent Skeleton")
            {
                SetFollowParentSkeleton(property.value == "true" || property.value == "1");
            }
            else if (property.name.starts_with("Wind"))
            {
                auto wind = m_wind;
                if (ReadWindProperty(property, wind)) SetWind(wind);
            }
            else if (property.name == "SubmeshIndex")
            {
                m_submeshIndex = std::stoi(property.value);
            }
            else if (property.name == "SubmeshCount")
            {
                m_submeshCount = std::max(1, std::stoi(property.value));
            }
            else if (property.name == "ModelAssetId")
            {
                modelAssetId = property.value;
            }
            else if (property.name == "ModelObjectId")
            {
                try { modelObjectId = std::stoull(property.value); } catch (...) { modelObjectId = 0; }
            }
            else if (property.name == "MeshAssetReference" || property.name == "SourceMeshPath")
            {
                sourceMeshPath = property.value;
                serializedAssetMaterialReferences = sourceMeshPath.empty()
                                                        ? nullptr
                                                        : &manager.GetMeshAssetMaterialReferences(sourceMeshPath);
            }
            else if (property.name == "GenerateLightmapUvs")
            {
                m_generateLightmapUvs = property.value == "true" || property.value == "1";
            }
            else if (property.name == "Lightmap Scale")
            {
                try { SetLightmapScale(std::stof(property.value)); } catch (...) { m_lightmapScale = 1.0f; }
            }
            else if (property.name == "UseGeneratedLods")
            {
                useGeneratedLods = property.value == "true" || property.value == "1";
            }
            else if (property.name == "MinShadowLod")
            {
                m_minShadowLod = std::clamp(std::stoi(property.value), 0, MaxMinShadowLod);
            }
            else if (property.name == "Receive Decals")
                SetReceivesDecals(property.value == "true" || property.value == "1");
            else if (property.name == "Light Channels")
            {
                try { SetLightChannels(std::uint8_t(std::clamp(std::stoi(property.value), 0, 255))); }
                catch (const std::exception &) {}
            }
            else if (property.name == "Cast Shadows")
            {
                SetCastShadows(property.value == "true" || property.value == "1");
            }
            else if (property.name == "Draw Distance")
            {
                try { SetDrawDistance(std::stof(property.value)); } catch (...) { SetDrawDistance(0.0f); }
            }
            else if (property.name == "Shadow Distance")
            {
                try { SetShadowDistance(std::stof(property.value)); } catch (...) { SetShadowDistance(0.0f); }
            }
            else if (property.name == "PivotOffset")
            {
                SetPivotOffset(ParseVec3(property.value, glm::vec3(0.0f)));
            }
            else if (property.name == "MeshPositionOffset")
            {
                m_meshPositionOffset = ParseVec3(property.value, glm::vec3(0.0f));
            }
            else if (property.name == "MeshRotationOffset")
            {
                m_meshRotationOffset = ParseVec3(property.value, glm::vec3(0.0f));
            }
            else if (property.name.rfind(kSubmeshTransformPrefix, 0) == 0)
            {
                const std::string remainder = property.name.substr(std::char_traits<char>::length(kSubmeshTransformPrefix));
                const auto separatorIndex = remainder.find('.');
                if (separatorIndex == std::string::npos)
                {
                    continue;
                }

                const size_t submeshIndex = static_cast<size_t>(std::stoull(remainder.substr(0, separatorIndex)));
                const std::string fieldName = remainder.substr(separatorIndex + 1);
                if (fieldName == "Position")
                {
                    if (m_submeshPositionOffsets.size() <= submeshIndex)
                        m_submeshPositionOffsets.resize(submeshIndex + 1, glm::vec3(0.0f));
                    m_submeshPositionOffsets[submeshIndex] = ParseVec3(property.value, glm::vec3(0.0f));
                }
                else if (fieldName == "Rotation")
                {
                    if (m_submeshRotationOffsets.size() <= submeshIndex)
                        m_submeshRotationOffsets.resize(submeshIndex + 1, glm::vec3(0.0f));
                    m_submeshRotationOffsets[submeshIndex] = ParseVec3(property.value, glm::vec3(0.0f));
                }
            }
            else if (property.name.rfind(kMaterialSlotPrefix, 0) == 0)
            {
                if (allowSourceImport && m_submeshIndex >= 0)
                {
                    // Legacy imported hierarchies duplicated the full model table
                    // into every isolated child. The asset reload below restores
                    // the shared defaults; real child edits use SubmeshOverrides.
                    continue;
                }
                const std::string remainder = property.name.substr(std::char_traits<char>::length(kMaterialSlotPrefix));
                const auto separatorIndex = remainder.find('.');
                if (separatorIndex == std::string::npos)
                {
                    continue;
                }

                const size_t materialSlotIndex = static_cast<size_t>(std::stoul(remainder.substr(0, separatorIndex)));
                const std::string fieldName = remainder.substr(separatorIndex + 1);
                if (fieldName == "MaterialAsset" && serializedAssetMaterialReferences)
                {
                    const auto &defaults = *serializedAssetMaterialReferences;
                    if (materialSlotIndex < defaults.size() && property.value == defaults[materialSlotIndex])
                    {
                        // Fast-path legacy expanded scenes: do not build thousands of
                        // map/string override records for inherited asset defaults.
                        continue;
                    }
                }
                auto &serializedMaterial = serializedMaterials[materialSlotIndex];
                DeserializeInlineMaterialField(serializedMaterial, fieldName, property.value);
            }
            else if (property.name.rfind(kSubmeshOverridePrefix, 0) == 0)
            {
                const std::string remainder = property.name.substr(std::char_traits<char>::length(kSubmeshOverridePrefix));
                const auto separatorIndex = remainder.find('.');
                if (separatorIndex == std::string::npos)
                {
                    continue;
                }

                const size_t submeshIndex = static_cast<size_t>(std::stoul(remainder.substr(0, separatorIndex)));
                const std::string fieldName = remainder.substr(separatorIndex + 1);
                auto &serializedMaterial = serializedSubmeshMaterials[submeshIndex];
                DeserializeInlineMaterialField(serializedMaterial, fieldName, property.value);
            }
        }

        if (!modelAssetId.empty())
        {
            const std::string resolvedModelObject = assets::Project::IsEngineAssetReference(modelAssetId)
                                                        ? modelAssetId
                                                        : manager.ResolveModelObject(modelAssetId, modelObjectId);
            if (!resolvedModelObject.empty())
            {
                sourceMeshPath = resolvedModelObject;
            }
        }

        // Built-in primitives and direct mesh assets have a mesh reference but
        // no imported model identity. Resolve that identity when present, then
        // load the effective reference independently of where it came from.
        const auto validateVersion = [&](const SerializedMaterialData &material)
        {
            if (manager.GetAssetPipelineVersion() < 5 && (material.hasExtendedVersion || material.HasSlotFields() || material.occlusionStrength || material.clearCoat ||
                material.clearCoatRoughness || material.sheenColor || material.sheenRoughness || material.shaderGraphPath ||
                material.graphVariableCount || material.graphTextureCount || !material.graphVariables.empty() || !material.graphTextures.empty()))
                throw std::invalid_argument("Complete inline material persistence requires project version 5.");
        };
        for (const auto &[index, material] : serializedMaterials) validateVersion(material);
        for (const auto &[index, material] : serializedSubmeshMaterials) validateVersion(material);

        if (!sourceMeshPath.empty())
        {
            auto &engine = core::Engine::GetInstance();
            if (auto *builtinMesh = manager.LoadMeshAsset(sourceMeshPath))
            {
                SetMesh(builtinMesh);
                const auto &materialReferences = manager.GetMeshAssetMaterialReferences(sourceMeshPath);
                assetMaterialReferences = materialReferences;
                std::vector<render::Material *> loadedMaterials;
                if (allowSourceImport && m_submeshIndex >= 0 && static_cast<std::size_t>(m_submeshIndex) < builtinMesh->GetSubmeshCount())
                {
                    const std::size_t materialSlot = builtinMesh->GetSubmesh(static_cast<std::size_t>(m_submeshIndex)).materialIndex;
                    if (materialSlot < materialReferences.size())
                    {
                        loadedMaterials.push_back(manager.LoadMaterialAsset(materialReferences[materialSlot]));
                    }
                }
                else
                {
                    loadedMaterials.reserve((std::max<std::size_t>)(materialReferences.size(), 1));
                    for (const auto &materialReference : materialReferences)
                    {
                        loadedMaterials.push_back(manager.LoadMaterialAsset(materialReference));
                    }
                }
                if (loadedMaterials.empty())
                    loadedMaterials.push_back(manager.LoadMaterialAsset(std::string(assets::Project::kBuiltinDefaultShadedMaterialReference)));
                SetMaterials(loadedMaterials);
                if (m_submeshIndex < 0 || !allowSourceImport)
                {
                    for (size_t materialSlotIndex = 0; materialSlotIndex < materialReferences.size(); ++materialSlotIndex)
                    {
                        SetMaterialAssetForMaterialSlot(materialSlotIndex, materialReferences[materialSlotIndex]);
                    }
                }
                m_sourceMeshPath = sourceMeshPath;
                m_modelAssetId = modelAssetId;
                m_modelObjectId = modelObjectId;
                m_useGeneratedLods = false;
            }
            else
            {
                if (!allowSourceImport) throw std::runtime_error("Accepted linked model mesh cannot be loaded from its private generation.");
                const std::string resolvedMeshPath = manager.ResolveMeshAssetSourcePath(sourceMeshPath);
                assetimport::MeshImportOptions importOptions;
                importOptions.generateLightmapUvs = m_generateLightmapUvs;
                // No path when the model has not been imported yet. (Making an empty path absolute throws on libstdc++.)
                decltype(engine.ImportMeshAsset(resolvedMeshPath, importOptions)) importedMeshAsset{};
                if (!resolvedMeshPath.empty())
                    importedMeshAsset = useGeneratedLods ? engine.GenerateMeshAssetLods(resolvedMeshPath, importOptions)
                                                         : engine.ImportMeshAsset(resolvedMeshPath, importOptions);
                if (importedMeshAsset.mesh)
                {
                    SetMesh(importedMeshAsset.mesh);
                    SetMaterials(importedMeshAsset.materials);
                    m_sourceMeshPath = sourceMeshPath;
                    m_modelAssetId = modelAssetId;
                    m_modelObjectId = modelObjectId;
                    m_useGeneratedLods = useGeneratedLods;
                    if (importedMeshAsset.animations && !importedMeshAsset.animations->empty())
                    {
                        if (auto *owner = GetOwner())
                        {
                            if (auto *animationComponent = owner->GetComponent<AnimationComponent>())
                            {
                                animationComponent->SetClipsFromImportedAnimations(*importedMeshAsset.animations);
                                animationComponent->SetSourceAnimationPath(sourceMeshPath);
                            }
                        }
                    }
                }
                else
                {
                    // Not loadable yet (a fresh checkout opens before its models are imported) or missing: keep what was
                    // asked for, so Scene::ApplyModelAssetGeneration can bind it later and saving does not erase it.
                    m_sourceMeshPath = sourceMeshPath;
                    m_modelAssetId = modelAssetId;
                    m_modelObjectId = modelObjectId;
                    m_useGeneratedLods = useGeneratedLods;
                }
            }
        }

        for (const auto &[materialSlotIndex, serializedMaterial] : serializedMaterials)
        {
            // Older scene files stored the complete asset material table on every
            // MeshComponent. Treat matching entries as inherited defaults so the
            // first subsequent save automatically migrates them to the compact form.
            if (serializedMaterial.materialAsset.has_value() && !serializedMaterial.hasInlineProperties &&
                materialSlotIndex < assetMaterialReferences.size() &&
                *serializedMaterial.materialAsset == assetMaterialReferences[materialSlotIndex])
            {
                continue;
            }

            render::Material *material = nullptr;

            if (serializedMaterial.materialAsset.has_value())
            {
                if (auto *materialAsset = manager.LoadMaterialAsset(*serializedMaterial.materialAsset))
                {
                    SetMaterialForMaterialSlot(materialSlotIndex, materialAsset);
                    SetMaterialAssetForMaterialSlot(materialSlotIndex, *serializedMaterial.materialAsset);
                    material = materialAsset;

                }
            }

            if (!material || (!allowSourceImport && serializedMaterial.hasInlineProperties))
                material = CreateUniqueMaterialForMaterialSlot(materialSlotIndex);
            if (!material) continue;
            ApplySerializedMaterialData(*material, serializedMaterial, manager);
        }

        for (const auto &[submeshIndex, serializedMaterial] : serializedSubmeshMaterials)
        {
            render::Material *material = nullptr;

            if (serializedMaterial.materialAsset.has_value())
            {
                if (auto *materialAsset = manager.LoadMaterialAsset(*serializedMaterial.materialAsset))
                {
                    SetMaterialForSubmesh(submeshIndex, materialAsset);
                    SetMaterialAssetForSubmesh(submeshIndex, *serializedMaterial.materialAsset);
                    material = materialAsset;
                }
            }

            if (!material || (!allowSourceImport && serializedMaterial.hasInlineProperties))
                material = CreateUniqueMaterialForSubmesh(submeshIndex);
            if (!material) continue;
            ApplySerializedMaterialData(*material, serializedMaterial, manager);
        }
    }

    bool MeshComponent::SetRuntimeGeometry(render::MeshData data)
    {
        return SetRuntimeGeometry(std::move(data), {});
    }

    void MeshComponent::ShareMaterialOwnership(const MeshComponent &source)
    {
        if (&source == this)
            return;
        if (!m_privateResources)
            m_privateResources = source.m_privateResources;
        m_privateMaterials.insert(m_privateMaterials.end(), source.m_privateMaterials.begin(), source.m_privateMaterials.end());
    }

    bool MeshComponent::SetRuntimeGeometry(render::MeshData data, std::vector<render::Submesh> submeshes)
    {
        if (!render::Mesh::IsValidTriangleList(data) || !render::Mesh::AreValidSubmeshes(submeshes, data.indices.size()))
            return false;
        if (!m_runtimeGeometryActive)
        {
            m_runtimeGeometrySource = m_mesh;
            m_runtimeGeometryActive = true;
        }
        if (data.indices.empty())
        {
            SetMesh(nullptr);
            return true;
        }
        // The mesh object lives as long as the component, so renderer caches
        // keyed by it only see content revisions, never a reused address.
        if (!m_runtimeGeometry)
        {
            render::MeshConfig config;
            config.data = std::move(data);
            config.submeshes = std::move(submeshes);
            m_runtimeGeometry.reset(render::Mesh::FromConfig(config));
        }
        else if (!m_runtimeGeometry->ReplaceGeometry(std::move(data), std::move(submeshes)))
        {
            return false;
        }
        SetSubmeshRange(-1, 1);
        if (m_mesh != m_runtimeGeometry.get()) SetMesh(m_runtimeGeometry.get());
        else
        {
            RefreshMeshDerivedState();
            MarkRenderCommandsDirty();
        }
        return true;
    }

    void MeshComponent::ClearRuntimeGeometry()
    {
        if (!m_runtimeGeometryActive) return;
        m_runtimeGeometryActive = false;
        SetMesh(m_runtimeGeometrySource);
        m_runtimeGeometrySource = nullptr;
    }

    void MeshComponent::Update(float deltaTime)
    {
        (void)deltaTime;
    }

    MeshComponent *MeshComponent::FindMeshOffsetSource() const
    {
        if (m_submeshIndex < 0)
        {
            return const_cast<MeshComponent *>(this);
        }

        auto *owner = GetOwner();
        for (auto *current = owner ? owner->GetParent() : nullptr; current != nullptr; current = current->GetParent())
        {
            auto *candidate = current->GetComponent<MeshComponent>();
            if (!candidate || candidate->GetSubmeshIndex() >= 0)
            {
                continue;
            }

            const bool sameMesh = candidate->GetMesh() && candidate->GetMesh() == m_mesh;
            const bool sameAsset = !m_sourceMeshPath.empty() && candidate->GetSourceMeshPath() == m_sourceMeshPath;
            if (sameMesh || sameAsset)
            {
                return candidate;
            }
        }

        return const_cast<MeshComponent *>(this);
    }

    void MeshComponent::SetMeshPositionOffset(const glm::vec3 &offset)
    {
        auto *source = FindMeshOffsetSource();
        if (source != this)
        {
            source->SetMeshPositionOffset(offset);
            return;
        }
        if (m_meshPositionOffset == offset)
        {
            return;
        }
        m_meshPositionOffset = offset;
        MarkRenderCommandsDirty();
        if (auto *owner = GetOwner(); owner && owner->GetScene()) owner->GetScene()->QueueRenderSubtree(owner);
    }

    const glm::vec3 &MeshComponent::GetMeshPositionOffset() const
    {
        return FindMeshOffsetSource()->m_meshPositionOffset;
    }

    void MeshComponent::SetMeshRotationOffset(const glm::vec3 &offset)
    {
        auto *source = FindMeshOffsetSource();
        if (source != this)
        {
            source->SetMeshRotationOffset(offset);
            return;
        }
        if (m_meshRotationOffset == offset)
        {
            return;
        }
        m_meshRotationOffset = offset;
        MarkRenderCommandsDirty();
        if (auto *owner = GetOwner(); owner && owner->GetScene()) owner->GetScene()->QueueRenderSubtree(owner);
    }

    const glm::vec3 &MeshComponent::GetMeshRotationOffset() const
    {
        return FindMeshOffsetSource()->m_meshRotationOffset;
    }

    glm::mat4 MeshComponent::GetMeshOffsetTransform() const
    {
        const auto *source = FindMeshOffsetSource();
        if (m_pivotOffset + source->m_meshPositionOffset == glm::vec3(0.0f) &&
            source->m_meshRotationOffset == glm::vec3(0.0f))
        {
            return glm::mat4(1.0f);
        }

        glm::mat4 transform(1.0f);
        transform = glm::translate(transform, m_pivotOffset + source->m_meshPositionOffset);
        transform = glm::rotate(transform, glm::radians(source->m_meshRotationOffset.x), glm::vec3(1.0f, 0.0f, 0.0f));
        transform = glm::rotate(transform, glm::radians(source->m_meshRotationOffset.y), glm::vec3(0.0f, 1.0f, 0.0f));
        transform = glm::rotate(transform, glm::radians(source->m_meshRotationOffset.z), glm::vec3(0.0f, 0.0f, 1.0f));
        return transform;
    }

    void MeshComponent::SetSubmeshPositionOffset(size_t submeshIndex, const glm::vec3 &offset)
    {
        if (m_submeshPositionOffsets.size() <= submeshIndex)
            m_submeshPositionOffsets.resize(submeshIndex + 1, glm::vec3(0.0f));
        if (m_submeshPositionOffsets[submeshIndex] == offset)
            return;
        m_submeshPositionOffsets[submeshIndex] = offset;
        MarkRenderCommandsDirty();
    }

    glm::vec3 MeshComponent::GetSubmeshPositionOffset(size_t submeshIndex) const
    {
        return submeshIndex < m_submeshPositionOffsets.size() ? m_submeshPositionOffsets[submeshIndex] : glm::vec3(0.0f);
    }

    void MeshComponent::SetSubmeshRotationOffset(size_t submeshIndex, const glm::vec3 &offset)
    {
        if (m_submeshRotationOffsets.size() <= submeshIndex)
            m_submeshRotationOffsets.resize(submeshIndex + 1, glm::vec3(0.0f));
        if (m_submeshRotationOffsets[submeshIndex] == offset)
            return;
        m_submeshRotationOffsets[submeshIndex] = offset;
        MarkRenderCommandsDirty();
    }

    glm::vec3 MeshComponent::GetSubmeshRotationOffset(size_t submeshIndex) const
    {
        return submeshIndex < m_submeshRotationOffsets.size() ? m_submeshRotationOffsets[submeshIndex] : glm::vec3(0.0f);
    }

    glm::mat4 MeshComponent::GetSubmeshOffsetTransform(size_t submeshIndex) const
    {
        if (submeshIndex >= m_submeshPositionOffsets.size() &&
            submeshIndex >= m_submeshRotationOffsets.size())
        {
            return glm::mat4(1.0f);
        }

        const glm::vec3 position = GetSubmeshPositionOffset(submeshIndex);
        const glm::vec3 rotation = GetSubmeshRotationOffset(submeshIndex);
        if (position == glm::vec3(0.0f) && rotation == glm::vec3(0.0f))
        {
            return glm::mat4(1.0f);
        }

        glm::mat4 transform(1.0f);
        transform = glm::translate(transform, position);
        transform = glm::rotate(transform, glm::radians(rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
        transform = glm::rotate(transform, glm::radians(rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
        transform = glm::rotate(transform, glm::radians(rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
        return transform;
    }

    glm::mat4 MeshComponent::GetSubmeshNodeTransform(size_t submeshIndex)
    {
        if (!m_mesh || submeshIndex >= m_mesh->GetSubmeshCount())
        {
            return glm::mat4(1.0f);
        }
        const int nodeIndex = m_mesh->GetSubmesh(submeshIndex).animatedNodeIndex;
        if (nodeIndex < 0)
        {
            return glm::mat4(1.0f);
        }
        auto *animationComponent = FindAnimationComponent(GetOwner());
        if (m_mesh->HasSkeleton() && animationComponent)
        {
            return glm::mat4(1.0f);
        }
        const auto &nodes = m_mesh->GetAnimationNodes();
        return animationComponent && animationComponent->GetClipCount() > 0 &&
                       animationComponent->CanAnimateNode(nodes, nodeIndex)
                   ? animationComponent->GetNodeMatrix(nodes, nodeIndex)
                   : ComputeAnimationNodeBindMatrix(nodes, nodeIndex);
    }

    bool MeshComponent::NeedsFrameRenderSubmission() const
    {
        // Imported node/skeleton metadata alone does not make an object dynamic.
        // Keep animation owners conservative: paused poses, layers, editor
        // scrubbing and ragdolls can change independently of IsPlaying().
        if (m_mesh && m_followParentSkeleton && m_mesh->HasSkeleton())
            return FindFollowedSkeletonMesh() != nullptr;
        return m_mesh && (m_mesh->HasSkeleton() || m_hasAnimatedNodeSubmeshes) &&
            FindAnimationComponent(GetOwner()) != nullptr;
    }

    void MeshComponent::SetCameraHiddenJoints(std::vector<std::string> joints)
    {
        std::erase_if(joints, [](const std::string &joint) { return joint.empty(); });
        if (joints == m_cameraHiddenJoints)
            return;
        m_cameraHiddenJoints = std::move(joints);
        m_cameraHiddenJointsResolved = false;
        if (m_cameraHiddenJoints.empty())
        {
            m_cameraHiddenJointTargets.clear();
            m_cameraPalette.clear();
        }
        MarkRenderCommandsDirty();
    }

    const std::vector<glm::mat4> *MeshComponent::CameraPalette(const std::vector<glm::mat4> &jointMatrices, bool poseChanged)
    {
        if (m_cameraHiddenJoints.empty() || !m_mesh || !m_mesh->HasSkeleton())
            return nullptr;
        const auto &skeleton = m_mesh->GetSkeleton();
        const bool resolve = !m_cameraHiddenJointsResolved || m_cameraHiddenJointsSkeleton != &skeleton ||
                             m_cameraHiddenJointTargets.size() != skeleton.joints.size();
        if (resolve)
        {
            m_cameraHiddenJointTargets = ResolveHiddenJoints(skeleton, m_cameraHiddenJoints);
            m_cameraHiddenJointsSkeleton = &skeleton;
            m_cameraHiddenJointsResolved = true;
        }
        if (!HidesAnyJoint(m_cameraHiddenJointTargets))
            return nullptr;
        if (resolve || poseChanged || m_cameraPalette.size() != jointMatrices.size())
        {
            m_cameraPalette = jointMatrices;
            CollapseHiddenJoints(skeleton, m_cameraHiddenJointTargets, m_cameraPalette);
        }
        return &m_cameraPalette;
    }

    void MeshComponent::SetFollowParentSkeleton(bool follow)
    {
        if (follow == m_followParentSkeleton)
            return;
        m_followParentSkeleton = follow;
        m_followMap = {};
        m_followSourceSkeleton = m_followOwnSkeleton = nullptr;
        m_followPalette.clear();
        m_hasSubmittedJointPoseRevision = false;
        MarkRenderCommandsDirty();
    }

    void MeshComponent::SetCoveredJoints(std::vector<std::string> joints)
    {
        std::erase_if(joints, [](const std::string &joint) { return joint.empty(); });
        std::ranges::sort(joints);
        joints.erase(std::unique(joints.begin(), joints.end()), joints.end());
        if (joints == m_coveredJoints)
            return;
        m_coveredJoints = std::move(joints);
        m_coveredDirty = true;
        MarkRenderCommandsDirty();
    }

    namespace
    {
        // Lightmap layouts are refitted in 2% steps of each axis' stretch relative to the longest axis, so small edits
        // do not rebuild them and the bake and the renderer always agree on one layout. Key zero: evenly scaled.
        const float kLightmapScaleStep = std::log(1.02f);

        glm::ivec3 LightmapScaleKey(const glm::mat4 &transform)
        {
            const glm::vec3 scale(glm::length(glm::vec3(transform[0])), glm::length(glm::vec3(transform[1])),
                                  glm::length(glm::vec3(transform[2])));
            const float longest = std::max({scale.x, scale.y, scale.z});
            if (!(longest > 0.0f) || !std::isfinite(longest))
                return glm::ivec3(0);
            glm::ivec3 key;
            for (int axis = 0; axis < 3; ++axis)
                key[axis] = static_cast<int>(std::lround(std::log(std::max(scale[axis] / longest, 1.0e-4f)) / kLightmapScaleStep));
            return key;
        }

        glm::vec3 LightmapScaleFromKey(const glm::ivec3 &key)
        {
            return glm::exp(glm::vec3(key) * kLightmapScaleStep);
        }
    }

    render::Mesh *MeshComponent::GetLightmapMesh()
    {
        const auto *owner = GetOwner();
        const auto *scene = owner ? owner->GetScene() : nullptr;
        const bool canFit = m_isStatic && m_mesh && scene && scene->GetBakedLighting() && m_mesh->CanFitLightmapUvsToScale();
        const glm::ivec3 key = canFit ? LightmapScaleKey(owner->GetWorldTransform() * GetMeshOffsetTransform()) : glm::ivec3(0);
        if (key == glm::ivec3(0))
        {
            m_scaleFittedMesh.reset();
            m_scaleFittedSource = nullptr;
            return m_mesh;
        }
        if (!m_scaleFittedMesh || m_scaleFittedSource != m_mesh || m_scaleFittedSourceRevision != m_mesh->GetContentRevision() ||
            m_scaleFittedKey != key)
        {
            m_scaleFittedMesh = m_mesh->CreateScaleFittedLightmapUvs(LightmapScaleFromKey(key));
            m_scaleFittedSource = m_mesh;
            m_scaleFittedSourceRevision = m_mesh->GetContentRevision();
            m_scaleFittedKey = key;
        }
        return m_scaleFittedMesh ? m_scaleFittedMesh.get() : m_mesh;
    }

    render::Mesh *MeshComponent::DrawnMesh()
    {
        if (m_coveredJoints.empty() || !m_mesh || !m_mesh->HasSkeleton())
        {
            if (m_coveredMesh)
                m_coveredMesh.reset();
            m_coveredTriangles = 0;
            return GetLightmapMesh();
        }
        if (m_coveredDirty || m_coveredSource != m_mesh || m_coveredSourceRevision != m_mesh->GetContentRevision())
        {
            const auto covered = ResolveCoveredJoints(m_mesh->GetSkeleton(), m_coveredJoints);
            m_coveredMesh = BuildCoveredMesh(*m_mesh, covered, CoveredSkinThreshold, &m_coveredTriangles);
            m_coveredSource = m_mesh;
            m_coveredSourceRevision = m_mesh->GetContentRevision();
            m_coveredDirty = false;
        }
        return m_coveredMesh ? m_coveredMesh.get() : m_mesh;
    }

    MeshComponent *MeshComponent::FindFollowedSkeletonMesh() const
    {
        if (!m_followParentSkeleton || !m_mesh || !m_mesh->HasSkeleton())
            return nullptr;
        const auto *owner = GetOwner();
        for (auto *current = owner ? owner->GetParent() : nullptr; current; current = current->GetParent())
            if (auto *mesh = current->GetComponent<MeshComponent>();
                mesh && !mesh->m_followParentSkeleton && mesh->GetMesh() && mesh->GetMesh()->HasSkeleton())
                return mesh;
        return nullptr;
    }

    const std::vector<glm::mat4> *MeshComponent::FollowedPalette(bool &poseChanged)
    {
        auto *source = FindFollowedSkeletonMesh();
        auto *animation = source ? FindAnimationComponent(source->GetOwner()) : nullptr;
        if (!animation)
            return nullptr;
        const auto &sourceSkeleton = source->GetMesh()->GetSkeleton();
        const auto &ownSkeleton = m_mesh->GetSkeleton();
        const auto &sourcePalette = animation->GetJointMatrices(sourceSkeleton, source->GetMesh()->GetAnimationNodes());
        const bool remap = m_followSourceSkeleton != &sourceSkeleton || m_followOwnSkeleton != &ownSkeleton ||
                           m_followMap.anchor.size() != ownSkeleton.joints.size();
        if (remap)
        {
            m_followMap = BuildSkinPoseFollowMap(sourceSkeleton, ownSkeleton);
            m_followSourceSkeleton = &sourceSkeleton;
            m_followOwnSkeleton = &ownSkeleton;
        }
        const std::uint64_t poseRevision = animation->GetJointPoseRevision();
        poseChanged = remap || !m_hasSubmittedJointPoseRevision || poseRevision != m_lastSubmittedJointPoseRevision;
        m_lastSubmittedJointPoseRevision = poseRevision;
        m_hasSubmittedJointPoseRevision = true;
        if (poseChanged || m_followPalette.size() != ownSkeleton.joints.size())
            ApplySkinPoseFollow(m_followMap, sourcePalette, m_followPalette);
        return &m_followPalette;
    }

    void MeshComponent::SubmitRenderCommands()
    {
        if (m_mesh && m_visible)
        {
            auto entity = GetOwner();

            AnimationComponent *animationComponent = (m_mesh->HasSkeleton() || m_hasAnimatedNodeSubmeshes)
                                                         ? FindAnimationComponent(entity)
                                                         : nullptr;
            const std::vector<glm::mat4> *jointMatrices = nullptr;
            bool skinningPoseChanged = false;
            if (m_mesh->HasSkeleton())
            {
                if (m_followParentSkeleton)
                {
                    // Posed by the parent's skeleton; with no skinned parent it draws in its bind pose.
                    jointMatrices = FollowedPalette(skinningPoseChanged);
                }
                else if (animationComponent)
                {
                    jointMatrices = &animationComponent->GetJointMatrices(m_mesh->GetSkeleton(), m_mesh->GetAnimationNodes());
                    const std::uint64_t poseRevision = animationComponent->GetJointPoseRevision();
                    skinningPoseChanged = !m_hasSubmittedJointPoseRevision ||
                                          poseRevision != m_lastSubmittedJointPoseRevision;
                    m_lastSubmittedJointPoseRevision = poseRevision;
                    m_hasSubmittedJointPoseRevision = true;
                }
            }
            // Command construction is independent of the Static rendering flag.
            // Any unskinned mesh with no active node animation can reuse its
            // commands while its world transform remains unchanged.
            const size_t meshSubmeshCount = std::max<size_t>(m_mesh->GetSubmeshCount(), 1);
            const size_t submeshBegin = m_submeshIndex >= 0 ? static_cast<size_t>(m_submeshIndex) : 0;
            const size_t submeshEnd = m_submeshIndex >= 0 ? std::min(submeshBegin + static_cast<size_t>(std::max(1, m_submeshCount)), meshSubmeshCount) : meshSubmeshCount;
            bool canCacheRenderCommands = !jointMatrices;
            if (canCacheRenderCommands && m_hasAnimatedNodeSubmeshes && animationComponent)
                for (size_t index = submeshBegin; index < submeshEnd && index < m_mesh->GetSubmeshCount(); ++index)
                    if (animationComponent->CanAnimateNode(m_mesh->GetAnimationNodes(), m_mesh->GetSubmesh(index).animatedNodeIndex))
                    {
                        canCacheRenderCommands = false;
                        break;
                    }
            // A clip replacement can return this component to the cached path.
            // Never resurrect commands from before the animated interval.
            if (!canCacheRenderCommands)
            {
                m_renderCommandCacheDirty = true;
                core::Engine::GetInstance().GetRenderScene().RemoveRenderProducer(m_renderObjectIdentity.Value());
            }

            auto &renderScene = PlutoGE::core::Engine::GetInstance().GetRenderScene();
            if (!m_cachedRenderCommands.empty() && m_cachedRenderCommands.front().sourceObject != m_renderObjectIdentity.Value())
                m_renderCommandCacheDirty = true;
            const auto *offsetSource = FindMeshOffsetSource();
            const auto transformRevision = entity->GetTransformRevision();
            // Entity revisions include ancestor movement and reparenting. Mesh
            // offsets may be inherited separately, so check their values too.
            if (canCacheRenderCommands && !m_renderCommandCacheDirty && m_hasCachedRenderCommandModel &&
                m_cachedOwnerTransformRevision == transformRevision &&
                m_cachedMeshPositionOffset == offsetSource->m_meshPositionOffset &&
                m_cachedMeshRotationOffset == offsetSource->m_meshRotationOffset)
            {
                renderScene.PublishRenderProducer(m_renderObjectIdentity.Value(), m_renderSourceRevision, m_cachedRenderCommands);
                return;
            }
            const glm::mat4 modelMatrix = entity->GetWorldTransform() * GetMeshOffsetTransform();
            m_cachedOwnerTransformRevision = transformRevision;
            m_cachedMeshPositionOffset = offsetSource->m_meshPositionOffset;
            m_cachedMeshRotationOffset = offsetSource->m_meshRotationOffset;
            if (canCacheRenderCommands &&
                !m_renderCommandCacheDirty &&
                m_hasCachedRenderCommandModel &&
                AreMatricesApproximatelyEqual(m_cachedRenderCommandModel, modelMatrix))
            {
                renderScene.PublishRenderProducer(m_renderObjectIdentity.Value(), m_renderSourceRevision, m_cachedRenderCommands);

                return;
            }

            // Skinned meshes are never cached, so their camera draw (joints hidden) can sit beside the shadow draw.
            const std::vector<glm::mat4> *cameraPalette =
                jointMatrices && !canCacheRenderCommands ? CameraPalette(*jointMatrices, skinningPoseChanged) : nullptr;
            std::vector<render::RenderCommand> rebuiltCommands;
            const auto sourceRevision = ++m_renderSourceRevision;
            if (canCacheRenderCommands)
            {
                rebuiltCommands.reserve(submeshEnd - submeshBegin);
            }

            // Covered skin draws a copy without the covered triangles (same vertices, skeleton and submeshes).
            render::Mesh *drawnMesh = DrawnMesh();
            // Static draws carry their lightmap rects; a new bake marks them dirty (NotifyBakedLightingChanged).
            const auto *scene = entity->GetScene();
            const BakedLightingComponent *bakedLighting = m_isStatic && scene ? scene->GetBakedLighting() : nullptr;
            for (size_t submeshIndex = submeshBegin; submeshIndex < submeshEnd; ++submeshIndex)
            {
                auto *material = GetMaterialForSubmesh(submeshIndex);
                if (!material)
                {
                    continue;
                }
                if (drawnMesh != m_mesh && submeshIndex < drawnMesh->GetSubmeshCount() &&
                    drawnMesh->GetSubmesh(submeshIndex).indexCount == 0)
                {
                    continue; // Entirely covered.
                }

                const auto &submesh = submeshIndex < m_mesh->GetSubmeshCount() ? m_mesh->GetSubmesh(submeshIndex) : render::Submesh{};
                glm::mat4 submeshModelMatrix = modelMatrix * GetSubmeshOffsetTransform(submeshIndex);
                if (!jointMatrices && submesh.animatedNodeIndex >= 0)
                {
                    submeshModelMatrix *= (animationComponent && !canCacheRenderCommands && animationComponent->GetClipCount() > 0
                                                            ? animationComponent->GetNodeMatrix(m_mesh->GetAnimationNodes(), submesh.animatedNodeIndex)
                                                            : ComputeAnimationNodeBindMatrix(m_mesh->GetAnimationNodes(), submesh.animatedNodeIndex));
                }

                render::RenderCommand command;
                if (canCacheRenderCommands)
                {
                    command.sourceObject = m_renderObjectIdentity.Value();
                    command.sourceRevision = sourceRevision;
                }
                command.ownerEntity = entity->GetID();
                command.model = submeshModelMatrix;
                const auto previous = m_previousSubmeshModels.find(submeshIndex);
                command.previousModel = previous != m_previousSubmeshModels.end()
                                            ? previous->second : submeshModelMatrix;
                m_previousSubmeshModels[submeshIndex] = submeshModelMatrix;
                m_hasMoved |= command.previousModel != command.model;
                command.hasMoved = m_hasMoved;
                command.material = material;
                command.mesh = drawnMesh;
                // A skinned primitive's source vertices are stored in bind space,
                // while the shader can move them well outside that primitive's
                // original bounds. This is especially visible on assets split
                // into many small primitives (eyes, lashes, mouth, and so on): a
                // tiny bind-pose sphere can leave the frustum even though the
                // skinned geometry is still on screen. Use the conservative
                // whole-mesh bind bounds for every skinned draw. Computing exact
                // posed bounds on the CPU would require skinning all vertices.
                const size_t boundsSubmeshIndex = jointMatrices ? m_mesh->GetSubmeshCount() : submeshIndex;
                command.worldBounds = ComputeWorldBounds(*m_mesh, boundsSubmeshIndex, submeshModelMatrix);
                command.previousWorldBounds = ComputeWorldBounds(*m_mesh, boundsSubmeshIndex, command.previousModel);
                command.jointMatrices = jointMatrices;
                command.skinningPoseChanged = skinningPoseChanged;
                command.submeshIndex = static_cast<uint32_t>(submeshIndex);
                command.minShadowLodIndex = static_cast<uint32_t>(m_minShadowLod);
                command.castsShadow = m_castShadows;
                command.lightChannels = m_lightChannels;
                command.receivesDecals = m_receivesDecals;
                if (m_drawDistance > 0.0f)
                    command.maxDrawDistance = m_drawDistance;
                if (m_shadowDistance > 0.0f)
                    command.maxShadowDistance = m_shadowDistance;
                command.isStatic = m_isStatic;
                if (m_isStatic && bakedLighting)
                    command.lightmap = bakedLighting->FindRect(entity->GetID(), static_cast<std::uint32_t>(submeshIndex));
                // Lightmap Scale 0 is lit without lightmaps by choice, not "a static mesh the bake left out".
                command.lightmap.staticReceiver = m_isStatic && m_lightmapScale > 0.0f;
                command.foliageWind = m_wind;
                // Swaying geometry reaches beyond its rest bounds; grow them so culling stays conservative.
                if (const float sway = render::FoliageWindMaxDisplacement(m_wind); sway > 0.0f)
                {
                    command.worldBounds.radius += sway * glm::length(glm::vec3(command.model[1]));
                    command.previousWorldBounds.radius += sway * glm::length(glm::vec3(command.previousModel[1]));
                }

                if (cameraPalette)
                {
                    // The full pose only casts the shadow; cameras draw the pose with the hidden joints collapsed.
                    command.shadowOnly = true;
                    if (m_castShadows)
                        renderScene.SubmitRenderCommand(command);
                    command.shadowOnly = false;
                    command.castsShadow = false;
                    command.jointMatrices = cameraPalette;
                }
                if (!canCacheRenderCommands) renderScene.SubmitRenderCommand(command);
                if (canCacheRenderCommands)
                {
                    rebuiltCommands.push_back(command);
                }
            }

            if (canCacheRenderCommands)
            {
                std::sort(rebuiltCommands.begin(), rebuiltCommands.end(), CompareRenderCommandKeys);
                m_cachedRenderCommands = std::move(rebuiltCommands);
                m_cachedRenderCommandModel = modelMatrix;
                m_hasCachedRenderCommandModel = true;
                m_renderCommandCacheDirty = false;
                renderScene.PublishRenderProducer(m_renderObjectIdentity.Value(), m_renderSourceRevision, m_cachedRenderCommands);
                UpdateCachedPreviousModels();
            }

        };
    }
}
