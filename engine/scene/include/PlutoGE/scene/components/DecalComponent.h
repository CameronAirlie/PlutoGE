#pragma once

#include "PlutoGE/scene/components/Component.h"

#include <glm/glm.hpp>
#include <string>

namespace PlutoGE::render
{
    class Material;
}

namespace PlutoGE::scene
{
    struct DecalComponentConfig
    {
        std::string materialAssetReference;
        glm::vec4 tint{1.0f};
        float normalCutoff = 0.25f;
        float lifetime = 0.0f;
        float fadeDuration = 0.0f;
        bool affectsAlbedo = true;
        bool affectsNormal = true;
        bool affectsSurface = false;
        float normalStrength = 1.0f;
    };

    class DecalComponent final : public TypedComponent<DecalComponent>
    {
    public:
        explicit DecalComponent(const DecalComponentConfig &config = {});

        void Initialize() override;
        void Update(float deltaTime) override;
        // Only timed decals age; permanent ones (road markings) skip the per-frame call.
        bool RequiresFrameUpdate() const override { return m_lifetime > 0.0f; }
        void SubmitRenderCommand() const;
        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        void SetMaterialAssetReference(std::string assetReference);
        const std::string &GetMaterialAssetReference() const { return m_materialAssetReference; }
        const render::Material *GetMaterial() const { return m_material; }
        void SetTint(const glm::vec4 &tint) { m_tint = tint; }
        const glm::vec4 &GetTint() const { return m_tint; }
        float GetNormalCutoff() const { return m_normalCutoff; }
        float GetLifetime() const { return m_lifetime; }
        float GetFadeDuration() const { return m_fadeDuration; }
        void SetAffectsAlbedo(bool affects) { m_affectsAlbedo = affects; }
        bool GetAffectsAlbedo() const { return m_affectsAlbedo; }
        void SetAffectsNormal(bool affects) { m_affectsNormal = affects; }
        bool GetAffectsNormal() const { return m_affectsNormal; }
        void SetAffectsSurface(bool affects) { m_affectsSurface = affects; }
        bool GetAffectsSurface() const { return m_affectsSurface; }
        void SetNormalStrength(float strength);
        float GetNormalStrength() const { return m_normalStrength; }

    private:
        void ResolveMaterial();

        std::string m_materialAssetReference;
        render::Material *m_material = nullptr;
        glm::vec4 m_tint{1.0f};
        float m_normalCutoff = 0.25f;
        float m_lifetime = 0.0f;
        float m_fadeDuration = 0.0f;
        float m_age = 0.0f;
        bool m_affectsAlbedo = true;
        bool m_affectsNormal = true;
        bool m_affectsSurface = false;
        float m_normalStrength = 1.0f;
    };
}
