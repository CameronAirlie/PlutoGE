#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/Entity.h"
#include <cmath>
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/assets/PostProcessPresetAsset.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/RenderTexture.h"
#include "PlutoGE/render/postprocess/AutoExposureEffect.h"
#include "PlutoGE/render/postprocess/PostProcessEffectFactory.h"
#include "PlutoGE/render/postprocess/SceneCompositeEffect.h"
#include "PlutoGE/render/postprocess/SSGIEffect.h"
#include "PlutoGE/render/postprocess/DDGIEffect.h"
#include "PlutoGE/render/postprocess/ToneMappingEffect.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <map>
#include <string>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr const char *kEffectPrefix = "PostProcessEffects.";
        constexpr const char *kEffectParamsPrefix = "Params.";

        PropertyType ToScenePropertyType(render::PostProcessParameterType parameterType)
        {
            switch (parameterType)
            {
            case render::PostProcessParameterType::Float:
                return PropertyType::Float;
            case render::PostProcessParameterType::Int:
                return PropertyType::Int;
            case render::PostProcessParameterType::Bool:
                return PropertyType::Bool;
            case render::PostProcessParameterType::Enum:
                return PropertyType::Enum;
            case render::PostProcessParameterType::Color:
                return PropertyType::Color;
            case render::PostProcessParameterType::String:
            default:
                return PropertyType::String;
            }
        }

        render::PostProcessParameterType ToPostProcessParameterType(PropertyType propertyType)
        {
            switch (propertyType)
            {
            case PropertyType::Float:
                return render::PostProcessParameterType::Float;
            case PropertyType::Int:
                return render::PostProcessParameterType::Int;
            case PropertyType::Bool:
                return render::PostProcessParameterType::Bool;
            case PropertyType::Enum:
                return render::PostProcessParameterType::Enum;
            case PropertyType::Color:
                return render::PostProcessParameterType::Color;
            case PropertyType::String:
            case PropertyType::Vec3:
            default:
                return render::PostProcessParameterType::String;
            }
        }

        struct SerializedEffectData
        {
            std::string typeName;
            bool enabled = true;
            std::vector<render::PostProcessParameter> parameters;
        };

        render::PostProcessParameter *FindParameter(std::vector<render::PostProcessParameter> &parameters, const std::string &name)
        {
            auto it = std::find_if(parameters.begin(), parameters.end(), [&name](const auto &parameter)
                                   { return parameter.name == name; });
            if (it == parameters.end())
            {
                return nullptr;
            }

            return &(*it);
        }
    }

    CameraComponent::CameraComponent(render::Camera *camera, bool createDefaultEffects) : m_camera(camera)
    {
        if (!createDefaultEffects)
        {
            return;
        }

        auto &ssgiEffect = EmplacePostProcessEffect<render::SSGIEffect>();
        ssgiEffect.SetEnabled(false);

        auto &ddgiEffect = EmplacePostProcessEffect<render::DDGIEffect>();
        ddgiEffect.SetEnabled(false);

        EmplacePostProcessEffect<render::AutoExposureEffect>();
        AddPostProcessEffectByType("TAA");
        if (AddPostProcessEffectByType("MotionBlur"))
        {
            GetPostProcessEffect(GetPostProcessEffects().size() - 1)->SetEnabled(false);
        }
        if (AddPostProcessEffectByType("DepthOfField"))
        {
            GetPostProcessEffect(GetPostProcessEffects().size() - 1)->SetEnabled(false);
        }
        if (AddPostProcessEffectByType("LensFlare"))
        {
            GetPostProcessEffect(GetPostProcessEffects().size() - 1)->SetEnabled(false);
        }
        EmplacePostProcessEffect<render::ToneMappingEffect>();
        AddPostProcessEffectByType("ColorGrading");
        EmplacePostProcessEffect<render::SceneCompositeEffect>();
    }

    void CameraComponent::Update(float deltaTime)
    {
        RefreshPostProcessPreset();
        if (m_camera)
        {
            auto entity = GetOwner();
            glm::mat4 transform = entity->GetWorldTransform();

            m_camera->GetCameraData(transform, 1, 1);
        }
    }

    std::optional<glm::vec3> CameraComponent::WorldToViewport(const glm::vec3 &world, int width, int height) const
    {
        if (width <= 0 || height <= 0)
            return std::nullopt;
        const auto data = GetCameraData(width, height);
        const glm::vec4 view = data.view * glm::vec4(world, 1.0f);
        const float depth = -view.z; // cameras look down their -Z
        if (!(depth > 1e-6f))
            return std::nullopt;
        const glm::vec4 clip = data.projection * view;
        if (std::abs(clip.w) < 1e-12f)
            return std::nullopt;
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        return glm::vec3(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f, depth);
    }

    render::CameraData CameraComponent::GetCameraData(int width, int height) const
    {
        if (m_camera)
        {
            auto entity = GetOwner();
            glm::mat4 transform = entity->GetWorldTransform();

            auto data = m_camera->GetCameraData(transform, width, height);
            data.tagFilter = &m_tagFilter;
            data.renderRuntimeUI = m_renderRuntimeUI;
            return data;
        }
        return render::CameraData{}; // Return default camera data if no camera is set
    }

    void CameraComponent::AddPostProcessEffect(std::unique_ptr<render::IPostProcessEffect> effect)
    {
        if (!effect)
        {
            return;
        }

        m_postProcess.GetEffects().push_back(std::move(effect));
    }

    bool CameraComponent::AddPostProcessEffectByType(std::string_view typeName)
    {
        auto effect = render::CreatePostProcessEffect(typeName);
        if (!effect)
        {
            return false;
        }

        AddPostProcessEffect(std::move(effect));
        return true;
    }

    void CameraComponent::ClearPostProcessEffects()
    {
        m_postProcess.GetEffects().clear();
    }

    bool CameraComponent::RemovePostProcessEffect(size_t index)
    {
        auto &effects = m_postProcess.GetEffects();
        if (index >= effects.size())
        {
            return false;
        }

        effects.erase(effects.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    bool CameraComponent::MovePostProcessEffect(size_t fromIndex, size_t toIndex)
    {
        auto &effects = m_postProcess.GetEffects();
        if (fromIndex >= effects.size() || toIndex >= effects.size() || fromIndex == toIndex)
        {
            return false;
        }

        auto effect = std::move(effects[fromIndex]);
        effects.erase(effects.begin() + static_cast<std::ptrdiff_t>(fromIndex));
        effects.insert(effects.begin() + static_cast<std::ptrdiff_t>(toIndex), std::move(effect));
        return true;
    }

    render::IPostProcessEffect *CameraComponent::GetPostProcessEffect(size_t index)
    {
        auto &effects = m_postProcess.GetEffects();
        if (index >= effects.size())
        {
            return nullptr;
        }

        return effects[index].get();
    }

    const render::IPostProcessEffect *CameraComponent::GetPostProcessEffect(size_t index) const
    {
        const auto &effects = m_postProcess.GetEffects();
        if (index >= effects.size())
        {
            return nullptr;
        }

        return effects[index].get();
    }

    bool CameraComponent::SetTargetTextureAssetReference(std::string assetReference)
    {
        if (assetReference.empty())
        {
            m_targetTextureReference.clear();
            m_targetTexture = nullptr;
            return true;
        }
        if (!render::RenderTexture::IsAssetPath(assetReference))
            return false;
        const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(assetReference);
        auto *texture = dynamic_cast<render::RenderTexture *>(render::Texture::LoadFromFile(path.c_str()));
        if (!texture)
            return false;
        m_targetTexture = texture;
        m_targetTextureReference = std::move(assetReference);
        return true;
    }

    void CameraComponent::SetTargetTexture(render::RenderTexture *texture)
    {
        m_targetTexture = texture;
        m_targetTextureReference.clear();
    }

    bool CameraComponent::SetPostProcessPresetAssetReference(std::string assetReference)
    {
        return m_postProcess.SetPreset(core::Engine::GetInstance().GetAssetManager(), std::move(assetReference));
    }

    bool CameraComponent::RefreshPostProcessPreset()
    {
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        if (!m_postProcess.IsOutOfDate(assets))
            return false;
        return m_postProcess.Refresh(assets);
    }

    void RefreshCameraPostProcessPresets(Scene &scene)
    {
        const auto visit = [](const auto &self, Entity *entity) -> void
        {
            if (auto *camera = entity->GetComponent<CameraComponent>())
                camera->RefreshPostProcessPreset();
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : scene.GetRootEntities())
            visit(visit, root);
    }

    std::vector<Property> CameraComponent::Serialize() const
    {
        std::vector<Property> properties;
        if (m_camera)
        {
            properties.push_back({"FOV", scene::PropertyType::Float, std::to_string(m_camera->GetFOV())});
            properties.push_back({"Projection", scene::PropertyType::Enum, m_camera->IsOrthographic() ? "1" : "0", {"Perspective", "Orthographic"}});
            properties.push_back({"OrthographicHeight", scene::PropertyType::Float, std::to_string(m_camera->GetOrthographicHeight())});
            properties.push_back({"NearPlane", scene::PropertyType::Float, std::to_string(m_camera->GetNearPlane())});
            properties.push_back({"FarPlane", scene::PropertyType::Float, std::to_string(m_camera->GetFarPlane())});
        }

        properties.push_back({"MainCamera", scene::PropertyType::Bool, m_isMainCamera ? "true" : "false"});
        properties.push_back({"RenderType", scene::PropertyType::Enum, m_renderType == CameraRenderType::Overlay ? "1" : "0", {"Base", "Overlay"}});
        properties.push_back({"OverlayOrder", scene::PropertyType::Int, std::to_string(m_overlayOrder)});
        properties.push_back({"RenderTags", scene::PropertyType::String, CameraTagFilter::FormatTagList(m_tagFilter.GetIncludedTags())});
        properties.push_back({"IgnoredTags", scene::PropertyType::String, CameraTagFilter::FormatTagList(m_tagFilter.GetExcludedTags())});
        properties.push_back({"TargetTexture", scene::PropertyType::String, m_targetTextureReference});
        properties.push_back({"TransparentBackground", scene::PropertyType::Bool, m_transparentBackground ? "true" : "false"});
        properties.push_back({"FilterLightsByTags", scene::PropertyType::Bool, m_filterLightsByTags ? "true" : "false"});
        properties.push_back({"RenderRuntimeUI", scene::PropertyType::Bool, m_renderRuntimeUI ? "true" : "false"});

        properties.push_back({"PostProcessPresetAsset", scene::PropertyType::String, m_postProcess.GetPresetReference()});

        // Inline effects are retained only for legacy cameras that have not selected a preset yet.
        if (m_postProcess.HasPreset())
            return properties;

        const auto &effects = m_postProcess.GetEffects();
        properties.push_back({"PostProcessEffectCount", scene::PropertyType::Int, std::to_string(effects.size())});

        for (size_t index = 0; index < effects.size(); ++index)
        {
            const auto &effect = effects[index];
            if (!effect)
            {
                continue;
            }

            const std::string effectPrefix = std::string(kEffectPrefix) + std::to_string(index) + ".";
            properties.push_back({effectPrefix + "Type", scene::PropertyType::String, effect->GetTypeName()});
            properties.push_back({effectPrefix + "Enabled", scene::PropertyType::Bool, effect->IsEnabled() ? "true" : "false"});

            for (const auto &parameter : effect->GetParameters())
            {
                properties.push_back({
                    effectPrefix + kEffectParamsPrefix + parameter.name,
                    ToScenePropertyType(parameter.type),
                    parameter.value,
                    parameter.enumOptions,
                });
            }
        }

        return properties;
    }

    void CameraComponent::Deserialize(const std::vector<Property> &properties)
    {
        if (!m_camera)
        {
            m_camera = std::make_unique<render::Camera>(render::CameraConfig{});
        }

        bool hasSerializedEffects = false;
        std::string presetReference;
        std::map<size_t, SerializedEffectData> serializedEffects;

        for (const auto &property : properties)
        {
            if (property.name == "FOV")
            {
                m_camera->SetFOV(std::stof(property.value));
            }
            else if (property.name == "Projection")
            {
                m_camera->SetProjection(property.value == "1" ? render::CameraProjection::Orthographic : render::CameraProjection::Perspective);
            }
            else if (property.name == "OrthographicHeight")
            {
                m_camera->SetOrthographicHeight(std::stof(property.value));
            }
            else if (property.name == "NearPlane")
            {
                m_camera->SetNearPlane(std::stof(property.value));
            }
            else if (property.name == "FarPlane")
            {
                m_camera->SetFarPlane(std::stof(property.value));
            }
            else if (property.name == "MainCamera" || property.name == "Primary")
            {
                m_isMainCamera = (property.value == "true");
            }
            else if (property.name == "RenderType")
            {
                m_renderType = property.value == "1" ? CameraRenderType::Overlay : CameraRenderType::Base;
            }
            else if (property.name == "OverlayOrder")
            {
                m_overlayOrder = std::stoi(property.value);
            }
            else if (property.name == "RenderTags")
            {
                m_tagFilter.SetIncludedTags(CameraTagFilter::ParseTagList(property.value));
            }
            else if (property.name == "IgnoredTags")
            {
                m_tagFilter.SetExcludedTags(CameraTagFilter::ParseTagList(property.value));
            }
            else if (property.name == "TransparentBackground")
            {
                m_transparentBackground = property.value == "true";
            }
            else if (property.name == "RenderRuntimeUI")
            {
                m_renderRuntimeUI = property.value == "true" || property.value == "1";
            }
            else if (property.name == "FilterLightsByTags")
            {
                m_filterLightsByTags = property.value == "true";
            }
            else if (property.name == "TargetTexture")
            {
                // Keep the reference when the asset is missing so it is not lost on save.
                if (!SetTargetTextureAssetReference(property.value))
                {
                    m_targetTexture = nullptr;
                    m_targetTextureReference = property.value;
                }
            }
            else if (property.name == "PostProcessEffectCount")
            {
                hasSerializedEffects = true;
            }
            else if (property.name == "PostProcessPresetAsset")
            {
                presetReference = property.value;
            }
            else if (property.name.rfind(kEffectPrefix, 0) == 0)
            {
                hasSerializedEffects = true;

                const std::string remainder = property.name.substr(std::char_traits<char>::length(kEffectPrefix));
                const size_t separatorIndex = remainder.find('.');
                if (separatorIndex == std::string::npos)
                {
                    continue;
                }

                const size_t effectIndex = static_cast<size_t>(std::stoul(remainder.substr(0, separatorIndex)));
                const std::string effectField = remainder.substr(separatorIndex + 1);
                auto &serializedEffect = serializedEffects[effectIndex];

                if (effectField == "Type")
                {
                    serializedEffect.typeName = property.value;
                }
                else if (effectField == "Enabled")
                {
                    serializedEffect.enabled = (property.value == "true");
                }
                else if (effectField.rfind(kEffectParamsPrefix, 0) == 0)
                {
                    const std::string parameterName = effectField.substr(std::char_traits<char>::length(kEffectParamsPrefix));
                    if (parameterName.empty())
                    {
                        continue;
                    }

                    auto *parameter = FindParameter(serializedEffect.parameters, parameterName);
                    if (!parameter)
                    {
                        serializedEffect.parameters.push_back(render::PostProcessParameter{
                            .name = parameterName,
                            .type = ToPostProcessParameterType(property.type),
                            .value = property.value,
                            .enumOptions = property.enumOptions,
                        });
                        continue;
                    }

                    parameter->type = ToPostProcessParameterType(property.type);
                    parameter->value = property.value;
                    parameter->enumOptions = property.enumOptions;
                }
            }
        }

        if (!presetReference.empty() && SetPostProcessPresetAssetReference(presetReference))
        {
            return;
        }

        if (!hasSerializedEffects)
        {
            return;
        }

        ClearPostProcessEffects();
        // Fog saved on the camera before it became a scene component (the legacy Volumetric Fog effect).
        std::vector<assets::PostProcessEffectAsset> legacy;
        for (const auto &[index, serializedEffect] : serializedEffects)
            legacy.push_back({serializedEffect.typeName, serializedEffect.enabled, serializedEffect.parameters});
        m_postProcess.SetLegacyHeightFog(assets::LegacyHeightFog(legacy));
        assets::MigrateRetiredPostProcessEffects(legacy, "A camera");
        for (auto &serializedEffect : legacy)
        {
            auto effect = render::CreatePostProcessEffect(serializedEffect.typeName);
            if (!effect)
            {
                continue;
            }

            effect->SetEnabled(serializedEffect.enabled);
            effect->ApplyParameters(serializedEffect.parameters);
            m_postProcess.GetEffects().push_back(std::move(effect));
        }
    }
}
