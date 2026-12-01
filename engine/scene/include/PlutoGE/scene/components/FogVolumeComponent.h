#pragma once

#include "PlutoGE/render/FogVolume.h"
#include "PlutoGE/scene/components/Component.h"

#include <glm/glm.hpp>

namespace PlutoGE::scene
{
    // A local fog volume (docs/FOG.md): a box or ellipsoid of Size, placed, turned and scaled by its entity, that adds
    // fog (a bank over a lake, smoke in a room, a glowing swamp) or scales the fog inside it (Multiply 0 clears the
    // murk around a torch). Every enabled one on an active entity draws, up to render::FogVolumeDrawDistance away (with
    // noise and light shadows within the Height Fog's Volumetric Distance); a
    // scene without height fog still draws its volumes. Lit like the height fog.
    class FogVolumeComponent : public TypedComponent<FogVolumeComponent>
    {
    public:
        void Update(float) override {}
        bool RequiresFrameUpdate() const override { return false; }
        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        [[nodiscard]] const render::FogVolumeSettings &GetSettings() const noexcept { return m_settings; }
        void SetSettings(const render::FogVolumeSettings &settings) { m_settings = settings.Sanitized(); }
        // Unscaled size in metres (the entity's scale multiplies it).
        [[nodiscard]] glm::vec3 GetSize() const noexcept { return m_size; }
        void SetSize(const glm::vec3 &size);

        // The unit volume's placement in the world: the entity's transform times the size.
        [[nodiscard]] glm::mat4 GetVolumeTransform() const;
        // The volume the renderer draws.
        [[nodiscard]] render::FogVolume GetVolume() const;

        static constexpr float kMinSize = 0.01f, kMaxSize = 100000.0f;

    private:
        render::FogVolumeSettings m_settings;
        glm::vec3 m_size{10.0f, 4.0f, 10.0f};
    };
}
