#pragma once
#include "PlutoGE/scene/AdaptiveProbeVolume.h"

#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/HeavyPropertyCache.h"
#include "PlutoGE/scene/components/Component.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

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

    // How surfaces read the lightmap atlas between texel centres. Serialized by value: append new filters only.
    enum class LightmapFilter : std::uint8_t
    {
        // One hardware bilinear read: cheapest, but texels show as diamonds and steps where light changes quickly.
        Bilinear,
        // A cubic B-spline over 4x4 texels in four bilinear reads (Unity's and Unreal's lightmap filter): smooth
        // gradients and shadow edges at a slight blur. Needs the default 2 texels of chart padding.
        Bicubic,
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
    // Bake quality presets: how many rays a texel traces and how many bounces it gathers. Resolution, atlas limits and
    // the rest are left as they are. Settings that match no preset read as Custom.
    enum class LightmapQuality
    {
        Draft,    // fast and noisy: checking light placement
        Standard, // the defaults
        High,     // cleaner dim corners, about four times the bake time
        Custom,
    };
    LightmapQuality GetLightmapQuality(const LightmapBakeSettings &settings);
    void ApplyLightmapQuality(LightmapBakeSettings &settings, LightmapQuality quality);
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

    using LightmapRectMap = std::unordered_map<LightmapKey, render::LightmapRect, LightmapKeyHash>;
    using SceneSectionID = std::uint64_t;

    // A streamed section's share of a bake: its static draws' texels, in an atlas of its own that loads and unloads
    // with the section (SceneStreaming). Rects are keyed by the entity IDs in the section's scene file; a loaded
    // section's entities get fresh IDs, which BakedLightingComponent::AttachSection maps them to.
    struct LightmapSectionBake
    {
        std::string scene;          // the section's scene, as Streamed Sections names it
        std::string atlasReference; // the saved atlas; empty until the editor or a tool writes it
        // In memory after a bake, until saved; otherwise read when the section streams in.
        std::shared_ptr<const render::LightmapAtlas> atlas;
        LightmapRectMap rects;
        // The section's Ambient Light Volumes, baked with the scene around them, by the section file's entity IDs. They
        // replace whatever bake the section file holds when it streams in (ApplySectionVolumes).
        std::map<EntityID, std::shared_ptr<const BakedProbeVolume>> volumes;
    };

    // Everything one lightmap bake produced.
    struct LightmapBakeOutput
    {
        // The scene's own static draws; null when every lightmapped draw is in a streamed section.
        std::shared_ptr<const render::LightmapAtlas> atlas;
        // The saved atlas (a project:// reference); empty until the editor or a tool writes it.
        std::string atlasReference;
        LightmapRectMap rects;
        // The directional light whose static shadows the atlas' alpha holds, and its direction (towards the scene)
        // at bake time; zero when no Mixed directional light took part.
        glm::vec3 shadowMaskDirection{0.0f};
        bool hasShadowMask = false;
        // Streamed sections baked with the scene (BakedLightingComponent's Streamed Sections).
        std::vector<LightmapSectionBake> sections;
        // The renderer's page size, the largest page of any atlas in the bake, so pages of the scene and of every
        // section share one texture array whatever loads. Zero without sections: the scene's atlas' own size.
        glm::uvec2 pageSize{0};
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
        LightmapFilter GetLightmapFilter() const { return m_filter; }
        void SetLightmapFilter(LightmapFilter filter);

        // Automatic probes (docs/ADAPTIVE_PROBE_VOLUMES.md): with no Adaptive Probe Volume in the scene, the bake fits
        // an adaptive probe volume to the static geometry by itself (FitAutomaticProbeBounds) and keeps it here, so
        // moving objects are lit everywhere without a box to place. Placed volumes override it.
        static constexpr float kMinAutomaticProbeSpacing = 0.25f, kMaxAutomaticProbeSpacing = 32.0f;
        bool GetAutomaticProbes() const { return m_automaticProbes; }
        void SetAutomaticProbes(bool automatic);
        // The finest spacing the automatic probes ask for; coarser levels are 3 and 9 times it, and the bake widens all
        // of them when the scene would exceed the probe budget.
        float GetAutomaticProbeSpacing() const { return m_automaticProbeSpacing; }
        void SetAutomaticProbeSpacing(float spacing);
        // The baked automatic probes; null before a bake or when the scene has volumes of its own.
        const std::shared_ptr<const AdaptiveProbeVolume> &GetAutomaticProbeVolume() const { return m_automaticVolume; }
        // A new bake: not yet saved, so the reference clears until SetAutomaticProbeReference names its file.
        void SetAutomaticProbeVolume(AdaptiveProbeVolume volume);
        void ClearAutomaticProbeVolume();
        const std::string &GetAutomaticProbeReference() const { return m_automaticReference; }
        void SetAutomaticProbeReference(std::string reference) { m_automaticReference = std::move(reference); }
        // The automatic probes light the scene: Automatic Probes on, the mode Baked, a bake loaded, and the component
        // enabled and active.
        bool HasUsableAutomaticProbes() const;
        // Changes with the automatic probes and every setting the renderer reads with them.
        std::uint64_t GetAutomaticProbeRevision() const { return m_automaticRevision; }
        const LightmapBakeSettings &GetBakeSettings() const { return m_settings; }
        void SetBakeSettings(LightmapBakeSettings settings);

        // Scenes streamed into this one at runtime (SceneManager.LoadAdditive) whose static meshes the bake lightmaps,
        // each in an atlas of its own. They light and shadow each other and this scene. References as the scripts
        // load them (project:// or a project-relative path).
        const std::vector<std::string> &GetStreamedSections() const { return m_streamedSections; }
        void SetStreamedSections(std::vector<std::string> sections);

        // A bake is loaded: an atlas and at least one rect, of this scene or of a streamed section (volumes alone do not
        // count).
        bool HasBake() const;
        // Baked lighting applies: the mode is Baked, a bake is loaded and the component is enabled and active.
        bool IsActive() const;
        const LightmapBakeOutput &GetBake() const { return m_bake; }
        // The draw's rect in the renderer's texture array (GetResidency), or an invalid one when it was not baked or
        // its section's pages are not loaded.
        render::LightmapRect FindRect(EntityID entity, std::uint32_t submesh) const;
        // Replaces the bake and marks every mesh in the scene to rebuild its render commands.
        void SetBake(LightmapBakeOutput bake);
        void ClearBake();
        // Names the file the bake's atlas was saved to (LightmapFile.h), so the scene saves the bake and loads it again.
        // The atlas and rects in memory are unchanged.
        void SetAtlasReference(std::string reference);
        // The same for a streamed section's atlas (an index into GetBake().sections).
        void SetSectionAtlasReference(std::size_t section, std::string reference);
        // Loads the atlas named by the bake's reference when it is not in memory (scene load). Returns false and
        // leaves the bake without an atlas when the file is missing or unreadable. Section atlases load with their
        // sections.
        bool LoadAtlas(std::string *error = nullptr);

        // Streamed sections at runtime (SceneStreaming). The bake of the section whose scene file is at `path` (as
        // the asset manager resolves it), as an index into GetBake().sections, or -1.
        int FindSectionBake(const std::filesystem::path &path) const;
        // Puts a section's pages in free slots of the residency before its entities load, so the renderer can upload
        // them while the section waits (SceneStreaming): `atlas` is the section bake's atlas. The scene's own pages and
        // other sections' never move. False when the atlas does not fit the bake's page size or too many are loaded.
        bool ReserveSection(SceneSectionID id, std::size_t sectionBake, std::shared_ptr<const render::LightmapAtlas> atlas,
                            std::string *error = nullptr);
        // Whether a renderer has every slot of the section's pages (render::LightmapUploadLedger). True for a section
        // with no pages, and while nothing renders the scene or baked lighting is not active: nothing waits then.
        bool IsSectionUploaded(SceneSectionID id) const;
        // Gives a loaded section's static meshes their texels: `remap` maps the section file's entity IDs to the
        // loaded entities'. Reserves the section's slots unless ReserveSection already has, with the same atlas. The
        // rects apply once the slots are uploaded (PublishUploadedSections), at once when they already are.
        bool AttachSection(SceneSectionID id, std::size_t sectionBake, std::shared_ptr<const render::LightmapAtlas> atlas,
                           const std::unordered_map<EntityID, EntityID> &remap, std::string *error = nullptr);
        // Applies the rects of attached sections whose slots the renderer has since uploaded and rebuilds their meshes'
        // render commands. SceneStreaming::Pump calls it every frame.
        void PublishUploadedSections();
        // Gives a loaded section's Ambient Light Volumes their probes from this scene's bake (`remap` as for
        // AttachSection). Returns how many were applied.
        std::size_t ApplySectionVolumes(std::size_t sectionBake, const std::unordered_map<EntityID, EntityID> &remap) const;
        // Replaces the volumes a bake of ambient volumes alone produced for the section whose scene is `scene` (a
        // Streamed Sections reference), keeping its lightmaps; an entry is added for a section without them.
        void SetSectionVolumes(const std::string &scene, std::map<EntityID, std::shared_ptr<const BakedProbeVolume>> volumes);
        // Frees an unloaded (or cancelled) section's slots; its meshes are gone with it.
        void DetachSection(SceneSectionID id);
        std::size_t GetAttachedSectionCount() const { return m_attached.size(); }
        // Streamed sections loaded now, by their scene file (SceneStreaming notes each as it activates; DetachSection
        // forgets it). The adaptive probe volume draws the bricks of loaded sections (AdaptiveProbeVolume.h).
        void NoteSectionLoaded(SceneSectionID id, std::filesystem::path path);
        // Whether the section a Streamed Sections reference names is loaded.
        bool IsStreamedSectionLoaded(const std::string &reference) const;
        // Changes when a section is loaded or unloaded.
        std::uint64_t GetLoadedSectionsRevision() const { return m_loadedSectionsRevision; }

        // The pages the renderer holds now, and the revision that changes when they do.
        const render::LightmapResidency &GetResidency() const { return m_residency; }
        std::uint64_t GetResidencyRevision() const { return m_residencyRevision; }

        // ComputeLightingFingerprint (SceneBaker.h) of the scene the bake was made from, or 0 when unknown (scenes baked
        // before it was kept, or by tools that do not set it). Saved with the bake; a new or cleared bake resets it.
        std::uint64_t GetBakeFingerprint() const { return m_bakeFingerprint; }
        void SetBakeFingerprint(std::uint64_t fingerprint) { m_bakeFingerprint = fingerprint; }

        // Whether the editor rebakes the scene's lighting by itself after edits settle (as Unity's Auto Generate):
        // results show at once and are written with the scene when it is saved. Saved with the scene, so it is the
        // scene's choice, not an editor preference; the runtime ignores it.
        bool GetAutoBake() const { return m_autoBake; }
        void SetAutoBake(bool enabled) { m_autoBake = enabled; }

        // Changes with the mode, the bake and the atlas; the renderer re-uploads the atlas when it changes.
        std::uint64_t GetRevision() const { return m_revision; }

    private:
        struct AttachedSection
        {
            std::size_t bake = 0;
            std::shared_ptr<const render::LightmapAtlas> atlas;
            std::uint32_t firstSlot = 0;
            std::uint32_t pages = 0;
            // The loaded entities' rects, already in slots; in m_sectionRects once published (uploaded).
            std::vector<std::pair<LightmapKey, render::LightmapRect>> rects;
            bool published = false;
        };

        void Touch(bool bakeChanged);
        void MarkMeshesDirty() const;
        void RebuildResidency();
        void PublishSection(AttachedSection &section);
        void TouchResidency();
        glm::uvec2 PageSize() const;

        std::vector<std::string> m_streamedSections;
        std::unordered_map<SceneSectionID, AttachedSection> m_attached;
        std::unordered_map<SceneSectionID, std::filesystem::path> m_loadedSections;
        std::uint64_t m_bakeFingerprint = 0;
        std::uint64_t m_loadedSectionsRevision = 0;
        LightmapRectMap m_sectionRects; // loaded sections' rects, keyed by their loaded entities, already in slots
        render::LightmapResidency m_residency;
        std::shared_ptr<render::LightmapUploadLedger> m_uploads = std::make_shared<render::LightmapUploadLedger>();
        std::uint64_t m_residencyRevision = 0;

        SceneLightingMode m_mode = SceneLightingMode::Baked;
        // New scenes default to shadowmask; scenes saved before the setting load as Realtime, as they rendered.
        MixedShadowMode m_mixedShadows = MixedShadowMode::Shadowmask;
        float m_reflectionOcclusion = 1.0f;
        // New scenes leave realtime GI off while baked; scenes saved before the setting load as AlongsideBake.
        RealtimeGiMode m_realtimeGi = RealtimeGiMode::OffWhileBaked;
        // Every scene, older ones included, reads bicubically: the filter changes no baked data.
        LightmapFilter m_filter = LightmapFilter::Bicubic;
        bool m_automaticProbes = true;
        float m_automaticProbeSpacing = 1.0f;
        std::shared_ptr<const AdaptiveProbeVolume> m_automaticVolume;
        std::string m_automaticReference;
        std::uint64_t m_automaticRevision = 0;
        bool m_autoBake = false;
        LightmapBakeSettings m_settings;
        LightmapBakeOutput m_bake;
        std::uint64_t m_revision = 0;
        std::uint64_t m_bakeRevision = 0;
        HeavyPropertyCache m_rectText;
        HeavyPropertyCache m_sectionText;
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
