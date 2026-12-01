#pragma once

#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/scene/components/Component.h"

namespace PlutoGE::scene
{
    // The scene's global height fog (docs/FOG.md). The first enabled HeightFogComponent on an active entity draws the
    // fog (fog is not a post-process effect; see LegacyFogMigration.h for older scenes). The owning entity's world Y is the
    // fog's base height, the height at and below which it has its full Density: move the entity to raise or lower the
    // fog. Its other transform is ignored. Fog Volume components shape the fog locally.
    class HeightFogComponent : public TypedComponent<HeightFogComponent>
    {
    public:
        void Update(float) override {}
        bool RequiresFrameUpdate() const override { return false; }
        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        // The fog as authored, base height excluded: the entity carries it (GetSettings fills it in).
        [[nodiscard]] const render::HeightFogSettings &GetAuthoredSettings() const noexcept { return m_settings; }
        // Sanitizes `settings` and keeps all of it except the base height, which stays the entity's.
        void SetAuthoredSettings(const render::HeightFogSettings &settings);
        // The fog the renderer draws: the authored settings at the owning entity's world height.
        [[nodiscard]] render::HeightFogSettings GetSettings() const;

    private:
        render::HeightFogSettings m_settings;
    };
}
