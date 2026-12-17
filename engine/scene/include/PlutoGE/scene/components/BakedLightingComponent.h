#pragma once

#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/scene/HeavyPropertyCache.h"
#include "PlutoGE/scene/components/Component.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace PlutoGE::scene
{
    using EntityID = std::uint32_t;

    // Whether static geometry uses baked lighting at runtime. Serialized by value: append new modes only.
    enum class SceneLightingMode : std::uint8_t
    {
        // Every light is realtime; lightmaps are ignored (dynamic GI such as DDGI or SSGI supplies bounce light).
        Realtime,
        // Static geometry samples its lightmap; lights follow their Mode (Realtime, Mixed or Baked).
        Baked,
    };

    // How a Mixed directional light's shadows reach static geometry while baked lighting is active. Serialized by
    // value: append new modes only.
    enum class MixedShadowMode : std::uint8_t
    {
        // Every caster casts realtime shadows; the baked shadow mask only adds static shadows beyond the realtime
        // shadow distance (and when a graphics preset turns realtime shadows off).
        Realtime,
        // Static geometry's shadows come from the bake (lightmaps, and ambient volumes for surfaces without them);
        // only moving objects cast realtime shadows, which are filtered only where they can fall. Faster; static
        // shadows are as sharp as the lightmap.
        Shadowmask,
    };

    // Whether realtime GI effects (DDGI, SSGI) still run while baked lighting is active. Serialized by value: append
    // new modes only.
    enum class RealtimeGiMode : std::uint8_t
    {
        // They run as in a realtime scene. Lightmapped surfaces keep their baked light; the effects light the rest.
        AlongsideBake,
        // They are left out of every view: lightmaps light static geometry and ambient volumes light everything else.
        // On Bistro (docs/dev/static-lighting-plan.md) this saved 2.9 ms of an 8.8 ms frame.
        OffWhileBaked,
    };

    // How the lightmap bake samples. Saved with the scene, so every bake of it is reproducible.
    struct LightmapBakeSettings
    {
        float texelsPerUnit = 4.0f;  // lightmap texels per metre before the atlas budget scales them down
        int maxAtlasSize = 2048;     // the atlas' width and height limit, in texels
        // Pages of maxAtlasSize the bake may fill before it lowers the density. Scenes saved before the setting load
        // as 1, the single page they baked into.
        int maxPages = 4;
        int padding = 2;             // empty texels around every chart, so bilinear reads never bleed
        int directShadowSamples = 16; // shadow rays per texel for soft (sun-softness) shadows
        int indirectSamples = 128;   // gather rays per texel
        int skyVisibilitySamples = 64; // rays per texel for the sky visibility layer (reflection occlusion); 0: none
        int bounces = 2;             // diffuse bounces (1: light reflected once off a surface)
        float bounceStrength = 1.0f; // scales every bounce; 1 is physically based
        bool denoise = true;         // edge-aware filtering of the gathered light
        // Whether texels keep where their light comes from, so normal maps on lightmapped surfaces see it
        // (render::LightmapEncoding::Directionality). Off for scenes saved before the setting existed.
        render::LightmapDirectionality directionality = render::LightmapDirectionality::DominantDirection;

        bool operator==(const LightmapBakeSettings &) const = default;
    };
    void SanitizeLightmapBakeSettings(LightmapBakeSettings &settings);
    // GPU memory of one atlas page under these settings, in MiB (RGBA16F, one slice per layer the bake writes).
    int LightmapPageMegabytes(const LightmapBakeSettings &settings);

    // A draw's identity in a bake: its entity and submesh.
    struct LightmapKey
    {
        EntityID entity = 0;
        std::uint32_t submesh = 0;
        bool operator==(const LightmapKey &) const = default;
    };
    struct LightmapKeyHash
    {
        std::size_t operator()(const LightmapKey &key) const noexcept
        {
            return std::hash<std::uint64_t>{}((std::uint64_t(key.entity) << 32) ^ key.submesh);
        }
    };

    // Everything one lightmap bake produced.
    struct LightmapBakeOutput
    {
        std::shared_ptr<const render::LightmapAtlas> atlas;
        // The saved atlas (a project:// reference); empty until the editor or a tool writes it.
        std::string atlasReference;
        std::unordered_map<LightmapKey, render::LightmapRect, LightmapKeyHash> rects;
        // The directional light whose static shadows the atlas' alpha holds, and its direction (towards the scene)
        // at bake time; zero when no Mixed directional light took part.
        glm::vec3 shadowMaskDirection{0.0f};
        bool hasShadowMask = false;
    };

    // The scene's baked lighting: the runtime lighting mode, the lightmap bake settings and the last bake's output
    // (the atlas, saved beside the scene's assets, and where each static draw's texels are). One per scene; the
    // first enabled, active one counts. Meshes look their rect up when they rebuild render commands, and a new bake
    // marks them for rebuilding. See docs/BAKED_LIGHTING.md.
    class BakedLightingComponent : public TypedComponent<BakedLightingComponent>
    {
    public:
        void Update(float) override {}
        bool RequiresFrameUpdate() const override { return false; }

        std::vector<Property> Serialize() const override;
        std::vector<Property> SerializeEditableProperties() const;
        std::vector<Property> SerializeForInspector() const override { return SerializeEditableProperties(); }
        std::vector<Property> SerializeShared() const override;
        void Deserialize(const std::vector<Property> &properties) override;
        // A missing "Lightmap Rects" keeps the current bake.
        void DeserializeKeepingHeavyData(const std::vector<Property> &properties) override { Deserialize(properties); }
        std::uint64_t GetHeavyDataRevision() const override { return m_bakeRevision; }

        SceneLightingMode GetLightingMode() const { return m_mode; }
        void SetLightingMode(SceneLightingMode mode);
        MixedShadowMode GetMixedShadows() const { return m_mixedShadows; }
        void SetMixedShadows(MixedShadowMode mode);
        // How strongly lightmapped surfaces' baked sky visibility occludes their sky reflections, 0..1 (as an
        // ambient volume's Reflection Occlusion does for the surfaces it lights).
        float GetReflectionOcclusion() const { return m_reflectionOcclusion; }
        void SetReflectionOcclusion(float strength);
        RealtimeGiMode GetRealtimeGi() const { return m_realtimeGi; }
        void SetRealtimeGi(RealtimeGiMode mode);
        const LightmapBakeSettings &GetBakeSettings() const { return m_settings; }
        void SetBakeSettings(LightmapBakeSettings settings);

        // A bake is loaded: an atlas and at least one rect.
        bool HasBake() const;
        // Baked lighting applies: the mode is Baked, a bake is loaded and the component is enabled and active.
        bool IsActive() const;
        const LightmapBakeOutput &GetBake() const { return m_bake; }
        // The draw's rect, or an invalid one when it was not baked.
        render::LightmapRect FindRect(EntityID entity, std::uint32_t submesh) const;
        // Replaces the bake and marks every mesh in the scene to rebuild its render commands.
        void SetBake(LightmapBakeOutput bake);
        void ClearBake();
        // Names the file the bake's atlas was saved to (LightmapFile.h), so the scene saves the bake and loads it again.
        // The atlas and rects in memory are unchanged.
        void SetAtlasReference(std::string reference);
        // Loads the atlas named by the bake's reference when it is not in memory (scene load). Returns false and
        // leaves the bake without an atlas when the file is missing or unreadable.
        bool LoadAtlas(std::string *error = nullptr);

        // Changes with the mode, the bake and the atlas; the renderer re-uploads the atlas when it changes.
        std::uint64_t GetRevision() const { return m_revision; }

    private:
        void Touch(bool bakeChanged);
        void MarkMeshesDirty() const;

        SceneLightingMode m_mode = SceneLightingMode::Baked;
        // New scenes default to shadowmask; scenes saved before the setting load as Realtime, as they rendered.
        MixedShadowMode m_mixedShadows = MixedShadowMode::Shadowmask;
        float m_reflectionOcclusion = 1.0f;
        // New scenes leave realtime GI off while baked; scenes saved before the setting load as AlongsideBake.
        RealtimeGiMode m_realtimeGi = RealtimeGiMode::OffWhileBaked;
        LightmapBakeSettings m_settings;
        LightmapBakeOutput m_bake;
        std::uint64_t m_revision = 0;
        std::uint64_t m_bakeRevision = 0;
        HeavyPropertyCache m_rectText;
    };

    class Scene;

    // What Mixed Shadows does in a scene right now, for the editor. Shadowmask applies under the conditions the
    // renderer checks (render/SceneEnvironment.cpp ResolveBakedLighting); the message says which one is missing.
    struct MixedShadowsStatus
    {
        bool shadowmask = false; // static geometry's sun shadows come from the bake
        bool warning = false;    // something needs the user's attention (a rebake, a light's Mode)
        std::string message;
    };
    MixedShadowsStatus DescribeMixedShadows(const Scene &scene);
}
