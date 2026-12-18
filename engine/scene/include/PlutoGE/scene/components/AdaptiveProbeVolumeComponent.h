#pragma once
#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"

#include <cstdint>
#include <memory>
#include <string>

namespace PlutoGE::scene
{
    // Ambient light for a whole level (docs/ADAPTIVE_PROBE_VOLUMES.md): probes in bricks, dense near static geometry and
    // sparse in open air. The box is axis-aligned, centred on the owner's world position (rotation and scale are
    // ignored). Ambient Light Volumes inside it take precedence; it fills the rest. Moving or resizing the box
    // invalidates the bake. The bake is stored in a .plutoprobes file the scene names ("Baked Data").
    class AdaptiveProbeVolumeComponent : public TypedComponent<AdaptiveProbeVolumeComponent>
    {
    public:
        static constexpr float kMinSpacing = 0.1f, kMaxSpacing = 100.0f;
        static constexpr int kDefaultBudget = 262144;

        void Update(float) override {}
        bool RequiresFrameUpdate() const override { return false; }
        std::vector<Property> Serialize() const override;
        std::vector<Property> SerializeEditableProperties() const;
        void Deserialize(const std::vector<Property> &properties) override;
        std::vector<Property> SerializeForInspector() const override { return SerializeEditableProperties(); }

        void SetSize(glm::vec3 size);
        glm::vec3 GetSize() const { return m_size; }
        // The box in world space: its minimum corner and size.
        void GetWorldBounds(glm::vec3 &origin, glm::vec3 &size) const;
        float GetProbeSpacing() const { return m_spacing; }
        int GetDetailLevels() const { return m_levels; }
        int GetProbeBudget() const { return m_budget; }
        int GetDirectionCount() const { return m_directions; }
        float GetSurfaceClearance() const { return m_clearance; }
        void Configure(float spacing, int levels, int budget, int directions, float clearance);
        float GetBlendDistance() const { return m_blendDistance; }
        void SetBlendDistance(float distance);
        float GetReflectionOcclusion() const { return m_reflectionOcclusion; }
        void SetReflectionOcclusion(float strength);
        AmbientSkyLighting GetSkyLighting() const { return m_skyLighting; }
        void SetSkyLighting(AmbientSkyLighting mode) { m_skyLighting = mode; }

        // Enabled, active, baked and baked for the current box.
        bool HasUsableBake() const;
        const std::shared_ptr<const AdaptiveProbeVolume> &GetBakedVolume() const { return m_baked; }
        // A new bake: not yet saved, so the reference clears until SetDataReference names its file.
        void SetBakedVolume(AdaptiveProbeVolume volume);
        void ClearBake();
        const std::string &GetDataReference() const { return m_reference; }
        void SetDataReference(std::string reference);
        // Changes with the bake and with every setting the renderer reads.
        std::uint64_t GetRevision() const { return m_revision; }

    private:
        bool LoadData(std::string *error);

        glm::vec3 m_size{100.0f, 30.0f, 100.0f};
        float m_spacing = 1.0f;
        int m_levels = 3;
        int m_budget = kDefaultBudget;
        int m_directions = 128;
        float m_clearance = 0.02f;
        float m_blendDistance = 2.0f;
        float m_reflectionOcclusion = 1.0f;
        AmbientSkyLighting m_skyLighting = AmbientSkyLighting::Live;
        std::shared_ptr<const AdaptiveProbeVolume> m_baked;
        std::string m_reference;
        std::uint64_t m_revision = 0;
    };
}
