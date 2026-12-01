#include "PlutoGE/scene/LegacyFogMigration.h"

#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"

#include <memory>
#include <optional>

namespace PlutoGE::scene
{
    Entity *MigrateLegacyCameraFog(Scene &scene)
    {
        if (!scene.GetHeightFogComponents().empty())
            return nullptr;
        std::optional<render::HeightFogSettings> fog;
        for (const auto *camera : scene.GetCameraComponents())
            if (const auto &legacy = camera->GetLegacyHeightFog(); legacy && (!fog || camera->IsMainCamera()))
            {
                fog = legacy;
                if (camera->IsMainCamera())
                    break;
            }
        if (!fog)
            return nullptr;
        auto *entity = scene.AddEntity(std::make_unique<Entity>());
        if (!entity)
            return nullptr;
        entity->SetName("Height Fog");
        entity->SetPosition({0.0f, fog->baseHeight, 0.0f});
        entity->CreateComponent<HeightFogComponent>()->SetAuthoredSettings(*fog);
        return entity;
    }
}
