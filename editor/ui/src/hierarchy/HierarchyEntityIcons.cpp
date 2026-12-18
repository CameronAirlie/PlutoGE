#include "PlutoGE/ui/hierarchy/HierarchyEntityIcons.h"

#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/ClothComponent.h"
#include "PlutoGE/scene/components/DecalComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/NavAgentComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/SoundListenerComponent.h"
#include "PlutoGE/scene/components/SplineComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/scene/components/UIDropdownComponent.h"
#include "PlutoGE/scene/components/UIInputFieldComponent.h"
#include "PlutoGE/scene/components/UILayoutComponents.h"
#include "PlutoGE/scene/components/UIScrollViewComponent.h"
#include "PlutoGE/scene/components/UIShapeComponent.h"
#include "PlutoGE/scene/components/UISliderComponent.h"
#include "PlutoGE/scene/components/UIToggleComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/ui/EditorIcons.h"

#include <algorithm>
#include <array>

namespace PlutoGE::ui
{
    namespace
    {
        struct IconRule
        {
            bool (*matches)(const scene::Entity &);
            const char *icon;
        };

        template <typename T>
        bool Has(const scene::Entity &entity)
        {
            return entity.HasComponent<T>();
        }

        bool IsDirectionalLight(const scene::Entity &entity)
        {
            const auto *light = entity.GetComponent<scene::LightComponent>();
            return light && light->GetLight().type == scene::LightType::Directional;
        }

        bool IsSkinnedMesh(const scene::Entity &entity)
        {
            const auto *mesh = entity.GetComponent<scene::MeshComponent>();
            return mesh && mesh->GetMesh() && mesh->GetMesh()->HasSkeleton();
        }

        bool IsPrefabRoot(const scene::Entity &entity)
        {
            return entity.IsPrefabInstanceRoot();
        }

        // Ordered most specific first; the first match wins.
        constexpr std::array kRules{
            IconRule{&Has<scene::CameraComponent>, icons::EntityCamera},
            IconRule{&IsDirectionalLight, icons::EntityDirectionalLight},
            IconRule{&Has<scene::LightComponent>, icons::EntityPointLight},
            IconRule{&Has<scene::PhysicalSkyComponent>, icons::EntitySky},
            IconRule{&Has<scene::VolumetricCloudComponent>, icons::EntitySky},
            IconRule{&Has<scene::HeightFogComponent>, icons::EntitySky},
            IconRule{&Has<scene::OceanComponent>, icons::EntityOcean},
            IconRule{&Has<scene::TerrainComponent>, icons::EntityTerrain},
            IconRule{&Has<scene::FoliageComponent>, icons::EntityFoliage},
            IconRule{&Has<scene::ClothComponent>, icons::EntityCloth},
            IconRule{&Has<scene::ParticleSystemComponent>, icons::ParticleSystemAsset},
            IconRule{&Has<scene::IblCaptureComponent>, icons::Contrast},
            IconRule{&Has<scene::AmbientLightVolumeComponent>, icons::EntityVolume},
            IconRule{&Has<scene::AdaptiveProbeVolumeComponent>, icons::EntityVolume},
            IconRule{&Has<scene::AudioEnvironmentVolumeComponent>, icons::EntityVolume},
            IconRule{&Has<scene::FogVolumeComponent>, icons::EntityVolume},
            IconRule{&Has<scene::SoundEmitterComponent>, icons::AudioAsset},
            IconRule{&Has<scene::SoundListenerComponent>, icons::EntityListener},
            IconRule{&Has<scene::CanvasComponent>, icons::RmlDocumentAsset},
            // Native UI: controls before the graphics they are built from.
            IconRule{&Has<scene::UIScrollViewComponent>, icons::ExpandAll},
            IconRule{&Has<scene::UIDropdownComponent>, icons::Chevron},
            IconRule{&Has<scene::UIInputFieldComponent>, icons::Paste},
            IconRule{&Has<scene::UISliderComponent>, icons::Quality},
            IconRule{&Has<scene::UIToggleComponent>, icons::Check},
            IconRule{&Has<scene::UIButtonComponent>, icons::Crosshairs},
            IconRule{&Has<scene::UILayoutComponent>, icons::Grid},
            IconRule{&Has<scene::UITextComponent>, icons::Font},
            IconRule{&Has<scene::UIImageComponent>, icons::TextureAsset},
            IconRule{&Has<scene::UIShapeComponent>, icons::Swatches},
            IconRule{&Has<scene::DecalComponent>, icons::EntityDecal},
            IconRule{&Has<scene::SplineComponent>, icons::EntitySpline},
            IconRule{&Has<scene::NavigationMeshComponent>, icons::EntityNavMesh},
            IconRule{&Has<scene::NavAgentComponent>, icons::EntityNavAgent},
            IconRule{&IsPrefabRoot, icons::PrefabAsset},
            IconRule{&IsSkinnedMesh, icons::EntitySkinnedMesh},
            IconRule{&Has<scene::MeshComponent>, icons::MeshAsset},
            IconRule{&Has<scene::ScriptComponent>, icons::ScriptAsset},
        };

        // Components with nothing of their own to see or click in the viewport.
        constexpr std::array kViewportIconComponents{
            &Has<scene::CameraComponent>, &Has<scene::LightComponent>, &Has<scene::PhysicalSkyComponent>,
            &Has<scene::VolumetricCloudComponent>, &Has<scene::HeightFogComponent>, &Has<scene::IblCaptureComponent>,
            &Has<scene::AmbientLightVolumeComponent>, &Has<scene::AdaptiveProbeVolumeComponent>,
            &Has<scene::AudioEnvironmentVolumeComponent>,
            &Has<scene::FogVolumeComponent>,
            &Has<scene::SoundEmitterComponent>, &Has<scene::SoundListenerComponent>,
            &Has<scene::ParticleSystemComponent>, &Has<scene::DecalComponent>, &Has<scene::SplineComponent>,
            &Has<scene::NavigationMeshComponent>,
        };

        bool HasVisibleGeometry(const scene::Entity &entity)
        {
            const auto *mesh = entity.GetComponent<scene::MeshComponent>();
            return (mesh && mesh->IsEnabled() && mesh->IsVisible() && mesh->GetMesh()) ||
                   Has<scene::TerrainComponent>(entity) || Has<scene::OceanComponent>(entity);
        }
    }

    bool HasViewportEntityIcon(const scene::Entity &entity)
    {
        return !HasVisibleGeometry(entity) &&
               std::any_of(kViewportIconComponents.begin(), kViewportIconComponents.end(),
                           [&](auto has) { return has(entity); });
    }

    const char *GetHierarchyEntityIcon(const scene::Entity &entity)
    {
        for (const auto &rule : kRules)
        {
            if (rule.matches(entity))
            {
                return rule.icon;
            }
        }
        return icons::EntityEmpty;
    }
}
