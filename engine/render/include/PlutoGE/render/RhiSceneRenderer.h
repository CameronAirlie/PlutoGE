#pragma once
#include "PlutoGE/render/AdaptiveProbeTextures.h"
#include "PlutoGE/render/LocalLightSelection.h"
#include "PlutoGE/render/RhiTerrainLayerCache.h"
#include "PlutoGE/render/GraphicsQuality.h"
#include "PlutoGE/render/RenderingSettings.h"
#include "PlutoGE/render/RenderCommandView.h"
#include "PlutoGE/render/CameraCommandSelection.h"

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/TextureCompression.h"
#include "PlutoGE/render/TextureStreaming.h"
#include "PlutoGE/render/DynamicResolution.h"

#include <algorithm>
#include <compare>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

namespace PlutoGE::scene
{
    class Scene;
    struct AdaptiveProbeVolume;
    struct Light;
    struct ParticleCpuData;
}

namespace PlutoGE::render
{
    class RhiSkinningExecutor;
    class RhiSkinnedShadowBounds;
    struct RhiSkinningJob;
    class RhiDrawPreparationCache;
    class RealtimeReflectionCaptures;
    class BakedCapturePrefilter;
    class RhiTextureCompression;
    class RhiTextureStreaming;
    class DirectionalShadowCascadeRetention;
    class SunOcclusionBuilder;
    struct ParticleInstanceKey;
    struct RhiSceneTimingStats
    {
        float commandTranslationMs = 0.0f;
        float visiblePreparationMs = 0.0f;
        float shadowPreparationMs = 0.0f;
        float giPreparationMs = 0.0f;
        // Rigid meshes DDGI's scene left out because they are not Static while others are (VctSceneSelection.h), and
        // how many of those are level-sized (VctLargeExcludedMeshRadius). Zero without DDGI.
        std::size_t giExcludedMeshes = 0, giExcludedLargeMeshes = 0;
        float batchingMs = 0.0f;
        std::size_t reusedDrawPackets = 0;
        std::size_t rebuiltDrawPackets = 0;
        float translationPreparationMs = 0.0f;
        float meshUploadMs = 0.0f;
        float skinningDeformationMs = 0.0f;
        float skinningUploadMs = 0.0f;
        std::size_t gpuSkinningDispatches = 0, gpuSkinningVertices = 0, gpuSkinningPaletteBytes = 0;
        float textureReadMs = 0.0f;
        float textureUploadMs = 0.0f;
        std::size_t meshUploadCount = 0;
        // Of meshUploadCount, those whose CPU work was done ahead on a worker (PrepareMeshUpload).
        std::size_t preparedMeshUploads = 0;
        std::size_t skinningUpdateCount = 0;
        std::size_t skinningVertexCount = 0;
        std::size_t textureUploadCount = 0;
        // Material textures replaced by block-compressed uploads this frame, and encodes still running.
        std::size_t compressedTextureUploads = 0;
        std::size_t pendingTextureCompressions = 0;
        // Texture streaming (TextureStreaming.h): streamed uploads, their resident bytes against the budget, uploads
        // swapped to new levels this frame and reloads still running.
        std::size_t streamedTextures = 0;
        std::uint64_t streamedTextureBytes = 0, textureStreamingBudgetBytes = 0;
        std::size_t streamedTextureChanges = 0, pendingTextureStreams = 0;
        // The dynamic resolution scale this frame rendered at (1 when disabled), and its render size.
        float dynamicResolutionScale = 1.0f;
        std::uint32_t renderWidth = 0, renderHeight = 0;
        float sceneSetupMs = 0.0f;
        float renderRecordingMs = 0.0f;
        float beginFrameMs = 0.0f;
        float shadowRecordingMs = 0.0f;
        float instancePreparationMs = 0.0f;
        float instanceBinningMs = 0.0f;
        float geometryRecordingMs = 0.0f;
        bool parallelRecording = false;   // Shadows and geometry recorded on worker threads.
        float postProcessRecordingMs = 0.0f;
        float cameraCompositionMs = 0.0f;
        float temporalUpscalerMs = 0.0f;
        float submitMs = 0.0f;
        float totalMs = 0.0f;
        std::size_t visibleDrawCount = 0;
        std::size_t visibleInstanceCount = 0;
        std::size_t shadowCandidateCount = 0;
        // Skinned shadow-only casters skipped (not deformed) because they cannot
        // shadow any receiver in this view.
        std::size_t skinnedShadowCastersOutOfReach = 0;
        // Rigid casters dropped because the full list exceeded the VSM caster capacity.
        std::size_t rigidShadowCastersOutOfReach = 0;
        // Casters dropped beyond their producer's own shadow distance (RenderCommand::maxShadowDistance).
        std::size_t shadowCastersBeyondShadowDistance = 0;
        // Cascades that kept last frame's projection (DirectionalShadowCascadeRetention).
        std::size_t retainedShadowCascades = 0;
        // Casters skipped by cascades too coarse to resolve them (BasicLighting::shadowCasterMinimumTexels).
        std::size_t shadowCastersBelowTexelSize = 0;
        // Hardware ray-traced GI: instances in the top level, and whether it was rebuilt this frame.
        std::size_t rayTracedInstances = 0, rayTracedSkippedInstances = 0, rayTracedOutOfRangeInstances = 0;
        bool rayTracedSceneRebuilt = false;
        // Whether ray-traced reflections (the SSR effect's Ray Traced option) traced this frame, or why not.
        std::string rayTracedReflectionStatus = "Off";
        // Local light shadow mask: slots used, how many are traced against the world, and the world source.
        std::size_t lightVisibilitySlots = 0, tracedShadowLights = 0, rayTracedMovingInstances = 0;
        // Local lights shaded, and those that light the view but missed the PLUTO_MAX_LOCAL_LIGHTS budget.
        std::size_t shadedLocalLights = 0, droppedLocalLights = 0;
        // Spot lights whose cookie found no atlas layer (PLUTO_LIGHT_COOKIE_CAPACITY distinct cookies a frame).
        std::uint32_t overflowedLightCookies = 0;
        // Local lights with a shadow map in the local shadow atlas, and casters left without one (FrameStats).
        std::size_t localShadowMaps = 0, droppedLocalShadows = 0;
        std::string lightOcclusionSource;
        std::size_t recordedGeometryDepthDrawCount = 0;
        std::uint32_t geometryColorOutputs = 0;
        std::size_t geometryParameterCreates = 0, geometryParameterReuses = 0;
        std::size_t recordedGeometryDrawCount = 0;
        std::size_t recordedGeometryInstanceCount = 0;
        std::size_t viewCulledInstanceCount = 0;
        std::size_t impostorDrawCount = 0;
        std::size_t glassPanes = 0, glassSnapshots = 0;
        std::size_t glassDepthSnapshots = 0, glassSnapshotReuseHits = 0;
        bool fogScatteringVolume = false;
        std::size_t reusedOpaqueBatchGroups = 0, rebuiltOpaqueBatchGroups = 0, rebuiltOpaqueBatchDraws = 0;
        float glassBoundsCpuMs = 0, glassGroupingCpuMs = 0, glassDamageCpuMs = 0;
        float glassCopyRecordingCpuMs = 0, glassDrawRecordingCpuMs = 0;
        std::size_t sharedDrawPacketHits = 0;
        std::size_t glassFullFootprints = 0;
        std::uint64_t glassSnapshotPixels = 0;
        std::array<std::size_t, 5> glassBoundsReasons{}, glassGroupBoundaries{};
        std::size_t pointShadowAtlasUpdates = 0, pointShadowAtlasCacheHits = 0, pointShadowDraws = 0;
        std::size_t pointShadowFaceUpdates = 0, pointShadowFaceHits = 0, pointShadowObjectUploads = 0, pointShadowMaterialUploads = 0;
        std::size_t pointShadowStaticFaceUpdates = 0; // Static layer faces redrawn (PointShadowLayers).
        std::array<std::size_t, 4> pointShadowInvalidations{};
        std::size_t materialPreparations = 0, materialPreparationHits = 0;
        std::size_t graphSpecializedDraws = 0, graphInterpretedDraws = 0;
        std::array<std::uint64_t, 4> geometryTriangles{};
        rhi::Extent2D renderSize{}, outputSize{};
        GeometryDiagnosticMode geometryDiagnosticMode = GeometryDiagnosticMode::None;
        OcclusionMode occlusionMode = OcclusionMode::Off;
        OcclusionStats occlusion;
        bool occlusionActive = false;
        // GPU instance culling's latest diagnostics, when it binned anything (BasicRenderer::FrameStats::instanceCulling).
        InstanceCullingStats instanceCulling;
        // This frame's GPU-binned draws and the multi-draw batches they share (BasicRenderer::FrameStats).
        std::size_t gpuBinnedDraws = 0, gpuBinnedBatches = 0;
        float directionalShadowSoftness = 0.0f;
        unsigned skinningParticipants = 1;
        float skinningDispatchMs = 0, skinningCallerMs = 0, skinningWaitMs = 0, skinningMergeMs = 0;
        unsigned ssrSteps = 0, ssrRefinementSteps = 0;
        rhi::Extent2D ssrTraceSize{};
        std::size_t recordedShadowDrawCount = 0;
        std::size_t recordedShadowInstanceCount = 0;
        std::size_t shadowObjectUploadCount = 0;
        std::size_t shadowCascadeUpdateCount = 0;
        // Cascade caster draws of closed meshes that drew only their faces toward the light.
        std::size_t shadowFaceCulledDrawCount = 0;
        // Batched cascade caster draws that read only the packed position stream (12 bytes a vertex, not 72).
        std::size_t positionStreamShadowDrawCount = 0;
        // GPU-driven opaque: draws and multi-draw calls, calls drawn from compacted visible commands, and the
        // latest read-back totals of compacted and visible commands (valid once read back).
        std::size_t gpuDrivenDrawCount = 0, gpuDrivenBatchCount = 0, gpuDrivenCountBatchCount = 0;
        std::size_t gpuDrivenCompactedCommands = 0, gpuDrivenVisibleCommands = 0;
        bool gpuDrivenCompactionValid = false;
        // Indirect commands (draw clusters of split draws count one each) and draws split into clusters.
        std::size_t gpuDrivenCommandCount = 0, gpuDrivenClusteredDrawCount = 0;
        bool gpuDrivenClustersTested = false;
        // DDGI's Reflection Trace (BasicRenderer::FrameStats): texels traced, or why a requested trace was skipped.
        std::uint32_t ddgiReflectionTraceTexels = 0;
        const char *ddgiReflectionTraceSkipped = nullptr;
        // Full-screen post passes (bloom composite, exposure apply) folded into the fused tone and color pass.
        std::size_t fusedPostPassCount = 0;
        // TAA this frame: resolves run as the compute pass, and resolves that upsampled the render to the output.
        std::size_t computeTaaResolveCount = 0;
        std::size_t taaUpsampledResolveCount = 0;
        std::uint32_t outputWidth = 0, outputHeight = 0;
        std::size_t shadowCascadeCacheHitCount = 0;
        std::size_t shadowCascadeTargetCount = 0;
        VirtualShadowStats virtualShadows;
        bool virtualShadowsActive = false;
        std::string directionalShadowStatus = "Disabled";
        // Pixels the deferred probe resolve covered (BasicFrameStats::deferredProbePixels); zero when it was skipped.
        std::uint64_t deferredProbePixels = 0;
        // Shadowmask (Shadowmask.h): whether it is on, why static casters stayed in the realtime shadow maps (null when
        // they left), and the pixels the realtime sun shadow was filtered over (zero when the pass was skipped).
        bool shadowmask = false;
        const char *shadowmaskStaticCastersKept = nullptr;
        // The camera's DDGI or SSGI was left out because the scene's baked lighting asks for it (Realtime GI: Off
        // While Baked).
        bool realtimeGiSkippedForBake = false;
        std::uint64_t realtimeShadowPixels = 0;
        // Deferred capture reflections (BasicFrameStats::deferredCaptures): whether lightmapped surfaces left captures
        // to the pass, and the pixels it covered; and whether static surfaces read the exact shadow mask alone.
        bool deferredCaptures = false;
        std::uint64_t deferredCapturePixels = 0;
        bool directionalShadowMaskOnly = false;
        std::array<std::size_t, 4> recordedShadowDrawsByCascade{};
    };

    struct TemporalUpscalerStatus
    {
        rhi::TemporalUpscalerOptions options;
        rhi::Extent2D renderSize;
        rhi::Extent2D outputSize;
        bool requested = false;
        bool active = false;
        // The upscaler is active but receives the full output resolution, so
        // it provides temporal reconstruction without a raster cost saving.
        bool nativeInput = false;
        std::string reason;
    };

    class Mesh;
    class Texture;
    class IPostProcessEffect;
    struct RenderCommand;

    // Scene translation and GPU asset cache shared by editor and runtime
    // hosts. Pixel acquisition is injected so this layer never depends on a
    // particular asset decoder.
    class RhiSceneRenderer
    {
    public:
        bool SetGraphicsQuality(const GraphicsQuality &quality) noexcept
        {
            if (!quality.IsValid()) return false;
            if (m_graphicsQuality != quality)
            {
                ResetTemporalHistory();
                // Texture resolution is the device's, shared with every renderer on it: applied once per change
                // (the latest change wins), never each frame, so views at different tiers do not upload in turn.
                m_pendingTextureResolution = quality.GetTextureResolution();
            }
            m_graphicsQuality = quality;
            return true;
        }
        // Replaces the matching BasicLighting fields (occlusion culling) of every view rendered. The image is
        // unchanged, so temporal history survives a change.
        // Also applies the project's texture streaming choice (RenderingSettings::textureStreaming).
        void SetRenderingSettings(const RenderingSettings &settings);
        RhiSceneRenderer();
        ~RhiSceneRenderer();
        using TexturePixelReader = std::function<std::vector<std::byte>(const Texture &)>;

        bool Initialize(rhi::IRenderDevice &device, const BasicRendererShaderPackage &shaders);
        void Shutdown();
        void SetImmediateTextureUploads(bool enabled) noexcept
        {
            m_immediateTextureUploads = enabled;
        }
        // Block compression of material textures (TextureCompression.h). Renderers on one device share their
        // texture caches, so this applies to all of them; changing whether it is enabled re-uploads every texture.
        // Defaults to TextureCompressionSettings::FromEnvironment(). With immediate texture uploads, textures are
        // encoded before their first use instead of in the background.
        void SetTextureCompression(const TextureCompressionSettings &settings);
        // Mip streaming of block-compressed material textures (TextureStreaming.h), shared by every renderer on the
        // device. Off unless enabled here or by PLUTO_TEXTURE_STREAMING=1.
        void SetTextureStreaming(const TextureStreamingSettings &settings);
        [[nodiscard]] const TextureCompressionSettings &GetTextureCompression() const noexcept
        {
            return m_textureCompressionSettings;
        }
        // Automatic render resolution (DynamicResolution.h): the render size the view would otherwise use (native,
        // or the temporal upscaler's quality mode) is scaled each frame from completed GPU timings of this
        // renderer's submissions. Render targets are rebuilt when the scale changes level; a temporal upscaler
        // keeps its history across levels. Needs device GPU timing (Vulkan); without it the scale stays at its
        // maximum. Replace the decision with SetDynamicResolutionPolicy.
        void SetDynamicResolution(const DynamicResolutionSettings &settings);
        void SetDynamicResolutionPolicy(std::unique_ptr<IDynamicResolutionPolicy> policy);
        [[nodiscard]] const DynamicResolutionSettings &GetDynamicResolution() const noexcept
        {
            return m_dynamicResolutionSettings;
        }
        void InvalidateAssetCache();
        // Sets the device's material texture resolution. A change retires every upload that may have dropped levels,
        // so materials re-prepare and upload again at the new resolution (exact-use uploads keep theirs).
        void ApplyTextureResolution(const TextureResolutionPolicy &policy);
        void SetSubmissionLabel(std::string label);
        // BasicRenderer::SetGpuInstanceCulling, kept across Initialize.
        void SetGpuInstanceCulling(bool enabled);
        // BasicRenderer::SetGpuInstanceBatching, kept across Initialize.
        void SetGpuInstanceBatching(bool enabled);
        // Camera-stack layers render the same immutable scene pose. Reuse the
        // base view's vertex streams and previous-frame positions for one Render.
        // Camera/depth/temporal reconstruction histories remain view-local.
        void ReuseSkinningForFrame(const RhiSceneRenderer &source);
        // Camera-stack layers share the base view's viewpoint. The next Render
        // samples the base view's directional VSM and skips its own directional
        // caster preparation. Local-light shadows remain view-local.
        void ReuseDirectionalShadowsForFrame(VirtualShadowReceivers receivers) noexcept
        { m_reusedShadowReceivers = receivers; }
        // Scene-wide effects (oceans and particle systems) belong to the main
        // view. Secondary views disable them but keep the scene's lights.
        void SetSceneEffectsEnabled(bool enabled) noexcept
        { m_sceneEffectsEnabled = enabled; m_particleEffectsEnabled = enabled; }
        void SetParticleEffectsEnabled(bool enabled) noexcept { m_particleEffectsEnabled = enabled; }
        // Realtime reflection captures (IblCaptureComponent::UpdateMode::Realtime) are rendered by the view that
        // begins a frame's recording, before it. Views that render captures themselves turn them off.
        void SetRealtimeReflectionCapturesEnabled(bool enabled) noexcept { m_realtimeReflectionCapturesEnabled = enabled; }
        // BasicRenderer::SetAsyncComputeEnabled, for the renderer Initialize created.
        void SetAsyncComputeEnabled(bool enabled) noexcept;
        void SetTransparentBackground(bool enabled) noexcept { m_transparentBackground = enabled; }
        // Screen-space outlines for the following frames: visible commands owned by each layer's entities are
        // outlined in that layer's style, later layers on top. Layers without entities and past MaxOutlineLayers are
        // dropped; an empty span turns outlines off. The layers are copied.
        void SetOutlines(std::span<const OutlineLayer> layers);
        void SetTemporalUpscalerOptions(rhi::TemporalUpscalerOptions options) noexcept
        {
            if (m_upscalerOptions == options)
                return;
            const bool reconstructionChanged =
                m_upscalerOptions.technology != options.technology ||
                m_upscalerOptions.quality != options.quality ||
                m_upscalerOptions.hdr != options.hdr ||
                m_upscalerOptions.autoExposure != options.autoExposure;
            if (reconstructionChanged && m_device &&
                m_upscalerOptions.technology != rhi::TemporalUpscaler::None)
                m_device->ReleaseTemporalUpscalerContext(m_upscalerContextId);
            m_upscalerOptions = options;
            if (reconstructionChanged)
            {
                m_upscalerStatus = {};
                ResetTemporalHistory();
            }
        }
        void ResetTemporalHistory() noexcept
        {
            if (m_renderer)
                m_renderer->ResetTemporalHistory();
            ++m_skinningHistoryEpoch;
            m_upscalerHistoryValid = false;
            m_temporalFrameIndex = 0;
            m_previousTemporalJitterNdc = glm::vec2(0.0f);
        }
        // The texture array holding the scene's resident lightmap pages (GetResidency's slots), for tests.
        [[nodiscard]] rhi::TextureHandle GetLightmapAtlasTexture() const { return m_lightmapAtlas.Get(); }
        bool Render(std::uint32_t width, std::uint32_t height, const CameraData &cameraData,
                    const BasicLighting &lighting, RenderCommandView commands,
                    RenderCommandView shadowCommands,
                    std::span<IPostProcessEffect *const> postProcessEffects = {},
                    std::span<const BasicPostProcessEffect> atmosphereEffects = {},
                    const TexturePixelReader &texturePixelReader = {},
                    PostProcessDebugView debugView = PostProcessDebugView::None, bool submit = true,
                    const scene::Scene *scene = nullptr,
                    // When set, only these lights illuminate the view instead of every scene light.
                    std::optional<std::span<scene::Light *const>> lights = std::nullopt,
                    const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve = {}, bool linearOutput = false,
                    std::optional<glm::vec2> sharedClipJitter = std::nullopt,
                    BasicRenderer::RecordingMode recordingMode = BasicRenderer::RecordingMode::Begin);

        // Render in two phases, so a render thread can record a frame while the game simulates the next one.
        // Prepare does everything that reads the scene, assets and render commands (translation, visibility, GI
        // selection, particles, decals, uploads of new resources) and returns what recording needs. Record records
        // and, when the frame asked for it, submits; it reads only the PreparedFrame, this renderer and its device
        // resources. A PreparedFrame borrows this renderer's preparation caches: record it before the next Prepare,
        // and do not call this renderer from another thread while Record runs. Render is Prepare then Record.
        // Realtime reflection captures are the exception: Prepare records them, so a frame with captures has begun its
        // recording by the time Prepare returns (PreparedFrame::recordingMode is then Append).
        struct PreparedFrame
        {
            glm::mat4 viewProjection{1.0f};
            BasicLighting lighting;
            std::span<const BasicDraw> draws, shadowDraws, giDraws;
            // The first outlineCount entries: each outline layer's style and prepared draws.
            std::array<BasicOutlineLayer, MaxOutlineLayers> outlines{};
            std::size_t outlineCount = 0;
            std::span<const BasicParticleDraw> particles;
            std::vector<BasicPostProcessEffect> effects;
            std::vector<BasicDecalDraw> decals;
            // The scene's detail grass (BasicRenderer::SetDetailGrass); Record hands it over for its frame.
            std::vector<BasicDetailGrassField> detailGrass;
            // Sun occlusion past the shadow maps (BasicRenderer::SetSunOcclusion): null layers without terrain, sun, fog or
            // distant shadows.
            SunOcclusionLayers sunOcclusion;
            PostProcessDebugView debugView = PostProcessDebugView::None;
            bool useTemporalUpscaler = false;
            std::optional<rhi::TemporalUpscalerFrame> upscalerFrame;
            glm::mat4 unjitteredViewProjection{1.0f};
            bool submit = true;
            BasicRenderer::BeforeTemporalResolve beforeTemporalResolve;
            bool linearOutput = false;
            std::optional<glm::vec2> sharedClipJitter;
            BasicRenderer::RecordingMode recordingMode = BasicRenderer::RecordingMode::Begin;
            rhi::Extent2D renderSize{}, outputSize{};
            bool virtualShadowCapacityFallback = false;
            // The shader-graph clock the frame was prepared with; Record pins it on its thread.
            ScopedShaderGraphClock::Values clock;
            float preparationMs = 0.0f, recordingSetupMs = 0.0f;
        };
        [[nodiscard]] std::optional<PreparedFrame> Prepare(
            std::uint32_t width, std::uint32_t height, const CameraData &cameraData, const BasicLighting &lighting,
            RenderCommandView commands, RenderCommandView shadowCommands,
            std::span<IPostProcessEffect *const> postProcessEffects = {},
            std::span<const BasicPostProcessEffect> atmosphereEffects = {}, const TexturePixelReader &texturePixelReader = {},
            PostProcessDebugView debugView = PostProcessDebugView::None, bool submit = true,
            const scene::Scene *scene = nullptr, std::optional<std::span<scene::Light *const>> lights = std::nullopt,
            const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve = {}, bool linearOutput = false,
            std::optional<glm::vec2> sharedClipJitter = std::nullopt,
            BasicRenderer::RecordingMode recordingMode = BasicRenderer::RecordingMode::Begin);
        void Record(PreparedFrame &frame);

        [[nodiscard]] const glm::mat4 &GetInverseViewProjection() const noexcept;
        [[nodiscard]] const glm::mat4 &GetPreviousViewProjection() const noexcept;

        [[nodiscard]] rhi::TextureHandle GetColorTexture() const noexcept;
        // HDR output (BasicRenderer::SetDisplayHeadroom), kept across Initialize.
        void SetDisplayHeadroom(float headroom) noexcept
        {
            m_displayHeadroom = headroom;
            if (m_renderer)
                m_renderer->SetDisplayHeadroom(headroom);
        }
        [[nodiscard]] rhi::TextureHandle GetDisplayHdrTexture() const noexcept
        {
            return m_renderer ? m_renderer->GetDisplayHdrTexture() : rhi::TextureHandle{};
        }
        [[nodiscard]] rhi::TextureHandle GetDepthTexture() const noexcept;
        [[nodiscard]] rhi::TextureHandle GetNormalTexture() const noexcept;
        [[nodiscard]] rhi::TextureHandle GetMaterialTexture() const noexcept;
        [[nodiscard]] rhi::TextureHandle GetMotionTexture() const noexcept;
        [[nodiscard]] rhi::TextureHandle GetCoverageTexture() const noexcept;
        [[nodiscard]] std::size_t GetSceneCommandCount() const noexcept { return m_sceneCommandCount; }
        [[nodiscard]] std::size_t GetDrawCount() const noexcept { return m_drawCount; }
        // The adaptive probe volume's textures and paging state (diagnostics, tests).
        [[nodiscard]] const AdaptiveProbeTextures &GetAdaptiveProbeTextures() const noexcept { return m_adaptiveProbes; }
        [[nodiscard]] const RhiSceneTimingStats &GetTimingStats() const noexcept { return m_timingStats; }
        [[nodiscard]] const TemporalUpscalerStatus &GetTemporalUpscalerStatus() const noexcept
        {
            return m_upscalerStatus;
        }

    private:
        // Prepare without the realtime reflection captures before it.
        std::optional<PreparedFrame> PrepareView(
            std::uint32_t width, std::uint32_t height, const CameraData &cameraData, const BasicLighting &lighting,
            RenderCommandView commands, RenderCommandView shadowCommands,
            std::span<IPostProcessEffect *const> postProcessEffects,
            std::span<const BasicPostProcessEffect> atmosphereEffects, const TexturePixelReader &texturePixelReader,
            PostProcessDebugView debugView, bool submit, const scene::Scene *scene,
            std::optional<std::span<scene::Light *const>> lights,
            const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve, bool linearOutput,
            std::optional<glm::vec2> sharedClipJitter, BasicRenderer::RecordingMode recordingMode);

        GraphicsQuality m_graphicsQuality;
        // Set when the quality changes; the next Prepare applies it to the device's shared texture cache.
        std::optional<TextureResolutionPolicy> m_pendingTextureResolution;
        // Which scene lights each frame shades and gives shadow maps (by importance, with hysteresis).
        LocalLightSelector m_localLightSelector;
        RenderingSettings m_renderingSettings;
      bool m_immediateTextureUploads = false;
      bool m_sceneEffectsEnabled = true;
      bool m_particleEffectsEnabled = true;
      bool m_transparentBackground = false;
      // SetOutlines' layers, each with its entities sorted and unique.
      std::vector<OutlineLayer> m_outlineLayers;
      std::vector<const RenderCommand *> m_outlineCommands;
      std::string m_submissionLabel = "Scene";
      bool m_gpuInstanceCulling = true;
      bool m_gpuInstanceBatching = true;
      rhi::IRenderDevice *m_device = nullptr;
      std::unique_ptr<BasicRenderer> m_renderer;
      float m_displayHeadroom = 0.0f;
      std::unique_ptr<RhiSkinningExecutor> m_skinningExecutor;
      std::unique_ptr<RhiDrawPreparationCache> m_drawPreparation;
      // Created when a scene first has a realtime reflection capture.
      std::unique_ptr<RealtimeReflectionCaptures> m_realtimeReflectionCaptures;
      // GPU prefilter of baked captures; absent without its shader, when the CPU builds them (BuildBakedCapture).
      std::unique_ptr<BakedCapturePrefilter> m_bakedCapturePrefilter;
      // Frames a baked capture's atlas outlives its residency (SelectResidentCaptures).
      static constexpr std::uint64_t CaptureRetainFrames = 600;
      std::uint64_t m_captureFrame = 0, m_captureSerial = 0;
      bool m_realtimeReflectionCapturesEnabled = true;
      // Producers' impostors with their atlases uploaded, by albedo atlas (cleared with the texture caches).
      // By atlas and switch radius: foliage types sharing a mesh may move their cards to different distances.
      std::map<std::pair<const Texture *, float>, std::shared_ptr<const BasicImpostor>> m_impostors;
      struct CachedMesh
      {
          std::weak_ptr<const void> lifetime;
          BasicMesh mesh;
          std::unordered_map<std::uint64_t, std::uint32_t> canonicalGeometry;
          std::unordered_map<std::uint64_t, ShadowGeometryCluster> localBounds;
          std::uint64_t contentRevision = 0;
          // Everything that distinguishes this mesh's instanced LOD chains (BasicDraw::instanceLods).
          struct InstanceLodKey
          {
              std::uint32_t submesh = 0, minimumLod = 0;
              bool handsOverToImpostor = false;
              float distanceScale = DefaultLodDistanceScale;
              auto operator<=>(const InstanceLodKey &) const = default;
          };
          std::map<InstanceLodKey, std::shared_ptr<const BasicInstanceLodChain>> instanceLods;
          // Each submesh's shadow caster LOD chain (BasicDraw::shadowCasterLods), by submesh.
          std::unordered_map<std::size_t, std::shared_ptr<const ShadowCasterLodChain>> shadowCasterLods;
          // PreparedMeshUpload::closedSubmeshes.
          std::vector<std::uint8_t> closedSubmeshes; // bytes, not bits: workers write them in parallel
      };
      std::unordered_map<const Mesh *, CachedMesh> m_meshes;
      struct SkinnedMesh
      {
          std::weak_ptr<const void> lifetime;
          BasicMesh mesh;
          std::shared_ptr<std::vector<BasicVertex>> vertices = std::make_shared<std::vector<BasicVertex>>();
          std::size_t sourceVertexCount = 0;
          std::shared_ptr<RhiGpuSkinningSource> gpuSource;
          std::vector<glm::mat4> pose;
          std::shared_ptr<RhiSkinnedShadowBounds> shadowBounds;
          std::vector<ShadowGeometryCluster> shadowClusters;
          std::uint64_t lastFrame = 0;
          std::uint64_t queuedFrame = 0;
          std::uint64_t contentRevision = 0;
          std::uint64_t historyEpoch = 0;
          // Finest LOD level any draw of this pose needs this frame, and the
          // GPU layout prefix (with its finest fully deformed level) last written.
          std::uint32_t requiredLevel = 0;
          std::uint32_t deformedVertexCount = 0;
          std::uint32_t deformedLevel = 0;
          std::uint64_t growthFrame = 0;
          bool wasMoving = false;
          glm::vec3 boundsCenter{0};
          glm::vec3 boundsExtents{-1};
          float boundsRadius = 0;
      };
      struct PendingSkinning
      {
          SkinnedMesh *entry;
          const Mesh *mesh;
          const std::vector<glm::mat4> *pose;
          bool changed, topologyChanged, upload, hasHistory;
          std::size_t jobIndex;
      };
      std::vector<PendingSkinning> m_pendingSkinning;
      // Indices into m_pendingSkinning whose shadow bounds refit this flush.
      std::vector<std::size_t> m_skinningRefits;
      // Entries deformed earlier this frame that a later list or view needs at a finer LOD.
      std::vector<SkinnedMesh *> m_skinningGrowth;
      std::vector<RhiSkinningJob> m_skinningJobs;
      std::vector<const RenderCommand *> m_directionalShadowCommands;
      // The camera's commands without shadow-only ones (RenderCommand::shadowOnly), for one Prepare.
      CameraCommandSelection m_cameraCommands;
      std::unique_ptr<DirectionalShadowCascadeRetention> m_cascadeRetention;
      // A shared model can have multiple independently animated owners.
      struct SkinningCache
      {
          struct ShadowBounds
          {
              std::weak_ptr<const void> lifetime;
              std::uint64_t contentRevision = 0;
              std::shared_ptr<RhiSkinnedShadowBounds> bounds;
              std::shared_ptr<RhiGpuSkinningSource> gpuSource;
          };
          std::unordered_map<const Mesh *, std::unordered_map<const std::vector<glm::mat4> *, SkinnedMesh>> meshes;
          std::unordered_map<const Mesh *, ShadowBounds> shadowBounds;
      };
      std::shared_ptr<SkinningCache> m_skinningCache = std::make_shared<SkinningCache>();
      std::optional<std::pair<std::uint64_t, std::uint64_t>> m_reusedSkinningFrame;
      VirtualShadowReceivers m_reusedShadowReceivers;
      bool m_borrowedSkinningCache = false;
      std::uint64_t m_skinningFrame = 0;
      // Per-view material/packet aging must not follow a borrowed camera's clock.
      std::uint64_t m_preparationFrame = 0;
      std::uint64_t m_skinningHistoryEpoch = 0;
      struct TextureVersion { std::weak_ptr<const void> lifetime; std::uint64_t identity, revision; };
      // Immutable material images belong to the device, not an individual camera.
      // Keep one allocation across editor/game/secondary views on that device.
      struct CachedTexture
      {
          rhi::Texture texture;
          rhi::Format format = rhi::Format::R8G8B8A8Unorm;
          // Some use needs the exact RGBA8 texels (shader graphs, impostors, painted maps): never compress it.
          bool keepUncompressed = false;
          // Compression was queued, or decided against, for this upload; otherwise the next compressible use asks.
          bool compressionDecided = false;
          // Largest mip levels left out of this upload (TextureResolutionPolicy); exact uses need them all.
          std::uint32_t droppedLevels = 0;
          [[nodiscard]] rhi::TextureHandle Get() const noexcept { return texture.Get(); }
      };
      struct TextureCache
      {
          std::unordered_map<const Texture *, CachedTexture> srgb, linear, normal;
          // Material texture resolution every upload on the device takes (GraphicsQuality::textureDetail).
          TextureResolutionPolicy resolution;
          // Shared by every renderer on the device, like the caches it fills.
          std::shared_ptr<RhiTextureCompression> compression;
          std::shared_ptr<RhiTextureStreaming> streaming;
          // Uploads replaced while renderers on the device may still hold them. Renderers sharing the cache prepare
          // and record on their own schedules (render textures, camera layers), and keep prepared draws between
          // Prepares, so a replaced texture lives until every renderer has prepared its materials since the
          // replacement (`residency` versus each renderer's `preparedResidency`), and the device has completed the
          // submission pending at that point.
          struct RetiredTexture
          {
              rhi::Texture texture;
              std::uint64_t residency = 0;
              std::optional<std::uint64_t> releaseSubmission;
          };
          std::vector<RetiredTexture> retired;
          // Each live renderer's residencyRevision as of its last material preparation.
          std::vector<std::weak_ptr<const std::uint64_t>> preparedResidency;
          std::unordered_map<const Texture *, TextureVersion> versions;
          // Each read texture's mean: raw channels (linear data) and its colour decoded from sRGB (alpha raw).
          struct Mean { glm::vec4 raw{0.0f}, srgb{0.0f}; };
          std::unordered_map<const Texture *, Mean> means;
          std::uint64_t residencyRevision = 1;
          RhiTerrainLayerCache terrainLayers;
      };
      std::shared_ptr<TextureCache> m_textureCache;
      // The scene's sun occlusion layers, kept between frames (SunOcclusionBuilder.h).
      std::shared_ptr<SunOcclusionBuilder> m_sunOcclusion;
      TextureCompressionSettings m_textureCompressionSettings = TextureCompressionSettings::FromEnvironment();
      TextureStreamingSettings m_textureStreamingSettings = TextureStreamingSettings::FromEnvironment();
      // This renderer's TextureCache::preparedResidency entry.
      std::shared_ptr<std::uint64_t> m_preparedResidency = std::make_shared<std::uint64_t>(0);
      struct CachedIblCapture
      {
          TextureVersion version;
          rhi::Texture atlas;
          std::array<glm::vec4, 9> irradiance{};
          std::uint32_t resolution = 1; // the atlas' face resolution (a power of two)
          std::uint64_t serial = 0;     // unique per build: BasicIblCapture::revision
          std::uint64_t lastResident = 0;
      };
      std::unordered_map<const Texture *, CachedIblCapture> m_iblCaptures;
      rhi::Texture m_diffuseProbeAtlas;
      // The scene's resident lightmap pages (BakedLightingComponent::GetResidency), updated when its residency
      // revision changes: slots whose serial changed are rewritten in place, or the texture is re-created.
      rhi::Texture m_lightmapAtlas;
      const scene::Scene *m_lightmapScene = nullptr;
      std::uint64_t m_lightmapRevision = 0;
      glm::uvec2 m_lightmapSize{0};
      std::vector<LightmapEncoding> m_lightmapLayers;
      std::vector<std::uint64_t> m_lightmapSlotSerials; // per slot of m_lightmapAtlas: what it holds, completely
      // The slot being written a band of rows per frame (a streamed section's), and how far it has got.
      struct LightmapSlotUpload
      {
          std::uint32_t slot = 0;
          std::uint64_t serial = 0;
          std::uint32_t layer = 0;
          std::uint32_t row = 0;
      } m_lightmapUpload;
      bool m_lightmapSlotsPending = false;
      bool m_lightmapRowWrites = true; // the device writes rows of array slices (WriteTextureLayerRows)
      std::vector<std::uint64_t> m_lightmapHeldSerials; // what the texture before a re-creation held: written whole
      // This frame's resident reflection captures, as scene indices, and per scene capture its slot among them (-1: not
      // resident), chosen by SelectResidentCaptures.
      std::vector<std::size_t> m_residentCaptures;
      std::vector<int> m_residentCaptureIndices;
      void SelectResidentCaptures(const scene::Scene *scene, const CameraData &cameraData, const BasicLighting &lighting);
      [[nodiscard]] bool IsBakedCaptureCurrent(const CachedIblCapture &cached, const Texture &source) const;
      // The capture's irradiance and GGX atlas: recorded on the GPU into `commands` when given and the prefilter exists,
      // built on the CPU otherwise (about 0.6 s at 256 texels).
      bool BuildBakedCapture(const Texture &source, CachedIblCapture &cached, rhi::ICommandContext *commands);
      std::vector<std::uint16_t> m_lightmapRows;
      bool WriteLightmapSlots(const LightmapResidency &residency);
      std::uint32_t m_lightmapLayerCount = 1;
      int m_lightmapSkyVisibilityLayer = -1;
      int m_lightmapDirectionalityLayer = -1;
      void UploadLightmapAtlas(const scene::Scene *scene, BasicLighting &lighting);
      // The scene's adaptive probe volume (docs/ADAPTIVE_PROBE_VOLUMES.md): its index and probe data, uploaded when
      // the bake changes, with the bricks of the streamed sections loaded now paged in (AdaptiveProbeTextures).
      // Refresh runs before the frame's draws, so probe debug spheres find their probes' slots.
      void RefreshAdaptiveProbeVolume(const scene::Scene *scene);
      void UploadAdaptiveProbeVolume(const scene::Scene *scene, BasicLighting &lighting);
      AdaptiveProbeTextures m_adaptiveProbes;
      std::shared_ptr<const scene::AdaptiveProbeVolume> m_adaptiveProbeSource;
      const void *m_adaptiveProbeSections = nullptr; // the Baked Lighting component whose loaded sections were applied
      std::uint64_t m_adaptiveProbeSectionsRevision = 0;
      std::array<glm::vec4, 4> m_adaptiveProbeLanes{};
      bool m_adaptiveProbeFailed = false; // the current source does not fit the textures
      int m_diffuseProbeHitPointRow = 0, m_diffuseProbeSummaryRow = 0;
      const scene::Scene *m_diffuseProbeScene = nullptr;
      std::uint64_t m_diffuseProbeRevision = 0;
      // One CPU-only job bounds worker count and temporary image memory.
      std::future<std::vector<std::byte>> m_normalMipJob;
      const Texture *m_pendingNormalSource = nullptr;
      std::weak_ptr<const void> m_pendingNormalLifetime;
      std::uint64_t m_pendingNormalRevision = 0;
      std::uint32_t m_pendingNormalWidth = 0;
      std::uint32_t m_pendingNormalHeight = 0;
      std::size_t m_sceneCommandCount = 0;
      std::size_t m_drawCount = 0;
      // Per-emitter draws, then the same billboards in one global depth order.
      std::vector<BasicParticleDraw> m_particleDraws, m_orderedParticleDraws;
      std::vector<ParticleInstanceKey> m_particleInstanceKeys;
      std::vector<std::pair<const scene::ParticleCpuData *, float>> m_sortedParticles;
      RhiSceneTimingStats m_timingStats;
      std::uint64_t m_temporalFrameIndex = 0;
      glm::vec2 m_previousTemporalJitterNdc{0.0f};
      rhi::TemporalUpscalerOptions m_upscalerOptions;
      bool m_previousUpscalerOrthographic = false;
      glm::mat4 m_previousUpscalerViewProjection{1.0f};
      rhi::Extent2D m_previousRenderSize;
      rhi::Extent2D m_previousOutputSize;
      // The render size before dynamic resolution scaling, whose change resets every temporal history.
      rhi::Extent2D m_previousMaximumRenderSize;
      // The scale for the next frame, from GPU timings; null when disabled.
      [[nodiscard]] float UpdateDynamicResolution();
      DynamicResolutionSettings m_dynamicResolutionSettings;
      std::unique_ptr<IDynamicResolutionPolicy> m_dynamicResolution;
      // (pending submission when prepared, scale) of recent frames, to match GPU results with their scale.
      std::deque<std::pair<std::uint64_t, float>> m_dynamicResolutionFrames;
      std::uint64_t m_dynamicResolutionObservation = 0;
      bool m_upscalerHistoryValid = false;
      TemporalUpscalerStatus m_upscalerStatus;
      std::uint64_t m_upscalerContextId = 0;
    };
}
