#pragma once

#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/HeavyPropertyCache.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/render/Texture.h"

#include <glm/glm.hpp>
#include <memory>
#include <vector>
#include <span>

namespace PlutoGE::scene
{
    // A reflection capture: a cube map of the surroundings that surfaces inside its box reflect (docs/REFLECTIONS.md).
    // Baked captures are rendered once in the editor and saved with the scene (with their diffuse light); realtime
    // captures are re-rendered by the renderer while the scene runs, a few faces a frame, and hold reflections only.
    class IblCaptureComponent : public TypedComponent<IblCaptureComponent>
    {
    public:
        enum class UpdateMode { Baked, Realtime };
        // How reflections look the capture up: projected onto its box (a room), or by direction alone, as if the
        // surroundings were at infinity (a capture travelling with an object).
        enum class Projection { Box, Infinite };

        IblCaptureComponent() = default;
        ~IblCaptureComponent() override = default;

        void Update(float deltaTime) override;
        std::vector<Property> Serialize() const override;
        std::vector<Property> SerializeEditableProperties() const;
        void Deserialize(const std::vector<Property> &properties) override;
        std::vector<Property> SerializeForInspector() const override;
        std::vector<Property> SerializeShared() const override;
        // A missing or mismatched "Capture Pixels" already keeps the current capture.
        void DeserializeKeepingHeavyData(const std::vector<Property> &properties) override { Deserialize(properties); }
        std::uint64_t GetHeavyDataRevision() const override { return m_captureRevision; }

        void SetSize(const glm::vec3 &size);
        void SetIntensity(float intensity);
        void SetBlendDistance(float blendDistance);
        void SetResolution(int resolution);
        void SetFarPlane(float farPlane);
        bool IsAutomaticallyPlaced() const { return m_automaticallyPlaced; }
        void SetAutomaticallyPlaced(bool value) { m_automaticallyPlaced = value; }
        // Ambient bakes reposition automatic captures unless their placement is
        // kept, explicitly or because the user moved/resized it since placement.
        void RecordAutomaticPlacement(const glm::vec3 &worldPosition, const glm::vec3 &size);
        bool HasAutomaticPlacement() const { return m_hasAutomaticPlacement; }
        bool HasMovedFromAutomaticPlacement() const;
        bool KeepsPlacement() const { return m_automaticallyPlaced && (m_keepPlacement || HasMovedFromAutomaticPlacement()); }
        void SetKeepPlacement(bool keep) { m_keepPlacement = keep; }
        bool IsPlacementExplicitlyKept() const { return m_keepPlacement; }
        bool RestoreAutomaticPlacement();
        void MarkDirty() { m_dirty = true; }
        void ClearDirty() { m_dirty = false; }

        const glm::vec3 &GetSize() const { return m_size; }
        float GetIntensity() const { return m_intensity; }
        float GetBlendDistance() const { return m_blendDistance; }
        int GetPriority() const { return m_priority; }
        void SetPriority(int priority) { m_priority = priority; }
        int GetResolution() const { return m_resolution; }
        float GetFarPlane() const { return m_farPlane; }
        // Inside an ambient volume, scale reflections by the volume's irradiance relative to
        // the capture's own, so they darken where the capture point saw more light and
        // follow a live sky (BakedEnvironment.slang).
        bool RelightsFromAmbient() const { return m_relightFromAmbient; }
        void SetRelightFromAmbient(bool relight) { m_relightFromAmbient = relight; }
        UpdateMode GetUpdateMode() const { return m_updateMode; }
        void SetUpdateMode(UpdateMode mode) { m_updateMode = mode; }
        bool IsRealtime() const { return m_updateMode == UpdateMode::Realtime; }
        Projection GetProjection() const { return m_projection; }
        void SetProjection(Projection projection) { m_projection = projection; }
        // Realtime: cube faces re-rendered per frame (1-6).
        int GetFacesPerFrame() const { return m_facesPerFrame; }
        void SetFacesPerFrame(int faces);
        // Realtime: seconds between face updates once the capture is complete (0: every frame).
        float GetFaceInterval() const { return m_faceInterval; }
        void SetFaceInterval(float seconds);
        // Realtime: leave the owner entity and its descendants out of the capture, so an object does not reflect
        // itself from the inside.
        bool ExcludesOwnHierarchy() const { return m_excludeOwnHierarchy; }
        void SetExcludeOwnHierarchy(bool exclude) { m_excludeOwnHierarchy = exclude; }
        bool IsDirty() const { return m_dirty; }
        render::Texture *GetCaptureTexture() const { return m_captureTexture.get(); }
        void DiscardCaptureResult();
        bool SetCapturePixels(std::span<const float> pixels);
        glm::mat4 GetVolumeTransform() const;
        IblCaptureVolume BuildCaptureVolume() const;

    private:
        glm::vec3 m_size{10.0f};
        float m_intensity = 1.0f;
        float m_blendDistance = 1.0f;
        int m_priority = 0;
        int m_resolution = 256;
        float m_farPlane = 100.0f;
        bool m_dirty = true;
        bool m_automaticallyPlaced = false;
        bool m_keepPlacement = false;
        bool m_relightFromAmbient = true;
        UpdateMode m_updateMode = UpdateMode::Baked;
        Projection m_projection = Projection::Box;
        int m_facesPerFrame = 2;
        float m_faceInterval = 0.0f;
        bool m_excludeOwnHierarchy = true;
        bool m_hasAutomaticPlacement = false;
        glm::vec3 m_automaticPosition{0.0f};
        glm::vec3 m_automaticSize{10.0f};
        std::unique_ptr<render::Texture> m_captureTexture;
        std::vector<float> m_capturePixels;
        std::uint64_t m_captureRevision = 0;
        HeavyPropertyCache m_captureText;
    };
}
