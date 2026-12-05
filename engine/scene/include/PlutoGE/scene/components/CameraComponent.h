#pragma once

#include "PlutoGE/assets/PostProcessStack.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/scene/CameraTagFilter.h"
#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace PlutoGE::render
{
    class RenderTexture;
}

namespace PlutoGE::scene
{
    class Scene;

    // Base cameras render the scene; overlay cameras are composited on top of
    // the main base camera, in OverlayOrder (for example a weapon camera).
    enum class CameraRenderType
    {
        Base,
        Overlay,
    };

    class CameraComponent : public TypedComponent<CameraComponent>
    {
    public:
        explicit CameraComponent(render::Camera *camera = nullptr, bool createDefaultEffects = true);

        void Update(float deltaTime) override;

        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        void SetCamera(render::Camera *camera) { m_camera.reset(camera); }
        render::Camera *GetCamera() const { return m_camera.get(); }
        void SetMainCamera(bool isMainCamera) { m_isMainCamera = isMainCamera; }
        bool IsMainCamera() const { return m_isMainCamera; }
        void SetPrimary(bool isPrimary) { SetMainCamera(isPrimary); }
        bool IsPrimary() const { return IsMainCamera(); }
        void SetRenderType(CameraRenderType renderType) { m_renderType = renderType; }
        CameraRenderType GetRenderType() const { return m_renderType; }
        bool IsOverlay() const { return m_renderType == CameraRenderType::Overlay; }
        // Overlays composite in ascending order; later overlays draw on top.
        void SetOverlayOrder(int order) { m_overlayOrder = order; }
        int GetOverlayOrder() const { return m_overlayOrder; }
        void SetTagFilter(CameraTagFilter filter) { m_tagFilter = std::move(filter); }
        const CameraTagFilter &GetTagFilter() const { return m_tagFilter; }

        // A camera with a target texture renders into it instead of the screen.
        // Returns false, keeping the current target, if the asset cannot be loaded.
        bool SetTargetTextureAssetReference(std::string assetReference);
        const std::string &GetTargetTextureAssetReference() const { return m_targetTextureReference; }
        // Assigns a texture directly, for code-created render textures.
        void SetTargetTexture(render::RenderTexture *texture);
        render::RenderTexture *GetTargetTexture() const { return m_targetTexture; }
        // True while a target is assigned, even if its asset is missing, so an
        // offscreen camera never takes over the screen.
        bool RendersToTexture() const { return m_targetTexture || !m_targetTextureReference.empty(); }
        // Render texture cameras only: leave pixels without geometry transparent,
        // so a tag-filtered subject (such as a character preview) is a cutout.
        void SetTransparentBackground(bool transparent) { m_transparentBackground = transparent; }
        bool HasTransparentBackground() const { return m_transparentBackground; }
        // Include tags also select lights when enabled. Ignore tags always
        // exclude lights, including tags inherited from their parent entities.
        void SetFilterLightsByTags(bool filter) { m_filterLightsByTags = filter; }
        bool FiltersLightsByTags() const { return m_filterLightsByTags; }
        void SetRenderRuntimeUI(bool enabled) { m_renderRuntimeUI = enabled; }
        bool RendersRuntimeUI() const { return m_renderRuntimeUI; }

        render::CameraData GetCameraData(int width, int height) const;
        // Where a world point appears in a width x height view: x and y from the top-left, 0..1 across the view (as
        // scripts' ViewportToWorldRay takes them; outside 0..1 when off screen), and z its distance in front of the
        // camera along the view axis. Nothing for points level with or behind the camera.
        std::optional<glm::vec3> WorldToViewport(const glm::vec3 &world, int width, int height) const;

        void AddPostProcessEffect(std::unique_ptr<render::IPostProcessEffect> effect);
        bool AddPostProcessEffectByType(std::string_view typeName);
        void ClearPostProcessEffects();
        bool RemovePostProcessEffect(size_t index);
        bool MovePostProcessEffect(size_t fromIndex, size_t toIndex);
        const std::vector<std::unique_ptr<render::IPostProcessEffect>> &GetPostProcessEffects() const { return m_postProcess.GetEffects(); }
        render::IPostProcessEffect *GetPostProcessEffect(size_t index);
        const render::IPostProcessEffect *GetPostProcessEffect(size_t index) const;
        // Takes the effects from a preset asset and follows its changes. Empty clears the effects.
        bool SetPostProcessPresetAssetReference(std::string assetReference);
        const std::string &GetPostProcessPresetAssetReference() const { return m_postProcess.GetPresetReference(); }
        // Re-applies the preset if it was saved or previewed since. Update calls this; editors call
        // RefreshCameraPostProcessPresets for scenes that are not updating.
        bool RefreshPostProcessPreset();
        // Height fog this camera's preset or saved effects carried as the legacy Volumetric Fog post-process effect
        // (PostProcessStack::GetLegacyHeightFog); none for cameras made since fog became a scene component.
        [[nodiscard]] const std::optional<render::HeightFogSettings> &GetLegacyHeightFog() const
        {
            return m_postProcess.GetLegacyHeightFog();
        }

        template <typename TEffect, typename... TArgs>
        TEffect &EmplacePostProcessEffect(TArgs &&...args)
        {
            static_assert(std::is_base_of_v<render::IPostProcessEffect, TEffect>);

            auto effect = std::make_unique<TEffect>(std::forward<TArgs>(args)...);
            TEffect &effectRef = *effect;
            AddPostProcessEffect(std::move(effect));
            return effectRef;
        }

    private:
        std::unique_ptr<render::Camera> m_camera;
        bool m_isMainCamera = false;
        CameraRenderType m_renderType = CameraRenderType::Base;
        int m_overlayOrder = 0;
        CameraTagFilter m_tagFilter;
        std::string m_targetTextureReference;
        render::RenderTexture *m_targetTexture = nullptr;
        bool m_transparentBackground = false;
        bool m_filterLightsByTags = false;
        bool m_renderRuntimeUI = true;
        assets::PostProcessStack m_postProcess;
    };

    // Brings every camera in the scene up to date with its post-process preset.
    void RefreshCameraPostProcessPresets(Scene &scene);
}
