#pragma once

#include <functional>
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/render/QualityDetail.h"
#include <array>

#include "PlutoGE/assets/SurfaceResponseAsset.h"
#include "PlutoGE/scene/AssetReconciliation.h"
#include "PlutoGE/scene/ModelInstance.h"
#include "PlutoGE/scene/PhysicsContact.h"
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>

namespace PlutoGE::render
{
    class Material;
    class Texture;
}

namespace PlutoGE::scene
{
    class UISystem;
    class Component;
    class AmbientLightVolumeComponent;
    class AdaptiveProbeVolumeComponent;
    struct AdaptiveProbeVolume;
    class BakedLightingComponent;
    class RuntimeComponentIndex;
    class AnimationPoseBatch;
    namespace detail
    {
        class BulletShapeCache;
    }
    namespace water
    {
        class WaterSystem;
    }
    class SceneStreaming;
    class NavigationSystem;
    class Entity;
    class FoliageComponent;
    struct FoliageTypeAsset;
    class DecalComponent;
    class MeshComponent;
    class LightComponent;
    class PhysicalSkyComponent;
    class VolumetricCloudComponent;
    class WindComponent;
    class WeatherComponent;
    class HeightFogComponent;
    class FogVolumeComponent;
    class CameraComponent;
    class OutlineComponent;
    class DetailGrassComponent;
    class CanvasComponent;
    class RmlWidgetComponent;
    class ParticleSystemComponent;
    class TerrainComponent;
    struct Light;

    using EntityID = uint32_t;
    // Reflection captures a scene holds. The renderer draws with the PLUTO_MAX_IBL_CAPTURES (32) nearest the camera
    // (ReflectionCaptureConfig.h), so a level can place one per room or street.
    constexpr int kMaxIblCaptureVolumes = 256;

    struct IblCaptureVolume
    {
        glm::vec3 origin{0.0f};
        glm::vec3 size{1.0f};
        std::string environmentMapPath;
        render::Texture *environmentMapTexture = nullptr;
        float intensity = 1.0f;
        float blendDistance = 1.0f;
        // Higher priority claims overlapping space first; ties go to the smaller volume.
        int priority = 0;
        // Scale reflections by the ambient volume's irradiance (IblCaptureComponent::RelightsFromAmbient).
        bool relightFromAmbient = true;
        // Reflections look the capture up by direction alone, as if it showed surroundings at infinity, instead of
        // projecting it onto its box. For captures that move with an object (a car), whose box is no room.
        bool infiniteProjection = false;

        // A capture the renderer re-renders while the scene runs (IblCaptureComponent::UpdateMode::Realtime), instead
        // of an environment map baked in the editor. Realtime captures hold reflections only: diffuse light under them
        // stays what the scene's other ambient sources give.
        struct Realtime
        {
            // Identifies the capture from frame to frame (its component); never dereferenced.
            const void *source = nullptr;
            glm::vec3 center{0.0f};
            int resolution = 128;
            float farPlane = 100.0f;
            // Cube faces re-rendered per frame (1-6): fewer spread the cost over frames.
            int facesPerFrame = 2;
            // Seconds between face updates once all six exist: 0 renders faces every frame. A car's reflections read
            // as live at a few dozen updates a second, for a fraction of the CPU.
            float faceInterval = 0.0f;
            // Render commands of these entities are left out of the capture (the object it is attached to).
            std::vector<EntityID> excludedEntities;
        };
        std::optional<Realtime> realtime;

        [[nodiscard]] bool IsValid() const
        {
            return (environmentMapTexture != nullptr || (realtime && realtime->source)) && size.x > 0.0f &&
                   size.y > 0.0f && size.z > 0.0f;
        }
    };

    struct PhysicsRaycastHit
    {
        EntityID entityId = 0;
        glm::vec3 point{0.0f};
        glm::vec3 normal{0.0f, 1.0f, 0.0f};
        float distance = 0.0f;
        std::uint64_t foliageInstanceId = 0;
    };

    // Filters shared by the overlap and multi-hit queries. Triggers never take part in queries.
    struct PhysicsQueryOptions
    {
        // This entity and its descendants are ignored (usually the caller's own character).
        EntityID ignoredEntityId = 0;
        // When non-empty, only colliders whose entity has one of these tags count. Excludes win over includes.
        std::vector<std::string> includeTags;
        std::vector<std::string> excludeTags;
    };

    struct PhysicsRaycastRequest
    {
        glm::vec3 origin{0.0f};
        glm::vec3 direction{0.0f, -1.0f, 0.0f};
        float maxDistance = 0.0f;
    };

    // Cumulative counts of the collision work physics synchronization has done since the scene was created.
    // Read two snapshots and compare them to see what one change (a spawn, an edit) cost.
    struct PhysicsSynchronizationStats
    {
        // Bodies created in the query world (raycasts, sweeps, overlaps) and the simulation world.
        std::uint64_t queryBodiesCreated = 0;
        std::uint64_t simulationBodiesCreated = 0;
        // Times the simulation world was replaced as a whole (runtime start, ragdoll changes).
        std::uint64_t simulationWorldRebuilds = 0;
        // Collider shapes built; shared geometry (meshes, terrain) that was already built is not counted again.
        std::uint64_t collisionShapesBuilt = 0;
    };

    struct SceneUpdateTimingStats
    {
        struct ComponentTiming
        {
            std::string name;
            float totalMs = 0.0f;
            float maxInstanceMs = 0.0f;
            uint32_t callCount = 0;
            EntityID slowestEntityId = 0;
            std::string slowestEntityName;
        };

        float preparationMs = 0.0f;
        float runtimeUiMs = 0.0f;
        float componentsMs = 0.0f;
        float lateScriptsMs = 0.0f;
        float audioMs = 0.0f;
        float renderSubmissionMs = 0.0f;
        float meshSubmissionMs = 0.0f;
        float terrainSubmissionMs = 0.0f;
        float foliageSubmissionMs = 0.0f;
        float physicsMs = 0.0f;
        // Batched pose evaluation after the component pass (wall time; part of componentsMs).
        float animationPoseMs = 0.0f;
        std::uint32_t animationPoseCount = 0;
        std::vector<ComponentTiming> componentTimings;
        std::vector<ComponentTiming> animationTimings;
        std::vector<ComponentTiming> scriptUpdateTimings;
        std::vector<ComponentTiming> scriptLateUpdateTimings;
    };

    // Player quality ceilings on what the scene simulates (render/QualityDetail.h). Hosts set them each frame from the
    // graphics quality (render::GraphicsQuality::GetSimulationDetail); the defaults simulate as authored.
    using SimulationDetail = render::SimulationDetail;

    class Scene
    {
    public:
        Scene();
        ~Scene();
        SceneStreaming &GetStreaming();
        std::uint64_t GetSectionOwner(EntityID entity) const;

        Entity *AddEntity(std::unique_ptr<Entity> entity, Entity *parent = nullptr);
        void RemoveEntity(Entity *entity);
        bool InstallStaticModelInstance(StaticModelSceneInstance instance, std::string *errorMessage = nullptr);
        // Complete unpack only: every binding must already use ordinary authored resources.
        bool DetachStaticModelInstance(EntityID rootEntityId, std::string *errorMessage = nullptr);
        const std::unordered_map<EntityID, StaticModelSceneInstance> &GetStaticModelInstances() const { return m_staticModelInstances; }
        bool DestroyEntity(EntityID entityId);

        // A sound played once without an emitter entity (impacts, footsteps, UI clicks) while the runtime runs.
        struct SoundPlayback
        {
            std::string clipReference;
            glm::vec3 position{0.0f};
            bool spatial = true; // false: plays at full volume regardless of the listener (UI, music stingers)
            float volume = 1.0f;
            float pitch = 1.0f;
            float minDistance = 1.0f;
            float maxDistance = 25.0f;
            bool looping = false; // plays until StopOneShotSound (ambient beds such as water)
        };
        // Returns a handle for StopOneShotSound, or 0 when nothing will play (not running, empty or unknown clip).
        [[nodiscard]] uint64_t PlayOneShotSound(const SoundPlayback &playback);
        void StopOneShotSound(uint64_t handle);
        // Moves a playing scene sound and changes its volume (a loop following its source). False once it has ended.
        bool UpdateSoundPlayback(uint64_t handle, const glm::vec3 &position, float volume);
        // Sounds started with PlayOneShotSound that are still playing (or about to start).
        [[nodiscard]] std::size_t GetPlayingSoundCount() const { return m_sceneSounds.size(); }
        // The entity exists and is not about to be removed by a DestroyEntity earlier this frame (on it or an ancestor).
        [[nodiscard]] bool IsEntityAlive(EntityID entityId) const;
        // Rebind imported geometry while retaining explicit instance overrides.
        AssetReconciliationReport ApplyModelAssetGeneration(const std::string &sourceAssetId,
            const std::string &sourceReference, assets::AssetManager &manager, const ModelAssetSnapshot &previous);
        // Every foliage component in the scene, active or not (FoliageQueries.h searches the active ones).
        [[nodiscard]] const std::vector<FoliageComponent *> &GetFoliageComponents() const { return m_foliageComponents; }
        // After a .plutofoliage file changed: rereads it into every foliage type linked to it. Returns how many.
        std::size_t RefreshFoliageTypeAsset(const std::string &assetReference);
        // Shows unsaved settings on the foliage types linked to a file; RefreshFoliageTypeAsset goes back to the file.
        std::size_t PreviewFoliageTypeAsset(const std::string &assetReference, const FoliageTypeAsset &asset);
        std::size_t RefreshMaterialAsset(const std::string &materialAssetReference, render::Material *material);
        std::size_t RemapMaterialAsset(const std::string &oldMaterialAssetReference,
                                       const std::string &newMaterialAssetReference,
                                       render::Material *material);
        const std::vector<Entity *> &GetRootEntities() const { return m_rootEntities; }
        // Changes when entities are added, removed, reparented or reordered, or gain or lose components. Values are
        // unique across scenes, so a cache keyed on this alone cannot mistake one scene for another.
        [[nodiscard]] std::uint64_t GetStructureRevision() const { return m_structureRevision; }

        void StartRuntime();
        void StopRuntime();
        void Update(float deltaTime);
        // Optional viewport bounds use the host window's logical, top-left cursor coordinates.
        // They let late gameplay queries resample the OS cursor without changing UI event snapshots.
        void SetRuntimeUIInputOverride(const glm::vec2 &canvasSize, const glm::vec2 &mousePosition, bool pointerInside,
                                       const glm::vec4 &pointerViewport = glm::vec4(0.0f));
        [[nodiscard]] bool GetRuntimePointerViewport(glm::vec4 &viewport) const;
        void ClearRuntimeUIInputOverride();
        [[nodiscard]] bool GetRuntimeUIInputOverride(glm::vec2 &canvasSize,
                                                     glm::vec2 &mousePosition,
                                                     bool &pointerInside) const;
        [[nodiscard]] bool IsRuntimeStarted() const { return m_runtimeStarted; }
        void SetTimeScale(float timeScale);
        [[nodiscard]] float GetTimeScale() const { return m_timeScale; }
        // Values outside (0, 1] or not finite are taken as 1.
        void SetSimulationDetail(const SimulationDetail &detail);
        [[nodiscard]] const SimulationDetail &GetSimulationDetail() const { return m_simulationDetail; }
        // A paused runtime keeps submitting rendering from Update but runs no
        // scripts, UI, physics, animation or audio. StepRuntime advances exactly
        // one kRuntimeStepSeconds frame on the next Update while paused.
        static constexpr float kRuntimeStepSeconds = 1.0f / 60.0f;
        void SetRuntimePaused(bool paused) { m_runtimePaused = paused; }
        [[nodiscard]] bool IsRuntimePaused() const { return m_runtimePaused; }
        void StepRuntime() { m_runtimeStepPending = true; }
        [[nodiscard]] const SceneUpdateTimingStats &GetUpdateTimingStats() const { return m_updateTimingStats; }
        // Per-component, per-script and animation-phase breakdowns of GetUpdateTimingStats (phase totals are always
        // measured). Timing and naming every component update costs real frame time, so hosts turn it off while no
        // profiler or benchmark reads the breakdowns; their lists then stay empty.
        void SetDetailedTimingEnabled(bool enabled) noexcept { m_detailedTimingEnabled = enabled; }
        [[nodiscard]] bool IsDetailedTimingEnabled() const noexcept { return m_detailedTimingEnabled; }
        void RecordComponentTiming(const char *name, float elapsedMs, const Entity &entity);
        void RecordAnimationTiming(const char *phase, float elapsedMs, const Entity &entity);
        void RecordScriptTiming(const std::string &scriptClass, float elapsedMs, const Entity &entity, bool lateUpdate);
        [[nodiscard]] uint64_t GetUpdateSequence() const { return m_updateSequence; }
        // Gameplay time since Play started, advanced by each runtime Update (not while paused).
        struct RuntimeClock
        {
            float deltaTime = 0.0f;         // Scaled by the time scale.
            float unscaledDeltaTime = 0.0f; // Real frame time, also while the time scale is 0.
            double time = 0.0;
            double unscaledTime = 0.0;
            uint64_t frameCount = 0;
        };
        [[nodiscard]] const RuntimeClock &GetRuntimeClock() const { return m_runtimeClock; }
        static constexpr float kFixedTimeStep = 1.0f / 60.0f;
        // True during Update's component pass, while AnimationComponent::Update leaves poses for one batch after it.
        [[nodiscard]] bool IsBatchingAnimationPoses() const noexcept { return m_batchingAnimationPoses; }
        // Whether that batch samples poses across the shared task pool (on by default; off evaluates them in turn).
        void SetParallelAnimationEnabled(bool enabled) noexcept { m_parallelAnimation = enabled; }
        UISystem &GetUISystem();
        const UISystem &GetUISystem() const;
        // Ripples, splashes and water sound during play (docs/WATER.md).
        water::WaterSystem &GetWaterSystem() { return *m_waterSystem; }
        const water::WaterSystem &GetWaterSystem() const { return *m_waterSystem; }
        [[nodiscard]] bool HasNativeRuntimeUI() const;
        [[nodiscard]] bool HasRmlRuntimeUI() const;

        assets::SurfaceResponseAsset ResolveSurfaceResponse(EntityID id, bool *loaded = nullptr) const;
        Entity *FindEntityByName(const std::string &name) const; // Utility function to find an entity by name (can be useful for scripting and editor)
        Entity *FindEntityByID(EntityID id) const;               // Utility function to find an entity by its unique ID (useful for serialization and referencing)
        bool ContainsEntity(const Entity *entity) const;
        // Synchronize authoring edits before queries made outside Scene::Update.
        // Does not step simulation or rebuild an unchanged collision world.
        void SynchronizePhysicsQueries() const { RefreshPhysicsQueryCache(); }
        // During Scene::Update, re-reads collider transforms moved since the last query (render extrapolation, late
        // followers) without revalidating membership or configuration. Those are validated once per update, after
        // an invalidation, and by SynchronizePhysicsQueries, which authoring tools outside the update must use.
        void SynchronizePhysicsQueryTransforms() const;
        std::vector<Entity *> FindEntitiesByTag(const std::string &tag) const; // Utility function to find entities by tag (can be useful for scripting and editor)
        // Static-only queries reject movable rigidbodies and non-static mesh,
        // terrain or foliage components on the collider's ancestor chain.
        // Collider-only geometry without a movable rigidbody is static.
        // Tag filters match collider-owner tags; any include matches, excludes win.
        bool Raycast(const glm::vec3 &origin,
                     const glm::vec3 &direction,
                     float maxDistance,
                     PhysicsRaycastHit &hit,
                     EntityID ignoredEntityId = 0, bool staticObjectsOnly = false,
                     const std::vector<std::string> &includeTags = {},
                     const std::vector<std::string> &excludeTags = {}) const;
        // Distance is sphere-center travel to contact; ignores both entity hierarchies and triggers.
        bool SweepSphere(const glm::vec3 &from, const glm::vec3 &to, float radius,
                         PhysicsRaycastHit &hit, EntityID ignoredEntityId = 0, EntityID secondIgnoredEntityId = 0) const;
        // Entities whose solid colliders overlap the sphere or box, each reported once.
        [[nodiscard]] std::vector<EntityID> OverlapSphere(const glm::vec3 &center, float radius,
                                                          const PhysicsQueryOptions &options = {}) const;
        [[nodiscard]] std::vector<EntityID> OverlapBox(const glm::vec3 &center, const glm::vec3 &halfExtents,
                                                       const glm::quat &rotation, const PhysicsQueryOptions &options = {}) const;
        // Every solid collider the ray passes through, nearest first, one hit per collider.
        [[nodiscard]] std::vector<PhysicsRaycastHit> RaycastAll(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance,
                                                                const PhysicsQueryOptions &options = {}) const;
        // Upright capsule, total height including caps. Zero displacement tests overlap;
        // otherwise reports the first contact (including an initial overlap). Ignores triggers.
        bool QueryCapsule(const glm::vec3 &center, const glm::vec3 &displacement, float radius, float height,
                          PhysicsRaycastHit &hit, EntityID ignoredEntityId = 0) const;
        // How much (0-1) the geometry between a listener and a spatial sound muffles it, as the audio update computes
        // it. Colliders with Blocks Audio off, triggers, both entities' hierarchies and the surface the sound plays on
        // (hits within 0.3 m of the emitter) do not block.
        float ComputeAudioOcclusion(const glm::vec3 &listenerPosition, const glm::vec3 &listenerForward,
                                    const glm::vec3 &listenerUp, const glm::vec3 &emitterPosition,
                                    EntityID emitterEntityId = 0, EntityID listenerEntityId = 0,
                                    std::size_t sampleCount = 5) const;
        void RaycastBatch(const std::vector<PhysicsRaycastRequest> &requests,
                          EntityID ignoredEntityId,
                          std::vector<PhysicsRaycastHit> &hits,
                          std::vector<uint8_t> &hitResults) const;
        bool RaycastByTag(const glm::vec3 &origin,
                          const glm::vec3 &direction,
                          float maxDistance,
                          const std::string &tag,
                          PhysicsRaycastHit &hit,
                          EntityID ignoredEntityId = 0) const;
        glm::vec3 MoveKinematic(Entity &entity, const glm::vec3 &displacement, float skinWidth = 0.02f) const;
        bool AddRigidbodyForce(EntityID entityId,
                               const glm::vec3 &value,
                               bool impulse = false,
                               std::optional<glm::vec3> worldPosition = std::nullopt);
        bool GetRigidbodyVelocityAtPoint(EntityID entityId,
                                         const glm::vec3 &worldPosition,
                                         glm::vec3 &velocity) const;
        // Physics resimulation for rollback netcode: re-steps the runtime world outside the frame's own fixed
        // steps. BeginPhysicsResimulationStep() moves bodies to transforms and velocities set since the last step
        // (a rewind) and opens a fixed-update scope, so forces and raycasts behave as in FixedUpdate; the caller runs
        // its fixed-step logic, then EndPhysicsResimulationStep() steps the whole world by one fixed step and
        // dispatches collision events. Begin fails outside play or inside a fixed update. Every dynamic body in the
        // world advances, so callers rewind all of them first.
        bool BeginPhysicsResimulationStep();
        void EndPhysicsResimulationStep();
        // Forgets the touching contacts of an entity, so a contact that exists at a rewound moment reports Enter
        // again when it is resimulated.
        void ForgetCollisionContacts(EntityID entityId);
        static constexpr float kFixedPhysicsStep = 1.0f / 60.0f;
        Entity *SpawnDecal(const PhysicsRaycastHit &hit,
                           const std::string &materialAssetReference,
                           const glm::vec2 &size,
                           float depth = 0.1f,
                           float lifetime = 0.0f,
                           float fadeDuration = 0.0f);

        std::vector<Light *> GetLights() const; // Get active lights in the scene (for rendering)
        // Active lights whose owning entity passes `include` (for example a camera tag filter).
        std::vector<Light *> GetLights(const std::function<bool(const Entity &)> &include) const;
        // Editor-only key light and ambient for content authored without lights
        // (for example prefabs). It has no entity, so it is never serialized and
        // any directional light in the scene takes precedence over it.
        void SetPreviewLightingEnabled(bool enabled);
        [[nodiscard]] bool IsPreviewLightingEnabled() const { return m_previewLight != nullptr; }
        const std::vector<PhysicalSkyComponent *> &GetPhysicalSkyComponents() const;
        // The scene's baked lighting (lightmaps and the runtime lighting mode): the first enabled component on an
        // active entity, or null.
        BakedLightingComponent *GetBakedLighting() const;
        // Every Baked Lighting component outside streamed sections, switched off or not, in hierarchy order. More than
        // one is a mistake: only GetBakedLighting's is used, and their bakes share the scene's lightmap file.
        std::vector<BakedLightingComponent *> GetSceneBakedLightingComponents() const;
        // The scene's Baked Lighting even while switched off (component disabled or object inactive): the one in use,
        // else the first switched off. Null when the scene has none.
        BakedLightingComponent *FindBakedLighting() const;
        // The Baked Lighting a bake or a lighting setting writes to: the one in use; else the first switched-off one,
        // switched back on (component and its objects); else a new "Baked Lighting" object. Never a second one.
        BakedLightingComponent &EnsureBakedLighting();
        const std::vector<VolumetricCloudComponent *> &GetVolumetricCloudComponents() const;
        // Every WindComponent in hierarchy order; the renderer takes the first enabled one on an active entity.
        const std::vector<WindComponent *> &GetWindComponents() const;
        // Every WeatherComponent in hierarchy order; the renderer takes the first enabled one on an active entity.
        const std::vector<WeatherComponent *> &GetWeatherComponents() const;
        // Every HeightFogComponent in hierarchy order; the renderer takes the first enabled one on an active entity.
        const std::vector<HeightFogComponent *> &GetHeightFogComponents() const;
        // Every FogVolumeComponent in hierarchy order; the renderer draws every enabled one on an active entity.
        const std::vector<FogVolumeComponent *> &GetFogVolumeComponents() const;
        // Every CameraComponent in hierarchy order (for scene-wide lookups such as legacy camera fog).
        const std::vector<CameraComponent *> &GetCameraComponents() const;
        // Every OutlineComponent in hierarchy order (render::BuildSceneOutline skips disabled ones and inactive entities).
        const std::vector<OutlineComponent *> &GetOutlineComponents() const;
        // Every DetailGrassComponent in hierarchy order (the renderer draws those enabled on active entities).
        const std::vector<DetailGrassComponent *> &GetDetailGrassComponents() const;
        // Every registered TerrainComponent (the renderer uses those enabled on active entities).
        const std::vector<TerrainComponent *> &GetTerrainComponents() const { return m_terrainComponents; }
        void MarkShadowLightsDirty();
        void InvalidateFoliagePhysics();
        // A collider's geometry changed in place (a terrain's holes): the next physics query recreates that collider's
        // body (its signature carries the geometry's revision). Adding or removing colliders needs no call.
        void MarkColliderShapesDirty() const;
        [[nodiscard]] PhysicsSynchronizationStats GetPhysicsSynchronizationStats() const;
        void SubmitRenderCommands();
        const std::string &GetFilePath() const { return m_filePath; }
        void SetFilePath(const std::string &filePath) { m_filePath = filePath; }
        const std::string &GetEnvironmentMapPath() const { return m_environmentMapPath; }
        render::Texture *GetEnvironmentMapTexture() const { return m_environmentMapTexture; }
        bool HasEnvironmentMap() const { return m_environmentMapTexture != nullptr; }
        float GetEnvironmentIntensity() const { return m_environmentIntensity; }
        void SetEnvironmentMap(render::Texture *texture, const std::string &filePath);
        void ClearEnvironmentMap();
        void SetEnvironmentIntensity(float intensity);
        const BakedProbeVolume &GetBakedProbeVolume() const;
        std::vector<AdaptiveProbeVolumeComponent *> GetAdaptiveProbeVolumes() const;
        // The adaptive probe volume the renderer draws: the first with a usable bake, or null. One per scene is drawn.
        const AdaptiveProbeVolumeComponent *GetActiveAdaptiveProbeVolume() const;
        // The adaptive probes the renderer draws, with the settings it reads alongside: the active placed volume's, or
        // else the Baked Lighting object's automatic probes (BakedLightingComponent::HasUsableAutomaticProbes). A null
        // volume when there are neither.
        struct ActiveAdaptiveProbes
        {
            std::shared_ptr<const AdaptiveProbeVolume> volume;
            float reflectionOcclusion = 1.0f;
            float blendDistance = 0.0f;
            bool automatic = false;
        };
        ActiveAdaptiveProbes GetActiveAdaptiveProbes() const;
        std::vector<AmbientLightVolumeComponent *> GetAmbientLightVolumes() const;
        std::vector<const BakedProbeVolume *> GetBakedProbeVolumes() const;
        bool HasBakedProbeVolume() const { return !GetBakedProbeVolumes().empty(); }
        std::uint64_t GetBakedProbeRevision() const;
        void SetBakedProbeVolume(BakedProbeVolume bakedProbeVolume);
        void ClearBakedProbeVolume();
        const std::vector<IblCaptureVolume> &GetIblCaptureVolumes() const { return m_iblCaptureVolumes; }
        const std::vector<ParticleSystemComponent *> &GetParticleSystemComponents() const { return m_particleSystemComponents; }
        const std::vector<CanvasComponent *> &GetCanvasComponents() const { return m_canvasComponents; }
        const std::vector<RmlWidgetComponent *> &GetRmlWidgetComponents() const { return m_rmlWidgetComponents; }
        int AddIblCaptureVolume(IblCaptureVolume captureVolume);
        void ClearIblCaptureVolumes();

    protected:
        friend class Entity;
        friend class MeshComponent;
        // Rebuilt lazily in hierarchy order after structural edits. Enable and
        // active flags are evaluated at query time, including inactive ancestors.
        void InvalidateEnvironmentComponents()
        {
            m_environmentComponentsDirty = true;
        }
        void RefreshEnvironmentComponents() const;
        mutable bool m_environmentComponentsDirty = true;
        mutable std::vector<LightComponent *> m_environmentLights;
        mutable std::vector<PhysicalSkyComponent *> m_physicalSkies;
        mutable std::vector<BakedLightingComponent *> m_bakedLighting;
        mutable std::vector<VolumetricCloudComponent *> m_volumetricClouds;
        mutable std::vector<WindComponent *> m_winds;
        mutable std::vector<WeatherComponent *> m_weathers;
        mutable std::vector<HeightFogComponent *> m_heightFogs;
        mutable std::vector<FogVolumeComponent *> m_fogVolumes;
        mutable std::vector<CameraComponent *> m_cameras;
        mutable std::vector<OutlineComponent *> m_outlines;
        mutable std::vector<DetailGrassComponent *> m_detailGrass;
        void AddLight(Light *light) { m_lights.push_back(light); }
        void RemoveLight(Light *light)
        {
            auto it = std::find(m_lights.begin(), m_lights.end(), light);
            if (it != m_lights.end())
            {
                m_lights.erase(it);
            }
        }
        void QueueMeshRenderUpdate(MeshComponent *meshComponent);
        void QueueRenderSubtree(Entity *entity);
        void RegisterMeshComponent(MeshComponent *meshComponent);
        void UnregisterMeshComponent(MeshComponent *meshComponent);
        void RegisterTerrainComponent(TerrainComponent *terrainComponent);
        void UnregisterTerrainComponent(TerrainComponent *terrainComponent);
        void RegisterFoliageComponent(FoliageComponent *foliageComponent);
        void UnregisterFoliageComponent(FoliageComponent *foliageComponent);
        void RegisterParticleSystemComponent(ParticleSystemComponent *particleSystemComponent);
        void UnregisterParticleSystemComponent(ParticleSystemComponent *particleSystemComponent);
        void RegisterDecalComponent(DecalComponent *decalComponent);
        void UnregisterDecalComponent(DecalComponent *decalComponent);
        void RegisterCanvasComponent(CanvasComponent *canvasComponent);
        void UnregisterCanvasComponent(CanvasComponent *canvasComponent);
        void RegisterRmlWidgetComponent(RmlWidgetComponent *widgetComponent);
        void UnregisterRmlWidgetComponent(RmlWidgetComponent *widgetComponent);

    private:
        // Entity lifecycle hooks own runtime discovery invalidation.
        void RegisterRuntimeComponent(Component *component);
        void UnregisterRuntimeComponent(Component *component);
        void InvalidateRuntimeHierarchy();
        std::unique_ptr<RuntimeComponentIndex> m_runtimeComponents;
        // Poses AnimationComponent::Update leaves pending during the component pass, evaluated right after it.
        std::unique_ptr<AnimationPoseBatch> m_animationPoses;
        bool m_batchingAnimationPoses = false;
        bool m_parallelAnimation = true;
        friend class SceneStreaming;
        // Returns the section file's entity IDs mapped to the fresh ones its entities were given.
        std::unordered_map<EntityID, EntityID> AdoptSectionEntities(Scene &source, std::uint64_t section);
        void InvalidateSectionNavigation();
        bool m_sectionNavigationDirty = false;
        void UnloadSectionEntities(std::uint64_t section);
        std::unordered_map<EntityID, std::uint64_t> m_sectionOwners;
        std::unique_ptr<SceneStreaming> m_streaming;
        struct PhysicsQueryCache;
        struct RuntimePhysicsState;
        struct PendingRigidbodyForce
        {
            EntityID entityId = 0;
            glm::vec3 value{0.0f};
            std::optional<glm::vec3> worldPosition;
            bool impulse = false;
        };

        std::string m_name;
        // Declared first so generation readers are destroyed after borrowing entities.
        std::unordered_map<EntityID, StaticModelSceneInstance> m_staticModelInstances;
        std::vector<std::unique_ptr<Entity>> m_entityStorage;
        std::unordered_map<EntityID, Entity *> m_entitiesById;
        std::vector<Entity *> m_rootEntities;
        void NoteStructureChanged();
        std::uint64_t m_structureRevision = 0;
        std::vector<MeshComponent *> m_meshComponents;
        std::unordered_set<MeshComponent *> m_dirtyRenderMeshes, m_dynamicRenderMeshes;
        std::vector<std::uint64_t> m_removedRenderProducers;
        std::shared_ptr<const void> m_renderSceneLifetime = std::make_shared<const int>(0);
        std::uint64_t m_meshContentEpoch = 0;
        std::unordered_map<MeshComponent *, std::uint64_t> m_renderMeshRevisions;
        std::vector<TerrainComponent *> m_terrainComponents;
        std::vector<FoliageComponent *> m_foliageComponents;
        std::vector<ParticleSystemComponent *> m_particleSystemComponents;
        std::vector<DecalComponent *> m_decalComponents;
        std::vector<CanvasComponent *> m_canvasComponents;
        std::vector<RmlWidgetComponent *> m_rmlWidgetComponents;
        std::vector<Light *> m_lights;
        std::unique_ptr<Light> m_previewLight;
        std::string m_filePath;
        std::string m_environmentMapPath;
        render::Texture *m_environmentMapTexture = nullptr;
        float m_environmentIntensity = 1.0f;
        bool m_runtimeStarted = false;
        bool m_runtimePaused = false;
        bool m_runtimeStepPending = false;
        float m_timeScale = 1.0f;
        SimulationDetail m_simulationDetail;
        float m_shaderTime = 0.0f;
        float m_physicsTimeAccumulator = 0.0f;
        SceneUpdateTimingStats m_updateTimingStats;
        bool m_detailedTimingEnabled = true;
        std::vector<IblCaptureVolume> m_iblCaptureVolumes;
        std::unordered_set<uint64_t> m_activeCollisionPairs;
        struct TriggerState;
        std::unique_ptr<TriggerState> m_triggerState;
        struct SceneSound
        {
            uint64_t key = 0;
            std::string clipPath;
            SoundPlayback playback;
            float occlusion = 0.0f;
            bool pending = true;
        };
        std::vector<SceneSound> m_sceneSounds;
        uint64_t m_nextSceneSoundSerial = 1;
        std::vector<EntityID> m_pendingDestroyEntities;
        std::unordered_set<EntityID> m_pendingDestroyEntityIds;
        // Collider shapes for the query world, the simulation world and triggers. Bodies own their shapes; the cache
        // only remembers shared ones, so destruction order does not matter.
        mutable std::unique_ptr<detail::BulletShapeCache> m_collisionShapes;
        mutable PhysicsSynchronizationStats m_physicsSyncStats;
        mutable std::unique_ptr<PhysicsQueryCache> m_physicsQueryCache;
        uint64_t m_updateSequence = 0;
        RuntimeClock m_runtimeClock;
        bool m_updateInProgress = false;
        std::unique_ptr<RuntimePhysicsState> m_runtimePhysicsState;
        std::vector<PendingRigidbodyForce> m_pendingRigidbodyForces;
        bool m_inFixedScriptUpdate = false;
        struct RuntimeUIInputOverride
        {
            glm::vec2 canvasSize{0.0f};
            glm::vec2 mousePosition{0.0f};
            bool pointerInside = false;
            glm::vec4 pointerViewport{0.0f};
        };
        std::optional<RuntimeUIInputOverride> m_runtimeUIInputOverride;
        std::unique_ptr<UISystem> m_uiSystem;
        std::unique_ptr<water::WaterSystem> m_waterSystem;
        void CollectEntitySubtree(Entity *entity, std::vector<Entity *> &entities) const;
        bool RemoveEntityRecursive(Entity *current, Entity *target);
        void FlushPendingDestroyEntities();
        PhysicsQueryCache &GetPhysicsQueryCache() const;
        void RefreshPhysicsQueryCache() const;
        void RefreshPhysicsQueryMembership() const;
        void SynchronizePhysicsQueryBodyTransforms() const;
        // Colliders came, went or were reconfigured: the next query reconciles bodies with the scene's colliders,
        // keeping every unchanged one.
        void InvalidatePhysicsQueryMembership() const;
        void ResetRuntimePhysicsState();
        void RestoreRuntimePhysicsTransforms();
        void ApplyRuntimePhysicsRenderExtrapolation(float remainderTime);
        void RebuildRuntimePhysicsState(const std::vector<Entity *> &physicsEntities,
                                        const std::vector<Entity *> &activeEntities);
        void SyncPhysicsQueryTransform(const Entity &entity) const;
        // The foliage instance behind a hit on a Bullet collision object's compound child; 0 for anything else.
        [[nodiscard]] std::uint64_t FindFoliageInstance(const void *collisionObject, int childIndex, bool runtimeWorld) const;
        void StepPhysics(float deltaTime);
        // Moves dynamic Bullet bodies to entity transforms and rigidbody velocities changed since the last step.
        void SynchronizeDynamicBodiesFromEntities();
        // Keys are MakeCollisionPairKey pairs; contacts are seen from the pair's lower entity ID.
        void DispatchCollisionEvents(std::unordered_map<uint64_t, CollisionContact> currentCollisionPairs);
        // Trigger colliders against moving bodies, after each fixed step: OnTriggerEnter/Exit on both entities.
        void UpdateTriggers();
        [[nodiscard]] std::vector<EntityID> OverlapShape(const void *bulletShape, const glm::vec3 &position, const glm::quat &rotation,
                                                         const PhysicsQueryOptions &options) const;
    };
}
