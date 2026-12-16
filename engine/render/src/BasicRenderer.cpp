#include "PlutoGE/render/VctRelighting.h"
#include "PlutoGE/render/SkyEnvironmentConfig.h"
// The horizon ring (and its wrap texel) and the sun texel fit in the sky atlas's diffuse row after the quadrature.
static_assert(PLUTO_SKY_HORIZON_SUN_X >= 14 && PLUTO_SKY_MEAN_RADIANCE_X >= 14 &&
              PLUTO_SKY_MEAN_RADIANCE_X != PLUTO_SKY_HORIZON_SUN_X && PLUTO_SKY_HORIZON_X > PLUTO_SKY_MEAN_RADIANCE_X &&
              PLUTO_SKY_HORIZON_X > PLUTO_SKY_HORIZON_SUN_X &&
              PLUTO_SKY_HORIZON_X + PLUTO_SKY_HORIZON_SAMPLES + 1 <= PLUTO_SKY_ATLAS_WIDTH);
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/FrameRetainedCache.h"
#include "PlutoGE/core/TaskPool.h"
#include "ParallelRecording.h"
#include "GeometryArena.h"
#include "ObjectStream.h"
#include "OpaqueShadowBatches.h"
#include "ClipFrustum.h"
#include "PlutoGE/render/ShadowCasterLods.h"
#include "SurfaceFeatures.h"
#include "DistantShadowLanes.h"
#include "DirectionalShadowMask.h"
#include "atmosphere/AtmosphereLuts.h"
#include "PlutoGE/render/AtmosphereConfig.h"
#include "DeferredSurfaceLighting.h"
#include "OutlinePass.h"
#include "FoliageWindDraws.h"
#include "CascadedShadowLayers.h"
#include "PointShadowLayers.h"
#include "LightClusterGrid.h"
#include "GpuDrivenOpaque.h"
#include "GpuInstanceCulling.h"
#include "DetailGrassRenderer.h"
#include "InstanceBinning.h"
#include "LtcTable.h"
#include "gi/RayQueryDdgiRaySource.h"
#include "raytracing/RayTracedReflections.h"
#include "raytracing/RayTracingScene.h"
#include "BasicSurfaceParameters.h"
#include "PlutoGE/render/RenderGraph.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/VctVolumePlacement.h"
#include "PlutoGE/render/PostProcessGraphExecutor.h"
#include "PlutoGE/render/PostProcessResourcePool.h"
#include "GlassSnapshotBounds.h"
#include "SnapshotDamageTracker.h"
#include "DecalRasterBounds.h"
#include "DeferredProbeCoverage.h"
#include "Shadowmask.h"
#include "BasicDrawBatching.h"
#include "PersistentParameterCache.h"
#include "MaterialPreparationCache.h"
#include "RhiGpuSkinning.h"
#include "DeferredProbeIrradiance.h"
#include "TemporalReconstructionPasses.h"
#include "TemporalSampling.h"
#include "screenspace/ScreenSpaceAmbientOcclusion.h"
#include "screenspace/ScreenSpaceGlobalIllumination.h"
#include "screenspace/ScreenSpaceReflections.h"
#include "gi/DdgiVolume.h"
#include "gi/VoxelDdgiRaySource.h"
#include "surfacecache/SurfaceCacheRenderer.h"
#include "lighting/LightVisibilityMask.h"
#include "lighting/LightProfileAtlas.h"
#include "lighting/LightCookieAtlas.h"
#include "lighting/LocalLightPacking.h"
#include "lighting/LocalShadowAtlasLayout.h"
#include "lighting/WorldLightOcclusionSources.h"
#include "PlutoGE/render/DdgiPacket.h"
#include "CloudNoiseVolume.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/CloudShadowMap.h"
#include "atmosphere/CloudTemporalFilter.h"
#include "atmosphere/FogFroxelVolume.h"
#include "atmosphere/FogScatteringVolume.h"
#include "atmosphere/FogMedia.h"
#include "InstanceStorage.h"
#include "PostProcessParameterBlock.h"

#include <cstddef>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <ranges>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <glm/gtc/matrix_transform.hpp>

namespace PlutoGE::render
{
    namespace
    {
        class ScopedGpuTiming
        {
        public:
            ScopedGpuTiming(rhi::ICommandContext &commands, std::string_view name) : m_commands(commands)
            { m_commands.BeginGpuScope(name); }
            ~ScopedGpuTiming() { m_commands.EndGpuScope(); }
            ScopedGpuTiming(const ScopedGpuTiming &) = delete;
            ScopedGpuTiming &operator=(const ScopedGpuTiming &) = delete;
        private:
            rhi::ICommandContext &m_commands;
        };

        constexpr std::array<std::string_view, static_cast<std::size_t>(BasicPostProcessEffectType::Count)> PostProcessScopeNames{
            "RHI Tone Mapping", "RHI Gamma Correction", "RHI FXAA", "RHI Color Grading", "RHI Chromatic Aberration",
            "RHI Bloom", "RHI Lens Flare", "RHI Motion Blur", "RHI Depth of Field", "RHI Auto Exposure",
            "RHI TAA", "RHI SSAO", "RHI SSGI", "RHI SSR", "RHI Volumetric Fog", "RHI Physical Sky",
            "RHI Volumetric Clouds", "RHI Scene Composite", "RHI VCT GI", "RHI Ocean", "RHI DDGI"};

        // A texture handle as one value, for the sets of textures progressive VCT jobs borrow.
        std::uint64_t VctTextureKey(rhi::TextureHandle texture)
        {
            return (std::uint64_t{texture.generation} << 32) | texture.index;
        }
        // Every texture a GI draw binds while voxelized or shadowed.
        template <class Visit>
        void ForEachDrawTexture(const BasicDraw &draw, Visit visit)
        {
            for (const auto texture : {draw.baseColorTexture, draw.normalTexture, draw.metallicTexture, draw.roughnessTexture,
                                       draw.emissionTexture})
                if (texture) visit(texture);
            for (const auto texture : draw.surfaceTextures)
                if (texture) visit(texture);
            for (const auto texture : draw.graphTextures)
                if (texture) visit(texture);
        }

        // MaterialParameters::hasNormalTexture (BasicLit.slang): 0 none, 1 RGB normals, 2 XY normals (BC5).
        std::uint32_t MaterialNormalMode(const BasicDraw &draw)
        {
            if (!draw.normalTexture)
                return 0u;
            return draw.normalEncoding == NormalTextureEncoding::Xy ? 2u : 1u;
        }

        // std140 mirror of TerrainLayers.slang's TerrainLayerParameters.
        struct alignas(16) BasicTerrainLayerParameters
        {
            std::array<glm::vec4, kMaxTerrainLayers> tiling{};
            std::array<glm::vec4, kMaxTerrainLayers> tint{};
            glm::vec4 parameters{0.0f}; // x layer count, y height blend
            glm::vec4 mapping{0.0f};    // x vertex layers, y triplanar, z triplanar sharpness
            std::array<glm::vec4, kMaxTerrainLayers / 4> farRoughness{};
            glm::vec4 cover{0.0f}; // x covers, y distance scale (0: cover everywhere), z nearest start (m, unscaled)
            std::array<glm::vec4, kMaxTerrainGroundCover * BasicTerrainLayers::kTerrainGroundCoverVectors> coverData{};
        };
        static_assert(sizeof(BasicTerrainLayerParameters) ==
                      16 * (2 * kMaxTerrainLayers + 3 + kMaxTerrainLayers / 4 + kMaxTerrainGroundCover * BasicTerrainLayers::kTerrainGroundCoverVectors));

        struct alignas(16) BasicMaterialParameters
        {
            glm::vec4 baseColor{1.0f};
            glm::vec2 uvScale{1.0f};
            float metallic = 0.0f;
            float roughness = 1.0f;
            glm::vec3 emission{0.0f};
            float alphaCutoff = 0.5f;
            std::uint32_t alphaMode = 0;
            std::uint32_t hasNormalTexture = 0;
            std::uint32_t hasMetallicTexture = 0;
            std::uint32_t hasRoughnessTexture = 0;
            std::uint32_t metallicChannel = 0;
            std::uint32_t roughnessChannel = 0;
            std::uint32_t flipNormalY = 0;
            std::uint32_t twoSided = 0;
            glm::vec4 subsurfaceColorStrength{1.0f, 0.35f, 0.2f, 0.0f};
            glm::vec4 subsurfaceRadiusPadding{1.0f, 0.0f, 0.0f, 0.0f};
            glm::vec4 glassParameters{0.0f, 0.0f, 1.45f, 0.01f};
            glm::vec4 attenuationColorDistance{1.0f};
            glm::vec4 glassViewport{0.0f};
            std::array<glm::vec4, 4> glassFog{};
            ShaderGraphProgramData shaderGraph;
            glm::vec4 shaderGraphFrame{0};
            glm::uvec4 emissionParameters{0};
            std::array<glm::vec4, 3> emissionChannels{};
            BasicSurfaceParameters surface; // BasicSurfaceParameters.h
            FoliageWindParameters foliageWind; // BasicLit.slang foliageWind
        };
        static_assert(sizeof(BasicMaterialParameters) ==
                      224 + sizeof(ShaderGraphProgramData) + 80 + sizeof(BasicSurfaceParameters) + sizeof(FoliageWindParameters));

        // The transparency pass's parameters, the same for every pane (BasicLit.slang TransparencyPassParameters).
        struct alignas(16) TransparencyPassParameters
        {
            // Glass's screen-space reflection trace (SSR settings).
            glm::mat4 inverseViewProjection{1.0f};
            glm::vec4 trace{0.0f};
            glm::vec4 options{0.0f};
            // The fog's scattering volume (FogScatteringLayout::Lanes); zero without one.
            glm::vec4 fogScatteringLanes{0.0f};
        };
        static_assert(sizeof(TransparencyPassParameters) == 112);

        struct alignas(16) GraphShadowMaterial
        {
            glm::vec4 alpha, color, factors, emission, cameraTime;
            ShaderGraphProgramData graph;
            FoliageWindParameters foliageWind; // DirectionalShadow.slang foliageWind
        };
        // Fog density noise drifts with the shader-graph clock. Lanes 6.x and 6.z
        // are the horizontal wind velocity (6.y is the local light contribution)
        // and lane 4.z the noise frequency. Wrapping to the lattice period keeps
        // the offset precise in long sessions without a seam.
        glm::vec3 FogNoiseWindOffset(const BasicPostProcessEffect &effect)
        {
            const float frequency = effect.parameters[4].z;
            if (frequency <= 0.0f)
                return glm::vec3(0.0f);
            const double period = CloudNoiseVolume::Size / static_cast<double>(frequency);
            const double time = ShaderGraphTimeSeconds();
            glm::vec3 offset{0.0f};
            for (const int axis : {0, 2})
                offset[axis] = static_cast<float>(std::fmod(effect.parameters[6][axis] * time, period));
            return offset;
        }

        // The LOD a chunk of an instanced draw needs: that of its instance nearest in projected size, chosen as
        // Mesh::SelectSubmeshLod would choose it for that instance alone.
        std::uint32_t InstanceChunkLod(const BasicInstanceLodChain &chain, const std::vector<glm::mat4> &models,
                                       std::size_t first, std::size_t count, const glm::vec3 &camera, float lodProjection)
        {
            float largest = 0.0f;
            for (std::size_t index = first; index < first + count; ++index)
                largest = std::max(largest, ProjectedRadius(InstanceBounds(chain, models[index]), camera, lodProjection));
            return chain.Select(largest);
        }

        // A run of consecutive instances a shadow cascade draws at one LOD (the records path's firstInstance).
        struct ShadowLodRun
        {
            std::uint32_t firstInstance = 0, instanceCount = 0, firstIndex = 0, indexCount = 0;
        };

        // The instanced caster `draw` (with a LOD chain) as the camera passes' instance chunks, each at the LOD they
        // give it (the coarsest where an impostor takes the chunk), adjacent chunks at one LOD merged. Empty when a
        // LOD lies outside the mesh: the caller then draws the whole draw at its own LOD.
        std::vector<ShadowLodRun> ShadowLodRuns(const BasicDraw &draw, std::size_t chunk, const glm::vec3 &camera, float lodProjection)
        {
            const auto &chain = *draw.instanceLods;
            const auto &models = *draw.instanceModels;
            const auto meshIndices = draw.mesh->GetIndexCount();
            std::vector<ShadowLodRun> runs;
            for (std::size_t first = 0; first < models.size(); first += chunk)
            {
                const auto count = std::min(chunk, models.size() - first);
                const auto lodIndex = std::min<std::size_t>(InstanceChunkLod(chain, models, first, count, camera, lodProjection),
                                                            chain.lods.size() - 1);
                const auto &lod = chain.lods[lodIndex];
                if (lod.firstIndex >= meshIndices) return {};
                const auto indexCount = std::min(lod.indexCount, meshIndices - lod.firstIndex);
                if (!runs.empty() && runs.back().firstIndex == lod.firstIndex && runs.back().indexCount == indexCount)
                    runs.back().instanceCount += static_cast<std::uint32_t>(count);
                else
                    runs.push_back({static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(count), lod.firstIndex, indexCount});
            }
            return runs;
        }

        GraphShadowMaterial ShadowMaterial(const BasicDraw &draw, glm::vec3 camera, float time,
                                           const FoliageWindFrame &wind)
        {
            GraphShadowMaterial data{glm::vec4(draw.uvScale,draw.alphaCutoff,draw.baseColor.a),
                draw.baseColor,glm::vec4(draw.metallic,draw.roughness,float(draw.alphaMode),0),
                glm::vec4(draw.emission,0),glm::vec4(camera,time),{},wind.Parameters(draw.foliageWind)};
            if(draw.shaderGraphProgram) data.graph=draw.shaderGraphProgram->data;
            return data;
        }

        struct alignas(16) BasicFrameParameters
        {
            glm::mat4 viewProjection{1.0f};
            glm::vec4 cameraPositionAmbient{0.0f, 0.0f, 0.0f, 0.3f};
            glm::vec4 directionalDirectionIntensity{0.4f, -0.8f, 0.3f, 1.0f};
            glm::vec4 directionalColor{1.0f};
            std::array<glm::mat4, 4> shadowMatrices{
                glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
            std::uint32_t shadowsEnabled = 0;
            std::uint32_t shadowFlipY = 0;
            float shadowDepthScale = 1.0f;
            float shadowDepthBias = 0.0f;
            std::array<glm::vec4, 4> shadowInverseResolutions{};
            glm::vec4 shadowCascadeSplits{0.0f};
            std::array<glm::vec4, 4> shadowCascadeMetrics{};
            glm::vec4 shadowCascadeParameters{0.0f};    // count, blend distance, softness, padding
            glm::vec4 shadowFilterParameters{0.0f};     // enabled, radius, render scale, depth scale
            glm::vec4 shadowFilterEdgeParameters{0.0f}; // minimum depth, normal threshold, normal softness
            glm::mat4 view{1.0f};
            glm::mat4 motionViewProjection{1.0f};
            glm::mat4 previousViewProjection{1.0f};
            std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> physicalSkyParameters{};
            glm::vec4 physicalSkySettings{0.0f}; // enabled, exposure, ambient scale, padding
            CloudOcclusionParameters cloudOcclusion{};
            glm::vec4 temporalClipOffset{0.0f}; // clip jitter xy, temporal accumulation, dither frame
            std::array<glm::vec4, 32> pointPositionRange{};
            std::array<glm::vec4, 32> pointColorIntensity{};
            std::array<glm::vec4, 32> pointSettings{};
            std::array<glm::vec4, 32> pointDirectionSpot{};
            glm::vec4 pointParameters{0.0f};
            std::array<glm::vec4, 4> iblOriginIntensity{}, iblSizeBlend{}, iblSettings{};
            std::array<glm::vec4, 36> iblIrradiance{};
            glm::vec4 probeOrigin{}, probeSize{}, probeResolution{};
            glm::vec4 probeAtlasParameters{}; // Prepared hit-point row and volume descriptors present.
            std::array<AmbientProbeVolumeParameters, PLUTO_AMBIENT_PROBE_VOLUMES> probeVolumes{};
            glm::vec4 geometryParameters{}; // Preserve receiver shadow sampling for diagnostic outputs.
            glm::mat4 lightClusterProjection{1.0f}; // LightClusterShading
            glm::vec4 lightClusterDepth{0.0f};
            std::array<glm::vec4, 32> pointShape{}; // source radius, tube axis times length
            glm::vec4 lightVisibilityParameters{0.0f}; // x the light visibility mask is present
            // Live sky for ambient volumes (SkyIrradiance.h): rgb SH coefficients, [0].w 1 when present.
            std::array<glm::vec4, 9> skyIrradiance{};
            // Weather on surfaces (SurfaceWetness.slang): x wetness 0..1; yzw reserved.
            glm::vec4 surfaceWeather{0.0f};
            // Light visibility mask slot per light id (MakeLightVisibilitySlotTable; 0 none, else slot + 1).
            LightVisibilitySlotTable lightVisibilitySlots{};
            // Lightmaps (LightmapSampling.slang): x lightmaps active, y directional mode (LightBakeMode), z 1 when the
            // atlas' alpha is the directional light's static shadow mask, w 1 under shadowmask (Shadowmask.h).
            glm::vec4 bakedLighting{0.0f};
            // Lightmap layers (LightmapSampling.slang): x the atlas texture's stacked layer count, y the sky
            // visibility layer (-1 none), z its reflection occlusion strength, w reserved.
            glm::vec4 lightmapLayers{1.0f, -1.0f, 1.0f, 0.0f};
            // Distant shadows (SunOcclusion.slang; DistantShadowLanes.h): the terrain layer, the canopy layer and their
            // fades and options.
            glm::vec4 distantTerrainShadow{0.0f};
            glm::vec4 distantCanopyShadow{0.0f};
            glm::vec4 distantShadowParameters{0.0f};
            glm::vec4 distantCanopySky{0.0f};
            // More lightmap layers (LightmapSampling.slang): x the directionality layer (-1 none); yzw reserved for
            // further encodings.
            glm::vec4 lightmapLayersExtra{-1.0f, -1.0f, -1.0f, -1.0f};
            // Contact-hardening shadows (ShadowPenumbra.slang): x tan of the directional light's angular radius (0: the
            // fixed softness tent); yzw reserved for local lights.
            glm::vec4 shadowPenumbra{0.0f};
            // Photometric light profiles (LightProfileSampling.slang) by local light id: the nadir and atlas layer (-1
            // none), and the direction of horizontal angle 0.
            std::array<glm::vec4, 32> pointProfileAxis{};
            std::array<glm::vec4, 32> pointProfileRight{};
        };
        static_assert(sizeof(BasicFrameParameters) ==
                      6400 + 16 * PLUTO_LIGHT_VISIBILITY_ID_ROWS + 16 * PLUTO_SKY_LANE_COUNT + sizeof(CloudOcclusionParameters));
        static_assert(PLUTO_FRAME_LOCAL_LIGHTS == 32, "Frame parameters carry 32 local lights");

        // The SurfaceFeature bits whose BasicLit paths this frame's parameters can reach (SurfaceFeatures.slang states
        // the test each path makes). Layers depend on the material and are narrowed per draw (DrawSurfaceFeatures).
        std::uint32_t FrameSurfaceFeatures(const BasicFrameParameters &frame)
        {
            std::uint32_t features = SurfaceLayers;
            if (frame.pointParameters.x > 0.0f) features |= SurfaceLocalLights;
            if (std::ranges::any_of(frame.iblSettings, [](const glm::vec4 &settings) { return settings.x >= 0.5f; }))
                features |= SurfaceReflectionCaptures;
            if (static_cast<int>(frame.probeOrigin.w) > 0) features |= SurfaceDiffuseVolumes;
            if (frame.bakedLighting.x > 0.5f) features |= SurfaceLightmap;
            if (frame.distantTerrainShadow.z > 0.0f || frame.distantCanopyShadow.z > 0.0f) features |= SurfaceDistantShadows;
            if (frame.shadowsEnabled != 0)
                features |= frame.shadowCascadeParameters.w > 0.5f ? SurfaceVirtualShadows : SurfaceCascadedShadows;
            if (frame.shadowsEnabled != 0 && frame.shadowPenumbra.x > 0.0f) features |= SurfaceContactHardening;
            return features;
        }

        struct alignas(16) BasicObjectParameters
        {
            glm::mat4 model{1.0f};
            glm::mat4 previousModel{1.0f};
            glm::vec4 debugParameters{0.0f}; // normalized LOD
            glm::vec4 lightmapScaleOffset{0.0f}; // LightmapRect::Packed; zero scale: not lightmapped
        };
        constexpr std::size_t kMaxInstancesPerDraw = 64;
        static_assert(OpaqueShadowBatches::Capacity == kMaxInstancesPerDraw);
        // InstancedObjectParameters in BasicLit.slang: an instanced draw's first record and shared constants.
        struct alignas(16) BasicInstanceDrawParameters
        {
            glm::uvec4 range{0u};
            glm::vec4 debugParameters{0.0f};
        };

        struct alignas(16) BasicInstanceObjectParameters
        {
            std::array<BasicObjectParameters, kMaxInstancesPerDraw> instances{};
        };
        static_assert(sizeof(BasicInstanceObjectParameters) == kMaxInstancesPerDraw * sizeof(BasicObjectParameters),
                      "Object stream blocks must match the instanced shader input");
        struct alignas(16) BasicShadowInstanceParameters
        {
            std::array<glm::mat4, kMaxInstancesPerDraw> models{};
        };

        struct alignas(16) BasicDebugViewParameters
        {
            glm::mat4 inverseViewProjection{1.0f};
            glm::vec4 cameraPosition{0.0f};
            std::uint32_t mode = 0;
            std::uint32_t flipY = 0;
            std::uint32_t zeroToOneDepth = 0;
            std::uint32_t padding = 0;
        };
        static_assert(sizeof(BasicDebugViewParameters) == 96);

        constexpr std::size_t kMaxFusedColorOperations = 8;
        struct alignas(16) ColorOperationParameters
        {
            glm::vec4 control{0.0f};
            std::array<glm::vec4, PLUTO_POST_PROCESS_LANES> parameters{};
        };
        struct alignas(16) FusedColorParameters
        {
            glm::vec4 header{0.0f};
            glm::vec4 prefix{0.0f}; // bloom intensity, bloom on, exposure on (FusedColor.slang)
            std::array<ColorOperationParameters, kMaxFusedColorOperations> operations{};
        };
        static_assert(sizeof(ColorOperationParameters) == 16 + 16 * PLUTO_POST_PROCESS_LANES);
        static_assert(sizeof(FusedColorParameters) == 32 + kMaxFusedColorOperations * sizeof(ColorOperationParameters));

        int ColorOperationCode(BasicPostProcessEffectType type)
        {
            switch (type)
            {
            case BasicPostProcessEffectType::ToneMapping: return 0;
            case BasicPostProcessEffectType::GammaCorrection: return 1;
            case BasicPostProcessEffectType::ColorGrading: return 2;
            default: return -1;
            }
        }

        struct alignas(16) VctVoxelParameters
        {
            glm::vec3 volumeOrigin{0.0f}; float volumeSize = 1.0f;
            std::uint32_t resolution = 1, hasDirectionalLight = 0;
            float secondaryBounce = 0.0f;
            std::uint32_t bounceCascade = 0;
            glm::vec4 lightDirectionIntensity{0.0f};
            glm::vec4 lightColor{0.0f};
            std::array<glm::mat4, 4> shadowMatrices{
                glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
            glm::mat4 view{1.0f};
            glm::vec4 shadowCascadeSplits{0.0f};
            std::uint32_t shadowsEnabled = 0, shadowFlipY = 0;
            float shadowDepthScale = 1.0f, shadowDepthBias = 0.0f;
            std::array<glm::vec4, 4> shadowInverseResolutions{};
            glm::vec4 shadowCascadeParameters{0.0f}; // count, blend distance, softness, padding
            glm::uvec4 localLightCount{};
            std::array<VctLocalLight, 16> localLights{};
        };
        struct alignas(16) VctObjectParameters { glm::mat4 model{1.0f}; };
        struct alignas(16) VctMaterialParameters
        {
            glm::vec4 baseColor{1.0f};
            glm::vec2 uvScale{1.0f}; float metallic = 0.0f, alphaCutoff = 0.5f;
            glm::vec3 emission{0.0f}; std::uint32_t alphaMode = 0;
            std::uint32_t hasAlbedoTexture = 0, hasMetallicTexture = 0;
            std::uint32_t metallicChannel = 0, padding = 0;
            ShaderGraphProgramData graph;
            glm::vec4 graphCameraTime{0}, graphFactors{0};
            glm::uvec4 emissionParameters{0};
            std::array<glm::vec4, 3> emissionChannels{};
            glm::vec4 diffuseTransmission{0.0f}; // rgb colour, a factor
        };
        struct alignas(16) VctResolveParameters
        {
            std::uint32_t resolution = 1, destinationZOffset = 0;
            float secondaryGain = 0.0f; std::uint32_t padding = 0;
            VctRelightRegion region;
        };
        struct alignas(16) VctMipParameters
        {
            std::uint32_t axis = 0; std::int32_t sign = 1;
            std::uint32_t cascadeIndex = 0, cascadeMipSize = 1, sourceMip = 0;
            glm::uvec3 padding{};
            VctRelightRegion region;
        };
        struct alignas(16) VctTraceParameters
        {
            glm::mat4 inverseViewProjection{1.0f}, view{1.0f};
            std::array<glm::vec4, 3> cascadeOriginSize{};
            glm::vec4 traceSettings{};
            glm::uvec4 traceCounts{};
            std::uint32_t flipY = 0, debugView = 0, indirectOnly = 0, zeroToOneDepth = 0;
            glm::vec4 cacheOriginSize{0.0f}, cacheSettings{0.0f};
        };
        struct alignas(16) VctTemporalParameters
        {
            glm::mat4 inverseViewProjection{1.0f}, view{1.0f}, previousView{1.0f};
            glm::vec2 inverseResolution{0.0f}; float temporalBlend = 0.0f, depthThreshold = 0.0f;
            float normalThreshold = 0.0f; std::uint32_t flipY = 0, hasHistory = 0, debugView = 0, zeroToOneDepth = 0;
            std::uint32_t indirectOnly = 0;
            std::uint32_t modulateIndirect = 1, lightingChanged = 0;
            std::uint32_t traceInterleave = 0, traceWidth = 0;
        };
        static_assert(sizeof(VctVoxelParameters) == 1536);
        static_assert(sizeof(VctObjectParameters) == 64);
        static_assert(sizeof(VctMaterialParameters) == 64+sizeof(ShaderGraphProgramData)+112);
        static_assert(sizeof(VctResolveParameters) == 48);
        static_assert(sizeof(VctMipParameters) == 64);
        static_assert(offsetof(VctMipParameters, region) == 32);
        static_assert(sizeof(VctTraceParameters) == 256);
        static_assert(sizeof(VctTemporalParameters) == 256);

        template <typename T>
        void HashVctValue(std::uint64_t &hash, const T &value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            const auto *bytes = reinterpret_cast<const unsigned char *>(&value);
            for (std::size_t index = 0; index < sizeof(T); ++index)
            {
                hash ^= bytes[index];
                hash *= 1099511628211ull;
            }
        }

        // Hashes a trivially copyable array 64-bit words at a time, in four independent lanes. HashVctValue's byte-wise
        // FNV spends a dependent multiply per byte, which over a foliage cell's thousands of instance matrices costs
        // milliseconds; this digests the same bytes an order of magnitude faster.
        template <typename T>
        void HashVctArray(std::uint64_t &hash, std::span<const T> values)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            constexpr std::uint64_t Multiplier = 0x9e3779b97f4a7c15ull;
            const auto bytes = std::as_bytes(values);
            std::array<std::uint64_t, 4> lanes{hash, hash ^ 0x243f6a8885a308d3ull, hash ^ 0x13198a2e03707344ull,
                                               hash ^ 0xa4093822299f31d0ull};
            std::size_t offset = 0;
            for (; offset + sizeof(std::uint64_t) * lanes.size() <= bytes.size(); offset += sizeof(std::uint64_t) * lanes.size())
                for (std::size_t lane = 0; lane < lanes.size(); ++lane)
                {
                    std::uint64_t word;
                    std::memcpy(&word, bytes.data() + offset + lane * sizeof(word), sizeof(word));
                    lanes[lane] = (lanes[lane] ^ word) * Multiplier;
                    lanes[lane] ^= lanes[lane] >> 29;
                }
            hash = 14695981039346656037ull;
            for (const auto lane : lanes)
                HashVctValue(hash, lane);
            for (; offset < bytes.size(); ++offset)
                HashVctValue(hash, bytes[offset]);
            HashVctValue(hash, values.size());
        }

        VctVoxelParameters VctLightingParameters(const BasicLighting &lighting, bool injectLocalLights,
            glm::vec3 origin, float size, std::uint32_t resolution, const glm::mat4 &shadowMatrix,
            bool vulkan, bool zeroToOne)
        {
            VctVoxelParameters voxel;
            voxel.secondaryBounce = 0.0f;
            voxel.bounceCascade = 0u;
            voxel.localLightCount.z = 1; // Raster caches material/emission, compute supplies lighting.
            voxel.volumeOrigin = origin;
            voxel.volumeSize = size;
            voxel.resolution = resolution;
            const auto &injectionLight = lighting;
            // A Baked sun's bounce is already in the lightmaps and probes.
            voxel.hasDirectionalLight = injectionLight.directionalIntensity > 0.0f &&
                !injectionLight.bakedLighting.DirectionalBaked() ? 1u : 0u;
            voxel.lightDirectionIntensity = glm::vec4(glm::normalize(injectionLight.directionalDirection), injectionLight.directionalIntensity);
            voxel.lightColor = glm::vec4(injectionLight.directionalColor, 1.0f);
            if (injectLocalLights)
            {
                const auto appendLight = [&](const BasicPointLight &light, glm::vec4 directionSpot, glm::vec2 cone = {}) {
                    const auto closest = glm::clamp(light.position, origin,
                        origin + glm::vec3(size));
                    if (light.intensity <= 0 || light.range <= 0 ||
                        glm::length(light.position - closest) >= light.range || voxel.localLightCount.x >= 16) return;
                    // Voxel lighting has no profile table: the profile's mean keeps the bounce's energy.
                    voxel.localLights[voxel.localLightCount.x++] = {
                        glm::vec4(light.position, light.range), glm::vec4(light.color, light.UnshapedIntensity()), directionSpot,
                        glm::vec4(cone, 0, 0)};
                };
                for (const auto &light : injectionLight.pointLights) appendLight(light, glm::vec4(0));
                for (const auto &spot : injectionLight.spotLights) appendLight(spot.light, glm::vec4(spot.direction, 1), spot.cone.Cosines());
                // Voxel lighting has no area lights: a rectangle lights as a spot spanning its front hemisphere.
                for (const auto &rect : injectionLight.rectLights) appendLight(rect.light, glm::vec4(rect.direction, 1), glm::vec2(0.0f));
            }
            voxel.shadowMatrices.fill(shadowMatrix);
            voxel.view = glm::mat4(1.0f);
            voxel.shadowCascadeSplits = glm::vec4(1e10f);
            voxel.shadowsEnabled = injectionLight.shadowsEnabled ? 1u : 0u;
            voxel.shadowFlipY = vulkan ? 1u : 0u;
            voxel.shadowDepthScale = zeroToOne ? 1.0f : 0.5f;
            voxel.shadowDepthBias = zeroToOne ? 0.0f : 0.5f;
            voxel.shadowInverseResolutions.fill(glm::vec4(1.0f / 1024));
            voxel.shadowCascadeParameters = glm::vec4(1.0f, 0.0f, 1.0f, 0.0f);
            return voxel;
        }

        // A local light's emitter shape as the surface shader reads it (SceneLightingParameters.slang pointShape).
        glm::vec4 PointShape(const BasicPointLight &light)
        {
            const auto finite = [](float value) { return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f; };
            const float axisLength = glm::length(light.sourceAxis);
            const float length = std::isfinite(axisLength) && axisLength > 1.e-6f ? finite(light.sourceLength) : 0.0f;
            return {finite(light.sourceRadius), length > 0.0f ? light.sourceAxis / axisLength * length : glm::vec3(0.0f)};
        }

        // A rectangle light's orthonormal frame and sanitised size: `right` is made perpendicular to `forward`.
        struct RectBasis { glm::vec3 forward, right; float width, height; };
        RectBasis RectLightBasis(const BasicRectLight &rect)
        {
            const auto finiteSize = [](float value) { return std::isfinite(value) ? std::max(value, 0.001f) : 1.0f; };
            glm::vec3 forward = rect.direction;
            const float forwardLength = glm::dot(forward, forward);
            forward = std::isfinite(forwardLength) && forwardLength > 1.e-8f ? glm::normalize(forward) : glm::vec3(0, -1, 0);
            glm::vec3 right = rect.right - forward * glm::dot(rect.right, forward);
            const float rightLength = glm::dot(right, right);
            if (!std::isfinite(rightLength) || rightLength < 1.e-8f)
                right = glm::normalize(glm::cross(std::abs(forward.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0), forward));
            else
                right = glm::normalize(right);
            return {forward, right, finiteSize(rect.width), finiteSize(rect.height)};
        }

        std::uint64_t VctLightingSignature(const BasicLighting &lighting, bool injectLocalLights)
        {
            std::uint64_t hash = 14695981039346656037ull;
            HashVctValue(hash, injectLocalLights);
            if (injectLocalLights)
            {
                const auto hashLight = [&](const BasicPointLight &light) {
                    HashVctValue(hash, light.position); HashVctValue(hash, light.range);
                    HashVctValue(hash, light.color); HashVctValue(hash, light.UnshapedIntensity());
                };
                HashVctValue(hash, lighting.pointLights.size());
                for (const auto &light : lighting.pointLights) hashLight(light);
                HashVctValue(hash, lighting.spotLights.size());
                for (const auto &spot : lighting.spotLights) { hashLight(spot.light); HashVctValue(hash, spot.direction); HashVctValue(hash, spot.cone.Cosines()); }
                HashVctValue(hash, lighting.rectLights.size());
                for (const auto &rect : lighting.rectLights) { hashLight(rect.light); HashVctValue(hash, rect.direction); }
            }
            HashVctValue(hash, lighting.directionalDirection);
            HashVctValue(hash, lighting.directionalColor);
            HashVctValue(hash, lighting.directionalIntensity);
            HashVctValue(hash, lighting.shadowsEnabled);
            HashVctValue(hash, lighting.shadowCasterDistance);
            return hash;
        }

        std::uint64_t VctShadowSignature(const BasicLighting &lighting)
        {
            std::uint64_t hash = 14695981039346656037ull;
            const bool enabled = lighting.shadowsEnabled && lighting.directionalIntensity > 0.0f;
            HashVctValue(hash, enabled);
            if (enabled)
            {
                HashVctValue(hash, lighting.directionalDirection);
                HashVctValue(hash, lighting.shadowCasterDistance);
            }
            return hash;
        }

        // The voxel cascade's injection shadow (UpdateVoxelScene): fitted to the cascade's volume and reaching
        // toward the sun by the shadow caster distance.
        glm::mat4 VctInjectionShadowMatrix(glm::vec3 origin, float size, const BasicLighting &lighting)
        {
            const float radius = size * 0.8660254f;
            const float casterReach = std::max(lighting.shadowCasterDistance, radius * 2.0f);
            const glm::vec3 center = origin + glm::vec3(size * 0.5f);
            const glm::vec3 direction = glm::normalize(lighting.directionalDirection);
            const glm::vec3 up = std::abs(direction.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
            return glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.01f, radius * 2.0f + casterReach) *
                   glm::lookAtRH(center - direction * (radius + casterReach), center, up);
        }

        // The LOD an instanced draw is voxelized at in a cascade of `voxelSize` voxels: the one its shadow caster LOD
        // chain gives a shadow level of that texel size (SelectShadowCasterLodVariants), never finer than the draw's
        // own. A voxel holds no more of a tree than a shadow texel of its size, and LOD0 forests took the per-frame
        // triangle budget for thousands of frames.
        void ApplyVctInstanceLod(BasicDraw &draw, float voxelSize)
        {
            const auto *chain = draw.shadowCasterLods.get();
            if (!chain || chain->lods.size() < 2 || !(draw.maxInstanceRadius > 0.0f))
                return;
            std::uint32_t drawLod = 0;
            while (drawLod < chain->lods.size() && chain->lods[drawLod].firstIndex != draw.firstIndex) ++drawLod;
            if (drawLod == chain->lods.size())
                return;
            const float texels[] = {voxelSize};
            const auto variants = SelectShadowCasterLodVariants(*chain, drawLod, draw.maxInstanceRadius, texels);
            if (variants.empty())
                return;
            const auto &lod = chain->lods[variants.back().lod];
            draw.firstIndex = lod.firstIndex;
            draw.indexCount = lod.indexCount;
        }

        BasicLighting VctRelevantLighting(const BasicLighting &lighting, glm::vec3 origin, float size, float gain)
        {
            BasicLighting result = lighting;
            for (auto &light : result.pointLights) light.intensity *= gain;
            for (auto &spot : result.spotLights) spot.light.intensity *= gain;
            for (auto &rect : result.rectLights) rect.light.intensity *= gain;
            const auto outside = [&](const BasicPointLight &light) {
                return light.range <= 0 || light.intensity <= 0 ||
                    glm::length(light.position - glm::clamp(light.position, origin, origin + size)) >= light.range;
            };
            std::erase_if(result.pointLights, outside);
            std::erase_if(result.spotLights, [&](const auto &spot) { return outside(spot.light); });
            std::erase_if(result.rectLights, [&](const auto &rect) { return outside(rect.light); });
            return result;
        }

        std::uint64_t VctContentSignature(std::span<const BasicDraw> draws,
                                          const BasicLighting &lighting)
        {
            std::uint64_t hash = 14695981039346656037ull;
            for (const auto &draw : draws)
            {
                if (!draw.contributesToGi || draw.surfaceType == 1 || draw.alphaMode == 2 || !draw.mesh || !draw.mesh->IsValid())
                    continue;
                if (draw.preparationRevision)
                {
                    HashVctValue(hash, draw.preparationRevision);
                    HashVctValue(hash, draw.mesh->GetRevision());
                }
                else
                {
                    HashVctValue(hash, draw.mesh);
                    HashVctValue(hash, draw.model);
                    if (draw.instanceModels)
                        for (const auto &model : *draw.instanceModels)
                            HashVctValue(hash, model);
                    HashVctValue(hash, draw.castsShadow);
                    HashVctValue(hash, draw.firstIndex);
                    HashVctValue(hash, draw.indexCount);
                    HashVctValue(hash, draw.baseColor);
                    HashVctValue(hash, draw.uvScale);
                    HashVctValue(hash, draw.metallic);
                    HashVctValue(hash, draw.alphaCutoff);
                    HashVctValue(hash, draw.diffuseTransmission);
                    HashVctValue(hash, draw.diffuseTransmissionColor);
                    HashVctValue(hash, draw.diffuseTransmissionAlbedoTint);
                    HashVctValue(hash, draw.emission);
                    HashVctValue(hash, draw.emissionTexture);
                    HashVctValue(hash, draw.emissionTexCoord);
                    HashVctValue(hash, draw.emissionChannelMask);
                    for (const auto &channel : draw.emissionChannels) HashVctValue(hash, channel);
                    HashVctValue(hash, draw.alphaMode);
                    HashVctValue(hash, draw.baseColorTexture);
                    HashVctValue(hash, draw.metallicTexture);
                    HashVctValue(hash, draw.metallicChannel);
                    if (draw.shaderGraphProgram)
                    {
                        HashVctValue(hash, draw.shaderGraphProgram->hash);
                        for (const auto &texture : draw.graphTextures)
                            HashVctValue(hash, texture);
                        HashVctValue(hash, draw.graphSamplers);
                    }
                }
                // Time/view-dependent graphs still invalidate GI even when
                // their immutable object/material packet is unchanged.
                if (draw.shaderGraphProgram)
                {
                    if (draw.shaderGraphProgram->usesTime)
                        HashVctValue(hash, ShaderGraphTimeSeconds());
                    if (draw.shaderGraphProgram->usesViewDirection)
                        HashVctValue(hash, lighting.cameraPosition);
                }
            }
            return hash;
        }

        std::uint64_t ShadowContentSignature(const glm::mat4 &shadowMatrix,
                                             std::uint32_t resolution,
                                             std::span<const std::uint64_t> drawSignatures,
                                             std::span<const std::size_t> visibleDrawIndices)
        {
            std::uint64_t hash = 14695981039346656037ull;
            HashVctValue(hash, shadowMatrix);
            HashVctValue(hash, resolution);
            HashVctValue(hash, visibleDrawIndices.size());
            for (const auto drawIndex : visibleDrawIndices)
            {
                HashVctValue(hash, drawSignatures[drawIndex]);
            }
            return hash;
        }

        // What DDGI's hardware rays trace: draws within reach of the probe volume around the camera, at least the size
        // the project traces. The reach is the widest cascade's half diagonal plus a quarter for rays leaving it; the
        // centre snaps to twice that cascade's probe spacing, so the traced set (and the top level) changes only every
        // few dozen metres of travel. The snap is added to the reach so the volume always stays covered.
        RayTracingScene::Settings RayTracedSceneSettings(const DdgiGridSettings &grid, const BasicLighting &lighting)
        {
            constexpr float RayReach = 1.25f;
            const int widest = std::max(grid.cascades, 1) - 1;
            const float snap = std::max(2.0f * grid.CascadeSpacing(widest), 1.0f);
            return {.minimumInstanceRadius = std::max(lighting.rayTracedMinimumInstanceRadius, 0.0f),
                    .center = glm::round(lighting.cameraPosition / snap) * snap,
                    .range = RayReach * 0.5f * glm::length(grid.Extent(widest)) + snap,
                    .detail = lighting.rayTracedGeometryDetail};
        }

        std::uint64_t ShadowDrawSignature(const BasicDraw &draw)
        {
            std::uint64_t hash = 14695981039346656037ull;
            HashVctValue(hash, draw.mesh);
            HashVctValue(hash, draw.model);
            HashVctValue(hash, draw.firstIndex);
            HashVctValue(hash, draw.indexCount);
            HashVctValue(hash, draw.mesh->GetRevision());
            HashVctValue(hash, draw.alphaMode);
            HashVctValue(hash, draw.alphaCutoff);
            HashVctValue(hash, draw.diffuseTransmission);
            HashVctValue(hash, draw.diffuseTransmissionColor);
            HashVctValue(hash, draw.diffuseTransmissionAlbedoTint);
            HashVctValue(hash, draw.baseColor);
            HashVctValue(hash, draw.baseColorTexture);
            HashVctValue(hash, draw.uvScale);
            HashVctValue(hash, draw.shadowBoundsCenter);
            HashVctValue(hash, draw.shadowBoundsRadius);
            if (draw.instanceModels && !draw.instanceModels->empty())
                HashVctArray(hash, std::span<const glm::mat4>(*draw.instanceModels));
            return hash;
        }

        std::uint64_t PointShadowCasterSignature(const BasicDraw &draw, std::uint64_t signature,
                                                  glm::vec3 camera, float graphTime, const FoliageWindFrame &wind)
        {
            // Swaying casters change every frame; their shape is a function of the wind's time.
            if (wind.Animates(draw.foliageWind))
                HashVctValue(signature, wind.Parameters(draw.foliageWind));
            if (draw.shaderGraphProgram)
            {
                const auto &graph = *draw.shaderGraphProgram;
                HashVctValue(signature, ShadowMaterial(draw,
                    graph.usesViewDirection ? camera : glm::vec3(0), graph.usesTime ? graphTime : 0, wind));
                HashVctValue(signature, draw.normalTexture);
                HashVctValue(signature, draw.metallicTexture);
                HashVctValue(signature, draw.roughnessTexture);
                HashVctValue(signature, draw.graphTextures);
                HashVctValue(signature, draw.graphSamplers);
            }
            return signature;
        }

        // A light profile's nadir and horizontal-zero direction made orthonormal: `right` loses its part along the axis,
        // and an axis-aligned right replaces one parallel to it.
        std::pair<glm::vec3, glm::vec3> OrthonormalProfileBasis(glm::vec3 axis, glm::vec3 right)
        {
            const float axisLength = glm::length(axis);
            axis = std::isfinite(axisLength) && axisLength > 1.e-6f ? axis / axisLength : glm::vec3(0.0f, -1.0f, 0.0f);
            right -= axis * glm::dot(right, axis);
            float rightLength = glm::length(right);
            if (!std::isfinite(rightLength) || rightLength < 1.e-4f)
            {
                right = std::abs(axis.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
                right -= axis * glm::dot(right, axis);
                rightLength = glm::length(right);
            }
            return {axis, right / rightLength};
        }

        template <typename T>
        std::span<const std::byte> Bytes(const T &value)
        {
            return std::as_bytes(std::span(&value, 1));
        }

        template <typename T, std::size_t Extent>
        std::span<const std::byte> Bytes(std::span<const T, Extent> values)
        {
            return std::as_bytes(values);
        }
    }

    struct BasicRenderer::ShadowSignatureCache : core::FrameRetainedCache<std::uint64_t, ShadowSignatureEntry>
    {
        ShadowSignatureCache() : FrameRetainedCache({.retainFrames = 240, .sweepFrames = 64}) {}
    };

    BasicRenderer::BasicRenderer() : m_shadowSignatureCache(std::make_unique<ShadowSignatureCache>())
    {
        // PLUTO_DEFERRED_LOCAL_LIGHTS=0 lights local lights in every surface shader, for comparisons.
        if (const char *value = std::getenv("PLUTO_DEFERRED_LOCAL_LIGHTS"); value && std::string_view(value) == "0")
            m_deferredLocalLightPolicy.enabled = false;
        // PLUTO_PREPASSED_COVERAGE=0 keeps the alpha test's discard in prepassed shading, for comparisons.
        if (const char *value = std::getenv("PLUTO_PREPASSED_COVERAGE"); value && std::string_view(value) == "0")
            m_prepassedCoverage = false;
        // PLUTO_FOG_FROXELS=0 evaluates fog lighting at every march step, for comparisons.
        if (const char *value = std::getenv("PLUTO_FOG_FROXELS"); value && std::string_view(value) == "0")
            m_fogFroxelSettings.enabled = false;
        // PLUTO_FOG_SCATTERING=0 marches transparent surfaces' fog per pixel instead of reading the scattering volume.
        if (const char *value = std::getenv("PLUTO_FOG_SCATTERING"); value && std::string_view(value) == "0")
            m_fogFroxelSettings.scatteringVolume = false;
        // PLUTO_DEFERRED_CAPTURES=0 blends reflection captures in every surface shader, for comparisons.
        if (const char *value = std::getenv("PLUTO_DEFERRED_CAPTURES"); value && std::string_view(value) == "0")
            m_deferredCapturePolicy.enabled = false;
        // PLUTO_SHADOW_MASK_ONLY=0 keeps the in-shader directional shadow filter fallback on static surfaces, for
        // comparisons.
        if (const char *value = std::getenv("PLUTO_SHADOW_MASK_ONLY"); value && std::string_view(value) == "0")
            m_shadowMaskOnlyEnabled = false;
    }

    void BasicRenderer::SetFogFroxels(const FogFroxelSettings &settings)
    {
        m_fogFroxelSettings = settings;
        if (m_fogFroxels) m_fogFroxels->SetSettings(ScaleFogFroxelDetail(m_fogFroxelSettings, m_fogFroxelDetail));
    }

    void BasicRenderer::SetFogFroxelDetail(float detail)
    {
        if (detail == m_fogFroxelDetail) return;
        m_fogFroxelDetail = detail;
        if (m_fogFroxels) m_fogFroxels->SetSettings(ScaleFogFroxelDetail(m_fogFroxelSettings, m_fogFroxelDetail));
    }
    // Geometry object constants, in blocks shaped like the instanced vertex input (BasicInstanceObjectParameters).
    class GeometryObjectStream : public ObjectStream<BasicObjectParameters, kMaxInstancesPerDraw>
    {
    };

    BasicRenderer::~BasicRenderer() = default;

    void BasicRenderer::SetPipelineStandIns(bool enabled)
    {
        m_pipelineStandIns = enabled;
        if (m_shadowMask) m_shadowMask->SetPipelineStandIns(enabled);
        if (m_deferredSurfaceLighting) m_deferredSurfaceLighting->SetPipelineStandIns(enabled);
    }

    bool BasicRenderer::Initialize(rhi::IRenderDevice &device, const BasicRendererShaderPackage &shaders)
    {
        Shutdown();
        if (shaders.vertex.spirv.empty())
            return false;
        if (shaders.fragment.spirv.empty())
            return false;
        if (shaders.instancedVertex.spirv.empty())
            return false;
        if (shaders.shadowInstancedVertex.spirv.empty())
            return false;

        try
        {
            m_device = &device;
            SetGeometryArenaEnabled(m_geometryArenaEnabled);
            rhi::GraphicsPipelineDescriptor descriptor;
            descriptor.vertexShader = shaders.vertex;
            descriptor.fragmentShader = shaders.fragment;
            descriptor.colorFormats = {rhi::Format::R16G16B16A16Float, rhi::Format::R8G8B8A8Unorm,
                                       rhi::Format::R8G8B8A8Unorm, MotionVectorFormat,
                                       rhi::Format::R8G8B8A8Unorm, rhi::Format::R16G16B16A16Float, rhi::Format::R16G16B16A16Float, rhi::Format::R16G16B16A16Float};
            descriptor.resourceBindings = {
                {27,0,27,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {28,0,28,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {29,0,29,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {30,0,30,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {31,0,31,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {26,1,18,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment},
                {22,1,14,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {23,1,15,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {24,1,16,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {25,1,17,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {8, 1, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                {9, 1, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                {10, 1, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                {11, 1, 3, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                {12, 1, 4, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                {13, 1, 5, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {14, 1, 6, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {15, 1, 7, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {16, 1, 8, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {19, 1, 11, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {21, 1, 13, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {20, 1, 12, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {LightVisibilitySlot, 0, LightVisibilitySlot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {DirectionalShadowMask::MaskSlot, 0, DirectionalShadowMask::MaskBinding, rhi::ResourceBindingType::SampledTexture,
                 rhi::ShaderStageMask::Fragment},
                {LtcTableSlot, 0, 8, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {LightmapAtlasSlot, 0, LightmapAtlasBinding, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {LightProfileSlot, 0, LightProfileAtlasBinding, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {LightCookieSlot, 0, PLUTO_LIGHT_COOKIE_BINDING, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {PLUTO_DECAL_BUFFER_ALBEDO_SLOT, 0, PLUTO_DECAL_BUFFER_ALBEDO_BINDING, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {PLUTO_DECAL_BUFFER_NORMAL_SLOT, 0, PLUTO_DECAL_BUFFER_NORMAL_BINDING, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                {PLUTO_DECAL_BUFFER_SURFACE_SLOT, 0, PLUTO_DECAL_BUFFER_SURFACE_BINDING, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                // Distant shadows (SurfaceSunOcclusion.slang): read per vertex only.
                {SurfaceTerrainOcclusionSlot, 0, SurfaceTerrainOcclusionSlot, rhi::ResourceBindingType::SampledTexture,
                 rhi::ShaderStageMask::Vertex},
                {SurfaceCanopyOcclusionSlot, 0, SurfaceCanopyOcclusionSlot, rhi::ResourceBindingType::SampledTexture,
                 rhi::ShaderStageMask::Vertex},
                {1, 0, 1, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                {LightClusterGrid::MasksSlot, 0, 4, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Fragment},
                {LightClusterGrid::RecordsSlot, 0, PLUTO_LOCAL_LIGHT_RECORD_BINDING, rhi::ResourceBindingType::StorageBuffer,
                 rhi::ShaderStageMask::Fragment},
                // Object parameters stay last: the instanced variant replaces them.
                {16, 2, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex},
            };
            for (std::uint32_t index = 0; index < BasicSurfaceTextureCount; ++index)
                descriptor.resourceBindings.insert(descriptor.resourceBindings.end() - 1,
                    {SurfaceTextureSlot + index, 1, SurfaceTextureBinding + index, rhi::ResourceBindingType::SampledTexture,
                     rhi::ShaderStageMask::Fragment});
            descriptor.vertexLayout = {
                .stride = sizeof(BasicVertex),
                .attributes = {
                    {0, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, position))},
                    {1, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, normal))},
                    {2, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv))},
                    {3, rhi::Format::R32G32B32A32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, tangent))},
                    {4, rhi::Format::R32G32B32A32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, previousPosition))},
                    {5, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv2))},
                },
            };
            // The migration renderer accepts existing scene assets whose
            // winding conventions are not yet normalized across importers.
            descriptor.cullMode = rhi::CullMode::None;
            descriptor.debugName = "BasicRenderer opaque pipeline";
            {
                // The general pipeline: recordGeometry binds it for its resource layout, which every geometry pipeline
                // shares, and each draw then binds its own specialised pipeline. It carries every surface path, so it
                // is the slowest to compile and is compiled only if something ever draws with it.
                auto general = descriptor;
                general.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::OnFirstUse;
                m_pipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(general));
            }
            if (!shaders.skyQuadrature.fragment.spirv.empty())
            {
                // Surfaces filter the specular levels with hardware bilinear
                // reads, which every backend supports for this format.
                constexpr auto skyAtlasFormat = rhi::Format::R16G16B16A16Float;
                rhi::GraphicsPipelineDescriptor sky;
                sky.vertexShader = shaders.skyQuadrature.vertex;
                sky.fragmentShader = shaders.skyQuadrature.fragment;
                sky.colorFormats = {skyAtlasFormat};
                sky.depthTest = sky.depthWrite = false;
                sky.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {PLUTO_ATMOSPHERE_QUADRATURE_SKY_VIEW_SLOT, 0, PLUTO_ATMOSPHERE_QUADRATURE_SKY_VIEW_SLOT,
                     rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                sky.debugName = "Physical sky fixed quadrature";
                m_skyQuadraturePipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(sky));
                m_skyQuadratureBuffer = rhi::Buffer(device, device.CreateBuffer(
                    {sizeof(m_skyEnvironmentParameters), rhi::BufferUsage::Uniform, "Physical sky quadrature parameters"}));
                m_skyQuadratureTexture = rhi::Texture(device, device.CreateTexture(
                    {PLUTO_SKY_ATLAS_WIDTH, PLUTO_SKY_ATLAS_HEIGHT, skyAtlasFormat, rhi::TextureUsage::ColorAttachment, "Physical sky lighting atlas", true}));
                if (!shaders.cloudShadow.fragment.spirv.empty())
                {
                    rhi::GraphicsPipelineDescriptor clouds;
                    clouds.vertexShader = shaders.cloudShadow.vertex;
                    clouds.fragmentShader = shaders.cloudShadow.fragment;
                    clouds.colorFormats = {skyAtlasFormat};
                    clouds.depthTest = clouds.depthWrite = false;
                    clouds.resourceBindings = {
                        {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                        {15, 0, 15, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                    clouds.debugName = "Cloud shadow map";
                    m_cloudShadowPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(clouds));
                    m_cloudShadowBuffer = rhi::Buffer(device, device.CreateBuffer(
                        {sizeof(CloudShadowPassParameters), rhi::BufferUsage::Uniform, "Cloud shadow map parameters"}));
                }
            }
            auto instancedDescriptor = descriptor;
            instancedDescriptor.vertexShader = shaders.instancedVertex;
            instancedDescriptor.resourceBindings.back() =
                {17, 3, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex};
            instancedDescriptor.resourceBindings.push_back(
                {InstanceRecordSlot, 3, 1, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Vertex});
            instancedDescriptor.resourceBindings.push_back(
                {InstanceIndexSlot, 3, 2, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Vertex});
            instancedDescriptor.resourceBindings.push_back(
                {InstanceStorageSlot, 3, 3, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex});
            // Instanced pipelines declare both instance paths: a path not in use binds these placeholders.
            m_instanceStoragePlaceholder = rhi::Buffer(device, device.CreateBuffer(
                {sizeof(InstanceStorage::Record), rhi::BufferUsage::Storage, "Instance storage placeholder"}));
            m_geometryDescriptors = {descriptor, instancedDescriptor};
            m_compactFragments = shaders.compactFragments;
            m_coverageFragments = shaders.coverageFragments;
            m_opaqueDepth = shaders.opaqueDepth;
            m_graphVariants = shaders.graphVariants;
            m_standardFragment = shaders.standardFragment;
            m_indirectFragments = shaders.indirectFragments;
            m_colorVertices = {shaders.colorVertex, shaders.colorInstancedVertex};
            m_standardVertices = shaders.standardVertices;
            m_standardColorVertices = shaders.standardColorVertices;
            m_terrainShaders = shaders.terrain;
            m_impostorShaders = shaders.impostor;
            if (m_impostorShaders.Available())
            {
                // One card per instance: corner ids 0-3 (BasicLitImpostor.slang impostorCorner).
                constexpr std::array<std::uint32_t, 6> cardIndices{0, 1, 2, 2, 1, 3};
                m_impostorCardIndices = rhi::Buffer(device, device.CreateBuffer(
                    {sizeof(cardIndices), rhi::BufferUsage::Index, "Impostor card indices"}, Bytes(cardIndices)));
            }
            if (!shaders.transparentFragment.spirv.empty())
            {
                auto transparentDescriptor = descriptor;
                transparentDescriptor.fragmentShader = shaders.transparentFragment;
                transparentDescriptor.colorFormats = {rhi::Format::R16G16B16A16Float};
                transparentDescriptor.depthWrite = false;
                transparentDescriptor.blend.enabled = true;
                transparentDescriptor.resourceBindings.push_back(
                    {17, 1, 9, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                transparentDescriptor.resourceBindings.push_back(
                    {18, 1, 10, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                transparentDescriptor.resourceBindings.push_back(
                    {3, 0, 3, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
                transparentDescriptor.resourceBindings.push_back(
                    {32, 1, 19, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                // The view's fog media (FogMedia.slang) for the camera-to-pane fog.
                transparentDescriptor.resourceBindings.push_back(
                    {PLUTO_FOG_MEDIA_GLASS_SLOT, 0, PLUTO_FOG_MEDIA_GLASS_SLOT, rhi::ResourceBindingType::UniformBuffer,
                     rhi::ShaderStageMask::Fragment});
                // The fog's scattering volume (FogScattering.slang), the same fog with one lookup.
                transparentDescriptor.resourceBindings.push_back(
                    {FogScatteringSlot, 0, FogScatteringSlot, rhi::ResourceBindingType::SampledTexture,
                     rhi::ShaderStageMask::Fragment});
                // The DDGI volume as transparent surfaces read it (DDGIForward.slang); placeholders without one.
                transparentDescriptor.resourceBindings.push_back(
                    {PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, 0, PLUTO_DDGI_FORWARD_PARAMETERS_BINDING,
                     rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
                for (const auto [slot, binding] : {std::pair{PLUTO_DDGI_FORWARD_STATE_BINDING, PLUTO_DDGI_FORWARD_STATE_BINDING},
                                                   std::pair{PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING},
                                                   std::pair{PLUTO_DDGI_FORWARD_DISTANCE_SLOT, PLUTO_DDGI_FORWARD_DISTANCE_BINDING}})
                    transparentDescriptor.resourceBindings.push_back(
                        {std::uint32_t(slot), 0, std::uint32_t(binding), rhi::ResourceBindingType::SampledTexture,
                         rhi::ShaderStageMask::Fragment});
                if (!m_ddgiForwardPlaceholder)
                    m_ddgiForwardPlaceholder = rhi::Buffer(device, device.CreateBuffer(
                        {sizeof(DdgiForwardGpuParameters), rhi::BufferUsage::Uniform, "DDGI forward placeholder"},
                        Bytes(DdgiForwardGpuParameters{})));
                transparentDescriptor.cullMode = rhi::CullMode::Back;
                transparentDescriptor.debugName = "RHI glass and translucency";
                // The translucency pipelines themselves are created per variant on first use (TransparentPipeline).
                m_transparentDescriptor = transparentDescriptor;
                transparentDescriptor.cullMode = rhi::CullMode::None;
                if (!shaders.particleBoundaryFragment.spirv.empty())
                {
                    auto boundary = transparentDescriptor;
                    boundary.fragmentShader = shaders.particleBoundaryFragment;
                    boundary.colorFormats = {rhi::Format::R32Float};
                    boundary.blend.enabled = false;
                    boundary.cullMode = rhi::CullMode::Back;
                    boundary.debugName = "Particle transparent surface boundary";
                    m_particleBoundaryPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(boundary));
                    boundary.cullMode = rhi::CullMode::None;
                    m_particleBoundaryTwoSidedPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(boundary));
                }
                rhi::GraphicsPipelineDescriptor copy;
                copy.vertexShader = shaders.glassSceneCopy.vertex;
                copy.fragmentShader = shaders.glassSceneCopy.fragment;
                copy.colorFormats = {rhi::Format::R16G16B16A16Float, rhi::Format::R32Float};
                copy.depthFormat = rhi::Format::Undefined;
                copy.depthTest = copy.depthWrite = false;
                copy.cullMode = rhi::CullMode::None;
                copy.resourceBindings = {
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                copy.debugName = "Glass scene snapshot";
                m_glassSceneCopyPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(copy));
                copy.vertexShader = shaders.glassColorCopy.vertex;
                copy.fragmentShader = shaders.glassColorCopy.fragment;
                copy.colorFormats = {rhi::Format::R16G16B16A16Float};
                copy.resourceBindings = {{1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                copy.debugName = "Glass color snapshot refresh";
                m_glassColorCopyPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(copy));
                copy.vertexShader = shaders.glassDepthCopy.vertex;
                copy.fragmentShader = shaders.glassDepthCopy.fragment;
                copy.colorFormats = {rhi::Format::R32Float};
                copy.resourceBindings = {{2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                copy.debugName = "Glass immutable depth snapshot";
                m_glassDepthCopyPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(copy));
            }
            if (!shaders.decals.fragment.spirv.empty())
            {
                rhi::GraphicsPipelineDescriptor decal;
                decal.vertexShader = shaders.decals.vertex;
                decal.fragmentShader = shaders.decals.fragment;
                decal.colorFormats = {rhi::Format::R16G16B16A16Float, rhi::Format::R8G8B8A8Unorm};
                decal.depthFormat = rhi::Format::Undefined;
                decal.depthTest = decal.depthWrite = false;
                decal.cullMode = rhi::CullMode::None;
                decal.blend = {true, true};
                decal.resourceBindings = {{0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment}};
                for (std::uint32_t slot = 1; slot <= 5; ++slot)
                    decal.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                decal.debugName = "Projected surface decals";
                m_decalPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(decal));
                decal.vertexShader = shaders.decalSnapshot.vertex;
                decal.fragmentShader = shaders.decalSnapshot.fragment;
                decal.colorFormats = {rhi::Format::R16G16B16A16Float, rhi::Format::R16G16B16A16Float};
                decal.blend = {};
                decal.resourceBindings = {
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                decal.debugName = "Decal surface snapshot";
                m_decalSnapshotPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(decal));
                if (!shaders.decalBuffer.fragment.spirv.empty())
                {
                    decal.vertexShader = shaders.decalBuffer.vertex;
                    decal.fragmentShader = shaders.decalBuffer.fragment;
                    decal.colorFormats = {rhi::Format::R8G8B8A8Srgb, rhi::Format::R8G8B8A8Unorm, rhi::Format::R8G8B8A8Unorm};
                    // Premultiplied: rgb = src + dst (1 - a), and the coverage composites the same way.
                    decal.blend = {true, false};
                    decal.resourceBindings = {
                        {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                        {3, 0, 3, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                        {5, 0, 5, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                        {6, 0, 6, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                    decal.debugName = "Decal buffer";
                    m_decalBufferPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(decal));
                }
            }
            if (!shaders.particles.vertexShader.spirv.empty())
            {
                auto particle = shaders.particles;
                particle.colorFormat = rhi::Format::R16G16B16A16Float;
                particle.depthWrite = false;
                particle.blend.enabled = true;
                particle.cullMode = rhi::CullMode::None;
                particle.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {4, 0, 4, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {5, 0, 5, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    // Frame lighting prefix: per-particle fog in the vertex stage, the sun of scattering particles in
                    // the fragment stage (see Particles.slang).
                    {7, 0, 7, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                    // The sun's visibility for scattering particles (DirectionalVolumeShadow.slang): cascades,
                    // virtual shadow maps, the cloud shadow map and terrain sun occlusion.
                    {12, 0, 12, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {13, 0, 13, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {14, 0, 14, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {CloudShadowAtlasSlot, 0, CloudShadowAtlasSlot, rhi::ResourceBindingType::SampledTexture,
                     rhi::ShaderStageMask::Fragment},
                    {TerrainSunOcclusionSlot, 0, TerrainSunOcclusionSlot, rhi::ResourceBindingType::SampledTexture,
                     rhi::ShaderStageMask::Fragment},
                    // Fog volumes and light glow in the per-particle fog (FogMedia.slang).
                    {PLUTO_FOG_MEDIA_SLOT, 0, PLUTO_FOG_MEDIA_SLOT, rhi::ResourceBindingType::UniformBuffer,
                     rhi::ShaderStageMask::AllGraphics}};
                for (std::uint32_t cascade = 0; cascade < 4; ++cascade)
                    particle.resourceBindings.push_back({8 + cascade, 0, 8 + cascade, rhi::ResourceBindingType::SampledTexture,
                                                         rhi::ShaderStageMask::Fragment});
                particle.vertexLayout = {
                    sizeof(BasicParticleVertex),
                    {{0, rhi::Format::R32G32B32Float, offsetof(BasicParticleVertex, position)},
                     {1, rhi::Format::R32G32B32A32Float, offsetof(BasicParticleVertex, color)},
                     {2, rhi::Format::R32G32Float, offsetof(BasicParticleVertex, uv)},
                     {3, rhi::Format::R32G32B32A32Float, offsetof(BasicParticleVertex, ageDensityRandomSize)},
                     {4, rhi::Format::R32G32B32Float, offsetof(BasicParticleVertex, center)}}};
                particle.debugName = "RHI particles";
                m_particlePipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(particle));
                if (!shaders.particleInstancedVertex.spirv.empty())
                {
                    particle.vertexShader = shaders.particleInstancedVertex;
                    particle.vertexLayout = {};
                    particle.resourceBindings.push_back(
                        {3, 0, 3, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Vertex});
                    particle.debugName = "RHI instanced particles";
                    m_particleInstancedPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(particle));
                    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 2, 1, 3};
                    m_particleQuadIndices = rhi::Buffer(device, device.CreateBuffer(
                        {sizeof(indices), rhi::BufferUsage::Index, "Particle quad indices"}, Bytes(indices)));
                }
            }
            rhi::GraphicsPipelineDescriptor shadowDescriptor;
            shadowDescriptor.vertexShader = shaders.shadowVertex;
            shadowDescriptor.fragmentShader = shaders.shadowFragment;
            shadowDescriptor.colorFormat = rhi::Format::R32Float;
            shadowDescriptor.resourceBindings = {
                {8,1,0,rhi::ResourceBindingType::UniformBuffer,rhi::ShaderStageMask::AllGraphics},
                {9,1,1,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {10,1,2,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {11,1,3,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {12,1,4,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics},
                {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex},
                {16, 2, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex}};
            for(unsigned i=0;i<4;++i)shadowDescriptor.resourceBindings.push_back({22+i,1,14+i,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics});
            shadowDescriptor.vertexLayout = {sizeof(BasicVertex), {
                {0, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, position))},
                {1, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, normal))},
                {2, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv))}}};
            // Scene assets do not yet carry a normalized winding/two-sided
            // contract into the RHI packet. Front-face culling drops thin and
            // mirrored casters entirely, so preserve correctness here.
            shadowDescriptor.cullMode = rhi::CullMode::None;
            // ...except casters known to be closed (ShadowCasterCullMode): their faces turned from the light hold no
            // nearest depth. Draws that set nothing keep None.
            shadowDescriptor.dynamicCullMode = true;
            // The light projection is a conventional zero-to-one orthographic
            // projection. Do not inherit the main camera's reverse-Z compare.
            shadowDescriptor.depthCompare = rhi::CompareOperation::Less;
            shadowDescriptor.debugName = "Directional shadow pipeline";
            m_shadowPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(shadowDescriptor));
            auto shadowInstancedDescriptor = shadowDescriptor;
            shadowInstancedDescriptor.vertexShader = shaders.shadowInstancedVertex;
            *std::find_if(shadowInstancedDescriptor.resourceBindings.begin(),shadowInstancedDescriptor.resourceBindings.end(),[](const auto &b){return b.slot==16;}) =
                {17, 3, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex};
            // Storage casters (DirectionalShadow.slang shadowInstanceModel): records and their first-record block.
            shadowInstancedDescriptor.resourceBindings.push_back(
                {InstanceRecordSlot, 3, 1, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Vertex});
            shadowInstancedDescriptor.resourceBindings.push_back(
                {InstanceStorageSlot, 3, 3, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex});
            shadowInstancedDescriptor.debugName = "Directional instanced shadow pipeline";
            m_shadowInstancedPipeline = rhi::GraphicsPipeline(
                device, device.CreateGraphicsPipeline(shadowInstancedDescriptor));
            if (!shaders.opaqueShadow.vertex.spirv.empty() &&
                !shaders.opaqueShadow.fragment.spirv.empty())
            {
                auto opaque = shadowDescriptor;
                opaque.vertexShader = shaders.opaqueShadow.vertex;
                opaque.fragmentShader = shaders.opaqueShadow.fragment;
                opaque.vertexLayout.attributes.resize(1);
                opaque.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex},
                    {17, 3, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Vertex}};
                opaque.debugName = "Batched material-free opaque shadows";
                m_opaqueShadowPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(opaque));
                // The same casters fetched from a mesh's packed position stream (BasicMesh::PositionBuffer).
                opaque.vertexLayout = {GeometryArena::PositionStride, {{0, rhi::Format::R32G32B32Float, 0}}};
                opaque.debugName = "Batched material-free opaque shadows (position stream)";
                m_opaqueShadowPositionPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(opaque));
                m_opaqueShadowBatches = std::make_unique<OpaqueShadowBatches>();
            }
            if (!shaders.maskedShadowFragment.spirv.empty())
            {
                shadowDescriptor.fragmentShader = shadowInstancedDescriptor.fragmentShader = shaders.maskedShadowFragment;
                for (auto *masked : {&shadowDescriptor, &shadowInstancedDescriptor})
                {
                    masked->debugName = "Alpha masked directional shadows";
                }
                m_maskedShadowPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(shadowDescriptor));
                m_maskedShadowInstancedPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(shadowInstancedDescriptor));
            }
            if (!shaders.shadowDepthSeed.vertex.spirv.empty() &&
                !shaders.shadowDepthSeed.fragment.spirv.empty())
            {
                auto seed = shadowDescriptor;
                seed.vertexShader = shaders.shadowDepthSeed.vertex;
                seed.fragmentShader = shaders.shadowDepthSeed.fragment;
                seed.vertexLayout = {};
                seed.resourceBindings = {{1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                seed.depthCompare = rhi::CompareOperation::Always;
                seed.debugName = "Cached static shadow depth seed";
                m_shadowDepthSeedPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(seed));
                m_shadowLayers = std::make_unique<CascadedShadowLayers>();
            }
            if (!shaders.displayOutput.vertex.spirv.empty() &&
                !shaders.displayOutput.fragment.spirv.empty())
            {
                rhi::GraphicsPipelineDescriptor displayDescriptor;
                displayDescriptor.vertexShader = shaders.displayOutput.vertex;
                displayDescriptor.fragmentShader = shaders.displayOutput.fragment;
                displayDescriptor.depthFormat = rhi::Format::Undefined;
                displayDescriptor.colorFormat = rhi::Format::R8G8B8A8Unorm;
                displayDescriptor.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {3, 0, 3, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {4, 0, 4, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {5, 0, 5, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {6, 0, 6, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                displayDescriptor.cullMode = rhi::CullMode::None;
                displayDescriptor.depthTest = false;
                displayDescriptor.depthWrite = false;
                displayDescriptor.debugName = "Display output";
                m_displayPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(displayDescriptor));
                // HDR output (docs/HDR_OUTPUT.md): the same pass writing the highlights to a second, float target.
                if (!shaders.displayOutputHdr.vertex.spirv.empty() && !shaders.displayOutputHdr.fragment.spirv.empty())
                {
                    displayDescriptor.vertexShader = shaders.displayOutputHdr.vertex;
                    displayDescriptor.fragmentShader = shaders.displayOutputHdr.fragment;
                    displayDescriptor.colorFormats = {rhi::Format::R8G8B8A8Unorm, rhi::Format::R16G16B16A16Float};
                    displayDescriptor.debugName = "Display output (HDR)";
                    displayDescriptor.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::Idle;
                    m_displayHdrPipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(displayDescriptor));
                }
            }
            if (auto outlines = std::make_unique<OutlinePass>();
                outlines->Initialize(device, shaders.outline.vertex, shaders.outline.fragment, sizeof(BasicFrameParameters)))
                m_outlines = std::move(outlines);
            const auto createPostProcessPipeline = [&](const auto &vertex, const auto &fragment,
                                                       const char *debugName, BasicPostProcessEffectType type,
                                                       rhi::Format outputFormat = rhi::Format::R16G16B16A16Float,
                                                       std::initializer_list<std::uint32_t> extraTextures = {},
                                                       std::initializer_list<rhi::Format> colorTargets = {},
                                                       bool compileWhenIdle = false)
            {
                rhi::GraphicsPipelineDescriptor postDescriptor;
                postDescriptor.vertexShader = vertex;
                postDescriptor.fragmentShader = fragment;
                postDescriptor.depthFormat = rhi::Format::Undefined;
                // TAA history is HDR, which an 8-bit sRGB target cannot hold;
                // its reprojection depth has a separate full-precision target.
                postDescriptor.colorFormat = type == BasicPostProcessEffectType::TAA
                                                 ? rhi::Format::R16G16B16A16Float
                                                 : outputFormat;
                postDescriptor.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                };
                if (type == BasicPostProcessEffectType::Ocean)
                    postDescriptor.resourceBindings.push_back({15, 0, 15, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
                const auto inputs = InputsFor(type);
                const auto addInput = [&](BasicPostProcessInput input, std::uint32_t slot)
                {
                    if (HasInput(inputs, input))
                        postDescriptor.resourceBindings.push_back(
                            {slot, 0, slot, rhi::ResourceBindingType::SampledTexture,
                             rhi::ShaderStageMask::Fragment});
                };
                addInput(BasicPostProcessInput::Depth, 2);
                addInput(BasicPostProcessInput::Normal, 3);
                addInput(BasicPostProcessInput::Material, 4);
                addInput(BasicPostProcessInput::Motion, 5);
                addInput(BasicPostProcessInput::History, 6);
                addInput(BasicPostProcessInput::Albedo, 7);
                addInput(BasicPostProcessInput::EnvironmentSpecular, 8);
                if (type == BasicPostProcessEffectType::TAA)
                {
                    // Colour, coverage and layered depth histories.
                    postDescriptor.colorFormats = {rhi::Format::R16G16B16A16Float, rhi::Format::R32Float, rhi::Format::R32Float};
                    postDescriptor.resourceBindings.push_back(
                        {8, 0, 8, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {10, 0, 10, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {9, 0, 9, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                }
                // Baked noise lattice volume: cloud density and fog density variation.
                if (type == BasicPostProcessEffectType::VolumetricCloud || type == BasicPostProcessEffectType::VolumetricFog)
                    postDescriptor.resourceBindings.push_back(
                        {15, 0, 15, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                if (type == BasicPostProcessEffectType::VolumetricFog || type == BasicPostProcessEffectType::Ocean)
                {
                    postDescriptor.resourceBindings.push_back(
                        {12, 0, 12, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
                    for (std::uint32_t slot = 13; slot <= 14; ++slot)
                        postDescriptor.resourceBindings.push_back(
                            {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    // Fog and water consume the same scene lighting resources.
                    // Reuse the frame buffer and shadow cascades from opaque
                    // lighting so both paths share one authoritative light state.
                    postDescriptor.resourceBindings.push_back(
                        {7, 0, 7, rhi::ResourceBindingType::UniformBuffer,
                         rhi::ShaderStageMask::Fragment});
                    for (std::uint32_t cascade = 0; cascade < 4; ++cascade)
                        postDescriptor.resourceBindings.push_back(
                            {8 + cascade, 0, 8 + cascade,
                             rhi::ResourceBindingType::SampledTexture,
                             rhi::ShaderStageMask::Fragment});
                }
                // Fog's sun reads the cloud shadow map in the sky lighting atlas (VolumetricFog.slang), and its sky
                // light the ambient volumes' sky visibility in the probe atlas (FogAmbientVolumes.slang).
                if (type == BasicPostProcessEffectType::VolumetricFog)
                {
                    postDescriptor.resourceBindings.push_back(
                        {CloudShadowAtlasSlot, 0, CloudShadowAtlasSlot, rhi::ResourceBindingType::SampledTexture,
                         rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {31, 0, 31, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {TerrainSunOcclusionSlot, 0, TerrainSunOcclusionSlot, rhi::ResourceBindingType::SampledTexture,
                         rhi::ShaderStageMask::Fragment});
                    // The canopy layer, for forest haze (VolumetricFog.slang forestHaze).
                    postDescriptor.resourceBindings.push_back(
                        {FogCanopyOcclusionSlot, 0, FogCanopyOcclusionSlot, rhi::ResourceBindingType::SampledTexture,
                         rhi::ShaderStageMask::Fragment});
                    // Fog volumes and light glow (FogMedia.slang), and local lights' point shadows in it.
                    postDescriptor.resourceBindings.push_back(
                        {PLUTO_FOG_MEDIA_SLOT, 0, PLUTO_FOG_MEDIA_SLOT, rhi::ResourceBindingType::UniformBuffer,
                         rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {PLUTO_FOG_POINT_SHADOW_SLOT, 0, PLUTO_FOG_POINT_SHADOW_SLOT,
                         rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    // The DDGI probes' light (FogProbeLighting.slang): the fog's DDGI block, the probe ambient and the
                    // probe occlusion volume.
                    postDescriptor.resourceBindings.push_back(
                        {PLUTO_FOG_PROBE_PARAMETERS_SLOT, 0, PLUTO_FOG_PROBE_PARAMETERS_SLOT,
                         rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {PLUTO_FOG_PROBE_AMBIENT_SLOT, 0, PLUTO_FOG_PROBE_AMBIENT_SLOT,
                         rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                    postDescriptor.resourceBindings.push_back(
                        {PLUTO_FOG_PROBE_OCCLUSION_SLOT, 0, PLUTO_FOG_PROBE_OCCLUSION_SLOT,
                         rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Fragment});
                }
                for (const auto slot : extraTextures)
                    postDescriptor.resourceBindings.push_back(
                        {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                if (colorTargets.size() > 0)
                    postDescriptor.colorFormats.assign(colorTargets.begin(), colorTargets.end());
                // Passes only some views need compile once nothing more urgent is compiling, so they are usually ready
                // before the first view that needs them (which otherwise compiled them inside its frame).
                if (compileWhenIdle)
                    postDescriptor.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::Idle;
                postDescriptor.cullMode = rhi::CullMode::None;
                postDescriptor.depthTest = false;
                postDescriptor.depthWrite = false;
                postDescriptor.debugName = debugName ? debugName : "Unnamed post process";
                return rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(postDescriptor));
            };
            constexpr std::array<const char *, static_cast<std::size_t>(BasicPostProcessEffectType::Count)> debugNames{
                "Tone mapping post process", "Gamma correction post process", "FXAA post process",
                "Color grading post process", "Chromatic aberration post process", "Bloom graph",
                "Lens flare post process", "Motion blur post process", "Depth of field post process",
                "Auto exposure post process", "Temporal anti-aliasing post process",
                "Screen-space ambient occlusion", "Screen-space global illumination",
                "Screen-space reflections", "Volumetric fog", "Physical sky",
                "Volumetric clouds", "Scene composite", "Voxel cone traced global illumination", "Ocean",
                "Dynamic diffuse global illumination"};
            for (std::size_t index = 0; index < m_postProcessPipelines.size(); ++index)
            {
                // SSAO, SSGI and SSR are screen-space passes with their own pipelines (src/screenspace), and DDGI a
                // probe volume (src/gi).
                const auto type = static_cast<BasicPostProcessEffectType>(index);
                if (type == BasicPostProcessEffectType::SSAO || type == BasicPostProcessEffectType::SSR ||
                    type == BasicPostProcessEffectType::SSGI || type == BasicPostProcessEffectType::DDGI) continue;
                if ((shaders.postProcess[index].vertex.spirv.empty()) ||
                    (shaders.postProcess[index].fragment.spirv.empty()))
                    continue;
                if (type == BasicPostProcessEffectType::Ocean)
                {
                    // The ocean reads its camera state (Ocean.slang cameraMain) from a pass of its own. Without that
                    // shader the state is cleared to "above the water" instead.
                    if (!shaders.oceanCamera.vertex.spirv.empty() && !shaders.oceanCamera.fragment.spirv.empty())
                        m_oceanCameraPipeline = createPostProcessPipeline(
                            shaders.oceanCamera.vertex, shaders.oceanCamera.fragment, "Ocean camera state",
                            BasicPostProcessEffectType::Ocean, rhi::Format::R32G32B32A32Float, {OceanCameraSlot});
                    m_oceanCameraTarget = rhi::Texture(device, device.CreateTexture(
                        {1, 1, rhi::Format::R32G32B32A32Float, rhi::TextureUsage::ColorAttachment, "Ocean camera state", true}));
                    if (!m_oceanCameraTarget)
                        continue;
                    m_postProcessPipelines[index] = createPostProcessPipeline(
                        shaders.postProcess[index].vertex, shaders.postProcess[index].fragment, debugNames[index],
                        type, rhi::Format::R16G16B16A16Float, {OceanCameraSlot});
                    m_oceanVolumeDepthPipeline = createPostProcessPipeline(
                        shaders.postProcess[index].vertex, shaders.postProcess[index].fragment,
                        "Ocean volume distance", BasicPostProcessEffectType::Ocean, rhi::Format::R32Float, {OceanCameraSlot});
                    continue;
                }
                m_postProcessPipelines[index] = createPostProcessPipeline(
                    shaders.postProcess[index].vertex, shaders.postProcess[index].fragment, debugNames[index], type);
            }
            const auto hasShader = [](const BasicPostProcessShaderPackage &shader)
            {
                return !shader.vertex.spirv.empty() &&
                       !shader.fragment.spirv.empty();
            };
            for (std::size_t index = 0; index < m_volumetricTracePipelines.size(); ++index)
            {
                const auto &shader = shaders.volumetricTrace[index];
                if (hasShader(shader))
                    m_volumetricTracePipelines[index] = createPostProcessPipeline(shader.vertex, shader.fragment,
                        index == 0 ? "Fog trace" : "Cloud trace", index == 0 ?
                        BasicPostProcessEffectType::VolumetricFog : BasicPostProcessEffectType::VolumetricCloud);
            }
            // The fog's froxel volume: the injection writes the lighting and the local medium and reads last frame's
            // (slots 4 and 6), the marches read this frame's (3 and 5).
            if (hasShader(shaders.fogFroxels) && hasShader(shaders.fogFroxelMarch[0]) && hasShader(shaders.fogFroxelMarch[1]))
            {
                m_fogFroxelPipeline = createPostProcessPipeline(shaders.fogFroxels.vertex, shaders.fogFroxels.fragment,
                    "Fog froxel injection", BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float,
                    {FogFroxelHistorySlot, PLUTO_FOG_PROBE_LIGHT_SLOT});
                // The probes' light at half the grid's resolution, which the injection reads (FogFroxels.slang).
                // It also writes the haze's sky share per cell, which a second pass averages from the camera for the
                // froxel march.
                if (hasShader(shaders.fogProbeLight))
                    m_fogProbeLightPipeline = createPostProcessPipeline(
                        shaders.fogProbeLight.vertex, shaders.fogProbeLight.fragment, "Fog probe light volume",
                        BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float, {},
                        {rhi::Format::R16G16B16A16Float, rhi::Format::R8G8B8A8Unorm});
                if (m_fogProbeLightPipeline && hasShader(shaders.fogHazeShare))
                    m_fogHazeSharePipeline = createPostProcessPipeline(
                        shaders.fogHazeShare.vertex, shaders.fogHazeShare.fragment, "Fog haze share",
                        BasicPostProcessEffectType::VolumetricFog, rhi::Format::R8G8B8A8Unorm,
                        {PLUTO_FOG_HAZE_SHARE_CELLS_SLOT});
                for (std::size_t index = 0; index < m_fogFroxelMarchPipelines.size(); ++index)
                    m_fogFroxelMarchPipelines[index] = createPostProcessPipeline(
                        shaders.fogFroxelMarch[index].vertex, shaders.fogFroxelMarch[index].fragment,
                        index == 0 ? "Volumetric fog (froxels)" : "Fog trace (froxels)",
                        BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float,
                        {FogFroxelSlot, PLUTO_FOG_HAZE_SHARE_SLOT});
                m_fogFroxels = std::make_unique<FogFroxelVolume>();
                m_fogFroxels->SetSettings(ScaleFogFroxelDetail(m_fogFroxelSettings, m_fogFroxelDetail));
            }
            // The same passes for views with fog volumes or glowing lights (FogMedia.slang), compiled at idle priority
            // (a view that has them before then compiles them as it binds them): the per-step marches, the injection writing the medium too (slot 6 its history) and the
            // froxel marches reading it (slot 5).
            {
                const auto &media = shaders.fogMedia;
                for (std::size_t index = 0; index < m_fogMediaMarchPipelines.size(); ++index)
                    if (hasShader(media.march[index]))
                        m_fogMediaMarchPipelines[index] = createPostProcessPipeline(media.march[index].vertex,
                            media.march[index].fragment, index == 0 ? "Volumetric fog (media)" : "Fog trace (media)",
                            BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float, {}, {}, true);
                if (m_fogFroxels && hasShader(media.froxels) && hasShader(media.froxelMarch[0]) && hasShader(media.froxelMarch[1]))
                {
                    m_fogFroxelMediumPipeline = createPostProcessPipeline(media.froxels.vertex, media.froxels.fragment,
                        "Fog froxel injection (media)", BasicPostProcessEffectType::VolumetricFog,
                        rhi::Format::R16G16B16A16Float,
                        {FogFroxelHistorySlot, FogFroxelMediumHistorySlot, PLUTO_FOG_PROBE_LIGHT_SLOT},
                        {rhi::Format::R16G16B16A16Float, rhi::Format::R16G16B16A16Float}, true);
                    for (std::size_t index = 0; index < m_fogFroxelMediaMarchPipelines.size(); ++index)
                        m_fogFroxelMediaMarchPipelines[index] = createPostProcessPipeline(
                            media.froxelMarch[index].vertex, media.froxelMarch[index].fragment,
                            index == 0 ? "Volumetric fog (froxels, media)" : "Fog trace (froxels, media)",
                            BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float,
                            {FogFroxelSlot, FogFroxelMediumSlot, PLUTO_FOG_HAZE_SHARE_SLOT}, {}, true);
                }
            }
            // The froxel volume integrated for transparent surfaces (FogScattering.slang): from this frame's lighting
            // (slot 3), and its local medium too (slot 5) in views with fog media. Compiled at idle priority, for the
            // first frame that draws transparent surfaces in fog.
            if (m_fogFroxels && hasShader(shaders.fogScattering))
            {
                m_fogScatteringPipelines[0] = createPostProcessPipeline(shaders.fogScattering.vertex,
                    shaders.fogScattering.fragment, "Fog scattering volume", BasicPostProcessEffectType::VolumetricFog,
                    rhi::Format::R16G16B16A16Float, {FogFroxelSlot}, {}, true);
                if (m_fogFroxelMediumPipeline && hasShader(shaders.fogMedia.scattering))
                    m_fogScatteringPipelines[1] = createPostProcessPipeline(shaders.fogMedia.scattering.vertex,
                        shaders.fogMedia.scattering.fragment, "Fog scattering volume (media)",
                        BasicPostProcessEffectType::VolumetricFog, rhi::Format::R16G16B16A16Float,
                        {FogFroxelSlot, FogFroxelMediumSlot}, {}, true);
                m_fogScattering = std::make_unique<FogScatteringVolume>();
            }
            if (hasShader(shaders.volumetricComposite))
            {
                rhi::GraphicsPipelineDescriptor composite;
                composite.vertexShader = shaders.volumetricComposite.vertex;
                composite.fragmentShader = shaders.volumetricComposite.fragment;
                composite.colorFormat = rhi::Format::R16G16B16A16Float;
                composite.depthFormat = rhi::Format::Undefined;
                composite.depthTest = composite.depthWrite = false;
                composite.cullMode = rhi::CullMode::None;
                composite.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {2, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {6, 0, 6, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment}};
                composite.debugName = "Volumetric reconstruction";
                m_volumetricCompositePipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(composite));
            }
            if (hasShader(shaders.fusedColor))
                m_fusedColorPipeline = createPostProcessPipeline(shaders.fusedColor.vertex,
                    shaders.fusedColor.fragment, "Fused tone and color", BasicPostProcessEffectType::ColorGrading,
                    rhi::Format::R16G16B16A16Float, {2, 3}); // bloom glow and metered exposure
            constexpr std::array<const char *, 2> exposureNames{
                "Auto exposure metering", "Auto exposure application"};
            for (std::size_t index = 0; index < m_autoExposurePipelines.size(); ++index)
            {
                const auto &stage = shaders.autoExposure[index];
                if ((stage.vertex.spirv.empty()) ||
                    (stage.fragment.spirv.empty()))
                    continue;
                rhi::GraphicsPipelineDescriptor exposureDescriptor;
                exposureDescriptor.vertexShader = stage.vertex;
                exposureDescriptor.fragmentShader = stage.fragment;
                exposureDescriptor.depthFormat = rhi::Format::Undefined;
                exposureDescriptor.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                    {6, 0, 6, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                };
                if (index == 0)
                {
                    exposureDescriptor.resourceBindings.push_back(
                        {7, 0, 7, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Fragment});
                    // Bloom's glow, when the fused tone and color pass composites it.
                    exposureDescriptor.resourceBindings.push_back(
                        {8, 0, 8, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                }
                exposureDescriptor.cullMode = rhi::CullMode::None;
                exposureDescriptor.depthTest = false;
                exposureDescriptor.depthWrite = false;
                exposureDescriptor.colorFormat = index == 0 ? rhi::Format::R32Float
                                                            : rhi::Format::R16G16B16A16Float;
                exposureDescriptor.debugName = exposureNames[index];
                m_autoExposurePipelines[index] = rhi::GraphicsPipeline(
                    device, device.CreateGraphicsPipeline(exposureDescriptor));
            }
            // Histogram metering: the meter reads the bins at binding 7, so they exist whenever it does.
            if (m_autoExposurePipelines[0])
            {
                m_autoExposureHistogram = rhi::Buffer(device, device.CreateBuffer(
                    {PLUTO_EXPOSURE_BINS * sizeof(std::uint32_t), rhi::BufferUsage::Storage, "Auto exposure histogram"}));
                constexpr std::array<const char *, 2> histogramNames{"Auto exposure histogram clear", "Auto exposure histogram"};
                for (std::size_t index = 0; index < m_autoExposureHistogramPipelines.size(); ++index)
                {
                    if (shaders.autoExposureHistogram[index].spirv.empty())
                        continue;
                    rhi::ComputePipelineDescriptor compute;
                    compute.computeShader = shaders.autoExposureHistogram[index];
                    compute.resourceBindings = {
                        {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                        {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute},
                        {2, 0, 2, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Compute},
                        {3, 0, 3, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute}};
                    if (index == 0) // The clear only writes the bins.
                        compute.resourceBindings = {compute.resourceBindings[2]};
                    compute.debugName = histogramNames[index];
                    m_autoExposureHistogramPipelines[index] = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
                }
            }
            if (!shaders.taaCompute.spirv.empty())
            {
                rhi::ComputePipelineDescriptor taa;
                taa.computeShader = shaders.taaCompute;
                taa.resourceBindings = {{0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute}};
                for (const std::uint32_t slot : {1u, 2u, 3u, 5u, 6u, 8u, 9u, 10u})
                    taa.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute});
                for (const std::uint32_t slot : {11u, 12u, 13u})
                    taa.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute});
                taa.debugName = "TAA resolve (compute)";
                m_taaComputePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(taa));
            }
            constexpr std::array<const char *, 4> bloomNames{
                "Bloom prefilter", "Bloom downsample", "Bloom upsample", "Bloom composite"};
            for (std::size_t index = 0; index < m_bloomPipelines.size(); ++index)
            {
                const auto &stage = shaders.bloom[index];
                if ((stage.vertex.spirv.empty()) ||
                    (stage.fragment.spirv.empty()))
                    continue;
                rhi::GraphicsPipelineDescriptor bloomDescriptor;
                bloomDescriptor.vertexShader = stage.vertex;
                bloomDescriptor.fragmentShader = stage.fragment;
                bloomDescriptor.depthFormat = rhi::Format::Undefined;
                bloomDescriptor.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
                };
                // Only reconstruction and composite consume the second image.
                // Vulkan requires every resource declared by the pipeline layout
                // to be bound, even when a particular shader entry point does
                // not reference the module-level declaration.
                if (index >= 2)
                    bloomDescriptor.resourceBindings.push_back(
                        {7, 0, 7, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                bloomDescriptor.cullMode = rhi::CullMode::None;
                bloomDescriptor.depthTest = false;
                bloomDescriptor.depthWrite = false;
                bloomDescriptor.colorFormat = rhi::Format::R16G16B16A16Float;
                bloomDescriptor.debugName = bloomNames[index];
                m_bloomPipelines[index] = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(bloomDescriptor));
            }
            if (!shaders.vctCompute[0].spirv.empty())
            {
                rhi::ComputePipelineDescriptor compute;
                compute.computeShader = shaders.vctCompute[0];
                compute.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                    {1, 0, 1, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {2, 0, 2, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {3, 0, 3, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {4, 0, 4, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {5, 0, 5, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute}};
                compute.resourceBindings.push_back({6, 0, 6, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute});
                compute.resourceBindings.push_back({7, 0, 7, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute});
                compute.resourceBindings.push_back({8, 0, 8, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute});
                compute.debugName = "VCT accumulation resolve";
                m_vctResolvePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
            }
            if (!shaders.vctCompute[4].spirv.empty())
            {
                rhi::ComputePipelineDescriptor compute;
                compute.computeShader = shaders.vctCompute[4];
                compute.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                    {4, 0, 4, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute}};
                for (std::uint32_t slot = 1; slot <= 3; ++slot)
                    compute.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute});
                for (std::uint32_t slot = 10; slot <= 13; ++slot)
                    compute.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute});
                compute.debugName = "VCT cached surface relighting";
                m_vctRelightPipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
                // The same relight reading the surface cache, with its lookup's bindings.
                if (!shaders.surfaceCache.vctRelight.spirv.empty())
                {
                    compute.computeShader = shaders.surfaceCache.vctRelight;
                    SurfaceCacheBinding::Describe(compute.resourceBindings, rhi::ShaderStageMask::Compute);
                    compute.debugName = "VCT surface relighting from the surface cache";
                    m_vctRelightSurfaceCachePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
                }
            }
            if (!shaders.vctCompute[3].spirv.empty())
            {
                rhi::ComputePipelineDescriptor compute;
                compute.computeShader = shaders.vctCompute[3];
                compute.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                    {1, 0, 1, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {2, 0, 2, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {3, 0, 3, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute}};
                for (std::uint32_t slot = 7; slot <= 12; ++slot)
                    compute.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute});
                compute.debugName = "VCT voxel secondary bounce";
                m_vctBouncePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
            }
            if (!shaders.vctCompute[1].spirv.empty())
            {
                rhi::ComputePipelineDescriptor compute;
                compute.computeShader = shaders.vctCompute[1];
                compute.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                    {1, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute},
                    {2, 0, 2, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute}};
                compute.debugName = "VCT directional mip generation";
                m_vctDirectionalMipPipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
            }
            if (!shaders.vctCompute[2].spirv.empty())
            {
                rhi::ComputePipelineDescriptor compute;
                compute.computeShader = shaders.vctCompute[2];
                compute.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Compute},
                    {1, 0, 1, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute},
                    {2, 0, 2, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Compute}};
                for (std::uint32_t slot = 7; slot <= 12; ++slot)
                    compute.resourceBindings.push_back({slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Compute});
                compute.debugName = "VCT persistent probe update";
                m_vctProbePipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(compute));
            }
            if (!shaders.vctVoxelization.vertexShader.spirv.empty() &&
                !shaders.vctVoxelization.geometryShader.spirv.empty() &&
                !shaders.vctVoxelization.fragmentShader.spirv.empty())
            {
                auto voxelization = shaders.vctVoxelization;
                voxelization.colorFormat = rhi::Format::Undefined;
                voxelization.depthFormat = rhi::Format::Undefined;
                voxelization.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                    {1, 0, 1, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                    {2, 0, 2, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
                    {3, 0, 3, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                    {4, 0, 4, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Fragment},
                    {5, 0, 5, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Fragment},
                    {6, 0, 6, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Fragment},
                    {7, 0, 7, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Fragment},
                    {9, 0, 9, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                    {10, 0, 10, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                    {11, 0, 11, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                    {12, 0, 12, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics},
                    {13, 0, 13, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics}};
                voxelization.resourceBindings.push_back({0, 0, 8, rhi::ResourceBindingType::StorageImage, rhi::ShaderStageMask::Fragment});
                voxelization.resourceBindings.push_back({14,0,14,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics});
                voxelization.resourceBindings.push_back({15,0,15,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics});
                for(unsigned i=0;i<4;++i)voxelization.resourceBindings.push_back({16+i,0,16+i,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::AllGraphics});
                voxelization.resourceBindings.push_back({20,0,20,rhi::ResourceBindingType::SampledTexture,rhi::ShaderStageMask::Fragment});
                voxelization.vertexLayout = {
                    .stride = sizeof(BasicVertex),
                    .attributes = {
                        {0, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, position))},
                        {1, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, normal))},
                        {2, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv))},
                        {3, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv2))}}};
                voxelization.cullMode = rhi::CullMode::None;
                voxelization.depthTest = false;
                voxelization.depthWrite = false;
                voxelization.debugName = "VCT dominant-axis voxelization";
                m_vctVoxelizationPipeline = rhi::GraphicsPipeline(
                    device, device.CreateGraphicsPipeline(voxelization));
            }
            constexpr std::array<const char *, 2> vctPostNames{"VCT cone trace", "VCT temporal resolve"};
            for (std::size_t index = 0; index < m_vctPostProcessPipelines.size(); ++index)
            {
                const auto &stage = shaders.vctPostProcess[index];
                if ((stage.vertex.spirv.empty()) ||
                    (stage.fragment.spirv.empty()))
                    continue;
                rhi::GraphicsPipelineDescriptor descriptor;
                descriptor.vertexShader = stage.vertex;
                descriptor.fragmentShader = stage.fragment;
                descriptor.depthFormat = rhi::Format::Undefined;
                descriptor.colorFormat = index == 0 ? rhi::Format::R16G16B16A16Float
                                                     : rhi::Format::R32G32B32A32Float;
                descriptor.resourceBindings = {
                    {0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment}};
                const auto addTexture = [&](std::uint32_t slot)
                {
                    descriptor.resourceBindings.push_back(
                        {slot, 0, slot, rhi::ResourceBindingType::SampledTexture,
                         rhi::ShaderStageMask::Fragment});
                };
                if (index == 0)
                {
                    addTexture(1); addTexture(2); addTexture(3); addTexture(4); addTexture(5);
                    for (std::uint32_t slot = 7; slot <= 14; ++slot) addTexture(slot);
                }
                else if (index == 1)
                {
                    // History, composite and the next frame's history metadata.
                    // Half precision suffices: history alpha is unused and the
                    // metadata depth test tolerates 1% of view depth.
                    descriptor.colorFormats = {rhi::Format::R16G16B16A16Float,
                                               rhi::Format::R16G16B16A16Float, rhi::Format::R16G16B16A16Float};
                    addTexture(1); addTexture(2); addTexture(3); addTexture(5);
                    addTexture(6); addTexture(7); addTexture(8); addTexture(4); addTexture(9); addTexture(10);
                }
                descriptor.cullMode = rhi::CullMode::None;
                descriptor.depthTest = false;
                descriptor.depthWrite = false;
                descriptor.debugName = vctPostNames[index];
                m_vctPostProcessPipelines[index] = rhi::GraphicsPipeline(
                    device, device.CreateGraphicsPipeline(descriptor));
            }
            m_cameraBuffer = rhi::Buffer(device, device.CreateBuffer({sizeof(BasicFrameParameters), rhi::BufferUsage::Uniform, "BasicRenderer frame"}));
            m_occlusion = std::make_unique<OcclusionCulling>();
            auto skinning = std::make_unique<RhiGpuSkinning>();
            if (skinning->Initialize(device, shaders.skinning)) m_gpuSkinning = std::move(skinning);
            auto probeIrradiance = std::make_unique<DeferredProbeIrradiance>();
            if (probeIrradiance->Initialize(device, {shaders.diffuseProbeTrace.vertex, shaders.diffuseProbeTrace.fragment,
                                                     shaders.diffuseProbeComposite.fragment,
                                                     shaders.diffuseProbeTraceReflections.fragment,
                                                     shaders.diffuseProbeCompositeReflections.fragment}))
                m_deferredProbeIrradiance = std::move(probeIrradiance);
            auto backgroundMotion = std::make_unique<BackgroundMotion>();
            if (backgroundMotion->Initialize(device, {shaders.backgroundMotion.vertex, shaders.backgroundMotion.fragment}))
                m_backgroundMotion = std::move(backgroundMotion);
            for (std::uint32_t divisor = 1; divisor <= 2; ++divisor)
            {
                auto guide = std::make_unique<ScreenSpaceGuide>();
                if (guide->Initialize(device, {shaders.screenSpaceGuide, shaders.screenSpaceGuideHierarchy}, divisor))
                    m_screenSpaceGuides[divisor - 1] = std::move(guide);
            }
            const auto fullscreen = [](const BasicPostProcessShaderPackage &shader)
            { return ScreenSpaceFullscreenShader{shader.vertex, shader.fragment}; };
            auto ambientOcclusion = std::make_unique<ScreenSpaceAmbientOcclusion>();
            if (ambientOcclusion->Initialize(device, {fullscreen(shaders.ssao[0]), fullscreen(shaders.ssao[2]),
                                                      fullscreen(shaders.ssaoDenoise), fullscreen(shaders.ssao[1]),
                                                      fullscreen(shaders.ssaoUpsample)}))
                m_ambientOcclusion = std::move(ambientOcclusion);
            ScreenSpaceReflections::Shaders reflectionShaders{
                .reference = fullscreen(shaders.postProcess[static_cast<std::size_t>(BasicPostProcessEffectType::SSR)]),
                .trace = shaders.ssrTrace, .reuse = fullscreen(shaders.ssrReuse),
                .temporal = fullscreen(shaders.ssrTemporal), .composite = fullscreen(shaders.ssrComposite)};
            for (std::size_t stage = 0; stage < reflectionShaders.referenceStages.size(); ++stage)
                reflectionShaders.referenceStages[stage] = fullscreen(shaders.ssrStages[stage]);
            auto reflections = std::make_unique<ScreenSpaceReflections>();
            if (reflections->Initialize(device, reflectionShaders))
                m_reflections = std::move(reflections);
            auto lightVisibility = std::make_unique<LightVisibilityMask>();
            if (lightVisibility->Initialize(device, shaders.lightVisibility.contact))
            {
                m_lightVisibility = std::move(lightVisibility);
                auto voxelOcclusion = std::make_unique<VoxelLightOcclusionSource>();
                if (voxelOcclusion->Initialize(device, shaders.lightVisibility.voxel))
                    m_voxelLightOcclusion = std::move(voxelOcclusion);
                auto rayQueryOcclusion = std::make_unique<RayQueryLightOcclusionSource>();
                if (rayQueryOcclusion->Initialize(device, shaders.lightVisibility.rayQuery))
                    m_rayQueryLightOcclusion = std::move(rayQueryOcclusion);
            }
            // The Physically Based atmosphere: its tables and the sky pass that reads them, or neither.
            if (auto atmosphere = std::make_unique<AtmosphereLuts>();
                !shaders.skyAtmosphere.fragment.spirv.empty() &&
                atmosphere->Initialize(device, shaders.skyAtmosphere.vertex, shaders.atmosphereLuts))
            {
                rhi::GraphicsPipelineDescriptor sky;
                sky.vertexShader = shaders.skyAtmosphere.vertex;
                sky.fragmentShader = shaders.skyAtmosphere.fragment;
                sky.colorFormat = rhi::Format::R16G16B16A16Float;
                sky.depthFormat = rhi::Format::Undefined;
                sky.depthTest = sky.depthWrite = false;
                sky.cullMode = rhi::CullMode::None;
                sky.resourceBindings = {{0, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment}};
                for (const std::uint32_t slot : {1u, 2u, std::uint32_t(PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT),
                                                 std::uint32_t(PLUTO_ATMOSPHERE_SKY_VIEW_SLOT), std::uint32_t(PLUTO_ATMOSPHERE_AP_SLOT)})
                    sky.resourceBindings.push_back(
                        {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
                sky.debugName = "Physical sky (Physically Based atmosphere)";
                m_skyAtmospherePipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(sky));
                if (m_skyAtmospherePipeline)
                    m_atmosphereLuts = std::move(atmosphere);
            }
            auto shadowMask = std::make_unique<DirectionalShadowMask>();
            if (shadowMask->Initialize(device, m_geometryDescriptors[0], shaders.directionalShadowMask.vertex,
                                       shaders.directionalShadowMask.fragment))
            {
                m_shadowMask = std::move(shadowMask);
                m_shadowMask->SetPipelineStandIns(m_pipelineStandIns);
            }
            auto deferredSurfaceLighting = std::make_unique<DeferredSurfaceLighting>();
            if (deferredSurfaceLighting->Initialize(device, m_geometryDescriptors[0],
                    {shaders.deferredSurfaceLighting.vertex, shaders.deferredSurfaceLighting.fragment,
                     shaders.deferredSurfaceLightingReflections.fragment}))
            {
                m_deferredSurfaceLighting = std::move(deferredSurfaceLighting);
                m_deferredSurfaceLighting->SetPipelineStandIns(m_pipelineStandIns);
            }
            auto globalIllumination = std::make_unique<ScreenSpaceGlobalIllumination>();
            if (globalIllumination->Initialize(device, {shaders.ssgiTrace, fullscreen(shaders.ssgiFilter),
                                                        fullscreen(shaders.ssgiTemporal), fullscreen(shaders.ssgiComposite)}))
                m_globalIllumination = std::move(globalIllumination);
            if (auto surfaceCache = std::make_unique<SurfaceCacheRenderer>();
                surfaceCache->Initialize(device, {.scene = {shaders.surfaceCache.captureVertex, shaders.surfaceCache.captureFragment},
                                                  .lighting = {shaders.surfaceCache.lighting},
                                                  .debug = fullscreen(shaders.surfaceCache.debug)}))
                m_surfaceCache = std::move(surfaceCache);
            auto ddgi = std::make_unique<DdgiVolume>();
            auto ddgiRays = std::make_unique<VoxelDdgiRaySource>();
            if (ddgiRays->Initialize(device, shaders.ddgi.trace, shaders.ddgi.visibility) &&
                ddgi->Initialize(device, {.reset = shaders.ddgi.reset, .state = shaders.ddgi.state,
                                          .blendIrradiance = shaders.ddgi.blendIrradiance,
                                          .blendDistance = shaders.ddgi.blendDistance,
                                          .apply = fullscreen(shaders.ddgi.apply),
                                          .probes = fullscreen(shaders.ddgi.probes),
                                          .gather = fullscreen(shaders.ddgi.gather),
                                          .upsampledApply = fullscreen(shaders.ddgi.upsampledApply),
                                          .blendRadiance = shaders.ddgi.blendRadiance}))
            {
                m_ddgi = std::move(ddgi);
                m_ddgiRays = std::move(ddgiRays);
            }
            // The traced scene and its consumers, each optional: DDGI's hardware source and ray-traced reflections.
            if (auto rayTracingScene = std::make_unique<RayTracingScene>(); rayTracingScene->Initialize(device))
            {
                m_rayTracingScene = std::move(rayTracingScene);
                auto rayQueryRays = std::make_unique<RayQueryDdgiRaySource>();
                if (m_ddgi && rayQueryRays->Initialize(device, shaders.ddgi.rayQueryTrace, shaders.ddgi.rayQueryVisibility,
                                                       shaders.ddgi.rayQueryTraceTextured))
                    m_rayQueryDdgiRays = std::move(rayQueryRays);
                auto rayTracedReflections = std::make_unique<RayTracedReflections>();
                if (rayTracedReflections->Initialize(device, {.trace = shaders.rayTracedReflections,
                                                              .texturedTrace = shaders.rayTracedReflectionsTextured}))
                {
                    m_rayTracedReflections = std::move(rayTracedReflections);
                    // Hits read the DDGI volume through the forward lookup, which needs the zero block without one.
                    if (!m_ddgiForwardPlaceholder)
                        m_ddgiForwardPlaceholder = rhi::Buffer(device, device.CreateBuffer(
                            {sizeof(DdgiForwardGpuParameters), rhi::BufferUsage::Uniform, "DDGI forward placeholder"},
                            Bytes(DdgiForwardGpuParameters{})));
                }
            }
            auto upscalerSharpening = std::make_unique<UpscalerSharpening>();
            if (upscalerSharpening->Initialize(device, {shaders.upscalerSharpening.vertex, shaders.upscalerSharpening.fragment}))
                m_upscalerSharpening = std::move(upscalerSharpening);
            m_cloudNoise = std::make_unique<CloudNoiseVolume>();
            if (!m_cloudNoise->Initialize(device)) throw std::runtime_error("Cloud noise lattice creation failed");
            m_instanceStorage = std::make_unique<InstanceStorage>(device);
            m_instanceBinning = std::make_unique<InstanceBinning>();
            auto cloudTemporal = std::make_unique<CloudTemporalFilter>();
            if (cloudTemporal->Initialize(device, {shaders.cloudTemporal.vertex, shaders.cloudTemporal.fragment}))
                m_cloudTemporal = std::move(cloudTemporal);
            m_occlusion->Initialize(device, shaders.occlusion);
            m_lightClusters = std::make_unique<LightClusterGrid>();
            m_lightProfiles = std::make_unique<LightProfileAtlas>();
            m_lightCookies = std::make_unique<LightCookieAtlas>();
            m_lightCookies->Initialize(device, shaders.lightCookieCopy.vertex, shaders.lightCookieCopy.fragment);
            m_lightClusters->Initialize(device, shaders.lightClusterCulling);
            m_virtualShadowShaders = shaders.virtualShadows;
            // Compile VSM pipelines during renderer initialization, alongside
            // the other pipelines, never on the first shadowed viewport frame.
            if (m_virtualShadowShaders.Complete() && device.GetImmediateContext().SupportsGpuDrivenShadows())
            {
                m_virtualShadows = std::make_unique<VirtualShadowMaps>();
                m_virtualShadows->Initialize(device, m_virtualShadowShaders);
            }
            const VirtualShadowParameters emptyTable{};
            const float zero = 0;
            m_emptyVirtualShadowPageTable = rhi::Texture(device, device.CreateTexture(
                {1, 1, rhi::Format::R32Float, rhi::TextureUsage::Sampled, "Empty VSM page table"}, Bytes(zero)));
            m_emptyVirtualShadowTable = rhi::Buffer(device, device.CreateBuffer(
                {sizeof(emptyTable), rhi::BufferUsage::Uniform, "Empty virtual shadow table", /*immutable=*/true}, Bytes(emptyTable)));
            m_debugViewBuffer = rhi::Buffer(device, device.CreateBuffer(
                {sizeof(BasicDebugViewParameters), rhi::BufferUsage::Uniform, "BasicRenderer debug view"}));
            {
                const FogMediaParameters noMedia{};
                m_emptyFogMediaBuffer = rhi::Buffer(device, device.CreateBuffer(
                    {sizeof(FogMediaParameters), rhi::BufferUsage::Uniform, "No fog media", /*immutable=*/true}, Bytes(noMedia)));
            }
            m_postProcessResourcePool = std::make_unique<PostProcessResourcePool>(device);

            constexpr std::array<std::uint8_t, 4> neutralBaseColor = {255, 255, 255, 255};
            m_fallbackTexture = rhi::Texture(device, device.CreateTexture({1, 1, rhi::Format::R8G8B8A8Srgb, rhi::TextureUsage::Sampled, "BasicRenderer neutral base color"}, Bytes(std::span(neutralBaseColor))));
            constexpr std::array<std::uint8_t, 4> neutralNormal = {128, 128, 255, 255};
            constexpr std::array<std::uint8_t, 4> neutralData = {255, 255, 255, 255};
            m_fallbackNormalTexture = rhi::Texture(device, device.CreateTexture({1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "BasicRenderer neutral normal"}, Bytes(std::span(neutralNormal))));
            m_fallbackDataTexture = rhi::Texture(device, device.CreateTexture({1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "BasicRenderer neutral material data"}, Bytes(std::span(neutralData))));
            m_fallbackSampler = rhi::Sampler(device, device.CreateSampler(
                                                        {true, true, "BasicRenderer material sampler", true, 0.0f, 16.0f}));
            {
                const auto ltc = BuildLtcTableImage();
                m_ltcTable = rhi::Texture(device, device.CreateTexture(
                    {ltc.width, ltc.height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::Sampled,
                     "Rectangle light LTC table"}, Bytes(std::span(ltc.texels))));
            }
            for(unsigned i=0;i<4;++i)m_graphSamplers[i]=rhi::Sampler(device,device.CreateSampler({(i&1)==0,(i&2)==0,"Graph texture sampler"}));
            // Bindless materials stand in the fallback maps for absent ones, so they start once those exist.
            m_bindlessShaders = shaders.bindless;
            if (m_bindlessShaders.Available())
            {
                auto gpuDriven = std::make_unique<GpuDrivenOpaque>();
                gpuDriven->Initialize(device, m_bindlessShaders.visibility, MaterialFallbacks());
                if (gpuDriven->Available())
                    m_gpuDriven = std::move(gpuDriven);
            }
            if (device.GetImmediateContext().SupportsGpuOcclusionCulling())
            {
                auto culling = std::make_unique<GpuInstanceCulling>();
                if (culling->Initialize(device, shaders.instanceCulling))
                    m_gpuInstanceCulling = std::move(culling);
            }
            // Detail grass needs its generation pass and the BasicLitGrass variant (GeometryPipeline).
            m_detailGrassShaders = shaders.detailGrass;
            if (m_detailGrassShaders.Available())
            {
                auto grass = std::make_unique<DetailGrassRenderer>();
                if (grass->Initialize(device, m_detailGrassShaders))
                    m_detailGrass = std::move(grass);
            }
            m_screenSampler = rhi::Sampler(device, device.CreateSampler({true, false, "BasicRenderer screen sampler"}));
            m_shadowSampler = rhi::Sampler(device, device.CreateSampler({false, false, "BasicRenderer shadow sampler"}));
            m_vctVolumeSampler = rhi::Sampler(device, device.CreateSampler(
                                                          {true, false, "VCT volume sampler", true}));
            return true;
        }
        catch (...)
        {
            Shutdown();
            throw;
        }
    }

    void BasicRenderer::Shutdown()
    {
        ResetVctResources();
        m_geometryArena.reset();
        m_geometryPipelines.clear();
        m_geometryStandIns.Clear();
        m_geometryDescriptors = {};
        m_compactFragments = {};
        m_coverageFragments = {};
        m_opaqueDepth = {};
        m_graphVariants.reset();
        m_standardFragment = {};
        m_indirectFragments = {};
        m_colorVertices = {};
        m_standardVertices = {};
        m_standardColorVertices = {};
        m_terrainShaders = {};
        m_impostorShaders = {};
        m_impostorCardIndices.Reset();
        m_depthTarget.Reset();
        m_temporalUpscalerOutput.Reset();
        m_upscalerReactiveMask.Reset();
        m_displayTarget.Reset();
        m_postProcessPassTargets.clear();
        m_postProcessPassTargetDescriptions.clear();
        for (auto &target : m_taaHistoryTargets)
            target.Reset();
        for (auto &target : m_taaCoverageHistoryTargets)
            target.Reset();
        for (auto &target : m_taaDepthHistoryTargets)
            target.Reset();
        m_outputCoverage = {};
        for (auto &target : m_exposureHistoryTargets)
            target.Reset();
        m_particlePipeline.Reset();
        m_particleBoundaryPipeline.Reset();
        m_particleBoundaryTwoSidedPipeline.Reset();
        m_decalPipeline.Reset(); m_decalSnapshotPipeline.Reset(); m_decalBufferPipeline.Reset();
        for (auto &target : m_decalBufferTargets) target.Reset();
        m_decalParameters.clear();
        m_decalColorSnapshot.Reset(); m_decalAlbedoSnapshot.Reset();
        m_decalSnapshotSize = {};
        m_particleInstancedPipeline.Reset();
        m_particleQuadIndices.Reset();
        m_particleInstances.clear();
        m_particleInstanceCapacities.clear();
        m_fusedColorPipeline.Reset();
        m_fusedColorBuffers.clear();
        m_volumetricCompositePipeline.Reset();
        m_oceanVolumeDepthPipeline.Reset();
        m_oceanCameraPipeline.Reset();
        m_oceanCameraTarget.Reset();
        m_fogFroxelPipeline.Reset();
        m_fogProbeLightPipeline.Reset();
        m_fogHazeSharePipeline.Reset();
        m_fogFroxelMediumPipeline.Reset();
        for (auto &pipeline : m_fogMediaMarchPipelines)
            pipeline.Reset();
        for (auto &pipeline : m_fogFroxelMediaMarchPipelines)
            pipeline.Reset();
        for (auto &pipeline : m_fogFroxelMarchPipelines)
            pipeline.Reset();
        m_fogFroxels.reset();
        for (auto &pipeline : m_fogScatteringPipelines)
            pipeline.Reset();
        m_fogScattering.reset();
        for (auto &pipeline : m_volumetricTracePipelines)
            pipeline.Reset();
        m_particleDepthCopy.Reset();
        m_particleVertices.clear();
        m_particleVertexCapacities.clear();
        m_particleParameters.clear();
        m_pointShadowCacheValid = false;
        m_pointShadowColor.Reset();
        m_pointShadowDepth.Reset();
        for (auto &buffer : m_pointShadowCameras)
            buffer.Reset();
        m_pointShadowResources.clear();
        for (auto &face : m_pointShadowFaces) face.Reset();
        for (auto &draws : m_pointShadowFaceDraws) draws.clear();
        m_pointShadowLayers.reset();
        m_pointShadowStaticColor.Reset();
        m_pointShadowStaticDepth.Reset();
        m_colorTarget.Reset();
        m_normalTarget.Reset();
        m_materialTarget.Reset();
        m_motionTarget.Reset();
        m_albedoTarget.Reset();
        m_indirectTarget.Reset();
        m_environmentSpecularTarget.Reset();
        m_debugTarget.Reset();
        for (auto &target : m_shadowDepthTargets)
            target.Reset();
        for (auto &target : m_shadowColorTargets)
            target.Reset();
        m_shadowResolutions.fill(0);
        m_virtualShadows.reset();
        m_occlusion.reset();
        m_lightClusters.reset();
        if (m_gpuDriven)
            m_gpuDriven->Shutdown(*m_device);
        m_gpuDriven.reset();
        m_gpuInstanceCulling.reset();
        m_detailGrass.reset();
        m_detailGrassShaders = {};
        m_detailGrassFields = {};
        m_bindlessGeometryPipelines.clear();
        m_bindlessStandIns.Clear();
        m_gpuSkinning.reset();
        m_deferredProbeIrradiance.reset();
        m_backgroundMotion.reset();
        m_upscalerSharpening.reset();
        m_cloudNoise.reset();
        m_cloudTemporal.reset();
        m_instanceStorage.reset();
        m_instanceBinning.reset();
        m_instanceStoragePlaceholder.Reset();
        m_ddgiForwardPlaceholder.Reset();
        m_ambientOcclusion.reset();
        m_reflections.reset();
        m_globalIllumination.reset();
        m_shadowMask.reset();
        m_shadowMaskActive = false;
        m_atmosphereLuts.reset();
        m_skyAtmospherePipeline.Reset();
        m_deferredSurfaceLighting.reset();
        m_deferredLocalLightsActive = false;
        m_deferredCapturesActive = false;
        m_shadowMaskOnlyActive = false;
        m_lightVisibility.reset();
        m_rayQueryLightOcclusion.reset();
        m_voxelLightOcclusion.reset();
        m_lastVoxelScene.reset();
        m_lastVoxelSceneFrame = m_lastRayTracingSceneFrame = m_lastDdgiRayTracingSceneFrame = 0;
        m_ddgi.reset();
        m_surfaceCache.reset();
        m_surfaceCacheFrame = ~0ull;
        m_rayQueryDdgiRays.reset();
        m_rayTracedReflections.reset();
        m_rayTracingScene.reset();
        m_ddgiRays.reset();
        for (auto &guide : m_screenSpaceGuides)
            guide.reset();
        m_geometrySweepFrame = 0;
        m_emptyVirtualShadowTable.Reset();
        m_emptyVirtualShadowPageTable.Reset();
        m_emptyFogMediaBuffer.Reset();
        m_frameFogMediaBuffer = {};
        m_frameFogScattering = {};
        m_frameFogScatteringLayout = {};
        m_fogMediaFootprints.clear();
        m_virtualShadowShaders = {};
        m_shadowContentSignatures.fill(0);
        m_shadowCacheValid.fill(false);
        m_shadowSampler.Reset();
        m_vctVolumeSampler.Reset();
        m_screenSampler.Reset();
        m_fallbackSampler.Reset();
        for(auto &sampler:m_graphSamplers)sampler.Reset();
        m_materialMipLodBias = 0.0f;
        m_appliedMaterialSampling = {};
        m_fallbackTexture.Reset();
        m_fallbackNormalTexture.Reset();
        m_fallbackDataTexture.Reset();
        m_geometryParameters.reset();
        m_shadowParameters.reset();
        m_materialPreparation.reset();
        m_cameraBuffer.Reset();
        m_debugViewBuffer.Reset();
        for (auto &buffer : m_shadowCameraBuffers)
            buffer.Reset();
        m_shadowObjectBuffers.clear();
        m_shadowInstanceBuffers.clear();
        m_postProcessBuffers.clear();
        m_oceanBuffers.clear();
        m_fogMediaBuffers.clear();
        m_fogDdgiBuffers.clear();
        m_postProcessResourcePool.reset();
        for (auto &pipeline : m_bloomPipelines)
            pipeline.Reset();
        for (auto &pipeline : m_autoExposureHistogramPipelines)
            pipeline.Reset();
        m_autoExposureHistogram.Reset();
        for (auto &pipeline : m_autoExposurePipelines)
            pipeline.Reset();
        m_vctProbePipeline.Reset();
        m_vctRelightPipeline.Reset();
        m_vctRelightSurfaceCachePipeline.Reset();
        m_vctResolvePipeline.Reset();
        m_vctDirectionalMipPipeline.Reset();
        m_vctVoxelizationPipeline.Reset();
        for (auto &pipeline : m_vctPostProcessPipelines)
            pipeline.Reset();
        for (auto &pipeline : m_postProcessPipelines)
            pipeline.Reset();
        m_shadowPipeline.Reset();
        m_shadowInstancedPipeline.Reset();
        m_opaqueShadowPipeline.Reset();
        m_opaqueShadowPositionPipeline.Reset();
        m_opaqueShadowBatches.reset();
        m_opaqueShadowInstanceBuffers.clear();
        m_shadowDepthSeedPipeline.Reset();
        m_shadowLayers.reset();
        m_maskedShadowPipeline.Reset();
        m_maskedShadowInstancedPipeline.Reset();
        m_shadowMaterialBuffers.clear();
        m_shadowSignatureCache->Clear();
        m_displayPipeline.Reset();
        m_displayHdrPipeline.Reset();
        m_displayHdrTarget.Reset();
        m_outputHdr = {};
        m_outlines.reset();
        m_outlineLayers = {};
        m_transparentPipelines.clear();
        m_transparentStandIns.Clear();
        m_transparentDescriptor = {};
        m_glassSceneCopyPipeline.Reset();
        m_glassColorCopyPipeline.Reset();
        m_glassDepthCopyPipeline.Reset();
        m_skyQuadraturePipeline.Reset();
        m_skyQuadratureBuffer.Reset();
        m_skyQuadratureTexture.Reset();
        m_skyEnvironmentValid = false;
        m_cloudShadowPipeline.Reset();
        m_cloudShadowValid = false;
        m_cloudShadowBuffer.Reset();
        m_glassDepthCopy.Reset();
        for (auto &texture : m_particleTransparencyDepth) texture.Reset();
        m_transparencyPassBuffer.Reset();
        m_pipeline.Reset();
        m_device = nullptr;
        m_width = 0;
        m_height = 0;
        m_outputWidth = 0;
        m_outputHeight = 0;
        m_postProcessWidth = 0;
        m_postProcessHeight = 0;
        m_frameIndex = 0;
        m_previousModels.clear();
        m_hasPreviousFrame = false;
        m_hadCameraComposition = false;
        m_temporalMetadata = {};
        m_previousMotionViewProjection = glm::mat4(1.0f);
        m_outputColor = {};
        m_postProcessBufferCursor = 0;
        m_oceanBufferCursor = 0;
        m_fogMediaBufferCursor = 0;
        m_fogDdgiBufferCursor = 0;
        m_taaHistoryIndex = 0;
        m_taaHistoryValid = false;
        m_exposureHistoryIndex = 0;
        m_exposureHistoryValid = false;
    }

    bool BasicRenderer::IndirectCountCompactionAvailable() const noexcept
    {
        return m_gpuDriven && m_gpuDriven->CompactionAvailable();
    }

    void BasicRenderer::SetGeometryArenaEnabled(bool enabled)
    {
        m_geometryArenaEnabled = enabled;
        if (enabled && m_device)
        {
            // Depth-only passes read the packed position stream, which copies each vertex's leading float3.
            static_assert(offsetof(BasicVertex, position) == 0 && sizeof(BasicVertex::position) == GeometryArena::PositionStride);
            if (!m_geometryArena)
                m_geometryArena = std::make_unique<GeometryArena>(*m_device, std::uint32_t{sizeof(BasicVertex)}, true);
        }
        else
            m_geometryArena.reset();   // Meshes already in it keep their ranges alive.
    }

    void BasicRenderer::BindMeshBuffers(rhi::ICommandContext &commands, const BasicMesh &mesh)
    {
        // Mesh-relative first indices: the index buffer is bound at the mesh's first index.
        commands.BindVertexBuffer(mesh.m_vertexBuffer);
        commands.BindIndexBuffer(mesh.m_indexBuffer, rhi::Format::R32Uint, std::size_t(mesh.m_baseIndex) * sizeof(std::uint32_t));
    }

    BasicMesh BasicRenderer::CreateMesh(const BasicMeshData &data)
    {
        return CreateMesh(data.vertices, std::vector<std::uint32_t>(data.indices.begin(), data.indices.end()), {});
    }

    BasicMesh BasicRenderer::CreateMesh(std::span<const BasicVertex> vertices, std::vector<std::uint32_t> indices,
                                        std::vector<ShadowGeometryCluster> shadowClusters)
    {
        const BasicMeshData data{vertices, indices};
        if (!m_device || data.vertices.empty() || data.indices.empty())
            throw std::invalid_argument("BasicRenderer mesh data must be non-empty");

        BasicMesh mesh;
        mesh.m_revision = m_nextMeshRevision++;
        if (m_geometryArena)
        {
            auto range = m_geometryArena->Allocate(Bytes(data.vertices), data.indices);
            mesh.m_vertexBuffer = range->VertexBuffer();
            mesh.m_indexBuffer = range->IndexBuffer();
            mesh.m_positionBuffer = range->PositionBuffer();
            mesh.m_baseVertex = range->BaseVertex();
            mesh.m_baseIndex = range->BaseIndex();
            mesh.m_arenaRange = std::move(range);
        }
        else
        {
            mesh.m_ownedVertexBuffer = rhi::Buffer(*m_device, m_device->CreateBuffer(
                {data.vertices.size_bytes(), rhi::BufferUsage::Vertex, "BasicRenderer mesh vertices"}, Bytes(data.vertices)));
            mesh.m_ownedIndexBuffer = rhi::Buffer(*m_device, m_device->CreateBuffer(
                {data.indices.size_bytes(), rhi::BufferUsage::Index, "BasicRenderer mesh indices"}, Bytes(data.indices)));
            mesh.m_vertexBuffer = mesh.m_ownedVertexBuffer.Get();
            mesh.m_indexBuffer = mesh.m_ownedIndexBuffer.Get();
        }
        mesh.m_indexCount = static_cast<std::uint32_t>(data.indices.size());
        mesh.m_vertexCount = data.vertices.size();
        // Draw clusters for GPU cluster culling; a mesh of one cluster draws whole. Each shadow cluster is a run of
        // whole draw clusters, so their boxes merge into it exactly, without reading the indices again.
        const bool buildShadowClusters = shadowClusters.size() != ShadowGeometryClusterCount(indices.size());
        if (data.indices.size() > DrawClusterIndexCount)
        {
            constexpr std::size_t perShadow = ShadowClusterIndexCount / DrawClusterIndexCount;
            mesh.m_drawClusters.resize((data.indices.size() + DrawClusterIndexCount - 1) / DrawClusterIndexCount);
            if (buildShadowClusters)
                mesh.m_shadowClusters.resize(ShadowGeometryClusterCount(data.indices.size()));
            core::TaskPool::Shared().RunRanges(ShadowGeometryClusterCount(data.indices.size()), 64,
                [&](std::size_t, std::size_t begin, std::size_t end)
                {
                    for (std::size_t shadow = begin; shadow < end; ++shadow)
                    {
                        GeometryClusterBox merged;
                        const auto last = std::min(mesh.m_drawClusters.size(), (shadow + 1) * perShadow);
                        for (std::size_t cluster = shadow * perShadow; cluster < last; ++cluster)
                        {
                            const auto box = BuildGeometryClusterBox(data.vertices, data.indices, cluster, DrawClusterIndexCount);
                            mesh.m_drawClusters[cluster] = box.Cluster();
                            if (cluster == shadow * perShadow) merged = box;
                            else merged.Append(box);
                        }
                        if (buildShadowClusters)
                            mesh.m_shadowClusters[shadow] = merged.Cluster();
                    }
                });
        }
        if (!buildShadowClusters)
            mesh.m_shadowClusters = std::move(shadowClusters);
        else if (mesh.m_drawClusters.empty())
        {
            // A streamed terrain tile has around a thousand clusters: built serially they cost the frame several
            // milliseconds. Each cluster is independent.
            mesh.m_shadowClusters.resize(ShadowGeometryClusterCount(data.indices.size()));
            core::TaskPool::Shared().RunRanges(mesh.m_shadowClusters.size(), 64,
                [&](std::size_t, std::size_t begin, std::size_t end)
                {
                    for (std::size_t cluster = begin; cluster < end; ++cluster)
                        mesh.m_shadowClusters[cluster] = BuildShadowGeometryCluster(data.vertices, data.indices, cluster);
                });
        }
        mesh.m_shadowIndices = std::move(indices);
        return mesh;
    }

    std::shared_ptr<RhiGpuSkinningSource> BasicRenderer::CreateGpuSkinningSource(const Mesh &mesh)
    {
        if (!m_gpuSkinning) throw std::logic_error("GPU skinning is unavailable");
        return m_gpuSkinning->CreateSource(mesh.GetMeshData().vertices, BuildSkinningLodLayout(mesh));
    }

    BasicMesh BasicRenderer::CreateGpuSkinnedMesh(std::shared_ptr<const RhiGpuSkinningSource> source,
                                                 std::span<const ShadowGeometryCluster> bounds)
    {
        const std::span<const std::uint32_t> indices = source ? std::span(source->layout.indices) : std::span<const std::uint32_t>{};
        if (!m_gpuSkinning || !source || indices.empty() || bounds.empty())
            throw std::invalid_argument("GPU skinned mesh requires source geometry and bounds");
        BasicMesh mesh;
        mesh.m_gpuSkinningState = m_gpuSkinning->CreateState(source);
        mesh.m_vertexCount = source->vertexCount;
        mesh.m_ownedVertexBuffer = rhi::Buffer(*m_device,m_device->CreateBuffer(
            {mesh.m_vertexCount * sizeof(BasicVertex),rhi::BufferUsage::VertexStorage,"GPU skinned vertices"}));
        mesh.m_ownedIndexBuffer = rhi::Buffer(*m_device,m_device->CreateBuffer(
            {indices.size_bytes(),rhi::BufferUsage::Index,"GPU skinned indices",true},Bytes(indices)));
        mesh.m_vertexBuffer = mesh.m_ownedVertexBuffer.Get();
        mesh.m_indexBuffer = mesh.m_ownedIndexBuffer.Get();
        mesh.m_indexCount = static_cast<std::uint32_t>(indices.size());
        mesh.m_shadowClusters.assign(bounds.begin(),bounds.end());
        mesh.m_revision = m_nextMeshRevision++;
        return mesh;
    }

    void BasicRenderer::UpdateGpuSkinnedMesh(BasicMesh &mesh, std::span<const glm::mat4> palette, std::uint32_t firstVertex,
                                            std::uint32_t endVertex, bool hasHistory, bool geometryChanged,
                                            std::span<const ShadowGeometryCluster> bounds)
    {
        if (!m_gpuSkinning || !mesh.m_gpuSkinningState || bounds.size() != mesh.m_shadowClusters.size())
            throw std::invalid_argument("Invalid GPU skinned mesh update");
        for (std::size_t i = 0; i < bounds.size(); ++i)
            if (bounds[i].firstIndex != mesh.m_shadowClusters[i].firstIndex || bounds[i].indexCount != mesh.m_shadowClusters[i].indexCount)
                throw std::invalid_argument("GPU shadow bounds must preserve topology");
        m_gpuSkinning->Queue(*mesh.m_gpuSkinningState,palette,firstVertex,endVertex,hasHistory);
        if (geometryChanged)
        {
            mesh.m_revision = m_nextMeshRevision++;
            mesh.m_shadowClusters.assign(bounds.begin(),bounds.end());
        }
    }

    void BasicRenderer::UpdateMeshVertices(BasicMesh &mesh, std::span<const BasicVertex> vertices, bool geometryChanged,
                                          std::span<const ShadowGeometryCluster> shadowClusters)
    {
        PrepareMeshVertexUpdate(mesh, vertices, geometryChanged, shadowClusters);
        mesh.m_pendingVertices.assign(vertices.begin(), vertices.end());
        mesh.m_pendingSharedVertices.reset();
    }

    void BasicRenderer::UpdateSharedMeshVertices(BasicMesh &mesh, std::shared_ptr<const std::vector<BasicVertex>> vertices,
                                                bool geometryChanged, std::span<const ShadowGeometryCluster> shadowClusters)
    {
        if (!vertices) throw std::invalid_argument("Shared vertex stream must be present");
        PrepareMeshVertexUpdate(mesh, *vertices, geometryChanged, shadowClusters);
        mesh.m_pendingSharedVertices = std::move(vertices);
        mesh.m_pendingVertices.clear();
    }

    void BasicRenderer::PrepareMeshVertexUpdate(BasicMesh &mesh, std::span<const BasicVertex> vertices, bool geometryChanged,
                                              std::span<const ShadowGeometryCluster> shadowClusters)
    {
        if (mesh.m_gpuSkinningState)
            throw std::invalid_argument("GPU skinned meshes require palette updates");
        if (!m_device || !mesh.IsValid() || vertices.size() != mesh.m_vertexCount)
            throw std::invalid_argument("Dynamic mesh update must preserve vertex count");
        // Updates rewrite only the full vertices: the packed position stream would go stale, so stop using it.
        mesh.m_positionBuffer = {};
        // Their bounds would go stale too: deforming meshes draw whole.
        mesh.m_drawClusters.clear();
        if (!shadowClusters.empty())
        {
            if (shadowClusters.size() != mesh.m_shadowClusters.size())
                throw std::invalid_argument("Dynamic shadow bounds must preserve cluster count");
            for (std::size_t i = 0; i < shadowClusters.size(); ++i)
                if (shadowClusters[i].firstIndex != mesh.m_shadowClusters[i].firstIndex ||
                    shadowClusters[i].indexCount != mesh.m_shadowClusters[i].indexCount)
                    throw std::invalid_argument("Dynamic shadow bounds must preserve index ranges");
        }
        // Shadow caches must see deformation even when the model is stationary.
        if (geometryChanged)
        {
            mesh.m_revision = m_nextMeshRevision++;
            if (shadowClusters.empty())
                mesh.m_shadowClusters = BuildShadowGeometryClusters(vertices, std::span<const std::uint32_t>(mesh.m_shadowIndices));
            else mesh.m_shadowClusters.assign(shadowClusters.begin(), shadowClusters.end());
        }
    }

    void BasicRenderer::SetTemporalUpscalerOptions(rhi::TemporalUpscalerOptions options) noexcept
    {
        options.sharpness = std::clamp(options.sharpness, 0.0f, 1.0f);
        m_upscalerOptions = options;
    }

    void BasicRenderer::ApplyMaterialMipLodBias(float bias)
    {
        if (m_fallbackSampler && std::abs(bias - m_materialMipLodBias) <= 0.001f &&
            m_materialSampling == m_appliedMaterialSampling)
            return;
        m_fallbackSampler = rhi::Sampler(*m_device, m_device->CreateSampler(
            {.linearFiltering = true,
             .repeat = true,
             .debugName = "BasicRenderer material sampler",
             .mipFiltering = true,
             .mipLodBias = bias,
             .maxAnisotropy = m_materialSampling.maxAnisotropy,
             .minLod = m_materialSampling.minLod}));
        m_materialMipLodBias = bias;
        m_appliedMaterialSampling = m_materialSampling;
        // Bindless materials captured the previous sampler.
        if (m_gpuDriven)
            m_gpuDriven->ResetMaterials(*m_device, MaterialFallbacks());
    }

    float BasicRenderer::TemporalMipLodBias(std::span<const BasicPostProcessEffect> postProcessEffects) const noexcept
    {
        // Temporal reconstruction needs more detailed source mips than a
        // single point-sampled frame (TemporalSampling.h).
        if (m_upscalerOptions.technology != rhi::TemporalUpscaler::None)
            return UpscalerMipLodBias(m_width, m_outputWidth);
        const auto taa = std::ranges::find(postProcessEffects, BasicPostProcessEffectType::TAA,
                                           &BasicPostProcessEffect::type);
        return taa != postProcessEffects.end() ? NativeTaaMipLodBias(taa->parameters[1].w) : 0.0f;
    }

    bool BasicRenderer::Resize(std::uint32_t width, std::uint32_t height,
                               std::uint32_t outputWidth, std::uint32_t outputHeight)
    {
        if (!m_device || width == 0 || height == 0)
            return false;
        outputWidth = outputWidth == 0 ? width : outputWidth;
        outputHeight = outputHeight == 0 ? height : outputHeight;
        const bool needsTemporalOutput =
            m_upscalerOptions.technology != rhi::TemporalUpscaler::None;
        if (width == m_width && height == m_height && outputWidth == m_outputWidth &&
            outputHeight == m_outputHeight && m_colorTarget && m_depthTarget &&
            static_cast<bool>(m_temporalUpscalerOutput) == needsTemporalOutput)
            return true;
        // Viewport changes discard screen history, not stationary world illumination.
        for (auto &target : m_vctTraceTargets) target.Reset();
        m_vctCompositeTarget.Reset();
        for (auto &texture : m_vctHistoryTargets) texture.Reset();
        for (auto &texture : m_vctMetadataTargets) texture.Reset();
        m_vctHistoryValid = false;

        rhi::Texture newColor(*m_device, m_device->CreateTexture(
                                             {width, height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment, "BasicRenderer HDR color", true}));
        rhi::Texture newDisplay(*m_device, m_device->CreateTexture(
                                               {outputWidth, outputHeight, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::ColorAttachment, "BasicRenderer display output", true}));
        rhi::Texture newDepth(*m_device, m_device->CreateTexture(
                                             {width, height, rhi::Format::D32Float, rhi::TextureUsage::DepthStencilAttachment,
                                              "BasicRenderer depth", true}));
        m_glassDepthCopy.Reset();
        for (auto &texture : m_particleTransparencyDepth) texture.Reset();
        m_colorTarget = std::move(newColor);
        m_outputCoverage = {};
        m_displayTarget = std::move(newDisplay);
        m_normalTarget.Reset();
        m_materialTarget.Reset();
        m_motionTarget.Reset();
        m_albedoTarget.Reset();
        m_indirectTarget.Reset();
        m_environmentSpecularTarget.Reset();
        m_debugTarget.Reset();
        m_postProcessPassTargets.clear();
        m_postProcessPassTargetDescriptions.clear();
        // Without an SDK upscaler TAA resolves at the output size, upsampling a smaller render (native TAA
        // upsampling); an SDK upscaler replaces TAA, whose history then stays at the render size.
        const rhi::Extent2D taaHistorySize = needsTemporalOutput ? rhi::Extent2D{width, height}
                                                                 : rhi::Extent2D{outputWidth, outputHeight};
        m_taaHistorySize = taaHistorySize;
        for (std::size_t index = 0; index < m_taaHistoryTargets.size(); ++index)
        {
            m_taaHistoryTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                                                                     {taaHistorySize.width, taaHistorySize.height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment,
                                                                      index == 0 ? "TAA history A" : "TAA history B", true, 1, true}));
            // Storage too: the compute resolve writes them (TAA.slang computeMain).
            m_taaDepthHistoryTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                {taaHistorySize.width, taaHistorySize.height, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                 index == 0 ? "TAA depth A" : "TAA depth B", true, 1, true}));
            m_taaCoverageHistoryTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                {taaHistorySize.width, taaHistorySize.height, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                 index == 0 ? "TAA coverage A" : "TAA coverage B", true, 1, true}));
        }
        m_taaHistoryIndex = 0;
        m_taaHistoryValid = false;
        for (std::size_t index = 0; index < m_exposureHistoryTargets.size(); ++index)
            m_exposureHistoryTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                                                                          {1, 1, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                                                                           index == 0 ? "Exposure history A" : "Exposure history B", true}));
        m_exposureHistoryIndex = 0;
        m_exposureHistoryValid = false;
        // Screen-space passes size their targets on use; drop what the old extent held.
        for (auto &guide : m_screenSpaceGuides)
            if (guide) guide->ReleaseTargets();
        if (m_ambientOcclusion) m_ambientOcclusion->ReleaseTargets();
        if (m_reflections) m_reflections->ReleaseTargets();
        if (m_globalIllumination) m_globalIllumination->ReleaseTargets();
        if (m_lightVisibility) m_lightVisibility->ReleaseTargets();
        // Probe data is independent of the viewport and survives resizing.
        if (m_ddgi) m_ddgi->ReleaseTargets();
        m_depthTarget = std::move(newDepth);
        if (needsTemporalOutput)
            m_temporalUpscalerOutput = rhi::Texture(*m_device, m_device->CreateTexture(
                {.width = outputWidth, .height = outputHeight,
                 .format = rhi::Format::R16G16B16A16Float,
                 .usage = rhi::TextureUsage::Sampled,
                 .debugName = "Temporal upscaler HDR output",
                 .sampled = true, .depth = 1, .storage = true, .mipLevels = 1}));
        else
            m_temporalUpscalerOutput.Reset();
        m_width = width;
        m_height = height;
        m_outputWidth = outputWidth;
        m_outputHeight = outputHeight;
        m_postProcessWidth = width;
        m_postProcessHeight = height;
        m_hasPreviousFrame = false;
        m_previousModels.clear();
        m_outputColor = m_colorTarget.Get();
        return true;
    }

    const char *BasicRenderer::VirtualShadowUnavailableReason(std::span<const BasicDraw> draws,
                                                             std::span<const BasicDraw> shadowDraws,
                                                             bool sceneDepthPlansShadows) const
    {
        if (!m_device || !m_device->GetImmediateContext().SupportsGpuDrivenShadows())
            return "VSM unavailable: backend lacks GPU-driven shadows";
        if (!m_virtualShadowShaders.Complete()) return "VSM unavailable: shader artifacts missing";
        const auto casters = shadowDraws.empty() ? draws : shadowDraws;
        const auto unsupported = [](std::span<const BasicDraw> list, bool caster) {
            return std::any_of(list.begin(), list.end(), [caster](const auto &draw) {
                if (!draw.mesh || !draw.mesh->IsValid() || draw.alphaMode == 2 || draw.surfaceType == 1 ||
                    (caster && !draw.castsShadow) || !draw.shaderGraphProgram) return false;
                // Opaque fragment graphs cannot change depth or coverage. Vertex
                // graphs and masked fragment graphs require graph-aware depth shaders.
                const auto &header = draw.shaderGraphProgram->data.header;
                return header.z != 0 || (draw.alphaMode == 1 && header.x != 0);
            });
        };
        // Receivers only need graph-aware depth when VSM draws them itself; the coverage prepass already evaluates
        // their graphs exactly (coverageMain), so a masked net or a wind-deformed surface can still receive shadows.
        if ((!sceneDepthPlansShadows && unsupported(draws, false)) || unsupported(casters, true))
            return "VSM unavailable: vertex deformation or masked shader graph requires graph-aware depth rendering";
        // Receivers are drawn (and limited) only when planning cannot read the scene's depth.
        if (!VirtualShadowMaps::CanPrepare(sceneDepthPlansShadows ? std::span<const BasicDraw>{} : draws, casters))
            return "VSM unavailable: draw chunk capacity exceeded";
        return nullptr;
    }

    void BasicRenderer::EnsurePointShadowAtlas()
    {
        if (m_pointShadowColor)
            return;
        m_pointShadowColor = rhi::Texture(*m_device, m_device->CreateTexture(
            {PointShadowAtlasWidth(), PointShadowAtlasHeight(), rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
             "Point shadow atlas", true}));
        m_pointShadowDepth = rhi::Texture(*m_device, m_device->CreateTexture(
            {PointShadowAtlasWidth(), PointShadowAtlasHeight(), rhi::Format::D32Float,
             rhi::TextureUsage::DepthStencilAttachment, "Point shadow depth", true}));
    }

    void BasicRenderer::ApplyPointShadowResolution(std::uint32_t requested)
    {
        const auto clamped = std::clamp(requested, 128u, 512u);
        const auto size = std::uint32_t(1) << static_cast<std::uint32_t>(std::floor(std::log2(static_cast<double>(clamped))));
        if (size == m_pointShadowFaceSize)
            return;
        m_pointShadowFaceSize = size;
        m_pointShadowColor.Reset();
        m_pointShadowDepth.Reset();
        m_pointShadowStaticColor.Reset();
        m_pointShadowStaticDepth.Reset();
        // The whole-atlas key and every face's cache describe the old atlas.
        m_pointShadowCacheValid = false;
        for (auto &face : m_pointShadowFaces) face.Reset();
        if (m_pointShadowLayers) m_pointShadowLayers->Invalidate();
    }

    void BasicRenderer::EnsureShadowTargets(const BasicLighting &lighting)
    {
        const std::uint32_t cascadeCount = std::clamp(lighting.shadowCascadeCount, 1u, 4u);
        for (std::uint32_t cascade = 0; cascade < 4; ++cascade)
        {
            if (cascade >= cascadeCount)
                continue;
            if (!m_shadowCameraBuffers[cascade])
                m_shadowCameraBuffers[cascade] = rhi::Buffer(*m_device, m_device->CreateBuffer(
                    {sizeof(glm::mat4), rhi::BufferUsage::Uniform, "Directional shadow camera"}));
            const float scale = std::pow(std::clamp(lighting.shadowCascadeResolutionFalloff, 0.25f, 1.0f),
                                         static_cast<float>(cascade));
            const std::uint32_t resolution = std::clamp(
                static_cast<std::uint32_t>(std::lround(lighting.shadowResolution * scale)), 256u, 8192u);
            if (m_shadowColorTargets[cascade] && m_shadowDepthTargets[cascade] &&
                m_shadowResolutions[cascade] == resolution)
                continue;
            m_shadowColorTargets[cascade] = rhi::Texture(*m_device, m_device->CreateTexture(
                                                                        {resolution, resolution, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                                                                         "Directional shadow cascade", true}));
            m_shadowDepthTargets[cascade] = rhi::Texture(*m_device, m_device->CreateTexture(
                                                                        {resolution, resolution, rhi::Format::D32Float, rhi::TextureUsage::DepthStencilAttachment,
                                                                         "Directional shadow cascade depth", true}));
            m_shadowResolutions[cascade] = resolution;
            m_shadowCacheValid[cascade] = false;
        }
    }

    void BasicRenderer::SetStaticShadowCachingEnabled(bool enabled) noexcept
    {
        if (m_staticShadowCachingEnabled == enabled) return;
        m_staticShadowCachingEnabled = enabled;
        m_shadowCacheValid.fill(false);
        if (m_shadowLayers) m_shadowLayers->Invalidate();
    }

    void BasicRenderer::BindSunShadowResources(rhi::ICommandContext &commands, const VirtualShadowReceivers &receivers)
    {
        commands.BindUniformBuffer(12, receivers ? receivers.parameters : m_emptyVirtualShadowTable.Get());
        commands.BindTexture(13, receivers ? receivers.atlas : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
        commands.BindTexture(14, receivers ? receivers.pageTable : m_emptyVirtualShadowPageTable.Get(), m_shadowSampler.Get());
        commands.BindUniformBuffer(7, m_cameraBuffer.Get());
        const auto fallbackShadow = m_fallbackDataTexture.Get();
        for (std::uint32_t cascade = 0; cascade < 4; ++cascade)
            commands.BindTexture(8 + cascade,
                                 m_shadowDepthTargets[cascade] ? m_shadowDepthTargets[cascade].Get() : fallbackShadow,
                                 m_shadowSampler.Get());
    }

    void BasicRenderer::BindSunOcclusionMaps(rhi::ICommandContext &commands)
    {
        commands.BindTexture(CloudShadowAtlasSlot,
                             m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(),
                             m_screenSampler.Get());
        commands.BindTexture(TerrainSunOcclusionSlot,
                             m_terrainOcclusionTexture.Present() ? m_terrainOcclusionTexture.texture.Get() : m_fallbackDataTexture.Get(),
                             m_shadowSampler.Get());
    }

    void BasicRenderer::UploadSunOcclusion()
    {
        // The layers are 32-bit float (SunOcclusion.h; RGBA terrain, RG canopy): heights need full precision, and the
        // shaders fetch and filter them by hand, so they need no filtering support.
        const auto upload = [&](SunOcclusionTexture &target, const auto *layer, rhi::Format format, const char *name)
        {
            if (!layer || !layer->Valid())
            {
                target = {};
                return;
            }
            if (target.Present() && target.revision == layer->revision && target.grid == layer->grid)
                return;
            rhi::TextureDescriptor descriptor;
            descriptor.width = descriptor.height = static_cast<std::uint32_t>(layer->grid.resolution);
            descriptor.format = format;
            descriptor.usage = rhi::TextureUsage::Sampled;
            descriptor.debugName = name;
            descriptor.mipLevels = 1;
            target.texture = rhi::Texture(*m_device, m_device->CreateTexture(descriptor, Bytes(std::span(layer->texels))));
            target.grid = layer->grid;
            target.revision = layer->revision;
        };
        UploadTerrainOcclusion();
        upload(m_canopyOcclusionTexture, m_sunOcclusion.canopy.get(), rhi::Format::R32G32Float, "Canopy sun occlusion");
    }

    namespace
    {
        // Rows [first, first + count) of the terrain layer's texture. Its sky horizons, when present, are the right half
        // of a texture twice as wide (SunOcclusion.slang terrainSkyHorizonTexel): one binding serves both.
        std::span<const glm::vec4> TerrainOcclusionRows(const TerrainSunOcclusion &layer, std::size_t first, std::size_t count,
                                                        std::vector<glm::vec4> &scratch)
        {
            const auto size = static_cast<std::size_t>(layer.grid.resolution);
            if (!layer.HasHorizons())
                return std::span(layer.texels).subspan(first * size, count * size);
            scratch.resize(2 * size * count);
            for (std::size_t row = 0; row < count; ++row)
            {
                const auto source = static_cast<std::ptrdiff_t>((first + row) * size);
                std::copy_n(layer.texels.begin() + source, size, scratch.begin() + static_cast<std::ptrdiff_t>(2 * row * size));
                std::copy_n(layer.horizons->begin() + source, size, scratch.begin() + static_cast<std::ptrdiff_t>((2 * row + 1) * size));
            }
            return scratch;
        }
    }

    void BasicRenderer::UploadTerrainOcclusion()
    {
        auto &front = m_terrainOcclusionTexture;
        auto &refresh = m_terrainOcclusionRefresh;
        const auto &terrain = m_sunOcclusion.terrain;
        if (!terrain || !terrain->Valid())
        {
            front = {};
            refresh = {};
            return;
        }
        const auto size = static_cast<std::uint32_t>(terrain->grid.resolution);
        const bool horizons = terrain->HasHorizons();
        rhi::TextureDescriptor descriptor;
        descriptor.width = (horizons ? 2u : 1u) * size;
        descriptor.height = size;
        descriptor.format = rhi::Format::R32G32B32A32Float;
        descriptor.usage = rhi::TextureUsage::Sampled;
        descriptor.debugName = "Terrain sun occlusion";
        descriptor.mipLevels = 1;
        const auto replaceFront = [&](const std::shared_ptr<const TerrainSunOcclusion> &layer)
        {
            std::vector<glm::vec4> scratch;
            front.texture = rhi::Texture(*m_device, m_device->CreateTexture(descriptor,
                Bytes(TerrainOcclusionRows(*layer, 0, size, scratch))));
            front.grid = layer->grid;
            front.revision = layer->revision;
            front.horizons = layer->HasHorizons();
        };

        // A refresh in progress finishes the revision it started with; a newer one follows once it is shown.
        const bool sameShape = front.Present() && front.grid == terrain->grid && front.horizons == horizons;
        if (!refresh.layer)
        {
            if (front.Present() && front.revision == terrain->revision && sameShape)
                return;
            if (!sameShape)
            {
                // The first layer, or a new grid: nothing older can stand in, so it is created whole at once.
                refresh = {};
                replaceFront(terrain);
                return;
            }
            refresh.layer = terrain;
            refresh.nextRow = 0;
            // The back texture is the front before last, kept for this; a 32 MB layer is not allocated per revision.
            if (!refresh.texture)
                refresh.texture = rhi::Texture(*m_device, m_device->CreateTexture(descriptor));
        }
        else if (!sameShape)
        {
            refresh = {};
            replaceFront(terrain);
            return;
        }

        // A layer changes a few times a second while a world streams in (SunOcclusionBuilder kSweepInterval): written in
        // bands of about 4 MB, a refresh takes a handful of frames, where re-creating the texture took one frame tens of
        // milliseconds.
        constexpr std::size_t BandBytes = std::size_t(4) << 20;
        const std::uint32_t rowBytes = descriptor.width * static_cast<std::uint32_t>(sizeof(glm::vec4));
        const std::uint32_t count = std::min(size - refresh.nextRow, std::max(1u, static_cast<std::uint32_t>(BandBytes / rowBytes)));
        if (!m_device->WriteTextureRows(refresh.texture.Get(), refresh.nextRow, count,
                                        Bytes(TerrainOcclusionRows(*refresh.layer, refresh.nextRow, count, refresh.scratch))))
        {
            // The backend cannot write rows: the revision is created whole, as before.
            const auto layer = std::move(refresh.layer);
            refresh = {};
            replaceFront(layer);
            return;
        }
        refresh.nextRow += count;
        if (refresh.nextRow < size)
            return;
        std::swap(front.texture, refresh.texture);
        front.revision = refresh.layer->revision;
        refresh.layer.reset();
    }

    void BasicRenderer::Render(const glm::mat4 &viewProjection, std::span<const BasicDraw> draws)
    {
        Render(viewProjection, BasicLighting{}, draws);
    }

    void BasicRenderer::Render(const glm::mat4 &viewProjection, const BasicLighting &lighting,
                               std::span<const BasicDraw> draws,
                               std::span<const BasicPostProcessEffect> postProcessEffects,
                               std::span<const BasicDraw> shadowDraws, PostProcessDebugView debugView,
                               const rhi::TemporalUpscalerFrame *upscalerFrame, const glm::mat4 *motionViewProjection,
                               bool submit, std::span<const BasicDraw> giDraws,
                               std::span<const BasicParticleDraw> particles,
                               const BeforeTemporalResolve &beforeTemporalResolve, bool linearOutput,
                               std::optional<glm::vec2> sharedClipJitter,
                               std::span<const BasicDecalDraw> decals, RecordingMode recordingMode)
    {
        ++m_renderCount;
        m_frameStats = {};
        m_timingStats = {};
        if (m_rayTracingScene)
            m_rayTracingScene->BeginFrame();
        const bool automaticSweep = lighting.geometryDiagnosticMode == GeometryDiagnosticMode::AutomaticSweep;
        auto geometryMode = lighting.geometryDiagnosticMode;
        if (automaticSweep)
            geometryMode = GeometrySweepModes[(m_geometrySweepFrame++ / SweepFramesPerMode) % GeometrySweepModes.size()];
        else
            m_geometrySweepFrame = 0;
        m_frameStats.geometryDiagnosticMode = geometryMode;
        m_temporalUpscalerEvaluatedLastFrame = false;
        m_temporalMetadata = {};
        if (m_hadCameraComposition != static_cast<bool>(beforeTemporalResolve))
            ResetTemporalHistory();
        m_hadCameraComposition = static_cast<bool>(beforeTemporalResolve);
        m_outputCoverage = {};
        if (!m_device || !m_colorTarget || !m_depthTarget)
            throw std::logic_error("BasicRenderer must be initialized and resized before rendering");
        // Before any material is bound; recreated only when the bias changes.
        ApplyMaterialMipLodBias(TemporalMipLodBias(postProcessEffects));
        ApplyPointShadowResolution(lighting.pointShadowResolution);
        UploadSunOcclusion();

        m_inverseViewProjection = glm::inverse(viewProjection);
        m_postProcessView = lighting.view;
        m_postProcessProjection = viewProjection * glm::inverse(lighting.view);
        m_postProcessCameraPosition = glm::vec4(lighting.cameraPosition, 1.0f);

        auto &commands = m_device->GetImmediateContext();
        const float graphTime = ShaderGraphTimeSeconds();
        // Every pass packs its wind-animated draws' constants from this, at the shader-graph clock.
        m_foliageWind = {lighting.wind, graphTime, m_hasPreviousFrame ? m_previousGraphTime : graphTime};
        // Motion vectors are written at the render resolution: its pixels per world unit at unit view depth.
        if (const float scale = 0.5f * static_cast<float>(m_height) * std::abs(m_postProcessProjection[1][1]);
            std::isfinite(scale) && scale > 0.0f)
            m_foliageWind.motionPixelScale = scale;
        // A borrowed directional VSM replaces this view's own shadow work for
        // one frame; its atlas has no slots for this view's local lights.
        const auto reusedShadowReceivers = std::exchange(m_reusedShadowReceivers, {});
        const bool reuseDirectionalShadows = reusedShadowReceivers && lighting.shadowsEnabled &&
            lighting.shadowMethod == ShadowMethod::Virtual && reusedShadowReceivers.MatchesLight(lighting.directionalDirection);
        m_directionalShadowReceivers = {};
        const bool virtualShadowsRequested = !reuseDirectionalShadows &&
            ((lighting.shadowsEnabled && lighting.shadowMethod == ShadowMethod::Virtual) ||
             std::any_of(lighting.spotLights.begin(), lighting.spotLights.end(), [](const auto &spot) { return spot.light.castsShadows && spot.light.range > 0.02f; }));
        // Coverage depth: opaque and alpha-tested surfaces' exact depth, rendered once before they are shaded.
        const bool depthPrepassActive = m_depthPrepass && std::ranges::all_of(m_coverageFragments,
            [](const auto &shader) { return !shader.spirv.empty(); });
        const auto prepassEligible = [](const BasicDraw &draw)
        {
            return !draw.outlinePass && draw.surfaceType == 0 && draw.alphaMode < 2 &&
                !(draw.shaderGraphProgram && draw.shaderGraphProgram->requiresSceneTextures);
        };
        // When it holds every surface that samples virtual shadows, VSM planning reads it instead of rendering those
        // surfaces' depth a second time. Graphs that read scene textures are shaded without it; their views keep
        // VSM's own receiver pass.
        const bool coverageDepthPlansShadows = depthPrepassActive && std::ranges::all_of(draws, [&](const BasicDraw &draw)
            { return !VirtualShadowMaps::IsReceiver(draw) || prepassEligible(draw); });
        const char *virtualShadowIssue = virtualShadowsRequested
            ? VirtualShadowUnavailableReason(draws, shadowDraws, coverageDepthPlansShadows) : nullptr;
        bool virtualShadowsActive = virtualShadowsRequested && !virtualShadowIssue;
        const bool cascadedShadowsActive = lighting.shadowsEnabled && lighting.shadowMethod == ShadowMethod::Cascaded;
        if (lighting.shadowsEnabled)
        {
            m_frameStats.directionalShadowStatus = reuseDirectionalShadows ? "Virtual shadow maps (reused from base camera)" :
                virtualShadowIssue ? virtualShadowIssue :
                (virtualShadowsActive ? "Virtual shadow maps" : "Cascaded shadow maps (explicit legacy selection)");
        }
        // Retain compiled pipelines and residency across temporary disablement
        // or CSM selection. Inactive VSM records no GPU work; signatures and
        // projection epochs validate cached depth when it resumes.
        m_frameStats.virtualShadowsActive = virtualShadowsActive;
        core::CpuScope beginScope("RHI.BeginFrame", core::CpuCategory::Rendering);
        const auto beginFrameStart = std::chrono::steady_clock::now();
        if (recordingMode == RecordingMode::Begin)
            commands.BeginFrame(m_submissionLabel);
        m_gpuSkinningDispatches.clear();
        const auto collectDeformations = [&](std::span<const BasicDraw> list)
        {
            for (const auto &draw : list)
            {
                if (!draw.mesh || !draw.mesh->m_gpuSkinningState || !draw.mesh->m_gpuSkinningState->pending) continue;
                if (!m_gpuSkinning) throw std::logic_error("Queued GPU skinning requires its compute pipeline");
                const auto &state = *draw.mesh->m_gpuSkinningState;
                // Submeshes share one state; count its work once.
                if (std::ranges::any_of(m_gpuSkinningDispatches, [&](const auto &queued) { return queued.state == &state; })) continue;
                m_gpuSkinningDispatches.push_back({draw.mesh->m_gpuSkinningState.get(), draw.mesh->m_vertexBuffer});
                m_frameStats.gpuSkinningVertices += state.endVertex - state.firstVertex;
                m_frameStats.gpuSkinningPaletteBytes += state.paletteRows.size() * sizeof(glm::vec4);
            }
        };
        collectDeformations(draws);
        collectDeformations(shadowDraws);
        collectDeformations(giDraws);
        if (!m_gpuSkinningDispatches.empty())
        {
            commands.BeginGpuScope("RHI GPU skinning");
            using rhi::BarrierAccess;
            // Skinning rewrites vertices earlier draws (and their GI voxelization) fetched.
            commands.PipelineBarrier(BarrierAccess::Graphics | BarrierAccess::ComputeShaderRead,
                                     BarrierAccess::ComputeShaderWrite);
            m_gpuSkinning->BeginFrame();
            m_frameStats.gpuSkinningDispatches += m_gpuSkinning->Record(m_gpuSkinningDispatches);
            commands.PipelineBarrier(BarrierAccess::ComputeShaderWrite,
                                     BarrierAccess::VertexInputRead | BarrierAccess::VertexShaderRead |
                                     BarrierAccess::ComputeShaderRead);
            commands.EndGpuScope();
        }
        const auto uploadDeformedMeshes = [&](std::span<const BasicDraw> list)
        {
            for (const auto &draw : list)
            {
                if (!draw.mesh) continue;
                const auto &mesh = *draw.mesh;
                const auto vertices = mesh.m_pendingSharedVertices
                    ? std::span<const BasicVertex>(*mesh.m_pendingSharedVertices)
                    : std::span<const BasicVertex>(mesh.m_pendingVertices);
                if (vertices.empty()) continue;
                m_device->UpdateBuffer(mesh.m_vertexBuffer, std::size_t(mesh.m_baseVertex) * sizeof(BasicVertex),
                    Bytes(vertices));
                mesh.m_pendingVertices.clear();
                mesh.m_pendingSharedVertices.reset();
            }
        };
        uploadDeformedMeshes(draws);
        uploadDeformedMeshes(shadowDraws);
        uploadDeformedMeshes(giDraws);
        beginScope.End();
        const auto beginFrameEnd = std::chrono::steady_clock::now();
        const auto elapsedMs = [](const auto begin, const auto end)
        {
            return std::chrono::duration<float, std::milli>(end - begin).count();
        };
        m_timingStats.beginFrameMs = elapsedMs(beginFrameStart, beginFrameEnd);
        core::CpuScope shadowScope("Shadows", core::CpuCategory::Rendering);
        // Instance records serve shadow and camera passes alike; the frame begins before either uploads.
        if (m_instanceStorage)
            m_instanceStorage->BeginFrame();
        if (!m_geometryParameters) m_geometryParameters = std::make_unique<PersistentParameterCache>();
        // The shadow job acquires its material records from a cache of its own while the geometry job uses
        // m_geometryParameters on another worker (neither cache is thread-safe).
        if (!m_shadowParameters) m_shadowParameters = std::make_unique<PersistentParameterCache>();
        m_shadowParameters->BeginFrame();
        // Instanced shadow pipelines declare both instance paths (DirectionalShadow.slang shadowInstanceModel); the
        // unused one reads placeholders. Shadows record on worker threads and the parameter cache is not
        // thread-safe, so every handle they bind is acquired here, on this thread.
        std::vector<InstanceStorage::Range> shadowInstanceRecords;
        std::vector<rhi::BufferHandle> shadowInstanceRanges;
        static const BasicShadowInstanceParameters zeroShadowInstances{};
        static const glm::uvec4 shadowStorageOff{0u};
        const auto shadowInstancePlaceholder = m_geometryParameters->Acquire(*m_device, Bytes(zeroShadowInstances), 0xbb67ae8584caa73bull);
        const auto shadowStorageOffBlock = m_geometryParameters->Acquire(*m_device, Bytes(shadowStorageOff), 0x3c6ef372fe94f82bull);
        const auto BindShadowStorageOff = [&](rhi::ICommandContext &commands)
        {
            commands.BindUniformBuffer(InstanceStorageSlot, shadowStorageOffBlock);
            commands.BindStorageBuffer(InstanceRecordSlot, m_instanceStoragePlaceholder.Get());
        };
        const auto shadowRecordingStart = beginFrameEnd;

        if (shadowDraws.empty()) shadowDraws = draws;
        m_frameStats.shadowCandidates = shadowDraws.size();
        if (virtualShadowsActive || cascadedShadowsActive || !lighting.pointLights.empty())
        {
            core::CpuScope signatureScope("Shadow signatures", core::CpuCategory::Rendering);
            // Entries survive a while unused (the cache's retention), so casters leaving and re-entering reach keep theirs.
            m_shadowSignatureCache->BeginFrame();
            m_shadowDrawSignatures.assign(shadowDraws.size(), 0);
            m_shadowStillSignatures.assign(shadowDraws.size(), 0);
            for (std::size_t index = 0; index < shadowDraws.size(); ++index)
            {
                const auto &draw = shadowDraws[index];
                if (draw.mesh && draw.mesh->IsValid() && draw.castsShadow && draw.surfaceType != 1 && draw.alphaMode != 2)
                    {
                        const auto meshRevision = draw.mesh->GetRevision();
                        if (draw.preparationRevision)
                        {
                            auto [cached, created] = m_shadowSignatureCache->Use(draw.preparationRevision);
                            if (created || cached.meshRevision != meshRevision)
                                cached = {meshRevision, ShadowDrawSignature(draw)};
                            m_shadowDrawSignatures[index] = cached.signature;
                        }
                        else
                            m_shadowDrawSignatures[index] = ShadowDrawSignature(draw);
                        // Swaying casters change shape every frame, in every shadow method (VSM pages included):
                        // their cached pages and cascades are redrawn, while wind-free casters stay cached. VSM
                        // chunks beyond the shadow sway distance cast their rest pose under the still signature.
                        m_shadowStillSignatures[index] = m_shadowDrawSignatures[index];
                        if (m_foliageWind.Animates(draw.foliageWind))
                            HashVctValue(m_shadowDrawSignatures[index], m_foliageWind.Parameters(draw.foliageWind));
                        if (draw.shaderGraphProgram && !virtualShadowsActive)
                        {
                            HashVctValue(m_shadowDrawSignatures[index], draw.shaderGraphProgram->hash);
                            if (draw.shaderGraphProgram->usesTime) HashVctValue(m_shadowDrawSignatures[index], graphTime);
                            if (draw.shaderGraphProgram->usesViewDirection) HashVctValue(m_shadowDrawSignatures[index], lighting.cameraPosition);
                            HashVctValue(m_shadowDrawSignatures[index], draw.normalTexture);
                            HashVctValue(m_shadowDrawSignatures[index], draw.metallicTexture);
                            HashVctValue(m_shadowDrawSignatures[index], draw.roughnessTexture);
                            HashVctValue(m_shadowDrawSignatures[index], draw.graphTextures);
                            HashVctValue(m_shadowDrawSignatures[index], draw.graphSamplers);
                    }
                    }
            }
            m_shadowSignatureCache->Sweep();
        }
        if (virtualShadowsActive)
        {
            core::CpuScope prepareScope("VSM preparation", core::CpuCategory::Rendering);
            virtualShadowsActive = m_virtualShadows->Prepare(*m_device, lighting, viewProjection, draws, shadowDraws,
                m_shadowDrawSignatures, m_shadowStillSignatures, m_width, m_height,
                coverageDepthPlansShadows ? m_depthTarget.Get() : rhi::TextureHandle{}, m_foliageWind);
        }
        m_frameStats.virtualShadowsActive = virtualShadowsActive;
        if (virtualShadowsRequested && !virtualShadowIssue && !virtualShadowsActive)
            m_frameStats.directionalShadowStatus = "VSM unavailable: preparation failed";
        // Every receiver binding below samples this set: owned, borrowed or none.
        const VirtualShadowReceivers receiverShadows = reuseDirectionalShadows ? reusedShadowReceivers
            : virtualShadowsActive ? m_virtualShadows->Receivers(glm::normalize(lighting.directionalDirection))
                                   : VirtualShadowReceivers{};
        const bool directionalVirtualShadows = receiverShadows && lighting.shadowsEnabled &&
            lighting.shadowMethod == ShadowMethod::Virtual;
        if (directionalVirtualShadows && !reuseDirectionalShadows)
            m_directionalShadowReceivers = receiverShadows;
        if (cascadedShadowsActive)
            EnsureShadowTargets(lighting);
        else if (lighting.shadowMethod == ShadowMethod::Cascaded)
        {
            // The sun or its shadows are off for now: keep the cascades' storage, so switching them back on does not
            // re-create it, but redraw every cascade then (casters and the light may have changed meanwhile).
            m_shadowCacheValid.fill(false);
        }
        else
        {
            // Release CSM storage when switching methods; VSM never maintains
            // a second set of shadow maps for cache misses or post-processing.
            for (auto &target : m_shadowDepthTargets) target.Reset();
            for (auto &target : m_shadowColorTargets) target.Reset();
            for (auto &buffer : m_shadowCameraBuffers) buffer.Reset();
            for (auto &indices : m_shadowCascadeDrawIndices) indices.clear();
            m_shadowResolutions.fill(0);
            m_shadowCacheValid.fill(false);
            m_shadowObjectBuffers.clear();
            m_shadowInstanceBuffers.clear();
            m_shadowMaterialBuffers.clear();
        }
        for (const auto &target : m_shadowDepthTargets)
            if (target) ++m_frameStats.shadowCascadeTargets;
        std::array<glm::vec4, 4> inverseShadowResolutions{};
        for (std::size_t cascade = 0; cascade < inverseShadowResolutions.size(); ++cascade)
        {
            const float inverseResolution = 1.0f / static_cast<float>(std::max(m_shadowResolutions[cascade], 1u));
            inverseShadowResolutions[cascade] = glm::vec4(inverseResolution, inverseResolution, 0.0f, 0.0f);
        }

        const glm::mat4 currentMotionViewProjection = motionViewProjection
                                                          ? *motionViewProjection
                                                          : viewProjection;
        const auto taaEffect = std::ranges::find_if(postProcessEffects, [](const auto &effect)
        {
            return effect.type == BasicPostProcessEffectType::TAA;
        });
        glm::vec4 temporalClipOffset(0.0f);
        if (upscalerFrame)
        {
            temporalClipOffset.x = 2.0f * upscalerFrame->jitterPixels[0] /
                                   static_cast<float>(m_width);
            temporalClipOffset.y = -2.0f * upscalerFrame->jitterPixels[1] /
                                   static_cast<float>(m_height);
        }
        else if (taaEffect != postProcessEffects.end())
        {
            // RhiSceneRenderer stores current jitter in UV units here. Apply
            // it directly to clip-space position; motionViewProjection remains
            // unjittered, so history reprojection must not cancel it again.
            temporalClipOffset.x = -2.0f * taaEffect->parameters[2].x;
            temporalClipOffset.y = -2.0f * taaEffect->parameters[2].y;
        }
        if (sharedClipJitter)
        {
            temporalClipOffset.x = sharedClipJitter->x;
            temporalClipOffset.y = sharedClipJitter->y;
        }
        // The jittered projection the coverage depth is drawn with: depth hierarchies built from it test with it.
        glm::mat4 occlusionProjection = viewProjection;
        for (int column = 0; column < 4; ++column)
        {
            occlusionProjection[column][0] += temporalClipOffset.x * viewProjection[column][3];
            occlusionProjection[column][1] += temporalClipOffset.y * viewProjection[column][3];
        }
        // A temporal resolve accumulates jittered frames, so shading may replace
        // per-pixel blends (VSM level transitions) with a per-frame dither.
        if (upscalerFrame || taaEffect != postProcessEffects.end() || sharedClipJitter)
        {
            temporalClipOffset.z = 1.0f;
            temporalClipOffset.w = static_cast<float>(m_frameIndex % 64u);
        }
        m_framePreviousViewProjection = m_hasPreviousFrame ? m_previousMotionViewProjection : currentMotionViewProjection;
        // The geometry output layout decides which G-buffer targets exist,
        // and with them which lighting terms may be resolved in screen space.
        const bool geometryDebug = debugView != PostProcessDebugView::None;
        BasicPostProcessInput geometryInputs = lighting.requiredGeometryInputs;
        if (!decals.empty())
            geometryInputs = geometryInputs | BasicPostProcessInput::Normal | BasicPostProcessInput::Albedo;
        if (beforeTemporalResolve || linearOutput)
            geometryInputs = geometryInputs | BasicPostProcessInput::Normal | BasicPostProcessInput::Motion;
        for (const auto &effect : postProcessEffects) geometryInputs = geometryInputs | GeometryInputsFor(effect);
        if (upscalerFrame && m_upscalerOptions.technology != rhi::TemporalUpscaler::None)
            geometryInputs = geometryInputs | BasicPostProcessInput::Motion;
        auto geometryLayout = geometryDebug ? GeometryOutputLayout::Diagnostics :
            HasInput(geometryInputs, BasicPostProcessInput::Indirect) ?
                (HasInput(geometryInputs, BasicPostProcessInput::Albedo) || m_indirectFragments[0].spirv.empty()
                    ? GeometryOutputLayout::SurfaceAllIndirect : GeometryOutputLayout::SurfaceIndirect) : GeometryOutputLayout::Surface;
        const auto available = [](const auto &shader) { return !shader.spirv.empty(); };
        const bool compactAvailable = std::ranges::all_of(m_compactFragments, [&](const auto &variants)
            { return std::ranges::all_of(variants, available); });
        if (!geometryDebug && m_compactGeometry && compactAvailable &&
            !HasInput(geometryInputs, BasicPostProcessInput::Normal | BasicPostProcessInput::Material | BasicPostProcessInput::Albedo))
            geometryLayout = HasInput(geometryInputs, BasicPostProcessInput::Motion) ? GeometryOutputLayout::ColorMotion : GeometryOutputLayout::Color;
        if (HasInput(geometryInputs, BasicPostProcessInput::EnvironmentSpecular) && !geometryDebug) geometryLayout = GeometryOutputLayout::SurfaceReflections;
        // A deferred probe grid also adjusts reflections (BakedEnvironment.slang), which needs the
        // geometry pass's environment reflection; the forward path applies them itself.
        if (geometryLayout == GeometryOutputLayout::SurfaceAllIndirect && lighting.diffuseProbeReflections &&
            m_deferredProbeIrradiance && m_deferredProbeIrradiance->ReflectionsAvailable())
            geometryLayout = GeometryOutputLayout::SurfaceReflections;
        // Deferred local lights read the G-buffer's normal, material and albedo, so the layout must write them.
        {
            const DeferredLocalLightPolicy::Frame deferredFrame{
                .deviceSupported = m_deferredSurfaceLighting && m_deferredSurfaceLighting->Available(),
                .specialised = m_surfaceSpecialization,
                .diagnosticOutput = geometryDebug || geometryLayout == GeometryOutputLayout::Diagnostics,
                .localLights = lighting.pointLights.size() + lighting.spotLights.size() + lighting.rectLights.size(),
                .surfaceTargets = geometryLayout >= GeometryOutputLayout::Surface && geometryLayout != GeometryOutputLayout::SurfaceIndirect,
            };
            m_deferredLocalLightsActive = m_deferredLocalLightPolicy.Active(deferredFrame);
            if (m_deferredLocalLightsActive && geometryLayout < GeometryOutputLayout::Surface)
                geometryLayout = GeometryOutputLayout::Surface;
            else if (m_deferredLocalLightsActive && geometryLayout == GeometryOutputLayout::SurfaceIndirect)
                geometryLayout = GeometryOutputLayout::SurfaceAllIndirect;
            m_frameStats.deferredLocalLights = m_deferredLocalLightsActive;
        }
        // Capture reflections for lightmapped surfaces from the G-buffer (DeferredCapturePolicy). The directional shadow
        // is exact for static surfaces without their in-shader filter when there is none to filter, or when the shadow
        // mask will serve them (the conditions m_shadowMaskActive is decided on below) and they are out of the maps.
        {
            const bool directionalShadows = lighting.shadowsEnabled && (receiverShadows || cascadedShadowsActive);
            const bool shadowMaskExpected = m_shadowMask && m_shadowMaskEnabled && m_shadowMaskOnlyEnabled &&
                depthPrepassActive && !geometryDebug && geometryLayout != GeometryOutputLayout::Diagnostics;
            const DeferredCapturePolicy::Frame captureFrame{
                .deviceSupported = m_deferredSurfaceLighting && m_deferredSurfaceLighting->Available(),
                .specialised = m_surfaceSpecialization,
                .diagnosticOutput = geometryDebug || geometryLayout == GeometryOutputLayout::Diagnostics,
                .captures = std::ranges::any_of(lighting.iblCaptures, [](const BasicIblCapture &capture) { return static_cast<bool>(capture.atlas); }),
                .lightmapSkyVisibility = lighting.bakedLighting.HasSkyVisibility(),
                .exactDirectionalShadow = !directionalShadows || (shadowMaskExpected && DirectionalShadowMaskExact(lighting)),
                .surfaceTargets = geometryLayout >= GeometryOutputLayout::Surface && geometryLayout != GeometryOutputLayout::SurfaceIndirect,
            };
            m_deferredCapturesActive = m_deferredCapturePolicy.Active(captureFrame);
            if (m_deferredCapturesActive && geometryLayout < GeometryOutputLayout::Surface)
                geometryLayout = GeometryOutputLayout::Surface;
            else if (m_deferredCapturesActive && geometryLayout == GeometryOutputLayout::SurfaceIndirect)
                geometryLayout = GeometryOutputLayout::SurfaceAllIndirect;
            m_frameStats.deferredCaptures = m_deferredCapturesActive;
        }
        BasicFrameParameters frameParameters{
            viewProjection,
            glm::vec4(lighting.cameraPosition, lighting.ambientIntensity),
            glm::vec4(glm::normalize(lighting.directionalDirection), lighting.directionalIntensity),
            glm::vec4(lighting.directionalColor, 1.0f),
            lighting.shadowMatrices,
            lighting.shadowsEnabled && (receiverShadows || cascadedShadowsActive) ? 1u : 0u,
            lighting.shadowFlipY ? 1u : 0u,
            lighting.shadowDepthScale,
            lighting.shadowDepthBias,
            inverseShadowResolutions,
            lighting.shadowCascadeSplits,
            lighting.shadowCascadeMetrics,
            glm::vec4(static_cast<float>(std::clamp(lighting.shadowCascadeCount, 1u, 4u)),
                      std::max(lighting.shadowCascadeBlendDistance, 0.0f),
                      std::max(lighting.shadowSoftness, 0.0f), receiverShadows && lighting.shadowMethod == ShadowMethod::Virtual ? 1.0f : 0.0f),
            glm::vec4(lighting.shadowFilterEnabled ? 1.0f : 0.0f,
                      static_cast<float>(std::clamp(lighting.shadowFilterRadius, 0u, 4u)),
                      std::clamp(lighting.shadowFilterRenderScale, 0.25f, 1.0f),
                      std::max(lighting.shadowFilterDepthScale, 0.0f)),
            glm::vec4(std::max(lighting.shadowFilterMinDepthScale, 0.001f),
                      std::clamp(lighting.shadowFilterNormalThreshold, -1.0f, 1.0f),
                      std::max(lighting.shadowFilterNormalSoftness, 0.001f), 0.0f),
            lighting.view,
            currentMotionViewProjection,
            m_hasPreviousFrame ? m_previousMotionViewProjection
                               : currentMotionViewProjection,
            lighting.physicalSkyParameters,
            glm::vec4(lighting.physicalSkyEnabled ? 1.0f : 0.0f,
                      std::max(lighting.physicalSkyExposure, 0.0f),
                      // w: the sky lighting atlas holds the sky (1), a Physically Based sky (2).
                      1.0f, !m_skyQuadraturePipeline || geometryMode == GeometryDiagnosticMode::ReferenceSky ? 0.0f
                            : lighting.physicalSkyEnabled && lighting.physicalSkyAtmosphere.x > 0.5f && m_atmosphereLuts ? 2.0f
                                                                                                                         : 1.0f),
            BuildCloudOcclusion(postProcessEffects),
            temporalClipOffset,
        };
        const auto [pointCount, spotCount, rectCount] = PackLocalLightCounts(lighting);
        frameParameters.pointParameters = {static_cast<float>(pointCount + spotCount + rectCount),
                                           1.0f,
                                           static_cast<float>(m_pointShadowFaceSize),
                                           static_cast<float>(geometryMode)};
        for (std::size_t i = 0; i < lighting.iblCaptures.size(); ++i)
        {
            const auto &capture = lighting.iblCaptures[i];
            frameParameters.iblOriginIntensity[i] = glm::vec4(capture.origin, capture.atlas ? capture.intensity : 0);
            frameParameters.iblSizeBlend[i] = glm::vec4(capture.size, capture.blendDistance);
            // x: 0 none, otherwise 1 plus the PLUTO_IBL_CAPTURE_* flags (BakedEnvironment.slang iblCaptureFlags).
            const float flags = 1.0f + (capture.infiniteProjection ? 2.0f : 0.0f) + (capture.specularOnly ? 4.0f : 0.0f);
            frameParameters.iblSettings[i] = glm::vec4(capture.atlas ? flags : 0, capture.resolution,
                std::floor(std::log2(std::max(capture.resolution, 1.0f))), capture.relightFromAmbient ? 1 : 0);
            std::copy(capture.irradiance.begin(), capture.irradiance.end(), frameParameters.iblIrradiance.begin() + i * 9);
        }
        // Only a sky the camera renders lights live-sky volumes; otherwise they fall back to flat ambient.
        if (lighting.physicalSkyEnabled && lighting.skyIrradiance)
        {
            for (std::size_t i = 0; i < frameParameters.skyIrradiance.size(); ++i)
                frameParameters.skyIrradiance[i] = glm::vec4(lighting.skyIrradiance->coefficients[i], 0.0f);
            frameParameters.skyIrradiance[0].w = 1.0f;
        }
        frameParameters.surfaceWeather = glm::vec4(std::clamp(lighting.weather.wetness, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f);
        // The angle is the light's angular diameter; the penumbra grows with the tangent of its radius.
        if (const float angle = std::clamp(lighting.shadowSourceAngle, 0.0f, MaxShadowSourceAngle); angle > 0.0f)
            frameParameters.shadowPenumbra.x = std::tan(glm::radians(angle) * 0.5f);
        {
            const auto lanes = PackDistantShadowLanes(lighting,
                m_terrainOcclusionTexture.Present() ? &m_terrainOcclusionTexture.grid : nullptr,
                m_canopyOcclusionTexture.Present() ? &m_canopyOcclusionTexture.grid : nullptr,
                m_sunOcclusion.canopyShadowReach,
                m_terrainOcclusionTexture.Present() && m_terrainOcclusionTexture.horizons);
            frameParameters.distantTerrainShadow = lanes.terrain;
            frameParameters.distantCanopyShadow = lanes.canopy;
            frameParameters.distantShadowParameters = lanes.parameters;
            frameParameters.distantCanopySky = lanes.canopySky;
        }
        {
            const auto &baked = lighting.bakedLighting;
            const bool active = baked.active && baked.atlas;
            frameParameters.bakedLighting = glm::vec4(active ? 1.0f : 0.0f,
                active ? static_cast<float>(baked.directionalMode) : 0.0f,
                active && baked.directionalShadowMask ? 1.0f : 0.0f, active && baked.shadowmask ? 1.0f : 0.0f);
            frameParameters.lightmapLayers = glm::vec4(static_cast<float>(std::max<std::uint32_t>(baked.layerCount, 1u)),
                baked.HasSkyVisibility() ? static_cast<float>(baked.skyVisibilityLayer) : -1.0f,
                std::clamp(baked.reflectionOcclusion, 0.0f, 1.0f),
                m_deferredCapturesActive ? CaptureRelightReference(lighting.iblCaptures) : 0.0f);
            frameParameters.lightmapLayersExtra.x =
                baked.HasDirectionality() ? static_cast<float>(baked.directionalityLayer) : -1.0f;
        }
        // Clouds shade the directional light through a map traced into the sky atlas before any receiver reads it.
        const CloudShadowMap cloudShadow = m_cloudShadowPipeline && m_cloudNoise && geometryMode != GeometryDiagnosticMode::ReferenceSky
            ? BuildCloudShadowMap(postProcessEffects, lighting.cameraPosition, -lighting.directionalDirection)
            : CloudShadowMap{};
        if (cloudShadow.enabled)
        {
            frameParameters.cloudOcclusion.shadowMapping = cloudShadow.SurfaceMapping();
            frameParameters.cloudOcclusion.shadowLight = glm::vec4(glm::vec3(cloudShadow.pass.light), 1.0f);
        }
        // The clouds at the camera, once for the view (CloudOcclusion.slang cameraCloudLighting): the horizon haze reads
        // them in every fog, glass and particle pixel. The sun is the shaders' normalize(-directionalDirection).
        StoreCameraCloudLighting(frameParameters.cloudOcclusion, lighting.cameraPosition, -lighting.directionalDirection);
        // Passes after the geometry (fog, DDGI, voxel lighting) take the same cloud state.
        m_frameCloudOcclusion = frameParameters.cloudOcclusion;
        frameParameters.probeOrigin = glm::vec4(lighting.diffuseProbeOrigin, lighting.diffuseProbeAtlas ? lighting.diffuseProbeVolumeCount : 0);
        // Fog reads the volumes' sky visibility after the geometry (FogAmbientVolumes.slang).
        m_frameDiffuseProbeAtlas = lighting.diffuseProbeAtlas;
        frameParameters.probeSize = glm::vec4(lighting.diffuseProbeSize, 0);
        frameParameters.probeResolution = glm::vec4(glm::vec3(lighting.diffuseProbeResolution), lighting.diffuseProbeAtlasWidth);
        // Opaque probe-grid irradiance moves to a screen-space resolve when the
        // layout provides every target it reads; otherwise BasicLit samples it.
        const bool deferProbeIrradiance = m_deferredProbeIrradiance && lighting.diffuseProbeAtlas &&
            lighting.diffuseProbeVolumeCount > 0 && geometryMode != GeometryDiagnosticMode::ReferenceProbeGrid &&
            (geometryLayout == GeometryOutputLayout::SurfaceAllIndirect || geometryLayout == GeometryOutputLayout::SurfaceReflections);
        // The resolve also applies the grid's reflection terms when the layout writes the reflection it adjusts. Then
        // lightmapped surfaces defer those terms too, rather than sampling the whole grid per pixel in the forward pass.
        const bool deferProbeReflections = deferProbeIrradiance && lighting.diffuseProbeReflections &&
            geometryLayout == GeometryOutputLayout::SurfaceReflections && m_deferredProbeIrradiance->ReflectionsAvailable();
        frameParameters.probeAtlasParameters = glm::vec4(lighting.diffuseProbeHitPointRow,
            lighting.diffuseProbeVolumesPrepared ? 1.0f : 0.0f, lighting.diffuseProbeSummaryRow,
            deferProbeReflections ? 2.0f : deferProbeIrradiance ? 1.0f : 0.0f);
        frameParameters.probeVolumes = lighting.diffuseProbeVolumes;
        frameParameters.geometryParameters.x = debugView != PostProcessDebugView::None ? 1.0f : 0.0f;
        // Decals: with the coverage depth they draw into the decal buffer before surfaces shade (DecalBufferConfig.h),
        // so lighting, reflections and GI see them; without it they are composited over the lit image afterwards.
        m_decalBufferActive = !decals.empty() && depthPrepassActive && !geometryDebug && m_decalBufferPipeline;
        frameParameters.geometryParameters.z = m_decalBufferActive ? 1.0f : 0.0f;
        if (!decals.empty())
        {
            glm::mat4 jitterTranslation(1);
            jitterTranslation[3].x = temporalClipOffset.x;
            jitterTranslation[3].y = temporalClipOffset.y;
            m_decalViewProjection = jitterTranslation * viewProjection;
            const auto decalInverseViewProjection = glm::inverse(m_decalViewProjection);
            for (std::size_t index = 0; index < decals.size(); ++index)
            {
                if (index == m_decalParameters.size())
                    m_decalParameters.emplace_back(*m_device, m_device->CreateBuffer(
                        {sizeof(BasicDecalParameters), rhi::BufferUsage::Uniform, "Decal parameters"}));
                auto parameters = decals[index].parameters;
                parameters.inverseViewProjection = decalInverseViewProjection;
                parameters.viewport = {1.0f / m_width, 1.0f / m_height,
                    float((1) | (m_device->UsesZeroToOneClipDepth() ? 2 : 0)), decals[index].texture ? 1.0f : 0.0f};
                parameters.cameraPosition = glm::vec4(lighting.cameraPosition, 1.0f);
                if (!decals[index].normalTexture)
                    parameters.surface.w = float(std::uint32_t(parameters.surface.w) & ~PLUTO_DECAL_NORMAL_TEXTURE);
                m_device->UpdateBuffer(m_decalParameters[index].Get(), 0, Bytes(parameters));
            }
        }
        if (m_decalBufferActive && (!m_decalBufferTargets[0] || m_decalBufferSize.width != m_width || m_decalBufferSize.height != m_height))
        {
            constexpr std::array<rhi::Format, 3> formats{rhi::Format::R8G8B8A8Srgb, rhi::Format::R8G8B8A8Unorm, rhi::Format::R8G8B8A8Unorm};
            constexpr std::array<const char *, 3> names{"Decal buffer albedo", "Decal buffer normal", "Decal buffer surface"};
            for (std::size_t target = 0; target < formats.size(); ++target)
                m_decalBufferTargets[target] = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_width, m_height, formats[target], rhi::TextureUsage::ColorAttachment, names[target], true}));
            m_decalBufferSize = {m_width, m_height};
        }
        // LightmapSampling.slang lightmapDebugColor writes these views into the albedo target.
        frameParameters.geometryParameters.y = debugView == PostProcessDebugView::Lightmap ? 1.0f
            : debugView == PostProcessDebugView::LightmapCoverage ? 2.0f : 0.0f;
        // Local lights: every shaded light's record (LocalLightRecords.slang), then the frame subset's rows of the frame
        // parameters for the passes without clusters (fog, glass fog, particles).
        auto &records = m_localLightRecordScratch;
        records.assign(pointCount + spotCount + rectCount, LocalLightRecord{});
        // Photometric profiles: each profiled point or spot light's atlas layer and orientation.
        auto &profileSlots = m_lightProfiles->Slots();
        profileSlots.BeginFrame();
        // Spot cookies take atlas layers the same way (LightCookieAtlas.h).
        auto &cookieSlots = m_lightCookies->Slots();
        cookieSlots.BeginFrame();
        const auto packProfile = [&](LocalLightRecord &record, const LightProfileBinding &binding)
        {
            const int layer = profileSlots.Acquire(binding.profile);
            if (layer < 0)
                return;
            const auto basis = OrthonormalProfileBasis(binding.axis, binding.right);
            record.profileAxis = {basis.first, float(layer)};
            record.profileRight = {basis.second, 0.0f};
        };
        // Shadow maps in the local light shadow atlas (LocalShadowConfig.h): shadowed points, then spots without a
        // virtual shadow map, in importance order, placed once both loops have run.
        std::vector<std::uint32_t> &localShadowIds = m_localShadowRequestIds;
        std::vector<std::uint8_t> localShadowPoints;
        localShadowIds.clear();
        constexpr glm::vec3 directions[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        constexpr glm::vec3 ups[] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        for (std::size_t index = 0; index < pointCount; ++index)
        {
            const auto &light = lighting.pointLights[index];
            auto &record = records[index];
            record.positionRange = {light.position, light.range};
            record.colorIntensity = {light.color, light.intensity};
            record.shape = PointShape(light);
            record.extra = {0.0f, float(light.lightChannels), 0.0f, 0.0f};
            packProfile(record, light.profile);
            // Point matrices use ZO clip depth; a device without zero-to-one
            // clip depth would map it to [.5, 1].
            record.settings = {-1.0f, m_device->UsesZeroToOneClipDepth() ? 1.0f : 0.5f,
                m_device->UsesZeroToOneClipDepth() ? 0.0f : 0.5f, 0.0f};
            if (light.castsShadows && light.range > 0.02f)
            {
                localShadowIds.push_back(std::uint32_t(index));
                localShadowPoints.push_back(true);
            }
        }
        std::size_t spotShadowCount = 0;
        for (std::size_t spotIndex = 0; spotIndex < spotCount; ++spotIndex)
        {
            const auto &spot = lighting.spotLights[spotIndex];
            auto &record = records[pointCount + spotIndex];
            auto direction = spot.direction;
            const float lengthSquared = glm::dot(direction, direction);
            direction = std::isfinite(lengthSquared) && lengthSquared > 1.e-8f ? glm::normalize(direction) : glm::vec3(0,-1,0);
            record.positionRange = {spot.light.position, spot.light.range};
            record.colorIntensity = {spot.light.color, spot.light.intensity};
            record.shape = {PointShape(spot.light).x, 0.0f, 0.0f, 0.0f};
            record.directionSpot = {direction, 1};
            record.extra = {0.0f, float(spot.light.lightChannels), 0.0f, 0.0f};
            if (m_lightCookies->Available())
                if (const int layer = cookieSlots.Acquire(spot.light.cookie); layer >= 0)
                {
                    // The image's right axis, made orthogonal to the spot's direction (any perpendicular when parallel).
                    glm::vec3 right = spot.light.cookieRight - direction * glm::dot(spot.light.cookieRight, direction);
                    if (!(glm::dot(right, right) > 1.e-6f))
                        right = glm::cross(direction, std::abs(direction.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0));
                    record.shape = {record.shape.x, glm::normalize(right)};
                    record.extra.z = float(layer + 1);
                }
            packProfile(record, spot.light.profile);
            const auto cone = spot.cone.Cosines();
            record.settings = {-1, -1, cone.x, cone.y};
            if (virtualShadowsActive && spot.light.castsShadows && spot.light.range > 0.02f && spotShadowCount < PLUTO_VSM_SPOT_COUNT)
                record.settings.y = static_cast<float>(PLUTO_VSM_DIRECTIONAL_LEVELS + spotShadowCount++);
            else if (spot.light.castsShadows && spot.light.range > 0.02f)
            {
                localShadowIds.push_back(std::uint32_t(pointCount + spotIndex));
                localShadowPoints.push_back(false);
            }
        }
        // Rectangles take the ids after points and spots: forward and type 2 in directionSpot, half-height and the
        // right axis times half-width in shape (LocalLightRecords.slang).
        for (std::size_t rectIndex = 0; rectIndex < rectCount; ++rectIndex)
        {
            const auto &rect = lighting.rectLights[rectIndex];
            auto &record = records[pointCount + spotCount + rectIndex];
            const auto basis = RectLightBasis(rect);
            record.positionRange = {rect.light.position, rect.light.range};
            record.colorIntensity = {rect.light.color, rect.light.intensity};
            record.shape = {0.5f * basis.height, basis.right * (0.5f * basis.width)};
            record.directionSpot = {basis.forward, 2.0f};
            record.settings = {-1.0f, -1.0f, 0.0f, 0.0f};
            record.extra = {0.0f, float(rect.light.lightChannels), 0.0f, 0.0f};
        }
        // Place the atlas shadow maps. Past BasicLighting::localShadowMapLimit (the quality tier's cap) and past the
        // atlas's room the least important lights go without, and the view reports them.
        {
            const std::size_t limit = std::min(localShadowIds.size(), lighting.localShadowMapLimit);
            const auto layout = PlanLocalShadowTiles(std::span(localShadowPoints).first(limit));
            m_frameStats.droppedLocalShadows = localShadowIds.size() - limit + layout.dropped;
            m_localShadowActive.fill(false);
            m_localShadowFaceCount = 0;
            const std::uint32_t cell = m_pointShadowFaceSize / 2;
            std::size_t pointSlot = 0, spotSlot = 0;
            for (std::size_t request = 0; request < limit; ++request)
            {
                const auto &tile = layout.tiles[request];
                if (!tile.Valid())
                    continue;
                auto &record = records[localShadowIds[request]];
                record.settings.x = tile.Code();
                const glm::vec3 position = record.positionRange;
                const float range = record.positionRange.w;
                const auto face = [&](std::size_t slot, std::uint32_t index, const glm::mat4 &matrix)
                {
                    m_localShadowMatrices[slot] = matrix;
                    m_localShadowRegions[slot] = {std::int32_t(tile.FaceX(index, cell)), std::int32_t(tile.FaceY(cell)),
                                                  tile.FaceSize(cell), tile.FaceSize(cell)};
                    m_localShadowActive[slot] = true;
                    ++m_localShadowFaceCount;
                };
                if (localShadowPoints[request])
                {
                    for (std::uint32_t index = 0; index < 6; ++index)
                        face(pointSlot * 6 + index, index,
                             glm::perspectiveRH_ZO(glm::radians(90.0f), 1.0f, float(PLUTO_LOCAL_SHADOW_NEAR), range) *
                             glm::lookAt(position, position + directions[index], ups[index]));
                    ++pointSlot;
                }
                else
                {
                    // BasicLit.slang evaluateSpotAtlasShadow rebuilds this basis and projection.
                    const glm::vec3 forward = record.directionSpot;
                    const glm::vec3 up = std::abs(forward.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                    const float outer = std::acos(std::clamp(record.settings.z, 0.01f, 0.9999f));
                    face(6 * PLUTO_LOCAL_SHADOW_POINTS + spotSlot++, 0,
                         glm::perspectiveRH_ZO(2.0f * outer, 1.0f, float(PLUTO_LOCAL_SHADOW_NEAR), range) *
                         glm::lookAt(position, position + forward, up));
                }
            }
            m_frameStats.localShadowMaps = pointSlot + spotSlot;
        }
        const std::size_t pointShadowCount = m_localShadowFaceCount;
        profileSlots.EndFrame();
        m_lightProfiles->Upload(*m_device);
        cookieSlots.EndFrame();
        m_frameStats.overflowedLightCookies = cookieSlots.Overflowed();
        m_frameStats.shadedLocalLights = records.size();
        m_frameStats.droppedLocalLights = lighting.droppedLocalLights + DroppedLocalLights(lighting);
        {
            const auto frameLights = SelectFrameLocalLights(lighting);
            frameParameters.pointProfileAxis.fill(glm::vec4(0.0f, -1.0f, 0.0f, -1.0f));
            frameParameters.pointProfileRight.fill(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
            for (std::size_t slot = 0; slot < frameLights.count; ++slot)
            {
                const auto &record = records[frameLights.ids[slot]];
                frameParameters.pointPositionRange[slot] = record.positionRange;
                frameParameters.pointColorIntensity[slot] = record.colorIntensity;
                frameParameters.pointSettings[slot] = record.settings;
                frameParameters.pointDirectionSpot[slot] = record.directionSpot;
                frameParameters.pointShape[slot] = record.shape;
                frameParameters.pointProfileAxis[slot] = record.profileAxis;
                frameParameters.pointProfileRight[slot] = record.profileRight;
            }
        }
        {
            std::array<LocalLightBounds, PLUTO_MAX_LOCAL_LIGHTS> localLights;
            const auto localLightCount = records.size();
            for (std::size_t index = 0; index < localLightCount; ++index)
                localLights[index] = {glm::vec3(records[index].positionRange), records[index].positionRange.w};
            const auto clusters = m_clusteredLighting
                ? m_lightClusters->Prepare(*m_device, lighting.view, viewProjection * glm::inverse(lighting.view),
                                           std::span(localLights).first(localLightCount))
                : LightClusterShading{};
            frameParameters.lightClusterProjection = clusters.projection;
            frameParameters.lightClusterDepth = clusters.depth;
            m_frameStats.clusteredLocalLights = clusters.Enabled() ? localLightCount : 0;
        }
        // The light visibility mask traces the coverage depth, so it exists only with it. It needs to know which
        // local lights got shadow maps above: traced world occlusion is for the others.
        LocalShadowMapFlags localShadowMaps{};
        ForEachPackedLocalLight(lighting, [&](const BasicPointLight &, std::uint32_t id, PackedLocalLightType type, std::size_t)
        {
            const auto &settings = records[id].settings;
            localShadowMaps[id] = type == PackedLocalLightType::Point ? settings.x >= 0.0f
                                                                      : type == PackedLocalLightType::Spot && (settings.x >= 0.0f || settings.y >= 0.0f);
        });
        const bool lightVisibilityActive = depthPrepassActive && !geometryDebug &&
            PrepareLightVisibility(lighting, localShadowMaps);
        frameParameters.lightVisibilityParameters.x = lightVisibilityActive ? 1.0f : 0.0f;
        frameParameters.lightVisibilitySlots = lightVisibilityActive ? m_lightVisibility->SlotTable() : LightVisibilitySlotTable{};
        for (std::size_t id = 0; id < records.size(); ++id)
            records[id].extra.x = lightVisibilityActive ? static_cast<float>(m_lightVisibility->LocalSlot(id)) : 0.0f;
        m_device->UpdateBuffer(m_cameraBuffer.Get(), 0, Bytes(frameParameters));
        m_surfaceFeatures = m_surfaceSpecialization ? FrameSurfaceFeatures(frameParameters) : AllSurfaceFeatures;
        m_frameStats.surfaceFeatures = m_surfaceFeatures;
        m_surfaceLightmapSkyVisibility = frameParameters.lightmapLayers.y > -0.5f;
        m_terrainAntiTiling = lighting.terrainAntiTiling;
        m_groundCoverDistanceScale = lighting.groundCoverDistanceScale;
        // The directional shadow is filtered once per pixel of the coverage depth when every condition for reading
        // it holds: a prepass, a shadow to filter, and no diagnostic output that needs the in-shader filter's taps.
        m_shadowMaskActive = m_shadowMask && m_shadowMaskEnabled && depthPrepassActive && frameParameters.shadowsEnabled != 0 &&
            geometryLayout != GeometryOutputLayout::Diagnostics && !geometryDebug;
        m_frameStats.directionalShadowMask = m_shadowMaskActive;
        m_shadowMaskOnlyActive = m_shadowMaskActive && m_shadowMaskOnlyEnabled && m_surfaceSpecialization &&
            DirectionalShadowMaskExact(lighting);
        m_frameStats.directionalShadowMaskOnly = m_shadowMaskOnlyActive;
        if (m_shadowMaskActive)
        {
            // The clip transform the coverage depth was drawn with: the view-projection, then the temporal jitter
            // (BasicLit.slang vertexMain: clip.xy += jitter * clip.w).
            glm::mat4 jitter(1.0f);
            jitter[3][0] = frameParameters.temporalClipOffset.x;
            jitter[3][1] = frameParameters.temporalClipOffset.y;
            m_shadowMask->Prepare(m_width, m_height, jitter * frameParameters.viewProjection);
            // Shadowmask: static shadows are baked, so the realtime shadow matters only where moving casters' fall.
            m_realtimeShadowRectangles.reset();
            if (lighting.bakedLighting.shadowmask)
                m_realtimeShadowRectangles = RealtimeShadowRegion(shadowDraws, draws, lighting, viewProjection, m_width,
                    m_height, /*flipY=*/true).rectangles;
            m_frameStats.realtimeShadowPixels = m_realtimeShadowRectangles
                ? ScreenRegion{*m_realtimeShadowRectangles}.PixelCount() : std::uint64_t(m_width) * m_height;
        }
        if (m_deferredLocalLightsActive || m_deferredCapturesActive)
        {
            glm::mat4 jitter(1.0f);
            jitter[3][0] = frameParameters.temporalClipOffset.x;
            jitter[3][1] = frameParameters.temporalClipOffset.y;
            m_deferredSurfaceLighting->Prepare(m_width, m_height, jitter * frameParameters.viewProjection);
        }
        // Outlined geometry is rasterized once more into one depth mask per outline style, without temporal
        // jitter, and outlined over the final display output (OutlinePass).
        std::size_t outlineLayerCount = 0;
        if (m_outlines && m_displayPipeline && m_displayTarget && !linearOutput)
        {
            auto outlineCamera = frameParameters;
            outlineCamera.temporalClipOffset.x = 0.0f;
            outlineCamera.temporalClipOffset.y = 0.0f;
            outlineLayerCount = m_outlines->Prepare(m_outlineLayers, m_width, m_height, Bytes(outlineCamera));
        }
        // The Physically Based atmosphere's tables, before the sky atlas and the sky pass read them.
        const bool atmosphereLuts = lighting.physicalSkyEnabled && lighting.physicalSkyAtmosphere.x > 0.5f && m_atmosphereLuts;
        m_atmosphereLutsDrawn = atmosphereLuts;
        if (atmosphereLuts)
        {
            ScopedGpuTiming atmosphereTiming(commands, "RHI Atmosphere LUTs");
            BasicPostProcessParameters block;
            block.flipY = 1u;
            block.zeroToOneDepth = m_device->UsesZeroToOneClipDepth() ? 1u : 0u;
            std::copy(lighting.physicalSkyParameters.begin(), lighting.physicalSkyParameters.end(), block.parameters.begin());
            block.inverseViewProjection = m_inverseViewProjection;
            block.view = m_postProcessView;
            block.projection = m_postProcessProjection;
            block.cameraPosition = m_postProcessCameraPosition;
            const auto &lanes = lighting.physicalSkyParameters;
            m_atmosphereLuts->Record(commands, Bytes(block),
                                     {glm::vec4(lanes[PLUTO_SKY_LANE_SUN].w, lanes[PLUTO_SKY_LANE_SUN_COLOR].w,
                                                lanes[PLUTO_SKY_LANE_MOON_COLOR].w, lanes[PLUTO_SKY_LANE_GROUND].w),
                                      glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f)},
                                     m_screenSampler.Get(), m_fallbackDataTexture.Get());
        }
        // The sky pass clears the whole atlas when it refilters, the cloud shadow map's rows included.
        bool skyAtlasCleared = false;
        if (lighting.physicalSkyEnabled && m_skyQuadraturePipeline && geometryMode != GeometryDiagnosticMode::ReferenceSky)
        {
            // Generate before any receiver reads. RHI transitions the render target
            // to sampled usage on binding. Refilter only when sky parameters change.
            ScopedGpuTiming skyTiming(commands, "RHI Sky Quadrature");
            std::array<glm::vec4, PLUTO_SKY_LANE_COUNT + 2> parameters;
            std::copy(frameParameters.physicalSkyParameters.begin(), frameParameters.physicalSkyParameters.end(), parameters.begin());
            parameters[PLUTO_SKY_LANE_COUNT] = frameParameters.physicalSkySettings;
            // The Physically Based sky changes with the camera's height: refilter every 25 m it climbs or descends.
            parameters[PLUTO_SKY_LANE_COUNT + 1] =
                atmosphereLuts ? glm::vec4(1.0f, std::round(std::max(m_postProcessCameraPosition.y, 0.0f) / 25.0f) * 25.0f, 0.0f, 0.0f)
                               : glm::vec4(0.0f);
            if (!m_skyEnvironmentValid || parameters != m_skyEnvironmentParameters)
            {
                skyAtlasCleared = true;
                m_device->UpdateBuffer(m_skyQuadratureBuffer.Get(), 0, Bytes(parameters));
                rhi::RenderingInfo info;
                info.colorAttachments = {m_skyQuadratureTexture.Get()};
                info.width = PLUTO_SKY_ATLAS_WIDTH; info.height = PLUTO_SKY_ATLAS_HEIGHT; info.clearDepth = false;
                commands.BeginRendering(info);
                commands.BindPipeline(m_skyQuadraturePipeline.Get());
                commands.BindUniformBuffer(0, m_skyQuadratureBuffer.Get());
                commands.BindTexture(PLUTO_ATMOSPHERE_QUADRATURE_SKY_VIEW_SLOT,
                                     atmosphereLuts ? m_atmosphereLuts->Table(AtmosphereLuts::SkyView) : m_fallbackDataTexture.Get(),
                                     m_screenSampler.Get());
                commands.Draw(3);
                commands.EndRendering();
                m_skyEnvironmentParameters = parameters;
                m_skyEnvironmentValid = true;
            }
        }
        if (cloudShadow.enabled)
        {
            // Wind moves the clouds every frame. The pass keeps the sky rows: it
            // loads the atlas and discards outside its own region. While the map
            // stays put, a band of its rows a frame follows the wind; anything
            // else redraws it whole.
            ScopedGpuTiming cloudShadowTiming(commands, "RHI Cloud Shadow Map");
            const bool whole = skyAtlasCleared || !m_cloudShadowValid ||
                               !CloudShadowRefresh::Sliceable(m_cloudShadowDrawn, cloudShadow.pass);
            m_device->UpdateBuffer(m_cloudShadowBuffer.Get(), 0, Bytes(cloudShadow.pass));
            rhi::RenderingInfo info;
            info.colorAttachments = {m_skyQuadratureTexture.Get()};
            info.width = PLUTO_SKY_ATLAS_WIDTH; info.height = PLUTO_SKY_ATLAS_HEIGHT;
            info.clearColor = false; info.clearDepth = false;
            commands.BeginRendering(info);
            if (whole)
            {
                m_cloudShadowDrawn = cloudShadow.pass;
                m_cloudShadowValid = true;
                m_cloudShadowSlice = 0;
            }
            else
            {
                constexpr std::uint32_t band = PLUTO_SKY_CLOUD_SHADOW_SIZE / CloudShadowSlices;
                commands.SetScissor({0, static_cast<std::int32_t>(PLUTO_SKY_CLOUD_SHADOW_Y + m_cloudShadowSlice * band),
                                     PLUTO_SKY_CLOUD_SHADOW_SIZE, band});
                m_cloudShadowSlice = (m_cloudShadowSlice + 1) % CloudShadowSlices;
            }
            commands.BindPipeline(m_cloudShadowPipeline.Get());
            commands.BindUniformBuffer(0, m_cloudShadowBuffer.Get());
            commands.BindTexture(15, m_cloudNoise->Texture(), m_cloudNoise->Sampler());
            commands.Draw(3);
            commands.EndRendering();
        }
        else
            m_cloudShadowValid = false;
        shadowScope.End();
        // Instanced draws' records upload here, outside rendering; resident arrays (static foliage) only stay bound.
        const auto instanceBinningStart = std::chrono::steady_clock::now();
        core::CpuScope instanceBinningScope("Instance preparation and binning", core::CpuCategory::Rendering);
        auto instancePreparationEnd = instanceBinningStart;
        // LODs and impostor hand-overs are chosen on the displayed image, as the scene's mesh LODs are
        // (RenderSceneFrontend::UpdateRenderCommandLods): an upscaler's lower render height must not coarsen them.
        const InstanceView instanceView(viewProjection, lighting.cameraPosition, m_postProcessProjection[1][1],
                                        static_cast<float>(std::max(m_outputHeight, m_height)), lighting.foliageDetail,
                                        lighting.drawDistanceScale);
        if (m_instanceStorage)
        {
            const auto prepare = [&](const BasicDraw &draw)
            {
                if (!draw.instanceModels || draw.instanceModels->empty()) return;
                const bool hasPrevious = m_hasPreviousFrame && draw.previousInstanceModels &&
                                         draw.previousInstanceModels->size() == draw.instanceModels->size();
                m_instanceStorage->Prepare(draw.instanceModels, hasPrevious ? draw.previousInstanceModels : nullptr,
                                           draw.preparationRevision != 0);
            };
            for (const auto &draw : draws) prepare(draw);
            for (std::size_t layer = 0; layer < outlineLayerCount; ++layer)
                for (const auto &draw : m_outlines->Draws(layer)) prepare(draw);
            // Shadow casters record on worker threads, which must neither touch the storage nor the parameter
            // cache: their records and first-record blocks are prepared here.
            shadowInstanceRecords.assign(shadowDraws.size(), {});
            shadowInstanceRanges.assign(shadowDraws.size(), {});
            for (std::size_t index = 0; index < shadowDraws.size(); ++index)
            {
                const auto &draw = shadowDraws[index];
                if (!draw.instanceModels || draw.instanceModels->size() <= 1 || !draw.castsShadow) continue;
                const bool hasPrevious = m_hasPreviousFrame && draw.previousInstanceModels &&
                                         draw.previousInstanceModels->size() == draw.instanceModels->size();
                const auto records = m_instanceStorage->Prepare(
                    draw.instanceModels, hasPrevious ? draw.previousInstanceModels : nullptr, draw.preparationRevision != 0);
                if (!records) continue;
                const glm::uvec4 range{records.first, 1u, 0u, 0u};
                std::size_t rangeKey = 0x6a09e667f3bcc909ull;
                HashBatchValue(rangeKey, records.buffer.index);
                HashBatchValue(rangeKey, records.buffer.generation);
                HashBatchValue(rangeKey, records.first);
                shadowInstanceRecords[index] = records;
                shadowInstanceRanges[index] = m_geometryParameters->Acquire(*m_device, Bytes(range), rangeKey);
            }
            instancePreparationEnd = std::chrono::steady_clock::now();
            // Per-instance LOD: bin every instance of a draw with a LOD chain by the LOD it needs alone, leaving out
            // instances outside the view or beyond the draw's distance (a visible foliage cell is often mostly off
            // screen or out of range). The bins feed only the camera passes. GpuInstanceCulling bins the draws it
            // supports on the GPU, also culling occluded instances in two phases; InstanceBinning bins the rest.
            const auto recordsOf = [&](const BasicDraw &draw)
            {
                const bool hasPrevious = m_hasPreviousFrame && draw.previousInstanceModels &&
                                         draw.previousInstanceModels->size() == draw.instanceModels->size();
                return m_instanceStorage->Find(draw.instanceModels.get(), hasPrevious ? draw.previousInstanceModels.get() : nullptr);
            };
            const bool gpuBinning = m_gpuInstanceCulling && m_gpuInstanceCullingEnabled;
            std::vector<InstanceBinning::Source> cpuSources;
            std::vector<GpuInstanceCulling::Source> gpuSources;
            // Each binding group's latest source, by InstancedDrawBindingHash. Normalized LODs only show in the
            // diagnostics output, so only it keeps draws of different whole-cluster LODs apart.
            std::unordered_multimap<std::size_t, std::size_t> bindingGroups;
            const bool diagnosticOutput = geometryLayout == GeometryOutputLayout::Diagnostics;
            for (const auto &draw : draws)
            {
                if (!IsBinnedInstanceDraw(draw)) continue;
                // A cluster wholly outside the view or beyond its draw distance draws nothing: it is neither binned
                // nor recorded (recordDraw makes the same test).
                if (!instanceView.ClusterVisible(draw))
                {
                    m_frameStats.viewCulledInstances += draw.instanceModels->size();
                    continue;
                }
                const auto records = recordsOf(draw);
                if (!records) continue;
                if (gpuBinning && GpuInstanceCulling::Supports(draw))
                {
                    // A plant part's cells bind the same state wherever their producers put them in the list: they share
                    // multi-draw batches (GpuInstanceCulling::Batch), which each pass records once.
                    std::size_t sharesBindingsWith = GpuInstanceCulling::NoSource;
                    if (m_gpuInstanceBatchingEnabled)
                    {
                        const auto hash = InstancedDrawBindingHash(draw, diagnosticOutput);
                        auto [group, groupsEnd] = bindingGroups.equal_range(hash);
                        for (; group != groupsEnd; ++group)
                            if (SameInstancedDrawBindings(*gpuSources[group->second].draw, draw, diagnosticOutput))
                            {
                                sharesBindingsWith = group->second;
                                group->second = gpuSources.size();
                                break;
                            }
                        if (group == groupsEnd) bindingGroups.emplace(hash, gpuSources.size());
                    }
                    gpuSources.push_back({&draw, records, sharesBindingsWith});
                }
                else cpuSources.push_back({&draw, records});
            }
            m_frameStats.viewCulledInstances += m_instanceBinning->Bin(cpuSources, instanceView, *m_instanceStorage);
            m_instanceStorage->UploadBins();
            if (gpuBinning)
            {
                // Two-phase occlusion (GpuInstanceCulling): phase 0 tests the previous render's hierarchy while it
                // still describes the view (same size, and the camera moved little, or phase 0 would hide much that
                // phase 1 must then recover); phase 1 tests a hierarchy of phase 0's coverage depth, which the
                // coverage job builds. Without a depth prepass there is no such depth, and no occlusion at all: a
                // single phase must not hide anything it cannot draw later.
                constexpr float MaxOcclusionCameraTravel = 4.0f;
                const OcclusionDepthHierarchy *previous = m_occlusion ? &m_occlusion->Hierarchy() : nullptr;
                if (!previous || !m_hasPreviousFrame || m_occlusionHierarchyRender + 1 != m_renderCount ||
                    previous->width != m_width || previous->height != m_height ||
                    glm::distance(m_occlusionHierarchyCamera, lighting.cameraPosition) >= MaxOcclusionCameraTravel)
                    previous = nullptr;
                const OcclusionDepthHierarchy *current = nullptr;
                if (previous && depthPrepassActive && lighting.occlusionMode == OcclusionMode::Cull &&
                    m_occlusion->PrepareIntermediateHierarchy(*m_device, occlusionProjection, m_width, m_height))
                    current = &m_occlusion->IntermediateHierarchy();
                m_gpuInstanceCulling->Prepare(gpuSources, {viewProjection, lighting.cameraPosition, instanceView.lodProjection,
                                                           previous, current, &m_foliageWind,
                                                           instanceView.drawDistanceScale});
                m_gpuInstanceCulling->RecordPhase(commands, 0);
                m_frameStats.gpuBinnedDraws = gpuSources.size();
                m_frameStats.gpuBinnedBatches = m_gpuInstanceCulling->BatchCount();
                m_frameStats.gpuCullingSecondPhase = m_gpuInstanceCulling->TwoPhase();
                m_frameStats.instanceCulling = m_gpuInstanceCulling->Stats();
            }
            m_frameStats.instanceRecordUploads = m_instanceStorage->UploadedRecords();
            m_frameStats.residentInstanceRecords = m_instanceStorage->ResidentRecords();
        }
        // Detail grass: this frame's clumps are generated here, outside rendering, before the coverage depth and
        // geometry passes draw them (DetailGrassRenderer).
        if (m_detailGrass)
        {
            m_detailGrass->Prepare(*this, std::exchange(m_detailGrassFields, {}),
                                   {viewProjection, lighting.cameraPosition, &m_foliageWind});
            m_detailGrass->Record(commands);
            m_frameStats.detailGrassFields = m_detailGrass->Draws().size();
            m_frameStats.detailGrassCandidates = m_detailGrass->Candidates();
            m_frameStats.detailGrass = m_detailGrass->Stats();
        }
        instanceBinningScope.End();
        m_timingStats.instancePreparationMs = elapsedMs(instanceBinningStart, instancePreparationEnd);
        m_timingStats.instanceBinningMs = elapsedMs(instancePreparationEnd, std::chrono::steady_clock::now());
        // Cascade casters with a LOD chain draw each run of instances at the LOD the camera passes give it, so a
        // foliage cell beside the camera does not cast every clump at full detail, and distant instances' shadows
        // match the detail they are seen at. Instances the camera hands to an impostor keep the mesh's coarsest LOD:
        // every instance still casts. The runs join the draw's shadow signature, so retained cascades redraw when
        // a run changes LOD. Without first-instance support the draw casts at its own LOD, as before.
        std::vector<std::vector<ShadowLodRun>> shadowLodRuns(shadowDraws.size());
        if (m_shadowLods && cascadedShadowsActive && commands.SupportsFirstInstance())
            for (std::size_t index = 0; index < shadowDraws.size() && index < shadowInstanceRecords.size(); ++index)
            {
                const auto &draw = shadowDraws[index];
                if (!shadowInstanceRecords[index] || !draw.instanceLods || draw.instanceLods->lods.empty()) continue;
                shadowLodRuns[index] = ShadowLodRuns(draw, kMaxInstancesPerDraw, lighting.cameraPosition, instanceView.lodProjection);
                if (index < m_shadowDrawSignatures.size())
                    for (const auto &run : shadowLodRuns[index])
                        HashVctValue(m_shadowDrawSignatures[index],
                                     glm::uvec4(run.firstInstance, run.instanceCount, run.firstIndex, run.indexCount));
            }
        // Traced local light shadows test moving rigid casters too (docs/LIGHT_OCCLUSION.md). The mask records with the
        // coverage depth below, before DDGI updates the traced scene, so the moving instances are placed here with
        // this frame's transforms; DDGI's update later this frame then finds them current.
        core::CpuScope movingCollectScope("Traced moving casters", core::CpuCategory::Rendering);
        m_movingTracedDraws.clear();
        if (lightVisibilityActive && m_rayTracingScene && m_lightVisibility->TracedSlots() != 0 &&
            m_lightVisibility->OcclusionSource() == m_rayQueryLightOcclusion.get())
        {
            // Only when GI's scene is the static geometry (VctSceneSelection.h): a scene with nothing marked Static
            // puts every rigid draw in it already.
            const bool staticGiScene = !giDraws.empty() && std::ranges::none_of(giDraws, [](const BasicDraw &draw)
                { return !draw.staticGeometry && RayTracingScene::Traceable(draw); });
            if (staticGiScene)
                for (const auto &draw : shadowDraws.empty() ? draws : shadowDraws)
                    if (!draw.staticGeometry && draw.castsShadow && draw.diffuseTransmission <= 0.0f &&
                        RayTracingScene::Traceable(draw))
                        m_movingTracedDraws.push_back(draw);
        }
        movingCollectScope.End();
        core::CpuScope tracedSceneScope("Traced scene update", core::CpuCategory::Rendering);
        // The whole scene, as DDGI and reflections update it (their scene list, last frame's settings): a static
        // change must not wait behind a moving update that already took this frame's top-level build.
        if (m_rayQueryLightOcclusion && m_rayTracingScene && m_lightVisibility &&
            m_lightVisibility->OcclusionSource() == m_rayQueryLightOcclusion.get())
            (void)m_rayTracingScene->Update(commands, giDraws.empty() ? draws : giDraws, m_movingTracedDraws);
        tracedSceneScope.End();
        m_frameStats.rayTracedMovingInstances = m_rayTracingScene ? m_rayTracingScene->MovingInstanceCount() : 0;
        // Shadows and geometry record into their own command contexts, on worker threads when the device allows,
        // and execute on the GPU in that order. Inside each job `commands` is the job's context. A job writes only
        // its own caches and statistics; everything both read is prepared before Run.
        ParallelRecording recording(commands, m_parallelRecording ? &core::TaskPool::Shared() : nullptr);
        // Each job submits VSM meshes with binding state of its own.
        const auto virtualShadowSubmitter = [this](rhi::ICommandContext &commands)
        {
            return [this, &commands, boundShadowGeometry = rhi::BufferHandle{}](
                const VirtualShadowMaps::Submission &submission) mutable
            {
                const auto &mesh = *submission.draw->mesh;
                // VSM first indices are absolute (they include BaseIndex), so meshes sharing a geometry arena page
                // share one binding and batch together.
                if (boundShadowGeometry != mesh.m_vertexBuffer)
                {
                    commands.BindVertexBuffer(mesh.m_vertexBuffer);
                    commands.BindIndexBuffer(mesh.m_indexBuffer);
                    boundShadowGeometry = mesh.m_vertexBuffer;
                }
                if (submission.indirect)
                {
                    if (submission.commandCount > 1)
                        commands.DrawIndexedIndirectBatch(submission.indirect, submission.indirectOffset, submission.commandCount);
                    else commands.DrawIndexedIndirect(submission.indirect, submission.indirectOffset);
                }
                else
                    commands.DrawIndexedInstanced(submission.indexCount, submission.instances, submission.firstIndex);
            };
        };
        // Coverage depth executes first: VSM planning may read it (coverageDepthPlansShadows). It records in one chain
        // with the geometry job, whose draw and binding state it shares, and is given below once that state exists.
        const auto coverageDepthJob = depthPrepassActive ? std::optional(recording.Reserve()) : std::nullopt;
        // VSM receiver depth and planning record apart from the caster pages that consume them: the pages are the
        // longest shadow recording, and splitting there keeps every GPU scope inside one job.
        std::vector<std::size_t> shadowJobs;
        if (virtualShadowsActive)
            shadowJobs.push_back(recording.Add([&](rhi::ICommandContext &commands)
            {
                core::CpuScope recordScope("VSM planning recording", core::CpuCategory::Rendering);
                m_virtualShadows->RecordPlanning(commands, virtualShadowSubmitter(commands));
            }));
        shadowJobs.push_back(recording.Add([&](rhi::ICommandContext &commands)
        {
            if (virtualShadowsActive)
            {
                core::CpuScope recordScope("VSM page recording", core::CpuCategory::Rendering);
                m_virtualShadows->RecordPages(commands, virtualShadowSubmitter(commands));
                m_frameStats.virtualShadows = m_virtualShadows->GetStats();
            }
            if (cascadedShadowsActive)
            {
                if (m_staticShadowCachingEnabled && m_shadowLayers) m_shadowLayers->Observe(m_shadowDrawSignatures);
                const std::uint32_t cascadeCount = std::clamp(lighting.shadowCascadeCount, 1u, 4u);
                m_shadowVisibleInAnyCascade.assign(shadowDraws.size(), 0u);
                // Validate scene inputs once before repeating any per-cascade
                // visibility work. Include bounds and eligibility so previously
                // invisible casters can enter a cached cascade correctly.
                m_shadowDrawSignatures.resize(shadowDraws.size());
                std::uint64_t sceneSignature = 14695981039346656037ull;
                HashVctValue(sceneSignature, shadowDraws.size());
                for (std::size_t index = 0; index < shadowDraws.size(); ++index)
                {
                    const auto &draw = shadowDraws[index];
                    if (!draw.mesh || !draw.mesh->IsValid() || !CastsRealtimeDirectionalShadow(draw, lighting) || draw.surfaceType == 1 || draw.alphaMode == 2)
                        continue;
                    HashVctValue(sceneSignature, index);
                    HashVctValue(sceneSignature, m_shadowDrawSignatures[index]);
                    HashVctValue(sceneSignature, draw.shadowBoundsCenter);
                    HashVctValue(sceneSignature, draw.shadowBoundsRadius);
                }
                std::array<bool, 4> cascadeNeedsUpdate{};
                for (std::uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
                {
                    // Casters narrower than the cascade resolves would only add aliasing under the filter.
                    const float minimumCasterRadius = 0.5f * std::max(lighting.shadowCasterMinimumTexels, 0.0f) *
                                                      lighting.shadowCascadeMetrics[cascade].x;
                    auto inputSignature = sceneSignature;
                    HashVctValue(inputSignature, lighting.shadowMatrices[cascade]);
                    HashVctValue(inputSignature, m_shadowResolutions[cascade]);
                    HashVctValue(inputSignature, minimumCasterRadius);
                    if (m_shadowCacheValid[cascade] && m_shadowInputSignatures[cascade] == inputSignature)
                    {
                        ++m_frameStats.shadowCascadeCacheHits;
                        continue;
                    }
                    m_shadowInputSignatures[cascade] = inputSignature;
                    const ClipFrustum shadowFrustum(lighting.shadowMatrices[cascade]);
                    auto &indices = m_shadowCascadeDrawIndices[cascade];
                    indices.clear();
                    indices.reserve(shadowDraws.size());
                    for (std::size_t drawIndex = 0; drawIndex < shadowDraws.size(); ++drawIndex)
                    {
                        const auto &draw = shadowDraws[drawIndex];
                        if (!draw.mesh || !draw.mesh->IsValid() || !CastsRealtimeDirectionalShadow(draw, lighting) || draw.surfaceType == 1 || draw.alphaMode == 2 ||
                            !shadowFrustum.Intersects(draw))
                            continue;
                        if (draw.maxInstanceRadius >= 0.0f && draw.maxInstanceRadius < minimumCasterRadius)
                        {
                            ++m_frameStats.shadowCastersBelowTexelSize;
                            continue;
                        }
                        indices.push_back(drawIndex);
                    }
                    const auto signature = ShadowContentSignature(
                        lighting.shadowMatrices[cascade], m_shadowResolutions[cascade], m_shadowDrawSignatures, indices);
                    cascadeNeedsUpdate[cascade] = !m_shadowCacheValid[cascade] ||
                                                  m_shadowContentSignatures[cascade] != signature;
                    if (cascadeNeedsUpdate[cascade])
                    {
                        m_shadowContentSignatures[cascade] = signature;
                        ++m_frameStats.shadowCascadeUpdates;
                        for (const auto drawIndex : indices)
                            m_shadowVisibleInAnyCascade[drawIndex] = 1u;
                    }
                    else
                    {
                        ++m_frameStats.shadowCascadeCacheHits;
                    }
                }
                for (std::uint32_t cascade = cascadeCount; cascade < m_shadowCascadeDrawIndices.size(); ++cascade)
                    m_shadowCascadeDrawIndices[cascade].clear();
                const std::size_t shadowUploadCount = m_frameStats.shadowCascadeUpdates ? shadowDraws.size() : 0;
                if (m_shadowObjectBuffers.size() < shadowUploadCount) m_shadowObjectBuffers.resize(shadowUploadCount);
                std::vector<std::size_t> shadowInstanceBufferStarts(shadowUploadCount);
                // Instanced casters read persistent records (shared with the geometry pass) instead of 4 KiB of
                // matrices per 64-instance chunk in the per-frame uniform arena.
                std::vector<InstanceStorage::Range> shadowRecords(shadowUploadCount);
                std::vector<rhi::BufferHandle> shadowRecordRanges(shadowUploadCount); // each draw's first-record block
                // Casters share few materials (a foliage cell's thousands of draws, one), so each distinct material is
                // uploaded once: static ones as immutable cached records, animated or view-dependent ones into a
                // buffer this frame owns. A draw's material is its program and the leading lanes ShadowMaterial fills.
                m_shadowMaterials.assign(shadowUploadCount, {});
                struct ShadowMaterialIdentity
                {
                    std::array<glm::vec4, 5> lanes;
                    const ShaderGraphProgram *program;
                    FoliageWindParameters foliageWind;
                    bool operator==(const ShadowMaterialIdentity &) const = default;
                };
                std::unordered_map<std::size_t, std::vector<std::pair<ShadowMaterialIdentity, rhi::BufferHandle>>> shadowMaterialsByKey;
                std::size_t animatedShadowMaterials = 0;
                const auto shadowMaterial = [&](const BasicDraw &draw)
                {
                    const auto *program = draw.shaderGraphProgram.get();
                    auto material = ShadowMaterial(draw, program && program->usesViewDirection ? lighting.cameraPosition : glm::vec3(0.0f),
                                                   program && program->usesTime ? graphTime : 0.0f, m_foliageWind);
                    const ShadowMaterialIdentity identity{{material.alpha, material.color, material.factors, material.emission,
                                                           material.cameraTime}, program, material.foliageWind};
                    std::size_t key = 0x510e527fade682d1ull;
                    HashBatchValue(key, program);
                    for (const auto &lane : identity.lanes) HashBatchValue(key, lane);
                    for (const auto &lane : {identity.foliageWind.field, identity.foliageWind.timing,
                                             identity.foliageWind.response, identity.foliageWind.shape})
                        HashBatchValue(key, lane);
                    auto &bucket = shadowMaterialsByKey[key];
                    for (const auto &[known, handle] : bucket)
                        if (known == identity) return handle;
                    rhi::BufferHandle handle;
                    if ((program && (program->usesTime || program->usesViewDirection)) || material.foliageWind.Active())
                    {
                        if (animatedShadowMaterials == m_shadowMaterialBuffers.size())
                            m_shadowMaterialBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                                {sizeof(GraphShadowMaterial), rhi::BufferUsage::Uniform, "Shadow graph material"}));
                        handle = m_shadowMaterialBuffers[animatedShadowMaterials++].Get();
                        m_device->UpdateBuffer(handle, 0, Bytes(material));
                    }
                    else // Inside the shadow job: only the job's own cache (see m_shadowParameters).
                        handle = m_shadowParameters->Acquire(*m_device, Bytes(material), key);
                    bucket.emplace_back(identity, handle);
                    ++m_frameStats.shadowMaterialUploads;
                    return handle;
                };
                const bool batchOpaqueShadows = m_opaqueShadowBatchingEnabled && m_opaqueShadowPipeline && m_opaqueShadowBatches;
                std::size_t shadowInstanceBufferCursor = 0;
                for (std::size_t drawIndex = 0; drawIndex < shadowUploadCount; ++drawIndex)
                {
                    const auto &draw = shadowDraws[drawIndex];
                    if (m_shadowVisibleInAnyCascade[drawIndex] != 0u &&
                        !(batchOpaqueShadows && OpaqueShadowBatches::Eligible(draw)))
                    {
                        m_shadowMaterials[drawIndex] = shadowMaterial(draw);
                        if (drawIndex < shadowInstanceRecords.size() && shadowInstanceRecords[drawIndex])
                        {
                            shadowRecords[drawIndex] = shadowInstanceRecords[drawIndex];
                            shadowRecordRanges[drawIndex] = shadowInstanceRanges[drawIndex];
                        }
                        if (shadowRecords[drawIndex])
                        {
                            // Resident records: nothing to upload per chunk.
                        }
                        else if (draw.instanceModels && draw.instanceModels->size() > 1)
                        {
                            shadowInstanceBufferStarts[drawIndex] = shadowInstanceBufferCursor;
                            for (std::size_t first = 0; first < draw.instanceModels->size(); first += kMaxInstancesPerDraw)
                            {
                                if (shadowInstanceBufferCursor == m_shadowInstanceBuffers.size())
                                    m_shadowInstanceBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                                        {sizeof(BasicShadowInstanceParameters), rhi::BufferUsage::Uniform,
                                         "BasicRenderer shadow instances"}));
                                BasicShadowInstanceParameters parameters;
                                const auto count = std::min(kMaxInstancesPerDraw, draw.instanceModels->size() - first);
                                std::copy_n(draw.instanceModels->begin() + first, count, parameters.models.begin());
                                m_device->UpdateBuffer(m_shadowInstanceBuffers[shadowInstanceBufferCursor++].Get(), 0,
                                                       Bytes(parameters));
                                ++m_frameStats.shadowObjectUploads;
                            }
                        }
                        else
                        {
                            if (!m_shadowObjectBuffers[drawIndex])
                                m_shadowObjectBuffers[drawIndex] = rhi::Buffer(*m_device, m_device->CreateBuffer(
                                    {sizeof(BasicObjectParameters), rhi::BufferUsage::Uniform, "BasicRenderer shadow object"}));
                            m_device->UpdateBuffer(m_shadowObjectBuffers[drawIndex].Get(), 0,
                                                   Bytes(BasicObjectParameters{draw.model, draw.model}));
                            ++m_frameStats.shadowObjectUploads;
                        }
                    }
                }
                const auto submitShadowDraw = [&](std::size_t drawIndex, std::uint32_t cascade, rhi::BufferHandle camera)
                {
                    const auto &draw = shadowDraws[drawIndex];
                    const bool instanced = draw.instanceModels && draw.instanceModels->size() > 1;
                    const bool masked = draw.alphaMode == 1 && m_maskedShadowPipeline && m_maskedShadowInstancedPipeline;
                    commands.BindPipeline(masked
                        ? (instanced ? m_maskedShadowInstancedPipeline.Get() : m_maskedShadowPipeline.Get())
                        : (instanced ? m_shadowInstancedPipeline.Get() : m_shadowPipeline.Get()));
                    if (m_shadowFaceCullingEnabled &&
                        ShadowCasterClearOfNearPlane(lighting.shadowMatrices[cascade], draw.shadowBoundsCenter, draw.shadowBoundsRadius))
                        if (const auto cull = ShadowCasterCullMode(draw); cull != rhi::CullMode::None)
                        {
                            commands.SetCullMode(OrientShadowCull(cull, lighting.shadowMatrices[cascade]));
                            ++m_frameStats.shadowFaceCulledDraws;
                        }
                    commands.BindUniformBuffer(0, camera);
                    {
                        commands.BindUniformBuffer(8, m_shadowMaterials[drawIndex]);
                        commands.BindTexture(9, draw.baseColorTexture ? draw.baseColorTexture : m_fallbackTexture.Get(), m_fallbackSampler.Get());
                        commands.BindTexture(10,draw.normalTexture ? draw.normalTexture : m_fallbackNormalTexture.Get(),m_fallbackSampler.Get());
                        commands.BindTexture(11,draw.metallicTexture ? draw.metallicTexture : m_fallbackDataTexture.Get(),m_fallbackSampler.Get());
                        commands.BindTexture(12,draw.roughnessTexture ? draw.roughnessTexture : m_fallbackDataTexture.Get(),m_fallbackSampler.Get());
                        for(unsigned i=0;i<4;++i)commands.BindTexture(22+i,draw.graphTextures[i]?draw.graphTextures[i]:m_fallbackDataTexture.Get(),m_graphSamplers[draw.graphSamplers[i]&3].Get());
                    }
                    BindMeshBuffers(commands, *draw.mesh);
                    const std::uint32_t available = draw.firstIndex < draw.mesh->m_indexCount ? draw.mesh->m_indexCount - draw.firstIndex : 0;
                    const std::uint32_t count = (std::min)(draw.indexCount == 0 ? available : draw.indexCount, available);
                    if (count)
                    {
                        if (instanced && drawIndex < shadowRecords.size() && shadowRecords[drawIndex])
                        {
                            commands.BindStorageBuffer(InstanceRecordSlot, shadowRecords[drawIndex].buffer);
                            commands.BindUniformBuffer(InstanceStorageSlot, shadowRecordRanges[drawIndex]);
                            commands.BindUniformBuffer(17, shadowInstancePlaceholder);
                            if (drawIndex < shadowLodRuns.size() && !shadowLodRuns[drawIndex].empty())
                                for (const auto &run : shadowLodRuns[drawIndex])
                                {
                                    commands.DrawIndexedInstanced(run.indexCount, run.instanceCount, run.firstIndex, 0, run.firstInstance);
                                    ++m_frameStats.shadowDrawsByCascade[cascade];
                                    m_frameStats.shadowInstances += run.instanceCount;
                                }
                            else
                            {
                                commands.DrawIndexedInstanced(count, static_cast<std::uint32_t>(draw.instanceModels->size()), draw.firstIndex);
                                ++m_frameStats.shadowDrawsByCascade[cascade];
                                m_frameStats.shadowInstances += draw.instanceModels->size();
                            }
                        }
                        else if (instanced)
                        {
                            BindShadowStorageOff(commands);
                            std::size_t bufferIndex = shadowInstanceBufferStarts[drawIndex];
                            for (std::size_t first = 0; first < draw.instanceModels->size(); first += kMaxInstancesPerDraw)
                            {
                                const auto instanceCount = std::min(kMaxInstancesPerDraw, draw.instanceModels->size() - first);
                                commands.BindUniformBuffer(17, m_shadowInstanceBuffers[bufferIndex++].Get());
                                commands.DrawIndexedInstanced(count, static_cast<std::uint32_t>(instanceCount), draw.firstIndex);
                                ++m_frameStats.shadowDrawsByCascade[cascade];
                                m_frameStats.shadowInstances += instanceCount;
                            }
                        }
                        else
                        {
                            commands.BindUniformBuffer(16, m_shadowObjectBuffers[drawIndex].Get());
                            commands.DrawIndexed(count, draw.firstIndex);
                            ++m_frameStats.shadowDrawsByCascade[cascade];
                            ++m_frameStats.shadowInstances;
                        }
                    }
                };
                std::size_t opaqueInstanceBufferCursor = 0;
                for (std::uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
                {
                    if (!cascadeNeedsUpdate[cascade])
                        continue;
                    const auto scopeName = "RHI Shadow Cascade " + std::to_string(cascade);
                    commands.BeginGpuScope(scopeName);
                    m_device->UpdateBuffer(m_shadowCameraBuffers[cascade].Get(), 0, Bytes(lighting.shadowMatrices[cascade]));
                    rhi::RenderingInfo shadowInfo;
                    shadowInfo.colorAttachments = {m_shadowColorTargets[cascade].Get()};
                    shadowInfo.depthAttachment = m_shadowDepthTargets[cascade].Get();
                    shadowInfo.width = m_shadowResolutions[cascade];
                    shadowInfo.height = m_shadowResolutions[cascade];
                    shadowInfo.clearColorValue[0] = 1.0f;
                    shadowInfo.clearDepthValue = 1.0f;
                    const auto recordCasters = [&](std::span<const std::size_t> visible)
                    {
                        if (batchOpaqueShadows)
                        {
                            m_opaqueShadowBatches->Build(shadowDraws, visible);
                            for (const auto &batch : m_opaqueShadowBatches->batches)
                            {
                                const auto available = batch.firstIndex < batch.mesh->m_indexCount
                                    ? batch.mesh->m_indexCount - batch.firstIndex : 0u;
                                const auto count = std::min(batch.indexCount == 0 ? available : batch.indexCount, available);
                                if (count == 0) continue;
                                // Each cascade/batch owns a distinct buffer until submit.
                                // Later uploads must never overwrite earlier recorded draws.
                                if (opaqueInstanceBufferCursor == m_opaqueShadowInstanceBuffers.size())
                                    m_opaqueShadowInstanceBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                                        {sizeof(BasicShadowInstanceParameters), rhi::BufferUsage::Uniform, "Opaque shadow batch models"}));
                                const auto buffer = m_opaqueShadowInstanceBuffers[opaqueInstanceBufferCursor++].Get();
                                m_device->UpdateBuffer(buffer, 0, Bytes(batch.models));
                                const bool positionStream = m_positionStreamEnabled && m_opaqueShadowPositionPipeline &&
                                    batch.mesh->m_positionBuffer && batch.mesh->HasStaticGpuVertices();
                                commands.BindPipeline(positionStream ? m_opaqueShadowPositionPipeline.Get()
                                                                     : m_opaqueShadowPipeline.Get());
                                if (m_shadowFaceCullingEnabled && batch.cull != rhi::CullMode::None && batch.bounded &&
                                    ShadowCasterClearOfNearPlane(lighting.shadowMatrices[cascade],
                                                                 0.5f * (batch.boundsMin + batch.boundsMax),
                                                                 0.5f * glm::length(batch.boundsMax - batch.boundsMin)))
                                {
                                    commands.SetCullMode(OrientShadowCull(batch.cull, lighting.shadowMatrices[cascade]));
                                    ++m_frameStats.shadowFaceCulledDraws;
                                }
                                commands.BindUniformBuffer(0, m_shadowCameraBuffers[cascade].Get());
                                commands.BindUniformBuffer(17, buffer);
                                if (positionStream)
                                {
                                    commands.BindVertexBuffer(batch.mesh->m_positionBuffer);
                                    commands.BindIndexBuffer(batch.mesh->m_indexBuffer, rhi::Format::R32Uint,
                                                             std::size_t(batch.mesh->m_baseIndex) * sizeof(std::uint32_t));
                                    ++m_frameStats.positionStreamShadowDraws;
                                }
                                else
                                    BindMeshBuffers(commands, *batch.mesh);
                                commands.DrawIndexedInstanced(count, batch.count, batch.firstIndex);
                                ++m_frameStats.shadowDrawsByCascade[cascade];
                                m_frameStats.shadowInstances += batch.count;
                                ++m_frameStats.shadowObjectUploads;
                            }
                            for (const auto drawIndex : m_opaqueShadowBatches->fallback)
                                submitShadowDraw(drawIndex, cascade, m_shadowCameraBuffers[cascade].Get());
                        }
                        else
                            for (const auto drawIndex : visible)
                                submitShadowDraw(drawIndex, cascade, m_shadowCameraBuffers[cascade].Get());
                    };
                    std::uint64_t projectionSignature = 14695981039346656037ull;
                    HashVctValue(projectionSignature, lighting.shadowMatrices[cascade]);
                    HashVctValue(projectionSignature, m_shadowResolutions[cascade]);
                    const bool splitLayers = m_staticShadowCachingEnabled && m_shadowLayers && m_shadowDepthSeedPipeline &&
                        m_shadowLayers->CanAllocate(cascade, m_shadowResolutions[cascade]) &&
                        m_shadowLayers->Partition(cascade, projectionSignature, m_shadowCascadeDrawIndices[cascade]);
                    if (splitLayers)
                    {
                        auto &layer = m_shadowLayers->cascades[cascade];
                        const auto resolution = m_shadowResolutions[cascade];
                        if (layer.resolution != resolution || !layer.depth || !layer.color)
                        {
                            layer.color = rhi::Texture(*m_device, m_device->CreateTexture(
                                {resolution, resolution, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment, "Static shadow layer", true}));
                            layer.depth = rhi::Texture(*m_device, m_device->CreateTexture(
                                {resolution, resolution, rhi::Format::D32Float, rhi::TextureUsage::DepthStencilAttachment, "Static shadow layer depth", true}));
                            layer.resolution = resolution;
                            layer.valid = false;
                        }
                        const auto content = ShadowContentSignature(lighting.shadowMatrices[cascade], resolution,
                                                                     m_shadowDrawSignatures, layer.stationary);
                        if (!layer.valid || layer.content != content)
                        {
                            commands.BeginGpuScope(scopeName + " / Static layer rebuild");
                            auto staticInfo = shadowInfo;
                            staticInfo.colorAttachments = {layer.color.Get()};
                            staticInfo.depthAttachment = layer.depth.Get();
                            commands.BeginRendering(staticInfo);
                            recordCasters(layer.stationary);
                            commands.EndRendering();
                            commands.EndGpuScope();
                            layer.content = content;
                            layer.valid = true;
                        }
                        commands.BeginRendering(shadowInfo);
                        commands.BeginGpuScope(scopeName + " / Static depth seed");
                        commands.BindPipeline(m_shadowDepthSeedPipeline.Get());
                        commands.BindTexture(1, layer.depth.Get(), m_shadowSampler.Get());
                        commands.Draw(3);
                        commands.EndGpuScope();
                        recordCasters(layer.moving);
                        commands.EndRendering();
                    }
                    else
                    {
                        commands.BeginRendering(shadowInfo);
                        recordCasters(m_shadowCascadeDrawIndices[cascade]);
                        commands.EndRendering();
                    }
                    commands.EndGpuScope();
                    m_shadowCacheValid[cascade] = true;
                }
            }
            // A global key skips face culling for fully unchanged scenes. On a
            // miss, independently validate only the casters intersecting each face.
            std::uint64_t pointSignature = 14695981039346656037ull;
            std::array<ShadowFaceKey, PLUTO_LOCAL_SHADOW_FACES> pointFaceKeys{};
            std::array<bool, PLUTO_LOCAL_SHADOW_FACES> pointFaceUpdates{};
            std::vector<std::uint64_t> pointCasterSignatures(shadowDraws.size());
            const bool regionalPointClear = commands.SupportsDepthRegionClear() && commands.SupportsColorRegionClear();
            if (pointShadowCount > 0)
            {
                core::CpuScope cacheScope("Point shadow cache validation", core::CpuCategory::Rendering);
                HashVctValue(pointSignature, pointShadowCount);
                for (std::size_t index = 0; index < shadowDraws.size(); ++index)
                {
                    const auto &draw = shadowDraws[index];
                    if (!draw.mesh || !draw.mesh->IsValid() || !draw.castsShadow || draw.surfaceType == 1 || draw.alphaMode == 2) continue;
                    pointCasterSignatures[index] = PointShadowCasterSignature(draw, m_shadowDrawSignatures[index], lighting.cameraPosition, graphTime, m_foliageWind);
                    pointSignature += MixShadowMember(pointCasterSignatures[index]);
                }
                // Every frame, so casters that stop moving become stationary.
                if (!m_pointShadowLayers)
                    m_pointShadowLayers = std::make_unique<PointShadowLayers>();
                m_pointShadowLayers->Observe(pointCasterSignatures);
                for (std::size_t face = 0; face < PLUTO_LOCAL_SHADOW_FACES; ++face)
                    if (m_localShadowActive[face])
                    {
                        HashVctValue(pointSignature, face);
                        HashVctValue(pointSignature, m_localShadowMatrices[face]);
                        HashVctValue(pointSignature, m_localShadowRegions[face]);
                    }
                if (!m_pointShadowCacheValid || m_pointShadowSignature != pointSignature)
                {
                    for (std::size_t face = 0; face < PLUTO_LOCAL_SHADOW_FACES; ++face)
                    {
                        if (!m_localShadowActive[face]) continue;
                        auto &key = pointFaceKeys[face];
                        key = {14695981039346656037ull, 14695981039346656037ull, 14695981039346656037ull};
                        HashVctValue(key.projection, m_localShadowMatrices[face]);
                        // A face that moves in the atlas must redraw at its new place.
                        HashVctValue(key.projection, m_localShadowRegions[face]);
                        const ClipFrustum frustum(m_localShadowMatrices[face]);
                        auto &indices = m_pointShadowFaceDraws[face];
                        indices.clear();
                        for (std::size_t index = 0; index < shadowDraws.size(); ++index)
                        {
                            const auto &draw = shadowDraws[index];
                            if (!draw.mesh || !draw.mesh->IsValid() || !draw.castsShadow || draw.surfaceType == 1 ||
                                draw.alphaMode == 2 || !frustum.Intersects(draw)) continue;
                            indices.push_back(index);
                            std::uint64_t member = 14695981039346656037ull;
                            HashVctValue(member, draw.mesh);
                            HashVctValue(member, draw.firstIndex);
                            HashVctValue(member, draw.indexCount);
                            key.casters += MixShadowMember(member);
                            key.content += MixShadowMember(pointCasterSignatures[index]);
                        }
                        HashVctValue(key.casters, indices.size());
                        const auto reasons = m_pointShadowFaces[face].Invalidation(key);
                        pointFaceUpdates[face] = reasons != 0;
                        for (std::size_t reason = 0; reason < 4; ++reason)
                            if (reasons & (1u << reason)) ++m_frameStats.pointShadowInvalidations[reason];
                    }
                    if (!regionalPointClear && std::any_of(pointFaceUpdates.begin(), pointFaceUpdates.end(), [](bool dirty) { return dirty; }))
                        pointFaceUpdates = m_localShadowActive;
                }
                m_frameStats.pointShadowFaceUpdates = std::count(pointFaceUpdates.begin(), pointFaceUpdates.end(), true);
                m_frameStats.pointShadowFaceHits = pointShadowCount - m_frameStats.pointShadowFaceUpdates;
                if (m_frameStats.pointShadowFaceUpdates == 0) ++m_frameStats.pointShadowAtlasCacheHits;
            }
            if (m_frameStats.pointShadowFaceUpdates > 0)
            {
                core::CpuScope pointScope("Point shadow recording", core::CpuCategory::Rendering);
                commands.BeginGpuScope("RHI Point Shadows");
                ++m_frameStats.pointShadowAtlasUpdates;
                EnsurePointShadowAtlas();
                m_pointShadowResources.resize(shadowDraws.size());
                std::vector<bool> prepared(shadowDraws.size(), false);
                const auto faceRegion = [&](std::size_t face) { return m_localShadowRegions[face]; };
                const auto setFaceViewport = [&](std::size_t face)
                {
                    const auto region = faceRegion(face);
                    commands.SetViewport({static_cast<float>(region.x), static_cast<float>(region.y),
                                          static_cast<float>(region.width), static_cast<float>(region.height)});
                    commands.SetScissor(region);
                };
                const auto recordPointCasters = [&](std::size_t face, std::span<const std::size_t> drawIndices)
                {
                    setFaceViewport(face);
                    rhi::PipelineHandle boundPointPipeline;
                    const BasicMesh *boundPointMesh = nullptr;
                    std::array<rhi::TextureHandle, 8> boundPointTextures{};
                    std::array<rhi::SamplerHandle, 8> boundPointSamplers{};
                    const auto bindPointTexture = [&](std::size_t index, std::uint32_t slot,
                        rhi::TextureHandle texture, rhi::SamplerHandle sampler)
                    {
                        if (boundPointTextures[index] != texture || boundPointSamplers[index] != sampler)
                        {
                            commands.BindTexture(slot, texture, sampler);
                            boundPointTextures[index] = texture; boundPointSamplers[index] = sampler;
                        }
                    };
                    for (const auto drawIndex : drawIndices)
                    {
                        const auto &draw = shadowDraws[drawIndex];
                        const auto available =
                            draw.firstIndex < draw.mesh->m_indexCount ? draw.mesh->m_indexCount - draw.firstIndex : 0;
                        const auto count = std::min(draw.indexCount ? draw.indexCount : available, available);
                        if (!count)
                            continue;
                        const auto models = draw.instanceModels && !draw.instanceModels->empty()
                            ? std::span<const glm::mat4>(*draw.instanceModels) : std::span<const glm::mat4>(&draw.model, 1);
                        const bool masked = draw.alphaMode == 1 && m_maskedShadowPipeline;
                        // Several instances: one instanced draw per 64, not one draw each.
                        const bool instanced = models.size() > 1 &&
                            (masked ? static_cast<bool>(m_maskedShadowInstancedPipeline) : static_cast<bool>(m_shadowInstancedPipeline));
                        const auto pipeline = masked
                            ? (instanced ? m_maskedShadowInstancedPipeline.Get() : m_maskedShadowPipeline.Get())
                            : (instanced ? m_shadowInstancedPipeline.Get() : m_shadowPipeline.Get());
                        if (pipeline != boundPointPipeline)
                        {
                            commands.BindPipeline(pipeline);
                            commands.BindUniformBuffer(0, m_pointShadowCameras[face].Get());
                            if (instanced) BindShadowStorageOff(commands);
                            boundPointPipeline = pipeline;
                            boundPointMesh = nullptr; // A new pipeline rebinds vertex input.
                            boundPointTextures.fill({}); boundPointSamplers.fill({});
                        }
                        if (boundPointMesh != draw.mesh)
                        {
                            BindMeshBuffers(commands, *draw.mesh);
                            boundPointMesh = draw.mesh;
                        }
                        auto &resources = m_pointShadowResources[drawIndex];
                        if (!prepared[drawIndex])
                        {
                            prepared[drawIndex] = true;
                            const auto material = ShadowMaterial(draw,
                                draw.shaderGraphProgram && draw.shaderGraphProgram->usesViewDirection ? lighting.cameraPosition : glm::vec3(0),
                                draw.shaderGraphProgram && draw.shaderGraphProgram->usesTime ? graphTime : 0, m_foliageWind);
                            const auto bytes = Bytes(material);
                            if (!resources.material)
                                resources.material = rhi::Buffer(*m_device, m_device->CreateBuffer(
                                    {sizeof(material), rhi::BufferUsage::Uniform, "Point shadow material"}));
                            if (resources.materialBytes.size() != bytes.size() ||
                                std::memcmp(resources.materialBytes.data(), bytes.data(), bytes.size()) != 0)
                            {
                                m_device->UpdateBuffer(resources.material.Get(), 0, bytes);
                                resources.materialBytes.assign(bytes.begin(), bytes.end());
                                ++m_frameStats.pointShadowMaterialUploads;
                            }
                            const auto previousCount = resources.models.size();
                            if (instanced)
                            {
                                resources.objects.clear();
                                const auto chunks = (models.size() + kMaxInstancesPerDraw - 1) / kMaxInstancesPerDraw;
                                const bool resized = resources.instanceChunks.size() != chunks || previousCount != models.size();
                                resources.instanceChunks.resize(chunks);
                                for (std::size_t chunk = 0; chunk < chunks; ++chunk)
                                {
                                    const auto first = chunk * kMaxInstancesPerDraw;
                                    const auto chunkCount = std::min(kMaxInstancesPerDraw, models.size() - first);
                                    const bool newChunk = !resources.instanceChunks[chunk];
                                    if (newChunk)
                                        resources.instanceChunks[chunk] = rhi::Buffer(*m_device, m_device->CreateBuffer(
                                            {sizeof(BasicShadowInstanceParameters), rhi::BufferUsage::Uniform, "Point shadow instances"}));
                                    if (newChunk || resized ||
                                        !std::equal(models.begin() + first, models.begin() + first + chunkCount, resources.models.begin() + first))
                                    {
                                        BasicShadowInstanceParameters parameters;
                                        std::copy_n(models.begin() + first, chunkCount, parameters.models.begin());
                                        m_device->UpdateBuffer(resources.instanceChunks[chunk].Get(), 0, Bytes(parameters));
                                        ++m_frameStats.pointShadowObjectUploads;
                                    }
                                }
                                resources.models.assign(models.begin(), models.end());
                            }
                            else
                            {
                                resources.instanceChunks.clear();
                                resources.objects.resize(models.size());
                                resources.models.resize(models.size());
                                for (std::size_t model = 0; model < models.size(); ++model)
                                {
                                    const bool newObject = !resources.objects[model];
                                    if (newObject)
                                        resources.objects[model] = rhi::Buffer(*m_device, m_device->CreateBuffer(
                                            {sizeof(glm::mat4), rhi::BufferUsage::Uniform, "Point shadow object"}));
                                    if (newObject || model >= previousCount || resources.models[model] != models[model])
                                    {
                                        m_device->UpdateBuffer(resources.objects[model].Get(), 0, Bytes(models[model]));
                                        resources.models[model] = models[model];
                                        ++m_frameStats.pointShadowObjectUploads;
                                    }
                                }
                            }
                        }
                        commands.BindUniformBuffer(8, resources.material.Get());
                        bindPointTexture(0, 9, draw.baseColorTexture ? draw.baseColorTexture : m_fallbackTexture.Get(), m_fallbackSampler.Get());
                        bindPointTexture(1, 10, draw.normalTexture ? draw.normalTexture : m_fallbackNormalTexture.Get(), m_fallbackSampler.Get());
                        bindPointTexture(2, 11, draw.metallicTexture ? draw.metallicTexture : m_fallbackDataTexture.Get(), m_fallbackSampler.Get());
                        bindPointTexture(3, 12, draw.roughnessTexture ? draw.roughnessTexture : m_fallbackDataTexture.Get(), m_fallbackSampler.Get());
                        for (unsigned i = 0; i < 4; ++i)
                            bindPointTexture(4 + i, 22 + i, draw.graphTextures[i] ? draw.graphTextures[i] : m_fallbackDataTexture.Get(), m_graphSamplers[draw.graphSamplers[i] & 3].Get());
                        for (std::size_t chunk = 0; chunk < resources.instanceChunks.size(); ++chunk)
                        {
                            const auto chunkCount = std::min(kMaxInstancesPerDraw, models.size() - chunk * kMaxInstancesPerDraw);
                            commands.BindUniformBuffer(17, resources.instanceChunks[chunk].Get());
                            commands.DrawIndexedInstanced(count, static_cast<std::uint32_t>(chunkCount), draw.firstIndex);
                            ++m_frameStats.pointShadowDraws;
                        }
                        for (const auto &object : resources.objects)
                        {
                            commands.BindUniformBuffer(16, object.Get());
                            commands.DrawIndexed(count, draw.firstIndex);
                            ++m_frameStats.pointShadowDraws;
                        }
                    }
                };

                // A face whose stationary casters dominate keeps them in the static
                // atlas, redrawn only when they change, and redraws just its moving
                // casters over an exact copy. Needs per-face clears of both atlases.
                const bool canSplit = regionalPointClear && m_shadowDepthSeedPipeline && m_pointShadowLayers;
                std::array<bool, PLUTO_LOCAL_SHADOW_FACES> splitFaces{}, staticRebuilds{};
                std::array<ShadowFaceKey, PLUTO_LOCAL_SHADOW_FACES> staticKeys{};
                static thread_local std::array<std::vector<std::size_t>, PLUTO_LOCAL_SHADOW_FACES> stationaryCasters, movingCasters;
                for (std::size_t face = 0; face < PLUTO_LOCAL_SHADOW_FACES; ++face)
                {
                    if (!pointFaceUpdates[face]) continue;
                    if (!m_pointShadowCameras[face])
                        m_pointShadowCameras[face] = rhi::Buffer(
                            *m_device,
                            m_device->CreateBuffer({sizeof(glm::mat4), rhi::BufferUsage::Uniform, "Point shadow camera"}));
                    m_device->UpdateBuffer(m_pointShadowCameras[face].Get(), 0, Bytes(m_localShadowMatrices[face]));
                    if (!canSplit ||
                        !m_pointShadowLayers->Partition(m_pointShadowFaceDraws[face], stationaryCasters[face], movingCasters[face]))
                        continue;
                    splitFaces[face] = true;
                    auto &key = staticKeys[face];
                    key = {pointFaceKeys[face].projection, 14695981039346656037ull, 14695981039346656037ull};
                    for (const auto index : stationaryCasters[face])
                    {
                        std::uint64_t member = 14695981039346656037ull;
                        HashVctValue(member, shadowDraws[index].mesh);
                        HashVctValue(member, shadowDraws[index].firstIndex);
                        HashVctValue(member, shadowDraws[index].indexCount);
                        key.casters += MixShadowMember(member);
                        key.content += MixShadowMember(pointCasterSignatures[index]);
                    }
                    HashVctValue(key.casters, stationaryCasters[face].size());
                    staticRebuilds[face] = m_pointShadowLayers->faces[face].Invalidation(key) != 0;
                }
                if (std::any_of(staticRebuilds.begin(), staticRebuilds.end(), [](bool rebuild) { return rebuild; }))
                {
                    if (!m_pointShadowStaticColor || !m_pointShadowStaticDepth)
                    {
                        m_pointShadowStaticColor = rhi::Texture(*m_device, m_device->CreateTexture(
                            {PointShadowAtlasWidth(), PointShadowAtlasHeight(), rhi::Format::R32Float,
                             rhi::TextureUsage::ColorAttachment, "Point shadow static atlas", true}));
                        m_pointShadowStaticDepth = rhi::Texture(*m_device, m_device->CreateTexture(
                            {PointShadowAtlasWidth(), PointShadowAtlasHeight(), rhi::Format::D32Float,
                             rhi::TextureUsage::DepthStencilAttachment, "Point shadow static depth", true}));
                        m_pointShadowLayers->Invalidate();
                    }
                    commands.BeginGpuScope("RHI Point Shadows / Static layer");
                    rhi::RenderingInfo staticInfo;
                    staticInfo.colorAttachments = {m_pointShadowStaticColor.Get()};
                    staticInfo.depthAttachment = m_pointShadowStaticDepth.Get();
                    staticInfo.width = PointShadowAtlasWidth();
                    staticInfo.height = PointShadowAtlasHeight();
                    staticInfo.clearColor = staticInfo.clearDepth = false;
                    commands.BeginRendering(staticInfo);
                    for (std::size_t face = 0; face < PLUTO_LOCAL_SHADOW_FACES; ++face)
                    {
                        if (!staticRebuilds[face]) continue;
                        commands.ClearDepthRegion(faceRegion(face), 1.0f);
                        commands.ClearColorRegion(faceRegion(face), 0, {1, 1, 1, 1});
                        recordPointCasters(face, stationaryCasters[face]);
                        m_pointShadowLayers->faces[face].Publish(staticKeys[face]);
                        ++m_frameStats.pointShadowStaticFaceUpdates;
                    }
                    commands.EndRendering();
                    commands.EndGpuScope();
                }

                rhi::RenderingInfo info;
                info.colorAttachments = {m_pointShadowColor.Get()};
                info.depthAttachment = m_pointShadowDepth.Get();
                info.width = PointShadowAtlasWidth();
                info.height = PointShadowAtlasHeight();
                info.clearColorValue[0] = 1;
                info.clearDepthValue = 1;
                info.clearColor = info.clearDepth = !regionalPointClear;
                if (!regionalPointClear)
                    for (std::size_t face = 0; face < m_pointShadowFaces.size(); ++face)
                        if (!m_localShadowActive[face]) m_pointShadowFaces[face].Reset();
                commands.BeginRendering(info);
                for (std::size_t face = 0; face < PLUTO_LOCAL_SHADOW_FACES; ++face)
                {
                    if (!pointFaceUpdates[face]) continue;
                    if (regionalPointClear)
                    {
                        commands.ClearDepthRegion(faceRegion(face), 1.0f);
                        commands.ClearColorRegion(faceRegion(face), 0, {1, 1, 1, 1});
                    }
                    if (splitFaces[face])
                    {
                        // Exact texel copy of the stationary casters (same atlas layout).
                        setFaceViewport(face);
                        commands.BindPipeline(m_shadowDepthSeedPipeline.Get());
                        commands.BindTexture(1, m_pointShadowStaticDepth.Get(), m_shadowSampler.Get());
                        commands.Draw(3);
                        recordPointCasters(face, movingCasters[face]);
                    }
                    else
                        recordPointCasters(face, m_pointShadowFaceDraws[face]);
                    m_pointShadowFaces[face].Publish(pointFaceKeys[face]);
                }
                commands.EndRendering();
                commands.EndGpuScope();
            }
            if (pointShadowCount > 0)
            {
                m_pointShadowSignature = pointSignature;
                m_pointShadowCacheValid = true;
            }
        }));
        rhi::RenderingInfo renderingInfo;
        EnsureGeometryTargets(geometryLayout);
        renderingInfo.colorAttachments = {m_colorTarget.Get()};
        if (geometryLayout >= GeometryOutputLayout::Surface)
            renderingInfo.colorAttachments = {m_colorTarget.Get(), m_normalTarget.Get(), m_materialTarget.Get(),
                                              m_motionTarget.Get(), m_albedoTarget.Get()};
        else if (geometryLayout == GeometryOutputLayout::ColorMotion) renderingInfo.colorAttachments.push_back(m_motionTarget.Get());
        if (geometryLayout == GeometryOutputLayout::SurfaceIndirect) renderingInfo.colorAttachments.back() = m_indirectTarget.Get();
        else if (geometryLayout >= GeometryOutputLayout::SurfaceAllIndirect) renderingInfo.colorAttachments.push_back(m_indirectTarget.Get());
        if (geometryLayout >= GeometryOutputLayout::SurfaceReflections) renderingInfo.colorAttachments.push_back(m_environmentSpecularTarget.Get());
        if (geometryDebug) renderingInfo.colorAttachments.push_back(m_debugTarget.Get());
        renderingInfo.depthAttachment = m_depthTarget.Get();
        renderingInfo.width = m_width;
        renderingInfo.height = m_height;
        renderingInfo.clearColorValue[0] = 0.04f;
        renderingInfo.clearColorValue[1] = 0.06f;
        renderingInfo.clearColorValue[2] = 0.09f;
        renderingInfo.clearColorValues = {
            {0.04f, 0.06f, 0.09f, 1.0f}, // Scene color.
            {0.5f, 0.5f, 1.0f, 1.0f},    // Neutral encoded normal.
            {0.0f, 1.0f, 0.0f, 1.0f},    // Non-metallic, fully rough material.
            {0.0f, 0.0f, 0.0f, 1.0f},    // Signed, unbiased zero motion.
            {1.0f, 1.0f, 1.0f, 1.0f},    // Neutral receiver albedo.
            {0.0f, 0.0f, 0.0f, 0.0f},    // Indirect lighting.
            {0.0f, 0.0f, 0.0f, 0.0f},    // Environmental specular (replaceable by SSR).
            {0.0f, 0.0f, 1.0f, 1.0f},    // LOD, cascade, raw and filtered shadow visibility.
        };
        if (m_transparentBackground)
        {
            std::fill(std::begin(renderingInfo.clearColorValue), std::end(renderingInfo.clearColorValue), 0.0f);
            renderingInfo.clearColorValues[0] = {0, 0, 0, 0};
        }
        // VSM depth has simplified material coverage and is unjittered. Reuse
        // only when every receiver is a compatible opaque, single draw.
        const bool reuseReceiverDepth = virtualShadowsActive && temporalClipOffset == glm::vec4(0) &&
            std::ranges::all_of(draws, OcclusionCulling::SafeOccluder);
        bool occlusionActive = false;
        bool recordingDepth = false;
        // The GPU culling phases recordDraw draws GPU-binned instances of (bit p for phase p): the coverage depth draws
        // phase 0, then phase 1 once its culling has run; every other pass draws both.
        std::uint32_t gpuBinPhases = 3u;
        core::CpuScope geometryScope("Geometry", core::CpuCategory::Rendering);
        if (!geometryDebug) renderingInfo.clearColorValues.resize(geometryLayout == GeometryOutputLayout::SurfaceReflections ? 7u : 6u);
        if (geometryLayout == GeometryOutputLayout::SurfaceIndirect)
            renderingInfo.clearColorValues = {renderingInfo.clearColorValues[0],renderingInfo.clearColorValues[1],renderingInfo.clearColorValues[2],renderingInfo.clearColorValues[3],renderingInfo.clearColorValues[5]};
        else if (geometryLayout < GeometryOutputLayout::SurfaceIndirect) renderingInfo.clearColorValues.resize(5);
        if (geometryLayout == GeometryOutputLayout::ColorMotion) renderingInfo.clearColorValues = {renderingInfo.clearColorValues[0], renderingInfo.clearColorValues[3]};
        else if (geometryLayout == GeometryOutputLayout::Color) renderingInfo.clearColorValues.resize(1);
        const std::string geometryScopeName = automaticSweep
            ? std::string("RHI Geometry sweep / ") + GeometryDiagnosticName(geometryMode) : "RHI Geometry";
        if (!m_geometryParameters) m_geometryParameters = std::make_unique<PersistentParameterCache>();
        m_geometryParameters->BeginFrame();
        rhi::BufferHandle objectBuffer;
        BasicObjectParameters previousObjectParameters{};


        if (!m_materialPreparation) m_materialPreparation = std::make_unique<MaterialPreparationCache>();
        std::array<glm::vec4, 4> glassFog{};
        for (const auto &effect : postProcessEffects)
            if (effect.type == BasicPostProcessEffectType::VolumetricFog)
            {
                std::copy_n(effect.parameters.begin(), 4, glassFog.begin());
                glassFog[3].x = float(std::clamp(effect.quality, 1u, 64u));
                break;
            }
        TransparencyPassParameters transparencyPass;
        transparencyPass.inverseViewProjection = glm::inverse(occlusionProjection);
        for (const auto &effect : postProcessEffects)
            if (effect.type == BasicPostProcessEffectType::SSR)
            {
                transparencyPass.trace = effect.parameters[0];
                transparencyPass.options = {float(std::clamp(effect.quality, 8u, 128u)),
                    std::clamp(effect.parameters[1].w, 0.0f, 8.0f), effect.parameters[1].x,
                    m_device->UsesZeroToOneClipDepth() ? 1.0f : 0.0f};
                break;
            }
        m_materialPreparation->BeginFrame(m_width, m_height, glassFog);
        // Camera and probe/IBL bindings survive within a pass; material bindings
        // (geometryResourcesBound) are dropped by every opaque depth draw.
        bool frameResourcesBound = false;
        bool geometryResourcesBound = false;
        bool skyTextureBound = false;
        std::array<rhi::TextureHandle, 4> previousMaterialTextures{};
        std::array<rhi::TextureHandle, 4> previousGraphTextures{};
        std::array<rhi::SamplerHandle, 4> previousGraphSamplers{};
        rhi::TextureHandle previousEmissionTexture;
        std::array<rhi::TextureHandle, BasicSurfaceTextureCount> previousSurfaceTextures{};
        rhi::PipelineHandle boundDrawPipeline;
        const BasicMesh *boundDrawMesh = nullptr;
        rhi::BufferHandle drawCameraBuffer = m_cameraBuffer.Get();
        // Single objects read their constants from the frame's object stream through the instanced vertex input
        // (ObjectStream): one block bind per 64 draws instead of a descriptor rebind per draw.
        const bool objectStreaming = m_objectStreaming && commands.SupportsFirstInstance();
        if (objectStreaming)
        {
            if (!m_objectStream) m_objectStream = std::make_unique<GeometryObjectStream>();
            m_objectStream->BeginFrame();
        }
        GeometryObjectStream::Slot objectSlot;
        rhi::BufferHandle boundObjectBlock;
        // Instanced pipelines declare both instance paths (BasicLit.slang instanceObject); the path a draw does not use
        // reads placeholders: a zero object block for storage draws, storage switched off for streamed objects.
        constexpr std::size_t StreamedPlaceholderKey = 0x9e3779b97f4a7c15ull, StorageOffKey = 0xc2b2ae3d27d4eb4full;
        const auto streamedBlockPlaceholder = [&]
        {
            static const BasicInstanceObjectParameters zero{};
            return m_geometryParameters->Acquire(*m_device, Bytes(zero), StreamedPlaceholderKey);
        };
        const auto bindInstanceStorageOff = [&](rhi::ICommandContext &commands)
        {
            static const BasicInstanceDrawParameters off{};
            commands.BindUniformBuffer(InstanceStorageSlot, m_geometryParameters->Acquire(*m_device, Bytes(off), StorageOffKey));
            commands.BindStorageBuffer(InstanceRecordSlot, m_instanceStoragePlaceholder.Get());
            commands.BindStorageBuffer(InstanceIndexSlot, m_instanceStoragePlaceholder.Get());
        };
        rhi::BufferHandle boundMaterial;
        // GPU-binned batches a pass has drawn: every pass that records binned draws starts with beginBinnedPass.
        GpuInstanceBatchCursor gpuBatchCursor;
        const auto beginBinnedPass = [&]
        {
            gpuBatchCursor.Reset(m_gpuInstanceCulling && m_gpuInstanceCullingEnabled ? m_gpuInstanceCulling->BatchCount() : 0u);
        };
        bool recordingParticleBoundary = false;
        // Camera, light clusters, probes and reflection captures: bound once per pass.
        const auto bindFrameResources = [&](rhi::ICommandContext &commands)
        {
            commands.BindUniformBuffer(0, drawCameraBuffer);
            commands.BindStorageBuffer(LightClusterGrid::MasksSlot, m_lightClusters->Masks());
            commands.BindStorageBuffer(LightClusterGrid::RecordsSlot, m_lightClusters->Records());
            commands.BindTexture(31, lighting.diffuseProbeAtlas ? lighting.diffuseProbeAtlas : m_fallbackTexture.Get(), m_vctVolumeSampler.Get());
            commands.BindTexture(LtcTableSlot, m_ltcTable.Get(), m_screenSampler.Get());
            commands.BindTexture(LightProfileSlot, m_lightProfiles->Texture(m_fallbackTexture.Get()), m_screenSampler.Get());
            commands.BindTexture(LightCookieSlot, m_lightCookies->Texture(m_fallbackTexture.Get()), m_screenSampler.Get());
            for (std::size_t target = 0; target < DecalBufferSlots.size(); ++target)
                commands.BindTexture(DecalBufferSlots[target], m_decalBufferActive && m_decalBufferTargets[target]
                    ? m_decalBufferTargets[target].Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            commands.BindTexture(LightmapAtlasSlot, lighting.bakedLighting.active && lighting.bakedLighting.atlas
                ? lighting.bakedLighting.atlas : m_fallbackTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(SurfaceTerrainOcclusionSlot, m_terrainOcclusionTexture.Present()
                ? m_terrainOcclusionTexture.texture.Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            commands.BindTexture(SurfaceCanopyOcclusionSlot, m_canopyOcclusionTexture.Present()
                ? m_canopyOcclusionTexture.texture.Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            for (std::size_t i = 0; i < lighting.iblCaptures.size(); ++i)
                commands.BindTexture(27 + static_cast<unsigned>(i), lighting.iblCaptures[i].atlas ? lighting.iblCaptures[i].atlas : m_fallbackTexture.Get(), m_vctVolumeSampler.Get());
        };
        // Shadow receivers: bound by a pass's first shading draw.
        // The directional shadow maps and their parameters: what surfaces and the directional shadow mask pass read.
        const auto bindShadowMaps = [&](rhi::ICommandContext &commands)
        {
            for (std::uint32_t cascade = 0; cascade < m_shadowDepthTargets.size(); ++cascade)
                commands.BindTexture(13 + cascade, m_shadowDepthTargets[cascade]
                    ? m_shadowDepthTargets[cascade].Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            commands.BindUniformBuffer(1, receiverShadows ? receiverShadows.parameters : m_emptyVirtualShadowTable.Get());
            commands.BindTexture(19, receiverShadows ? receiverShadows.atlas : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            commands.BindTexture(20, receiverShadows ? receiverShadows.pageTable : m_emptyVirtualShadowPageTable.Get(), m_shadowSampler.Get());
        };
        // Everything shading draws read of shadows: the maps, point shadows and the screen-space masks.
        const auto bindShadowResources = [&](rhi::ICommandContext &commands)
        {
            bindShadowMaps(commands);
            commands.BindTexture(21, m_pointShadowColor ? m_pointShadowColor.Get() : m_fallbackDataTexture.Get(),
                                 m_shadowSampler.Get());
            commands.BindTexture(DirectionalShadowMask::MaskSlot, m_shadowMaskActive ? m_shadowMask->Mask() : m_fallbackDataTexture.Get(),
                                 m_shadowSampler.Get());
            commands.BindTexture(LightVisibilitySlot, lightVisibilityActive ? m_lightVisibility->Mask() : m_fallbackDataTexture.Get(),
                                 m_shadowSampler.Get());
        };
        const auto recordDraw = [&](rhi::ICommandContext &commands, const BasicDraw &draw, bool transparent, std::size_t historyIndex)
        {
            if (!draw.mesh || !draw.mesh->IsValid())
                return;
            const bool instanced = !transparent && draw.instanceModels && draw.instanceModels->size() > 1;
            // Detail grass draws its generated clumps through the instanced input (DetailGrassRenderer).
            const BasicDetailGrassDraw *grass = transparent ? nullptr : draw.detailGrass.get();
            if (grass && !m_detailGrass)
                return;
            // Impostor cards draw only through their instance bins, with their own vertex stages (GeometryPipeline).
            const BasicImpostor *impostor = draw.impostor.get();
            if (impostor && (!m_impostorShaders.Available() || !instanced || !draw.instanceLods))
                return;
            // A binned cluster out of the view or beyond its draw distance has nothing to draw (and no bins).
            if (instanced && IsBinnedInstanceDraw(draw) && !instanceView.ClusterVisible(draw))
                return;
            // GPU bins (GpuInstanceCulling). An earlier member of the draw's batch already drew them in this pass, and
            // bound nothing this draw needs afterwards: nothing is left to record.
            const auto *gpuBins = instanced && draw.instanceLods && m_gpuInstanceCulling && m_gpuInstanceCullingEnabled
                ? m_gpuInstanceCulling->Find(draw) : nullptr;
            if (gpuBins && gpuBatchCursor.Covered(*gpuBins))
                return;
            // Occlusion-culled indirect draws keep their own buffer: the GPU writes their arguments.
            const bool streamed = objectStreaming && !instanced && !transparent && !grass &&
                !(occlusionActive && !recordingDepth && !draw.outlinePass);
            const bool instancedInput = instanced || streamed || grass;
            const auto pipeline = transparent
                ? (recordingParticleBoundary
                    ? (draw.twoSided ? m_particleBoundaryTwoSidedPipeline.Get() : m_particleBoundaryPipeline.Get())
                    : TransparentPipeline(draw))
                : GeometryPipeline(draw, instancedInput, geometryLayout, recordingDepth,
                    depthPrepassActive && prepassEligible(draw) && !recordingDepth);
            if (boundDrawPipeline != pipeline)
            {
                commands.BindPipeline(pipeline);
                boundDrawPipeline = pipeline;
            }
            if (!frameResourcesBound)
            {
                frameResourcesBound = true;
                bindFrameResources(commands);
            }
            if (!instanced && !grass)
            {
                const bool singleInstance = draw.instanceModels && draw.instanceModels->size() == 1;
                const glm::mat4 &model = singleInstance ? draw.instanceModels->front() : draw.model;
                const glm::mat4 previousModel = singleInstance
                    ? (draw.previousInstanceModels && !draw.previousInstanceModels->empty()
                        ? draw.previousInstanceModels->front() : model)
                    : draw.previousModel.value_or(m_hasPreviousFrame && historyIndex < m_previousModels.size()
                        ? m_previousModels[historyIndex] : model);
                const BasicObjectParameters objectParameters{
                    model,
                    m_hasPreviousFrame ? previousModel : model,
                    glm::vec4(draw.normalizedLod, draw.outlinePass ? draw.outlineWidth : 0.0f, draw.probeDebug.x, draw.probeDebug.y),
                    draw.lightmap.Packed()};
                // Submeshes of one object share transforms and often LOD data.
                // Compare previous transforms too: motion vectors must retain
                // each draw's history even when current transforms match.
                const bool changed = std::memcmp(&previousObjectParameters, &objectParameters, sizeof(objectParameters)) != 0;
                if (streamed && (!objectSlot.block || changed))
                {
                    objectSlot = m_objectStream->Append(*m_device, objectParameters);
                    objectBuffer = {};
                    previousObjectParameters = objectParameters;
                }
                else if (!streamed && (!objectBuffer || changed))
                {
                    objectBuffer = objectParameters.model == objectParameters.previousModel
                        ? m_geometryParameters->Acquire(*m_device, Bytes(objectParameters))
                        : m_geometryParameters->AcquireTransient(*m_device, Bytes(objectParameters));
                    objectSlot = {};
                    previousObjectParameters = objectParameters;
                }
            }
            const auto depthResources = recordingDepth ? GeometryDepthResources(draw, instancedInput) : DepthResources::Full;
            const bool leanDepth = depthResources != DepthResources::Full;
            if (depthResources != DepthResources::Opaque)
            {
                const auto materialHandle = [&]() -> rhi::BufferHandle
                {
                    std::size_t key = draw.preparationRevision ? draw.preparedMaterialHash : BasicMaterialBatchHash(draw);
                    HashBatchValue(key, transparent);
                    // Swaying draws take this frame's wind constants; calm frames reuse the persistent block.
                    const bool windAnimated = m_foliageWind.Animates(draw.foliageWind);
                    HashBatchValue(key, windAnimated);
                    if (const auto cached = m_materialPreparation->Find(key, draw, transparent))
                    {
                        ++m_frameStats.materialPreparationHits;
                        ++m_geometryParameters->hits;
                        return cached;
                    }
                    BasicMaterialParameters materialParameters{
                        draw.baseColor, draw.uvScale, draw.metallic, draw.roughness,
                        draw.emission, draw.alphaCutoff, draw.alphaMode,
                        MaterialNormalMode(draw),
                        draw.metallicTexture ? 1u : 0u,
                        draw.roughnessTexture ? 1u : 0u,
                        draw.metallicChannel, draw.roughnessChannel,
                        draw.flipNormalY ? 1u : 0u, draw.twoSided ? 1u : 0u,
                        glm::vec4(glm::max(draw.subsurfaceColor, glm::vec3(0.0f)),
                                  std::clamp(draw.subsurface, 0.0f, 1.0f)),
                        glm::vec4(std::max(draw.subsurfaceRadius, 0.001f), 0.0f, 0.0f, 0.0f),
                        glm::vec4(float(draw.surfaceType), std::clamp(draw.transmission, 0.0f, 1.0f),
                                  std::clamp(draw.ior, 1.0f, 3.0f), std::max(draw.thickness, 0.0f)),
                        glm::vec4(glm::clamp(draw.attenuationColor, glm::vec3(0.0001f), glm::vec3(1.0f)),
                                  std::max(draw.attenuationDistance, 0.0001f)),
                        glm::vec4(1.0f / m_width, 1.0f / m_height,
                                  1.0f, 0.0f)};
                    materialParameters.emissionParameters = {draw.emissionTexture ? 1u : 0u, draw.emissionTexCoord == 1 ? 1u : 0u, draw.emissionChannelMask ? 1u : 0u, 0u};
                    materialParameters.emissionChannels = draw.emissionChannels;
                    materialParameters.surface = MakeBasicSurfaceParameters(draw);
                    if (draw.shaderGraphProgram)
                    {
                        materialParameters.shaderGraph = draw.shaderGraphProgram->data;
                        if (draw.shaderGraphProgram->usesTime)
                        {
                            materialParameters.shaderGraphFrame.x = graphTime;
                            materialParameters.shaderGraphFrame.y = m_hasPreviousFrame ? m_previousGraphTime : graphTime;
                        }
                        materialParameters.shaderGraphFrame.z = draw.shaderGraphProgram->requiresSceneTextures ? 1.0f : 0.0f;
                    }
                    if (transparent) materialParameters.glassFog = glassFog;
                    materialParameters.foliageWind = m_foliageWind.Parameters(draw.foliageWind);
                    const bool animated = (draw.shaderGraphProgram && draw.shaderGraphProgram->usesTime) || windAnimated;
                    const auto handle = animated
                        ? m_geometryParameters->AcquireTransient(*m_device, Bytes(materialParameters))
                        : m_materialPreparation->Insert(*m_device, key, draw, transparent, Bytes(materialParameters));
                    if (animated) m_materialPreparation->InsertTransient(key, draw, transparent, handle);
                    else ++m_geometryParameters->misses;
                    ++m_frameStats.materialPreparations;
                    return handle;
                }();
                if (!geometryResourcesBound || boundMaterial != materialHandle)
                    commands.BindUniformBuffer(8, materialHandle);
                boundMaterial = materialHandle;
                const std::array materialTextures{
                    draw.baseColorTexture ? draw.baseColorTexture : m_fallbackTexture.Get(),
                    draw.normalTexture ? draw.normalTexture : m_fallbackNormalTexture.Get(),
                    draw.metallicTexture ? draw.metallicTexture : m_fallbackDataTexture.Get(),
                    draw.roughnessTexture ? draw.roughnessTexture : m_fallbackDataTexture.Get()};
                for (std::uint32_t index = 0; index < (leanDepth ? 1u : materialTextures.size()); ++index)
                    if (!geometryResourcesBound || previousMaterialTextures[index] != materialTextures[index])
                        commands.BindTexture(9 + index, materialTextures[index], m_fallbackSampler.Get());
                if (!leanDepth)
                {
                    // Pass boundaries explicitly invalidate bindings; consecutive draws
                    // within either geometry or transparency can retain shared resources.
                    if (!geometryResourcesBound)
                        bindShadowResources(commands);
                    if (!geometryResourcesBound || !skyTextureBound)
                    {
                        commands.BindTexture(2, m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                        skyTextureBound = true;
                    }
                    for (unsigned i = 0; i < 4; ++i)
                    {
                        const auto texture = draw.graphTextures[i] ? draw.graphTextures[i] : m_fallbackDataTexture.Get();
                        const auto sampler = m_graphSamplers[draw.graphSamplers[i] & 3].Get();
                        if (!geometryResourcesBound || previousGraphTextures[i] != texture || previousGraphSamplers[i] != sampler)
                            commands.BindTexture(22 + i, texture, sampler);
                        previousGraphTextures[i] = texture;
                        previousGraphSamplers[i] = sampler;
                    }
                    const auto emissionTexture = draw.emissionTexture ? draw.emissionTexture : m_fallbackTexture.Get();
                    if (!geometryResourcesBound || previousEmissionTexture != emissionTexture)
                        commands.BindTexture(26, emissionTexture, m_fallbackSampler.Get());
                    previousEmissionTexture = emissionTexture;
                    for (std::size_t index = 0; index < BasicSurfaceTextureCount; ++index)
                    {
                        const auto texture = draw.surfaceTextures[index] ? draw.surfaceTextures[index] : m_fallbackDataTexture.Get();
                        if (!geometryResourcesBound || previousSurfaceTextures[index] != texture)
                            commands.BindTexture(SurfaceTextureSlot + static_cast<std::uint32_t>(index), texture,
                                                 m_fallbackSampler.Get());
                        previousSurfaceTextures[index] = texture;
                    }
                    if (const auto *terrain = draw.terrainLayers.get(); terrain && m_terrainShaders.Available())
                        BindTerrainLayers(commands, *terrain);
                }
                previousMaterialTextures = materialTextures;
                geometryResourcesBound = !leanDepth;
            }
            else
            {
                // The next alpha/graph draw must re-establish its material bindings.
                geometryResourcesBound = false;
            }
            if (grass)
            {
                // One indirect draw per LOD: the generation pass wrote each LOD's clump count, and its arguments carry
                // absolute first indices, so the index buffer binds at zero. The LOD's first clump and the layer's
                // shading ride in the instance block (BasicLitGrass.slang).
                commands.BindVertexBuffer(draw.mesh->m_vertexBuffer);
                commands.BindIndexBuffer(draw.mesh->m_indexBuffer, rhi::Format::R32Uint, 0);
                boundDrawMesh = nullptr;
                commands.BindStorageBuffer(DetailGrassInstanceSlot, grass->instances);
                // The instanced layout's other instance paths are declared too: keep them bound to valid buffers.
                commands.BindStorageBuffer(InstanceRecordSlot, m_instanceStoragePlaceholder.Get());
                commands.BindStorageBuffer(InstanceIndexSlot, m_instanceStoragePlaceholder.Get());
                commands.BindUniformBuffer(17, streamedBlockPlaceholder());
                boundObjectBlock = {};
                for (std::uint32_t lod = 0; lod < DetailGrassLodCount; ++lod)
                {
                    const BasicInstanceDrawParameters parameters{glm::uvec4(grass->firstInstance[lod], 0u, 0u, 0u), grass->shading};
                    std::size_t key = 0x2c1b3c6dull;
                    HashBatchValue(key, parameters.range.x);
                    for (int component = 0; component < 4; ++component) HashBatchValue(key, parameters.debugParameters[component]);
                    commands.BindUniformBuffer(InstanceStorageSlot, m_geometryParameters->Acquire(*m_device, Bytes(parameters), key));
                    commands.DrawIndexedIndirect(grass->arguments, grass->argumentOffset + std::size_t(lod) * 20u);
                    ++m_frameStats.geometryDraws;
                }
                return;
            }
            if (impostor)
            {
                // Cards have no vertex input: the card index buffer gives each corner its id.
                commands.BindIndexBuffer(m_impostorCardIndices.Get());
                boundDrawMesh = nullptr;
            }
            else if (boundDrawMesh != draw.mesh)
            {
                BindMeshBuffers(commands, *draw.mesh);
                boundDrawMesh = draw.mesh;
            }
            const std::uint32_t availableCount = draw.firstIndex < draw.mesh->m_indexCount
                                                     ? draw.mesh->m_indexCount - draw.firstIndex
                                                     : 0;
            const std::uint32_t requestedCount = draw.indexCount == 0 ? availableCount : draw.indexCount;
            const std::uint32_t drawCount = std::min(requestedCount, availableCount);
            if (drawCount != 0)
            {
                if (instanced)
                {
                    const bool hasPrevious = m_hasPreviousFrame && draw.previousInstanceModels &&
                                             draw.previousInstanceModels->size() == draw.instanceModels->size();
                    const auto records = m_instanceStorage->Find(draw.instanceModels.get(),
                                                                 hasPrevious ? draw.previousInstanceModels.get() : nullptr);
                    if (!records)
                        throw std::logic_error("Instanced draw recorded without prepared instance records");
                    commands.BindStorageBuffer(InstanceRecordSlot, records.buffer);
                    // The streamed-object block is declared too; any block of its size satisfies it.
                    commands.BindUniformBuffer(17, streamedBlockPlaceholder());
                    // Impostor cards take their layout here instead: bounds sphere, and frames per side in range.w.
                    const auto instanceDebug = impostor
                        ? glm::vec4(impostor->parameters.boundsCenter, impostor->parameters.boundsRadius)
                        : glm::vec4(draw.normalizedLod, draw.outlinePass ? draw.outlineWidth : 0.0f,
                                    draw.probeDebug.x, draw.probeDebug.y);
                    const std::uint32_t instanceLayout = impostor ? impostor->parameters.framesPerSide : 0u;
                    const auto *binned = !gpuBins && draw.instanceLods && m_instanceStorage->IndexBuffer()
                        ? m_instanceStorage->FindBins(draw.instanceModels.get(), draw.instanceLods.get()) : nullptr;
                    if (gpuBins)
                    {
                        // GPU bins (GpuInstanceCulling): the arguments hold absolute first indices, so the index buffer
                        // binds at zero; with first instances the slots go as indirect batches, else each finds its bin
                        // offset in the bin buffer's header (instanceRange.z = 2).
                        if (!impostor) commands.BindVertexBuffer(draw.mesh->m_vertexBuffer);
                        commands.BindIndexBuffer(impostor ? m_impostorCardIndices.Get() : draw.mesh->m_indexBuffer, rhi::Format::R32Uint, 0);
                        boundDrawMesh = nullptr;
                        commands.BindStorageBuffer(InstanceIndexSlot, m_gpuInstanceCulling->IndexBuffer());
                        const auto bind = [&](const glm::uvec4 &range)
                        {
                            const BasicInstanceDrawParameters parameters{range, instanceDebug};
                            std::size_t key = 0x2545f491u;
                            for (int component = 0; component < 4; ++component)
                            {
                                HashBatchValue(key, range[component]);
                                HashBatchValue(key, instanceDebug[component]);
                            }
                            commands.BindUniformBuffer(InstanceStorageSlot, m_geometryParameters->Acquire(*m_device, Bytes(parameters), key));
                        };
                        boundObjectBlock = {};
                        const auto arguments = m_gpuInstanceCulling->Arguments();
                        constexpr auto stride = GpuInstanceCulling::ArgumentStride;
                        // The phases this pass draws (gpuBinPhases), of those the frame binned.
                        const auto phases = m_gpuInstanceCulling->TwoPhase() ? GpuInstanceCulling::PhaseCount : 1u;
                        std::uint32_t firstPhase = phases, endPhase = 0;
                        for (std::uint32_t phase = 0; phase < phases; ++phase)
                            if ((gpuBinPhases & (1u << phase)) != 0)
                            {
                                firstPhase = std::min(firstPhase, phase);
                                endPhase = phase + 1;
                            }
                        if (firstPhase < endPhase && m_gpuInstanceCulling->UsesFirstInstance())
                        {
                            // With first instances: this draw's slots and those of the rest of its batch, per phase, as
                            // indirect batches. The later members bind the same state and so are recorded by this pass
                            // too; drawn here, they record nothing themselves (gpuBatchCursor).
                            bind({0u, 1u, 1u, instanceLayout});
                            const auto &batch = m_gpuInstanceCulling->GetBatch(*gpuBins);
                            const auto offset = gpuBins->firstSlot - batch.firstSlot;
                            const auto perPhase = batch.slotsPerPhase - offset;
                            const auto maxSlots = m_gpuInstanceCulling->MaxBatchSlots();
                            // A whole batch's consecutive phases are adjacent slots: they go as one call when it fits.
                            std::uint32_t rangeFirst = batch.PhaseSlot(firstPhase) + offset, rangeCount = 0;
                            for (std::uint32_t phase = firstPhase; phase < endPhase; ++phase)
                            {
                                const auto first = batch.PhaseSlot(phase) + offset;
                                if (rangeCount != 0 && (rangeFirst + rangeCount != first || rangeCount + perPhase > maxSlots))
                                {
                                    commands.DrawIndexedIndirectBatch(arguments, std::size_t(rangeFirst) * stride, rangeCount);
                                    rangeCount = 0;
                                }
                                if (rangeCount == 0) rangeFirst = first;
                                rangeCount += perPhase;
                            }
                            commands.DrawIndexedIndirectBatch(arguments, std::size_t(rangeFirst) * stride, rangeCount);
                            m_frameStats.geometryDraws += std::size_t(perPhase) * (endPhase - firstPhase);
                            gpuBatchCursor.Drew(*gpuBins);
                        }
                        else if (firstPhase < endPhase)
                        {
                            // Without first instances every draw is a batch of its own: one indirect draw per slot.
                            for (std::uint32_t phase = firstPhase; phase < endPhase; ++phase)
                                for (std::uint32_t lod = 0; lod < gpuBins->lodCount; ++lod)
                                {
                                    const auto slot = gpuBins->PhaseSlot(phase) + lod;
                                    bind({slot, 1u, 2u, instanceLayout});
                                    commands.DrawIndexedIndirect(arguments, std::size_t(slot) * stride);
                                }
                            m_frameStats.geometryDraws += std::size_t(gpuBins->lodCount) * (endPhase - firstPhase);
                        }
                    }
                    else if (binned)
                    {
                        // Per-instance LOD: one draw per LOD over that LOD's binned instances.
                        commands.BindStorageBuffer(InstanceIndexSlot, m_instanceStorage->IndexBuffer());
                        const auto &chain = *draw.instanceLods;
                        for (std::size_t lod = 0; lod < binned->bins.size(); ++lod)
                        {
                            const auto bin = binned->bins[lod];
                            const auto &range = chain.lods[lod];
                            // A card chain's range is in the card index buffer, not the mesh.
                            const std::uint32_t lodCount = impostor ? range.indexCount
                                : range.firstIndex < draw.mesh->m_indexCount
                                    ? std::min(range.indexCount, draw.mesh->m_indexCount - range.firstIndex) : 0u;
                            if (bin.count == 0 || lodCount == 0) continue;
                            // The instance index includes the first instance, so a bin's offset rides on the draw
                            // and its constants stay cached.
                            const BasicInstanceDrawParameters parameters{
                                glm::uvec4(0u, 1u, 1u, instanceLayout), instanceDebug};
                            std::size_t binKey = 0x51ed27f9u;
                            for (int component = 0; component < 4; ++component)
                                HashBatchValue(binKey, instanceDebug[component]);
                            HashBatchValue(binKey, instanceLayout);
                            commands.BindUniformBuffer(InstanceStorageSlot,
                                                       m_geometryParameters->Acquire(*m_device, Bytes(parameters), binKey));
                            boundObjectBlock = {};
                            commands.DrawIndexedInstanced(lodCount, bin.count, range.firstIndex, 0, bin.first);
                            ++m_frameStats.geometryDraws;
                            m_frameStats.geometryInstances += bin.count;
                            m_frameStats.geometryTriangles[draw.outlinePass ? 3 : transparent ? 2 : draw.alphaMode == 1 ? 1 : 0] +=
                                static_cast<std::uint64_t>(lodCount / 3) * bin.count;
                        }
                    }
                    else if (!impostor)
                    {
                    // The index-bin slot is declared by the pipeline: keep it bound to valid storage.
                    commands.BindStorageBuffer(InstanceIndexSlot, m_instanceStorage->IndexBuffer() ? m_instanceStorage->IndexBuffer()
                                                                                                    : m_instanceStoragePlaceholder.Get());
                    // Without a LOD chain the whole array is one draw; with one, each 64-instance chunk takes its LOD.
                    const std::size_t chunkSize = draw.instanceLods ? kMaxInstancesPerDraw : draw.instanceModels->size();
                    for (std::size_t first = 0; first < draw.instanceModels->size(); first += chunkSize)
                    {
                        const auto instanceCount = std::min(chunkSize, draw.instanceModels->size() - first);
                        std::uint32_t chunkFirstIndex = draw.firstIndex, chunkIndexCount = drawCount;
                        if (draw.instanceLods && !draw.instanceLods->lods.empty())
                        {
                            const auto lodIndex = InstanceChunkLod(*draw.instanceLods, *draw.instanceModels, first, instanceCount,
                                                                   lighting.cameraPosition, instanceView.lodProjection);
                            // A chunk all of whose instances another draw covers (an impostor's) is not drawn here.
                            if (lodIndex == draw.instanceLods->NotDrawn()) continue;
                            const auto &lod = draw.instanceLods->lods[lodIndex];
                            if (lod.firstIndex < draw.mesh->m_indexCount)
                            {
                                chunkFirstIndex = lod.firstIndex;
                                chunkIndexCount = std::min(lod.indexCount, draw.mesh->m_indexCount - lod.firstIndex);
                            }
                        }
                        const BasicInstanceDrawParameters parameters{
                            glm::uvec4(records.first + static_cast<std::uint32_t>(first), 1u, 0u, 0u),
                            glm::vec4(draw.normalizedLod, draw.outlinePass ? draw.outlineWidth : 0.0f, draw.probeDebug.x, draw.probeDebug.y)};
                        std::size_t instanceKey = 0;
                        HashBatchValue(instanceKey, records.buffer.index);
                        HashBatchValue(instanceKey, records.buffer.generation);
                        HashBatchValue(instanceKey, parameters.range.x);
                        HashBatchValue(instanceKey, parameters.debugParameters.x);
                        HashBatchValue(instanceKey, parameters.debugParameters.y);
                        HashBatchValue(instanceKey, parameters.debugParameters.z);
                        HashBatchValue(instanceKey, parameters.debugParameters.w);
                        commands.BindUniformBuffer(InstanceStorageSlot, m_geometryParameters->Acquire(*m_device, Bytes(parameters), instanceKey));
                        boundObjectBlock = {};
                        commands.DrawIndexedInstanced(chunkIndexCount, static_cast<std::uint32_t>(instanceCount), chunkFirstIndex);
                        ++m_frameStats.geometryDraws;
                        m_frameStats.geometryInstances += instanceCount;
                        m_frameStats.geometryTriangles[draw.outlinePass ? 3 : transparent ? 2 : draw.alphaMode == 1 ? 1 : 0] +=
                            static_cast<std::uint64_t>(chunkIndexCount / 3) * instanceCount;
                    }
                    }
                }
                else if (streamed)
                {
                    if (boundObjectBlock != objectSlot.block)
                    {
                        // Rebinding the object block follows every pass boundary and storage draw: switch storage off.
                        bindInstanceStorageOff(commands);
                        commands.BindUniformBuffer(17, objectSlot.block);
                        boundObjectBlock = objectSlot.block;
                    }
                    commands.DrawIndexedInstanced(drawCount, 1, draw.firstIndex, 0, objectSlot.index);
                    ++m_frameStats.geometryDraws;
                    ++m_frameStats.geometryInstances;
                    m_frameStats.geometryTriangles[draw.outlinePass ? 3 : draw.alphaMode == 1 ? 1 : 0] += drawCount / 3;
                }
                else
                {
                    commands.BindUniformBuffer(16, objectBuffer);
                    if (occlusionActive && !recordingDepth && !transparent && !draw.outlinePass)
                        commands.DrawIndexedIndirect(m_occlusion->Indirect(), static_cast<std::size_t>(&draw - draws.data()) * 20);
                    else
                        commands.DrawIndexed(drawCount, draw.firstIndex);
                    ++m_frameStats.geometryDraws;
                    ++m_frameStats.geometryInstances;
                    m_frameStats.geometryTriangles[draw.outlinePass ? 3 : transparent ? 2 : draw.alphaMode == 1 ? 1 : 0] += drawCount / 3;
                }
            }
        };
        // GPU-driven opaque draws keep the bound path's per-object values (motion history included) and the
        // pipeline state it would choose; Prepare decides which have bindless materials.
        if (m_gpuDriven)
        {
            core::CpuScope gpuDrivenScope("GPU-driven opaque preparation", core::CpuCategory::Rendering);
            std::vector<GpuDrivenOpaque::Source> sources;
            if (m_gpuDrivenOpaqueEnabled)
            {
                std::size_t history = 0;
                for (std::size_t index = 0; index < draws.size(); ++index)
                {
                    const auto &draw = draws[index];
                    if (!draw.mesh || !draw.mesh->IsValid())
                        continue;
                    const auto historyIndex = history++;
                    if (!GpuDrivenOpaque::Eligible(draw))
                        continue;
                    const bool singleInstance = draw.instanceModels && draw.instanceModels->size() == 1;
                    const glm::mat4 &model = singleInstance ? draw.instanceModels->front() : draw.model;
                    const glm::mat4 previousModel = singleInstance
                        ? (draw.previousInstanceModels && !draw.previousInstanceModels->empty()
                            ? draw.previousInstanceModels->front() : model)
                        : draw.previousModel.value_or(m_hasPreviousFrame && historyIndex < m_previousModels.size()
                            ? m_previousModels[historyIndex] : model);
                    sources.push_back({&draw, index, model, m_hasPreviousFrame ? previousModel : model,
                                       glm::vec4(draw.normalizedLod, 0.0f, draw.probeDebug.x, draw.probeDebug.y),
                                       BindlessGeometryPipeline(draw, geometryLayout,
                                                                depthPrepassActive && prepassEligible(draw)),
                                       draw.lightmap.Packed()});
                }
            }
            // Clusters are tested against GPU occlusion's hierarchy, so they split only when it culls.
            m_gpuDriven->Prepare(*m_device, sources, draws.size(),
                                 m_clusterCulling && m_occlusion && lighting.occlusionMode == OcclusionMode::Cull);
        }
        std::vector<BasicDraw> transparentDraws;
        if (coverageDepthJob)
        {
            recording.Set(*coverageDepthJob, [&](rhi::ICommandContext &commands)
            {
                commands.BeginGpuScope("RHI Geometry / Coverage depth");
                rhi::RenderingInfo depth;
                depth.depthAttachment = m_depthTarget.Get();
                depth.width = m_width; depth.height = m_height;
                depth.clearColor = false;
                commands.BeginRendering(depth);
                recordingDepth = true;
                beginBinnedPass();
                const bool secondPhase = m_gpuInstanceCulling && m_gpuInstanceCullingEnabled && m_gpuInstanceCulling->TwoPhase();
                gpuBinPhases = secondPhase ? 1u : 3u;
                for (std::size_t index = 0; index < draws.size(); ++index)
                    if (prepassEligible(draws[index])) recordDraw(commands, draws[index], false, index);
                if (m_detailGrass)
                    for (const auto &grass : m_detailGrass->Draws())
                        if (prepassEligible(grass)) recordDraw(commands, grass, false, m_previousModels.size());
                if (secondPhase)
                {
                    // Two-phase occlusion: a hierarchy of the depth so far, then the instances the previous frame's
                    // hierarchy hid and this one does not, drawn into the same depth before anything reads it.
                    commands.EndRendering();
                    m_occlusion->RecordIntermediateHierarchy(commands, m_depthTarget.Get());
                    m_gpuInstanceCulling->RecordPhase(commands, 1);
                    // The compute passes invalidate cached graphics bindings.
                    boundDrawPipeline = {};
                    boundDrawMesh = nullptr;
                    frameResourcesBound = false;
                    geometryResourcesBound = false;
                    skyTextureBound = false;
                    boundMaterial = {};
                    boundObjectBlock = {};
                    depth.clearDepth = false;
                    commands.BeginRendering(depth);
                    gpuBinPhases = 2u;
                    beginBinnedPass();
                    for (std::size_t index = 0; index < draws.size(); ++index)
                        if (prepassEligible(draws[index]) && draws[index].instanceLods && m_gpuInstanceCulling->Find(draws[index]))
                            recordDraw(commands, draws[index], false, index);
                }
                gpuBinPhases = 3u;
                recordingDepth = false;
                commands.EndRendering();
                commands.EndGpuScope();
                // Before shading, which reads the mask.
                if (lightVisibilityActive)
                    m_lightVisibility->Record(commands, MakeScreenSpaceView(m_width, m_height));
                m_frameStats.geometryDepthDraws = m_frameStats.geometryDraws;
                m_frameStats.geometryDraws = m_frameStats.geometryInstances = 0;
                m_frameStats.geometryTriangles = {};
            });
            renderingInfo.clearDepth = false;
        }
        const auto recordGeometry = [&](rhi::ICommandContext &commands)
        {
            commands.BeginGpuScope(geometryScopeName);
            // Transition shadow outputs before entering dynamic rendering.
            commands.BindPipeline(m_pipeline.Get());
            commands.BindTexture(2, m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            for (std::uint32_t cascade = 0; cascade < m_shadowDepthTargets.size(); ++cascade)
                commands.BindTexture(13 + cascade, m_shadowDepthTargets[cascade] ? m_shadowDepthTargets[cascade].Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            if (receiverShadows)
            {
                commands.BindTexture(19, receiverShadows.atlas, m_shadowSampler.Get());
                commands.BindTexture(20, receiverShadows.pageTable, m_shadowSampler.Get());
            }
            if (lightVisibilityActive)
                commands.BindTexture(LightVisibilitySlot, m_lightVisibility->Mask(), m_shadowSampler.Get());
            // The directional shadow once per pixel, now that the shadow maps and the coverage depth are complete.
            if (m_shadowMaskActive)
            {
                commands.BeginGpuScope("RHI Geometry / Directional shadow mask");
                m_shadowMask->Record(commands, m_surfaceFeatures, m_depthTarget.Get(), m_shadowSampler.Get(),
                    [&](rhi::ICommandContext &maskCommands)
                    {
                        maskCommands.BindUniformBuffer(0, drawCameraBuffer);
                        bindShadowMaps(maskCommands);
                    },
                    m_realtimeShadowRectangles ? std::optional<std::span<const rhi::Scissor>>(*m_realtimeShadowRectangles)
                                               : std::nullopt);
                commands.EndGpuScope();
                commands.BindTexture(DirectionalShadowMask::MaskSlot, m_shadowMask->Mask(), m_shadowSampler.Get());
            }
            // Decals into the decal buffer, over the complete coverage depth, before any surface shades.
            if (m_decalBufferActive)
            {
                commands.BeginGpuScope("RHI Geometry / Decal buffer");
                rhi::RenderingInfo decalInfo;
                decalInfo.colorAttachments = {m_decalBufferTargets[0].Get(), m_decalBufferTargets[1].Get(), m_decalBufferTargets[2].Get()};
                decalInfo.width = m_width;
                decalInfo.height = m_height;
                decalInfo.clearColorValues.assign(3, {0.0f, 0.0f, 0.0f, 0.0f});
                commands.BeginRendering(decalInfo);
                commands.BindPipeline(m_decalBufferPipeline.Get());
                commands.BindTexture(3, m_depthTarget.Get(), m_shadowSampler.Get());
                for (std::size_t index = 0; index < decals.size(); ++index)
                {
                    const auto bounds = DecalRasterBounds(m_decalViewProjection * glm::inverse(decals[index].parameters.inverseModel),
                        m_width, m_height, /*flipY=*/true);
                    if (!bounds.width || !bounds.height) continue;
                    commands.SetScissor(bounds);
                    commands.BindUniformBuffer(0, m_decalParameters[index].Get());
                    commands.BindTexture(5, decals[index].texture ? decals[index].texture : m_fallbackTexture.Get(), m_fallbackSampler.Get());
                    commands.BindTexture(6, decals[index].normalTexture ? decals[index].normalTexture : m_fallbackNormalTexture.Get(),
                                         m_fallbackSampler.Get());
                    commands.Draw(3);
                    ++m_frameStats.decalBufferDraws;
                }
                commands.SetScissor({0, 0, m_width, m_height});
                commands.EndRendering();
                commands.EndGpuScope();
                for (std::size_t target = 0; target < DecalBufferSlots.size(); ++target)
                    commands.BindTexture(DecalBufferSlots[target], m_decalBufferTargets[target].Get(), m_shadowSampler.Get());
            }
            // The legacy simplified occluder pass is two-sided. With material
            // culling it is only safe to use the exact coverage depth produced before.
            occlusionActive = (depthPrepassActive || !m_materialCulling) && m_occlusion && m_occlusion->Record(*m_device, commands, draws, occlusionProjection,
                m_width, m_height, lighting.occlusionMode, [&](const BasicDraw &draw)
                {
                    BindMeshBuffers(commands, *draw.mesh);
                    const auto available = draw.firstIndex < draw.mesh->m_indexCount ? draw.mesh->m_indexCount - draw.firstIndex : 0;
                    commands.DrawIndexed(std::min(draw.indexCount ? draw.indexCount : available, available), draw.firstIndex);
                }, depthPrepassActive ? m_depthTarget.Get() : reuseReceiverDepth ? m_virtualShadows->ReceiverDepth() : rhi::TextureHandle{});
            m_frameStats.occlusionActive = occlusionActive;
            if (occlusionActive)
            {
                m_frameStats.occlusion = m_occlusion->Stats();
                m_occlusionHierarchyRender = m_renderCount;
                m_occlusionHierarchyCamera = lighting.cameraPosition;
            }
            if (m_gpuDriven)
                m_gpuDriven->SetCompactionEnabled(m_indirectCountCompaction);
            if (m_gpuDriven)
                m_gpuDriven->RecordVisibility(*m_device, commands, occlusionActive ? m_occlusion->Indirect() : rhi::BufferHandle{},
                                              occlusionActive ? &m_occlusion->Hierarchy() : nullptr);
            // Compute/coverage passes invalidate all cached graphics bindings.
            boundDrawPipeline = {};
            boundDrawMesh = nullptr;
            frameResourcesBound = false;
            geometryResourcesBound = false;
            skyTextureBound = false;
            boundMaterial = {};
            boundObjectBlock = {};
            beginBinnedPass();
            commands.BeginRendering(renderingInfo);
            m_frameStats.geometryColorOutputs = static_cast<std::uint32_t>(renderingInfo.colorAttachments.size());
            std::size_t historyIndex = 0;
            commands.BeginGpuScope("RHI Geometry / Opaque and alpha-tested");
            if (m_gpuDriven && m_gpuDriven->FrameStats().draws != 0)
            {
                commands.BeginGpuScope("RHI Geometry / GPU-driven opaque");
                frameResourcesBound = true;
                bindFrameResources(commands);
                bindShadowResources(commands);
                commands.BindTexture(2, m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                skyTextureBound = true;
                // Standard surfaces read no graph textures, but the shared layout declares them.
                for (std::uint32_t slot = 22; slot < 26; ++slot)
                    commands.BindTexture(slot, m_fallbackDataTexture.Get(), m_graphSamplers[0].Get());
                m_gpuDriven->Draw(commands);
                const auto &gpuDriven = m_gpuDriven->FrameStats();
                m_frameStats.gpuDrivenDraws = gpuDriven.draws;
                m_frameStats.gpuDrivenBatches = gpuDriven.batches;
                m_frameStats.gpuDrivenMaterials = gpuDriven.materials;
                m_frameStats.gpuDrivenCountBatches = gpuDriven.countBatches;
                m_frameStats.gpuDrivenCommands = gpuDriven.commands;
                m_frameStats.gpuDrivenClusteredDraws = gpuDriven.clusteredDraws;
                m_frameStats.gpuDrivenClustersTested = gpuDriven.clusterTested;
                if (const auto visible = m_gpuDriven->LatestVisibleStats(); visible.valid)
                {
                    m_frameStats.gpuDrivenCompactedCommands = visible.commands;
                    m_frameStats.gpuDrivenVisibleCommands = visible.visible;
                    m_frameStats.gpuDrivenCompactionValid = true;
                }
                m_frameStats.geometryDraws += gpuDriven.draws;
                m_frameStats.geometryInstances += gpuDriven.draws;
                m_frameStats.geometryTriangles[0] += gpuDriven.triangles;
                // The next bound-path draw re-establishes its pipeline, geometry and material bindings.
                boundDrawPipeline = {};
                boundDrawMesh = nullptr;
                geometryResourcesBound = false;
                commands.EndGpuScope();
            }
            // At most eight additional query pairs; avoid per-draw queries exhausting
            // the backend timestamp pool or materially changing submission cost.
            const bool rangeTimings = geometryMode == GeometryDiagnosticMode::DrawRanges;
            const std::size_t rangeSize = std::max<std::size_t>(1, (draws.size() + 7) / 8);
            bool rangeScopeOpen = false;
            for (const auto &draw : draws)
            {
                const auto drawIndex = static_cast<std::size_t>(&draw - draws.data());
                if (rangeTimings && drawIndex % rangeSize == 0)
                {
                    if (rangeScopeOpen) commands.EndGpuScope();
                    commands.BeginGpuScope("RHI Geometry draws " + std::to_string(drawIndex) + "-" +
                        std::to_string(std::min(drawIndex + rangeSize, draws.size()) - 1));
                    rangeScopeOpen = true;
                }
                if (!draw.mesh || !draw.mesh->IsValid())
                    continue;
                if (draw.surfaceType == 1 || draw.alphaMode == 2)
                {
                    // BLEND textures can contain solid interior surfaces as well as
                    // cutouts. Resolve their near-opaque fragments with depth writes;
                    // the transparent shader draws only the remaining coverage.
                    // Refractive glass must stay entirely in the transparent pass.
                    if (draw.surfaceType == 0 && !(draw.shaderGraphProgram && draw.shaderGraphProgram->requiresSceneTextures))
                        recordDraw(commands, draw, false, historyIndex);
                    // Expand instances so each pane is sorted individually.
                    if (draw.instanceModels && !draw.instanceModels->empty())
                    {
                        for (const auto &model : *draw.instanceModels)
                        {
                            auto pane = draw;
                            pane.model = model;
                            pane.shadowBoundsRadius = -1.0f;
                            pane.instanceModels.reset();
                            transparentDraws.push_back(std::move(pane));
                        }
                    }
                    else
                        transparentDraws.push_back(draw);
                }
                else if (!(m_gpuDriven && m_gpuDriven->Handles(drawIndex)))
                    recordDraw(commands, draw, false, historyIndex);
                ++historyIndex;
            }
            if (rangeScopeOpen) commands.EndGpuScope();
            if (m_detailGrass && !m_detailGrass->Draws().empty())
            {
                commands.BeginGpuScope("RHI Geometry / Detail grass");
                for (const auto &grass : m_detailGrass->Draws())
                    recordDraw(commands, grass, false, m_previousModels.size());
                commands.EndGpuScope();
            }
            commands.EndGpuScope();
            commands.BeginGpuScope("RHI Geometry / Outlines");
            // Draw shells after all opaque surfaces so foreground geometry occludes them.
            historyIndex = 0;
            beginBinnedPass();
            for (const auto &draw : draws)
            {
                if (draw.outlineWidth > 0.0f && draw.alphaMode == 0 && draw.surfaceType == 0)
                {
                    auto shell = draw;
                    shell.outlinePass = true;
                    shell.baseColor = glm::vec4(draw.outlineColor, 1.0f);
                    recordDraw(commands, shell, false, historyIndex);
                }
                ++historyIndex;
            }
            commands.EndGpuScope();
            // Project each center once and sort small indices. Sorting whole draw
            // packets repeatedly copied shared ownership and recomputed view depths.
            std::vector<float> transparentDepths;
            std::vector<std::size_t> transparentOrder;
            transparentDepths.reserve(transparentDraws.size());
            transparentOrder.reserve(transparentDraws.size());
            for (const auto &draw : transparentDraws)
            {
                const auto center = draw.shadowBoundsRadius >= 0 ? draw.shadowBoundsCenter : glm::vec3(draw.model[3]);
                transparentDepths.push_back(-(lighting.view * glm::vec4(center, 1)).z);
                transparentOrder.push_back(transparentOrder.size());
            }
            std::stable_sort(transparentOrder.begin(), transparentOrder.end(), [&](auto a, auto b) {
                return transparentDepths[a] == transparentDepths[b]
                    ? transparentDraws[a].graphPassOrder < transparentDraws[b].graphPassOrder
                    : transparentDepths[a] > transparentDepths[b];
            });
            std::vector<BasicDraw> sortedTransparency;
            sortedTransparency.reserve(transparentDraws.size());
            for (const auto index : transparentOrder) sortedTransparency.push_back(std::move(transparentDraws[index]));
            transparentDraws.swap(sortedTransparency);
            commands.EndRendering();
            if (outlineLayerCount > 0)
            {
                commands.BeginGpuScope("RHI Geometry / Outline masks");
                const auto geometryDraws = m_frameStats.geometryDraws;
                const auto geometryInstances = m_frameStats.geometryInstances;
                const auto geometryTriangles = m_frameStats.geometryTriangles;
                boundDrawPipeline = {};
                boundDrawMesh = nullptr;
                frameResourcesBound = false;
                geometryResourcesBound = false;
                skyTextureBound = false;
                boundMaterial = {};
                boundObjectBlock = {};
                drawCameraBuffer = m_outlines->Camera();
                // Every surface type is drawn as coverage: glass and blended
                // materials are outlined by their shape, not their opacity.
                recordingDepth = true;
                for (std::size_t layer = 0; layer < outlineLayerCount; ++layer)
                {
                    rhi::RenderingInfo mask;
                    mask.depthAttachment = m_outlines->Mask(layer);
                    mask.width = m_width;
                    mask.height = m_height;
                    mask.clearColor = false;
                    commands.BeginRendering(mask);
                    beginBinnedPass();
                    for (const auto &draw : m_outlines->Draws(layer))
                        recordDraw(commands, draw, false, m_previousModels.size());
                    commands.EndRendering();
                }
                recordingDepth = false;
                drawCameraBuffer = m_cameraBuffer.Get();
                // The masks are presentation, not scene geometry.
                m_frameStats.geometryDraws = geometryDraws;
                m_frameStats.geometryInstances = geometryInstances;
                m_frameStats.geometryTriangles = geometryTriangles;
                commands.EndGpuScope();
            }
            commands.EndGpuScope();
        };
        const auto geometryJob = coverageDepthJob ? recording.AddAfter(*coverageDepthJob, recordGeometry)
                                                  : recording.Add(recordGeometry);
        // Created up front: shadows draw into it while geometry samples it.
        if (pointShadowCount > 0)
            EnsurePointShadowAtlas();
        const auto recordingStart = std::chrono::steady_clock::now();
        // Light clustering runs on async compute beside the scene's shadow and geometry work (inline without an
        // async queue); fragment shading waits for its masks.
        RenderGraph sceneGraph;
        const auto masks = m_lightClusters->Masks();
        if (m_lightClusters->Pending())
            sceneGraph.AddPass({"Light clusters", m_asyncComputeEnabled ? PassQueue::AsyncCompute : PassQueue::Graphics,
                                {{masks, rhi::BarrierAccess::ComputeShaderWrite}},
                                [&](rhi::ICommandContext &context)
                                {
                                    if (m_lightClusters->Record(context))
                                        ++m_frameStats.lightClusterUpdates;
                                }});
        // The local light records upload on the frame's own context, ahead of the geometry chains that read them: an
        // upload queued from frame preparation could land in a parallel recorder that runs after them.
        sceneGraph.AddPass({"Local light records", PassQueue::Graphics, {},
                            [&](rhi::ICommandContext &context)
                            {
                                if (m_lightClusters->UploadRecords(*m_device, std::as_bytes(std::span(m_localLightRecordScratch))))
                                    context.PipelineBarrier(rhi::BarrierAccess::TransferWrite, rhi::BarrierAccess::FragmentShaderRead);
                                // Cookies that took a layer this frame, drawn before any surface samples the atlas.
                                m_lightCookies->Record(context, m_fallbackSampler.Get());
                            }});
        sceneGraph.AddPass({"Shadows and geometry", PassQueue::Graphics,
                            {{masks, rhi::BarrierAccess::FragmentShaderRead}},
                            [&](rhi::ICommandContext &) { m_timingStats.parallelRecording = recording.Run(); }});
        const auto graphStats = sceneGraph.Execute(commands);
        m_frameStats.asyncComputeSections = graphStats.asyncSections;
        const auto recordingEnd = std::chrono::steady_clock::now();
        // CPU time each pass took to record (they overlap when recorded in parallel).
        // Instance preparation and binning run in that span but are reported on their own.
        m_timingStats.shadowRecordingMs = std::max(0.0f, elapsedMs(shadowRecordingStart, recordingStart) -
                                                         m_timingStats.instancePreparationMs - m_timingStats.instanceBinningMs);
        for (const auto job : shadowJobs)
            m_timingStats.shadowRecordingMs += recording.JobMilliseconds()[job];
        geometryScope.End();
        // The lighting terms the geometry pass left to the G-buffer (local lights, reflection captures), in one pass and
        // first: the probe resolve, decals and every later pass read the scene colour and the environment reflection
        // they complete. Local lights reach any eligible pixel; captures only the tiles where draws meet their boxes.
        m_frameStats.deferredCapturePixels = 0;
        if (m_deferredLocalLightsActive || m_deferredCapturesActive)
        {
            const std::uint32_t terms = (m_deferredLocalLightsActive ? DeferredLocalLightTerm : 0u) |
                                        (m_deferredCapturesActive ? DeferredCaptureTerm : 0u);
            ScreenRegion captureRegion;
            if (m_deferredCapturesActive)
            {
                captureRegion = DeferredCapturePixelRegion(draws, lighting.iblCaptures, viewProjection, m_width, m_height,
                                                           /*flipY=*/true);
                m_frameStats.deferredCapturePixels = captureRegion.PixelCount();
            }
            const ScreenRegion region = m_deferredLocalLightsActive ? ScreenRegion::Whole(m_width, m_height) : captureRegion;
            if (!region.Empty())
            {
                commands.BeginGpuScope("RHI Deferred Surface Lighting");
                m_deferredSurfaceLighting->Record(commands, terms, m_surfaceFeatures,
                    {.color = m_colorTarget.Get(), .depth = m_depthTarget.Get(), .normal = m_normalTarget.Get(),
                     .albedo = m_albedoTarget.Get(), .material = m_materialTarget.Get(),
                     .environmentSpecular = geometryLayout >= GeometryOutputLayout::SurfaceReflections
                         ? m_environmentSpecularTarget.Get() : rhi::TextureHandle{},
                     .pointSampler = m_shadowSampler.Get()},
                    region,
                    [&](rhi::ICommandContext &passCommands)
                    {
                        bindFrameResources(passCommands);
                        bindShadowResources(passCommands);
                    });
                commands.EndGpuScope();
            }
        }
        // Before decals, which relight from the composed surface colour.
        // With reflections, it returns the adjusted environment reflection later passes read.
        rhi::TextureHandle deferredEnvironmentSpecular;
        // Lightmapped surfaces defer at most the grid's reflection terms, and nothing when their lightmap holds sky
        // visibility: then a baked scene's resolve runs only around its unlightmapped draws. Detail grass is generated
        // here, with no draw bounds of its own: it needs the whole target.
        const ScreenRegion deferredProbeRegion = !deferProbeIrradiance ? ScreenRegion{}
            : m_frameStats.detailGrassFields > 0 ? ScreenRegion::Whole(m_width, m_height)
            : DeferredProbePixelRegion(draws, viewProjection, m_width, m_height,
                                       /*flipY=*/true,
                                       lighting.bakedLighting.active && lighting.bakedLighting.atlas &&
                                           (!deferProbeReflections || lighting.bakedLighting.HasSkyVisibility()));
        m_frameStats.deferredProbePixels = deferredProbeRegion.PixelCount();
        if (deferProbeIrradiance && !deferredProbeRegion.Empty())
            deferredEnvironmentSpecular = m_deferredProbeIrradiance->Record({
                .sceneParameters = m_cameraBuffer.Get(),
                .probeAtlas = lighting.diffuseProbeAtlas, .probeSampler = m_vctVolumeSampler.Get(), .screenSampler = m_screenSampler.Get(),
                .depth = m_depthTarget.Get(), .normal = m_normalTarget.Get(), .albedo = m_albedoTarget.Get(),
                .material = m_materialTarget.Get(), .indirect = m_indirectTarget.Get(), .color = m_colorTarget.Get(),
                .environmentSpecular = deferProbeReflections ? m_environmentSpecularTarget.Get() : rhi::TextureHandle{},
                .width = m_width, .height = m_height, .regions = deferredProbeRegion.rectangles,
                .inverseViewProjection = m_inverseViewProjection,
                .flipY = true, .zeroToOneDepth = m_device->UsesZeroToOneClipDepth()});
        // Temporal reconstruction reads motion for every pixel, including background.
        if (m_backgroundMotion && m_motionTarget && (upscalerFrame || taaEffect != postProcessEffects.end()))
            m_backgroundMotion->Record({
                .depth = m_depthTarget.Get(), .motion = m_motionTarget.Get(), .sampler = m_screenSampler.Get(),
                .width = m_width, .height = m_height, .view = lighting.view,
                .projection = currentMotionViewProjection * glm::inverse(lighting.view),
                .previousViewProjection = m_framePreviousViewProjection,
                .flipY = true});
        const auto geometryRecordingEnd = std::chrono::steady_clock::now();
        m_timingStats.geometryRecordingMs = recording.JobMilliseconds()[geometryJob] + elapsedMs(recordingEnd, geometryRecordingEnd) +
            (coverageDepthJob ? recording.JobMilliseconds()[*coverageDepthJob] : 0.0f);

        m_outputColor = m_colorTarget.Get();
        core::CpuScope postScope("Post processing", core::CpuCategory::Rendering);
        if (!decals.empty() && !m_decalBufferActive && m_decalPipeline && m_decalSnapshotPipeline)
        {
            ScopedGpuTiming timing(commands, "RHI Decals");
            const auto decalViewProjection = m_decalViewProjection;
            if (!m_decalColorSnapshot || m_decalSnapshotSize.width != m_width || m_decalSnapshotSize.height != m_height)
            {
                m_decalColorSnapshot = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_width, m_height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment, "Decal color snapshot", true}));
                m_decalAlbedoSnapshot = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_width, m_height, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment, "Decal albedo snapshot", true}));
                m_decalSnapshotSize = {m_width, m_height};
            }
            rhi::RenderingInfo snapshot;
            snapshot.colorAttachments = {m_decalColorSnapshot.Get(), m_decalAlbedoSnapshot.Get()};
            snapshot.width = m_width; snapshot.height = m_height;
            commands.BeginRendering(snapshot);
            commands.BindPipeline(m_decalSnapshotPipeline.Get());
            commands.BindTexture(1, m_colorTarget.Get(), m_screenSampler.Get());
            commands.BindTexture(2, m_albedoTarget.Get(), m_screenSampler.Get());
            commands.Draw(3); commands.EndRendering();
            rhi::RenderingInfo surface;
            surface.colorAttachments = {m_colorTarget.Get(), m_albedoTarget.Get()};
            surface.width = m_width; surface.height = m_height;
            surface.clearColor = surface.clearDepth = false;
            commands.BeginRendering(surface);
            commands.BindPipeline(m_decalPipeline.Get());
            commands.BindTexture(1, m_decalColorSnapshot.Get(), m_screenSampler.Get());
            commands.BindTexture(2, m_decalAlbedoSnapshot.Get(), m_screenSampler.Get());
            commands.BindTexture(3, m_depthTarget.Get(), m_shadowSampler.Get());
            commands.BindTexture(4, m_normalTarget.Get(), m_screenSampler.Get());
            for (std::size_t index = 0; index < decals.size(); ++index)
            {
                const auto bounds = DecalRasterBounds(decalViewProjection * glm::inverse(decals[index].parameters.inverseModel),
                    m_width, m_height, /*flipY=*/true);
                // The composite fallback only paints colour.
                if (!bounds.width || !bounds.height ||
                    (std::uint32_t(decals[index].parameters.surface.w) & PLUTO_DECAL_AFFECTS_ALBEDO) == 0u)
                    continue;
                commands.SetScissor(bounds);
                commands.BindUniformBuffer(0, m_decalParameters[index].Get());
                commands.BindTexture(5, decals[index].texture ? decals[index].texture : m_fallbackTexture.Get(), m_fallbackSampler.Get());
                commands.Draw(3);
            }
            commands.SetScissor({0, 0, m_width, m_height});
            commands.EndRendering();
        }
        const auto postProcessRecordingStart = std::chrono::steady_clock::now();
        commands.BeginGpuScope("RHI Post Process");
        m_postProcessBufferCursor = 0;
        m_oceanBufferCursor = 0;
        m_fogMediaBufferCursor = 0;
        m_fogDdgiBufferCursor = 0;
        m_frameFogMediaBuffer = {};
        m_frameFogScattering = {};
        m_frameFogScatteringLayout = {};
        m_postProcessWidth = m_width;
        m_postProcessHeight = m_height;
        std::size_t targetIndex = 0;
        rhi::TextureHandle oceanVolumeDepth{};
        const bool needsOceanVolumeDepth = std::any_of(postProcessEffects.begin(), postProcessEffects.end(), [](const auto &effect)
            { return effect.type == BasicPostProcessEffectType::VolumetricFog ||
                     effect.type == BasicPostProcessEffectType::VolumetricCloud; });
        // Reverse-depth intervals partition smoke at the rasterized surface,
        // including large/angled panes whose center is at a different depth.
        const bool hasParticleTransparency = !transparentDraws.empty() && std::ranges::any_of(particles,
            [](const auto &draw) { return !draw.vertices.empty() || !draw.instances.empty(); });
        rhi::TextureHandle particleLowerDepth, particleUpperDepth;
        std::size_t particleBoundaryIndex = 0;
        if (hasParticleTransparency)
        {
            if (!m_particleBoundaryPipeline)
                throw std::runtime_error("Smoke/glass composition requires particle boundary shader artifacts");
            if (!m_particleTransparencyDepth[0])
                for (auto &texture : m_particleTransparencyDepth)
                    texture = rhi::Texture(*m_device, m_device->CreateTexture(
                        {m_width, m_height, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                         "Particle transparency boundary", true}));
            particleLowerDepth = m_particleTransparencyDepth[0].Get();
            rhi::RenderingInfo clear;
            clear.colorAttachments = {particleLowerDepth};
            clear.width = m_width; clear.height = m_height;
            clear.clearDepth = false;
            commands.BeginRendering(clear);
            commands.EndRendering();
        }
        bool particlesPending = std::ranges::any_of(particles, [](const auto &draw)
            { return !draw.vertices.empty() || !draw.instances.empty(); });
        bool particlesPrepared = false;
        const auto renderParticles = [&](bool finalInterval, const rhi::Scissor *region = nullptr) {
            if (!particlesPending || !m_particlePipeline || (region && (region->width == 0 || region->height == 0)))
                return;
            if (!particlesPrepared)
            {
                particlesPrepared = true;
                // Particles sample scene depth while depth-testing against the attachment, so they read a copy. Only
                // depth: the glass depth snapshot writes it alone, where the combined snapshot's colour went unread.
                // Recreate on resize; depth is sampled independently from the depth attachment.
                if (!m_particleDepthCopy || m_particleDepthSize.width != m_width || m_particleDepthSize.height != m_height)
                {
                    m_particleDepthCopy =
                        rhi::Texture(*m_device, m_device->CreateTexture({m_width, m_height, rhi::Format::R32Float,
                                                                         rhi::TextureUsage::ColorAttachment,
                                                                         "Particle scene depth", true}));
                    m_particleDepthSize = {m_width, m_height};
                }
                rhi::RenderingInfo copy;
                copy.width = m_width;
                copy.height = m_height;
                if (m_glassDepthCopyPipeline)
                {
                    copy.colorAttachments = {m_particleDepthCopy.Get()};
                    commands.BeginRendering(copy);
                    commands.BindPipeline(m_glassDepthCopyPipeline.Get());
                }
                else
                {
                    auto &snapshot = AcquirePostProcessTarget(targetIndex++, m_width, m_height);
                    copy.colorAttachments = {snapshot.Get(), m_particleDepthCopy.Get()};
                    commands.BeginRendering(copy);
                    commands.BindPipeline(m_glassSceneCopyPipeline.Get());
                    commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                }
                commands.BindTexture(2, m_depthTarget.Get(), m_shadowSampler.Get());
                commands.Draw(3);
                commands.EndRendering();
                // Storage uploads are recorded transfer commands on Vulkan and
                // must finish before opening the rendering scope.
                for (std::size_t index = 0; index < particles.size(); ++index)
                {
                    const auto &draw = particles[index];
                    const bool instanced = !draw.instances.empty();
                    if (draw.vertices.empty() && !instanced)
                        continue;
                    if (instanced && !m_particleInstancedPipeline)
                        throw std::runtime_error("Instanced particles require the ParticlesInstanced shader artifact");
                    while (m_particleVertices.size() <= index)
                    {
                        m_particleVertices.emplace_back();
                        m_particleVertexCapacities.push_back(0);
                        m_particleInstances.emplace_back();
                        m_particleInstanceCapacities.push_back(0);
                        m_particleParameters.emplace_back(
                            *m_device, m_device->CreateBuffer({sizeof(BasicParticleParameters), rhi::BufferUsage::Uniform,
                                                               "Particle parameters"}));
                    }
                    const auto size = instanced ? draw.instances.size() * sizeof(BasicParticleInstance)
                                                : draw.vertices.size() * sizeof(BasicParticleVertex);
                    auto &capacity = instanced ? m_particleInstanceCapacities[index] : m_particleVertexCapacities[index];
                    auto &buffer = instanced ? m_particleInstances[index] : m_particleVertices[index];
                    if (capacity < size)
                    {
                        // Geometric growth avoids repeated reallocations while emitters fill.
                        capacity = std::max(size, capacity + capacity / 2);
                        buffer = rhi::Buffer(*m_device, m_device->CreateBuffer({capacity,
                            instanced ? rhi::BufferUsage::Storage : rhi::BufferUsage::Vertex, "Particle data"}));
                    }
                    const auto *data = instanced ? reinterpret_cast<const std::byte *>(draw.instances.data())
                                                 : reinterpret_cast<const std::byte *>(draw.vertices.data());
                    m_device->UpdateBuffer(buffer.Get(), 0, {data, size});
                    auto parameters = draw.parameters;
                    parameters.values[23] = {1.0f / m_width, 1.0f / m_height,
                                             1.0f, hasParticleTransparency ? 1.0f : 0.0f};
                    // Particles composite after the fog pass, so each applies
                    // the camera-to-particle fog that the background already has.
                    std::copy(glassFog.begin(), glassFog.end(), parameters.values.begin() + 24);
                    // Terrain sun occlusion beyond the shadow maps for scattering particles, as fog reads it.
                    const auto &terrainGrid = m_terrainOcclusionTexture.grid;
                    parameters.values[29] = m_terrainOcclusionTexture.Present()
                        ? glm::vec4(terrainGrid.origin.x, terrainGrid.origin.y, terrainGrid.extent, 0.0f)
                        : glm::vec4(0.0f);
                    m_device->UpdateBuffer(m_particleParameters[index].Get(), 0, Bytes(parameters));
                }
            }
            rhi::RenderingInfo info;
            info.colorAttachments = {m_outputColor};
            info.depthAttachment = m_depthTarget.Get();
            info.width = m_width; info.height = m_height;
            info.clearColor = info.clearDepth = false;
            commands.BeginRendering(info);
            if (region) commands.SetScissor(*region);
            for (std::size_t index = 0; index < particles.size(); ++index)
            {
                const auto &draw = particles[index];
                const bool instanced = !draw.instances.empty();
                if (!instanced && draw.vertices.empty())
                    continue;
                const auto &buffer = instanced ? m_particleInstances[index] : m_particleVertices[index];
                commands.BindPipeline(instanced ? m_particleInstancedPipeline.Get() : m_particlePipeline.Get());
                commands.BindUniformBuffer(0, m_particleParameters[index].Get());
                commands.BindUniformBuffer(PLUTO_FOG_MEDIA_SLOT, FrameFogMediaBuffer());
                BindSunShadowResources(commands, receiverShadows);
                BindSunOcclusionMaps(commands);
                commands.BindTexture(1, draw.texture ? draw.texture : m_fallbackTexture.Get(), m_fallbackSampler.Get());
                commands.BindTexture(2, m_particleDepthCopy.Get(), m_shadowSampler.Get());
                commands.BindTexture(4, particleLowerDepth ? particleLowerDepth : m_fallbackTexture.Get(), m_shadowSampler.Get());
                commands.BindTexture(5, !finalInterval && particleUpperDepth ? particleUpperDepth : m_fallbackTexture.Get(), m_shadowSampler.Get());
                if (instanced)
                {
                    commands.BindStorageBuffer(3, buffer.Get());
                    commands.BindIndexBuffer(m_particleQuadIndices.Get());
                    commands.DrawIndexedInstanced(6, static_cast<std::uint32_t>(draw.instances.size()));
                }
                else
                {
                    commands.BindVertexBuffer(buffer.Get());
                    commands.Draw(static_cast<std::uint32_t>(draw.vertices.size()));
                }
            }
            commands.EndRendering();
            if (finalInterval) particlesPending = false;
        };
        bool transparencyPending = !transparentDraws.empty();
        const auto renderTransparency = [&]()
        {
            if (!transparencyPending)
                return;
            transparencyPending = false;
            core::CpuScope transparencyScope("Transparency", core::CpuCategory::Rendering);
            ScopedGpuTiming transparencyTiming(commands, "RHI Transparency");
            if (!TransparencyAvailable() || !m_glassSceneCopyPipeline || !m_glassColorCopyPipeline || !m_glassDepthCopyPipeline)
                throw std::runtime_error("Transparent RHI materials require the Glass shader artifacts");
            if (!m_transparencyPassBuffer)
                m_transparencyPassBuffer = rhi::Buffer(*m_device, m_device->CreateBuffer(
                    {sizeof(TransparencyPassParameters), rhi::BufferUsage::Uniform, "Transparency pass parameters"}));
            // The fog's scattering volume, which the fog pass integrated for these surfaces (they march without it).
            const bool fogScattering = m_frameFogScattering && m_frameFogScatteringLayout.Present();
            transparencyPass.fogScatteringLanes = fogScattering ? m_frameFogScatteringLayout.Lanes() : glm::vec4(0.0f);
            m_frameStats.fogScatteringVolume = fogScattering;
            m_device->UpdateBuffer(m_transparencyPassBuffer.Get(), 0, Bytes(transparencyPass));
            // What every pipeline sharing the transparent layout reads the same for each pane: these parameters, the
            // view's fog media (FogMedia.slang) and the fog's scattering volume, both for the camera-to-pane fog.
            const auto bindTransparencyPassResources = [&]
            {
                commands.BindUniformBuffer(3, m_transparencyPassBuffer.Get());
                commands.BindUniformBuffer(PLUTO_FOG_MEDIA_GLASS_SLOT, FrameFogMediaBuffer());
                commands.BindTexture(FogScatteringSlot, fogScattering ? m_frameFogScattering : m_fallbackDataTexture.Get(),
                                     m_screenSampler.Get());
                // The DDGI volume (DDGIForward.slang): its resources, or a zero parameter block (no cascades) and
                // placeholders.
                const auto ddgi = FrameDdgiForwardResources();
                commands.BindUniformBuffer(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, ddgi.parameters);
                commands.BindTexture(PLUTO_DDGI_FORWARD_STATE_BINDING, ddgi.states, ddgi.pointSampler);
                commands.BindTexture(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, ddgi.irradiance, ddgi.linearSampler);
                commands.BindTexture(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, ddgi.distance, ddgi.linearSampler);
            };
            const bool hasGlass = std::any_of(transparentDraws.begin(), transparentDraws.end(), [](const auto &draw) { return draw.surfaceType == 1u; });
            const bool glassSsr = hasGlass && transparencyPass.trace.x > 0.0f;
            rhi::TextureHandle snapshot;
            rhi::TextureHandle graphSnapshot;
            const bool graphReadsScene = std::any_of(transparentDraws.begin(), transparentDraws.end(), [](const auto &draw) {
                return draw.shaderGraphProgram && draw.shaderGraphProgram->requiresSceneTextures;
            });
            if (graphReadsScene || glassSsr)
            {
                // Graph UVs and reflection hits are arbitrary. Capture the opaque image once,
                // before any overlays, independently of per-pane glass copies.
                graphSnapshot = AcquirePostProcessTarget(targetIndex++, m_width, m_height).Get();
                if (!m_glassDepthCopy)
                    m_glassDepthCopy = rhi::Texture(*m_device, m_device->CreateTexture(
                        {m_width, m_height, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                         "Opaque scene depth snapshot", true}));
                rhi::RenderingInfo copyInfo;
                copyInfo.colorAttachments = {graphSnapshot, m_glassDepthCopy.Get()};
                copyInfo.width = m_width;
                copyInfo.height = m_height;
                commands.BeginRendering(copyInfo);
                commands.SetScissor({0, 0, m_width, m_height});
                commands.BindPipeline(m_glassSceneCopyPipeline.Get());
                commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                commands.BindTexture(2, m_depthTarget.Get(), m_shadowSampler.Get());
                commands.Draw(3);
                commands.EndRendering();
            }
            if (graphReadsScene || glassSsr) ++m_frameStats.glassDepthSnapshots;
            if (hasGlass && !graphReadsScene && !glassSsr)
            {
                if (!m_glassDepthCopy)
                    m_glassDepthCopy = rhi::Texture(*m_device, m_device->CreateTexture(
                        {m_width, m_height, rhi::Format::R32Float, rhi::TextureUsage::ColorAttachment,
                         "Glass immutable opaque depth", true}));
                rhi::RenderingInfo depthCopy;
                depthCopy.colorAttachments = {m_glassDepthCopy.Get()};
                depthCopy.width = m_width; depthCopy.height = m_height;
                commands.BeginRendering(depthCopy);
                commands.BindPipeline(m_glassDepthCopyPipeline.Get());
                commands.BindTexture(2, m_depthTarget.Get(), m_shadowSampler.Get());
                commands.Draw(3);
                commands.EndRendering();
                ++m_frameStats.glassDepthSnapshots;
            }
            const auto boundsStart = std::chrono::steady_clock::now();
            SnapshotDamageTracker damage;
            damage.Reset(m_width, m_height);
            std::vector<rhi::Scissor> glassFootprints(transparentDraws.size());
            std::vector<rhi::Scissor> glassRasterFootprints(transparentDraws.size());
            for (std::size_t index = 0; (hasGlass || hasParticleTransparency) && index < transparentDraws.size(); ++index)
            {
                if (transparentDraws[index].surfaceType == 1u)
                {
                    GlassBoundsReason reason;
                    glassFootprints[index] = GlassSnapshotBounds(transparentDraws[index], viewProjection,
                        glm::vec2(temporalClipOffset), m_width, m_height, /*flipY=*/true, true, &reason);
                    ++m_frameStats.glassBoundsReasons[static_cast<std::size_t>(reason)];
                    if (glassFootprints[index].width == m_width && glassFootprints[index].height == m_height)
                        ++m_frameStats.glassFullFootprints;
                }
                glassRasterFootprints[index] = GlassSnapshotBounds(transparentDraws[index], viewProjection,
                    glm::vec2(temporalClipOffset), m_width, m_height, /*flipY=*/true, false);
            }
            m_frameStats.glassBoundsCpuMs += elapsedMs(boundsStart, std::chrono::steady_clock::now());
            frameResourcesBound = false;
            geometryResourcesBound = false;
            boundDrawPipeline = {};
            boundDrawMesh = nullptr;
            boundObjectBlock = {};
            bool rendering = false;
            std::size_t snapshotGroupEnd = 0;
            for (std::size_t paneIndex = 0; paneIndex < transparentDraws.size(); ++paneIndex)
            {
                const auto &pane = transparentDraws[paneIndex];
                if (hasParticleTransparency)
                {
                    if (rendering) { commands.EndRendering(); rendering = false; }
                    particleUpperDepth = m_particleTransparencyDepth[1 - particleBoundaryIndex].Get();
                    // Carry forward pixels outside this pane. Their particles are
                    // deferred until a later pane covers them, or the final interval.
                    rhi::RenderingInfo boundary;
                    boundary.colorAttachments = {particleUpperDepth};
                    boundary.width = m_width; boundary.height = m_height;
                    boundary.clearDepth = false;
                    commands.BeginRendering(boundary);
                    commands.BindPipeline(m_glassDepthCopyPipeline.Get());
                    commands.BindTexture(2, particleLowerDepth, m_shadowSampler.Get());
                    commands.Draw(3);
                    commands.EndRendering();
                    boundary.clearColor = false;
                    boundary.depthAttachment = m_depthTarget.Get();
                    commands.BeginRendering(boundary);
                    recordingParticleBoundary = true;
                    frameResourcesBound = false;
                    geometryResourcesBound = false;
                    boundDrawPipeline = {};
                    boundDrawMesh = nullptr;
                    boundObjectBlock = {};
                    commands.BindTexture(17, particleLowerDepth, m_shadowSampler.Get());
                    // The boundary pipeline shares the glass layout. Before the first pane's glass
                    // draw nothing has bound these yet, so bind them explicitly every time.
                    commands.BindTexture(18, m_fallbackDataTexture.Get(), m_shadowSampler.Get());
                    bindTransparencyPassResources();
                    commands.BindTexture(32, m_fallbackDataTexture.Get(), m_screenSampler.Get());
                    recordDraw(commands, pane, true, m_previousModels.size());
                    recordingParticleBoundary = false;
                    commands.EndRendering();
                    renderParticles(false, &glassRasterFootprints[paneIndex]);
                    particleLowerDepth = particleUpperDepth;
                    particleBoundaryIndex = 1 - particleBoundaryIndex;
                    frameResourcesBound = false;
                    geometryResourcesBound = false;
                    boundDrawPipeline = {};
                    boundDrawMesh = nullptr;
                    boundObjectBlock = {};
                    skyTextureBound = false;
                    damage.MarkWritten({0, 0, m_width, m_height});
                    snapshotGroupEnd = paneIndex;
                }
                if (pane.surfaceType == 1u) ++m_frameStats.glassPanes;
                if (pane.surfaceType == 1u && paneIndex >= snapshotGroupEnd)
                {
                    const auto groupingStart = std::chrono::steady_clock::now();
                    const auto group = PlanGlassSnapshotGroup(transparentDraws, glassFootprints, paneIndex, glassRasterFootprints);
                    snapshotGroupEnd = group.end;
                    ++m_frameStats.glassGroupBoundaries[static_cast<std::size_t>(group.boundary)];
                    const auto planningStart = std::chrono::steady_clock::now();
                    m_frameStats.glassGroupingCpuMs += elapsedMs(groupingStart, planningStart);
                    const auto copies = damage.PlanCopies(group.bounds);
                    const auto copyStart = std::chrono::steady_clock::now();
                    m_frameStats.glassDamageCpuMs += elapsedMs(planningStart, copyStart);
                    if (copies.empty()) ++m_frameStats.glassSnapshotReuseHits;
                    else
                    {
                        if (rendering) { commands.EndRendering(); rendering = false; }
                        if (!snapshot) snapshot = AcquirePostProcessTarget(targetIndex++, m_width, m_height).Get();
                        rhi::RenderingInfo copyInfo;
                        copyInfo.colorAttachments = {snapshot};
                        copyInfo.width = m_width; copyInfo.height = m_height;
                        copyInfo.clearColor = false;
                        commands.BeginRendering(copyInfo);
                        skyTextureBound = false;
                        boundDrawPipeline = {};
                        commands.BindPipeline(m_glassColorCopyPipeline.Get());
                        commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                        for (const auto &region : copies)
                        {
                            commands.SetScissor(region);
                            commands.Draw(3);
                            ++m_frameStats.glassSnapshots;
                            m_frameStats.glassSnapshotPixels += std::uint64_t(region.width) * region.height;
                        }
                        commands.EndRendering();
                    }
                    const auto commitStart = std::chrono::steady_clock::now();
                    m_frameStats.glassCopyRecordingCpuMs += elapsedMs(copyStart, commitStart);
                    for (const auto &region : copies) damage.CommitCopy(region);
                    m_frameStats.glassDamageCpuMs += elapsedMs(commitStart, std::chrono::steady_clock::now());
                }
                const auto drawStart = std::chrono::steady_clock::now();
                if (!rendering)
                {
                    rhi::RenderingInfo transparentInfo;
                    transparentInfo.colorAttachments = {m_outputColor};
                    transparentInfo.depthAttachment = m_depthTarget.Get();
                    transparentInfo.width = m_width;
                    transparentInfo.height = m_height;
                    transparentInfo.clearColor = transparentInfo.clearDepth = false;
                    commands.BeginRendering(transparentInfo);
                    rendering = true;
                }
                const bool graphScene = pane.shaderGraphProgram && pane.shaderGraphProgram->requiresSceneTextures;
                const auto sceneColor = graphScene ? graphSnapshot : snapshot;
                commands.BindTexture(17, sceneColor ? sceneColor : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                commands.BindTexture(18, sceneColor ? m_glassDepthCopy.Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
                bindTransparencyPassResources();
                commands.BindTexture(32, graphSnapshot ? graphSnapshot : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                recordDraw(commands, pane, true, m_previousModels.size());
                const auto damageStart = std::chrono::steady_clock::now();
                m_frameStats.glassDrawRecordingCpuMs += elapsedMs(drawStart, damageStart);
                if (hasGlass) damage.MarkWritten(glassRasterFootprints[paneIndex]);
                m_frameStats.glassDamageCpuMs += elapsedMs(damageStart, std::chrono::steady_clock::now());
            }
            if (rendering)
                commands.EndRendering();
        };
        const bool temporalUpscalerRequested =
            m_upscalerOptions.technology != rhi::TemporalUpscaler::None &&
            upscalerFrame && m_temporalUpscalerOutput &&
            m_outputWidth != 0 && m_outputHeight != 0;
        bool upscalePending = temporalUpscalerRequested;
        bool temporalUpscalerEvaluated = false;
        // Scene colour before translucent surfaces and particles: the upscaler's
        // reactive input. Captured only when translucency precedes an upscale.
        rhi::TextureHandle opaqueColor;
        const auto evaluateTemporalUpscaler = [&]()
        {
            if (!upscalePending)
                return;
            auto frame = *upscalerFrame;
            frame.color = m_outputColor;
            frame.depth = m_depthTarget.Get();
            frame.motionVectors = m_motionTarget.Get();
            frame.output = m_temporalUpscalerOutput.Get();
            if (opaqueColor)
            {
                if (!m_upscalerReactiveMask || m_upscalerReactiveMaskSize.width != m_width ||
                    m_upscalerReactiveMaskSize.height != m_height)
                {
                    m_upscalerReactiveMask = rhi::Texture(*m_device, m_device->CreateTexture(
                        {.width = m_width, .height = m_height, .format = rhi::Format::R32Float,
                         .usage = rhi::TextureUsage::Sampled, .debugName = "Temporal upscaler reactive mask",
                         .sampled = true, .depth = 1, .storage = true, .mipLevels = 1}));
                    m_upscalerReactiveMaskSize = {m_width, m_height};
                }
                frame.opaqueColor = opaqueColor;
                frame.reactiveMask = m_upscalerReactiveMask.Get();
            }
            frame.renderSize = {m_width, m_height};
            frame.outputSize = {m_outputWidth, m_outputHeight};
            upscalePending = false;
            // Separate the internal-resolution
            // post-process segment and give reconstruction its own query pair.
            commands.EndGpuScope();
            commands.BeginGpuScope("RHI Temporal Upscaler");
            const auto upscalerStart = std::chrono::steady_clock::now();
            const bool evaluated = m_device->EvaluateTemporalUpscaler(m_upscalerOptions, frame);
            m_timingStats.temporalUpscalerMs += elapsedMs(upscalerStart, std::chrono::steady_clock::now());
            commands.EndGpuScope();
            commands.BeginGpuScope("RHI Output Post Process");
            if (evaluated)
            {
                m_outputColor = m_temporalUpscalerOutput.Get();
                // Sharpening belongs to the upscaler output for every technology;
                // SDK sharpeners are disabled (see UpscalerSharpening).
                if (m_upscalerSharpening)
                    if (const auto sharpened = m_upscalerSharpening->Record({
                            .source = m_outputColor, .sampler = m_screenSampler.Get(), .width = m_outputWidth,
                            .height = m_outputHeight, .sharpness = m_upscalerOptions.sharpness}))
                        m_outputColor = sharpened;
                m_postProcessWidth = m_outputWidth;
                m_postProcessHeight = m_outputHeight;
                temporalUpscalerEvaluated = true;
                m_temporalUpscalerEvaluatedLastFrame = true;
            }
        };
        const bool hasTaa = !temporalUpscalerRequested && std::ranges::any_of(postProcessEffects, [](const auto &effect)
                                                                  { return effect.type == BasicPostProcessEffectType::TAA; });
        const bool hasAutoExposure = std::ranges::any_of(postProcessEffects, [](const auto &effect)
                                                         { return effect.type == BasicPostProcessEffectType::AutoExposure; });
        const bool hasSsao = std::ranges::any_of(postProcessEffects, [](const auto &effect)
                                                 { return effect.type == BasicPostProcessEffectType::SSAO; });
        if (!hasTaa)
            m_taaHistoryValid = false;
        if (!hasAutoExposure)
            m_exposureHistoryValid = false;
        if (!hasSsao && m_ambientOcclusion)
            m_ambientOcclusion->InvalidateHistory();
        // SSAO's depth hierarchy is built with its guide, whichever effect builds that guide first this frame.
        m_screenSpaceHierarchyFalloff.fill(0.0f);
        for (const auto &effect : postProcessEffects)
            if (effect.type == BasicPostProcessEffectType::SSAO)
                m_screenSpaceHierarchyFalloff[effect.parameters[1].w > 0.5f ? 1 : 0] = effect.parameters[0].x;
        if (m_reflections && std::ranges::none_of(postProcessEffects, [](const auto &effect)
                                                  { return effect.type == BasicPostProcessEffectType::SSR; }))
            m_reflections->InvalidateHistory();
        std::size_t fusedBufferIndex = 0;
        // Composites transparency and the final particle interval. Ahead of an
        // upscale, first snapshot the opaque colour for its reactive mask.
        const auto composeTranslucency = [&]()
        {
            if (upscalePending && !opaqueColor && (transparencyPending || particlesPending) && m_glassColorCopyPipeline)
            {
                opaqueColor = AcquirePostProcessTarget(targetIndex++, m_width, m_height).Get();
                rhi::RenderingInfo copyInfo;
                copyInfo.colorAttachments = {opaqueColor};
                copyInfo.width = m_width;
                copyInfo.height = m_height;
                copyInfo.clearColor = copyInfo.clearDepth = false;
                commands.BeginRendering(copyInfo);
                commands.BindPipeline(m_glassColorCopyPipeline.Get());
                commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                commands.Draw(3);
                commands.EndRendering();
            }
            renderTransparency();
            renderParticles(true);
        };
        // Ambient lighting as the geometry pass left it; DDGI and SSGI replace it in turn and SSAO attenuates the result.
        m_lightingColor = m_outputColor;
        m_lightingIndirect = m_indirectTarget ? m_indirectTarget.Get() : rhi::TextureHandle{};
        m_lightingEnvironmentSpecular = deferredEnvironmentSpecular ? deferredEnvironmentSpecular :
                                        geometryLayout == GeometryOutputLayout::SurfaceReflections && m_environmentSpecularTarget
                                            ? m_environmentSpecularTarget.Get() : rhi::TextureHandle{};
        // DDGI and SSGI also read this frame's albedo and material, which only these layouts write with the indirect term.
        m_ambientRelightingTargets = geometryLayout == GeometryOutputLayout::SurfaceAllIndirect ||
                                     geometryLayout == GeometryOutputLayout::SurfaceReflections;
        // VCT GI configures the voxel scene when present; otherwise DDGI's own voxel settings do.
        m_frameVoxelScene.reset();
        m_ddgiLightsTransparency = false;
        m_ddgiLightsFog = false;
        for (const auto type : {BasicPostProcessEffectType::VCTGI, BasicPostProcessEffectType::DDGI})
            if (const auto source = std::ranges::find(postProcessEffects, type, &BasicPostProcessEffect::type);
                !m_frameVoxelScene && source != postProcessEffects.end())
                m_frameVoxelScene = VoxelSceneFor(*source);
        bool compositionPending = static_cast<bool>(beforeTemporalResolve);
        const auto composeCameras = [&]()
        {
            if (!compositionPending)
                return;
            compositionPending = false;
            composeTranslucency();
            // Overlays append to this recording. Keep the frame's resources and
            // GPU scope alive through composition and the shared temporal resolve.
            core::CpuScope compositionScope("Camera stack composition", core::CpuCategory::Rendering);
            const auto compositionStart = std::chrono::steady_clock::now();
            beforeTemporalResolve(*this, glm::vec2(temporalClipOffset));
            m_timingStats.cameraCompositionMs = elapsedMs(compositionStart, std::chrono::steady_clock::now());
        };
        // Each cloud volume keeps a temporal history, addressed by its order among this frame's cloud packets.
        std::size_t cloudVolumes = 0;
        if (m_cloudTemporal)
            m_cloudTemporal->SetInterleavedTrace(m_cloudTraceInterleave);
        if (m_cloudTemporal)
            m_cloudTemporal->BeginFrame({m_postProcessView, m_postProcessProjection, m_previousMotionViewProjection,
                                         glm::vec3(m_postProcessCameraPosition),
                                         /*flipY=*/true, m_inverseViewProjection,
                                         m_device->UsesZeroToOneClipDepth(), m_postProcessWidth, m_postProcessHeight},
                                        m_hasPreviousFrame);
        for (std::size_t effectCursor = 0; effectCursor < postProcessEffects.size(); ++effectCursor)
        {
            const auto &effect = postProcessEffects[effectCursor];
            if (linearOutput && StageFor(effect.type) >= BasicPostProcessStage::TemporalResolve)
                continue;
            if (StageFor(effect.type) >= BasicPostProcessStage::TemporalResolve)
            {
                composeTranslucency();
                composeCameras();
            }
            if (upscalePending && StageFor(effect.type) >= BasicPostProcessStage::TemporalResolve)
                evaluateTemporalUpscaler();
            if (temporalUpscalerEvaluated && effect.type == BasicPostProcessEffectType::TAA)
                continue;
            // Bloom and/or auto exposure directly ahead of tone and color effects: bloom's chain and the exposure meter
            // run as usual, and their composite and application happen inside the fused pass.
            if (m_postPassFusionEnabled && m_fusedColorPipeline &&
                (effect.type == BasicPostProcessEffectType::Bloom || effect.type == BasicPostProcessEffectType::AutoExposure))
            {
                std::size_t cursor = effectCursor;
                const BasicPostProcessEffect *bloom = nullptr, *exposure = nullptr;
                if (postProcessEffects[cursor].type == BasicPostProcessEffectType::Bloom)
                    bloom = &postProcessEffects[cursor++];
                if (cursor < postProcessEffects.size() &&
                    postProcessEffects[cursor].type == BasicPostProcessEffectType::AutoExposure)
                    exposure = &postProcessEffects[cursor++];
                std::size_t count = 0;
                while (count < kMaxFusedColorOperations && cursor + count < postProcessEffects.size() &&
                       ColorOperationCode(postProcessEffects[cursor + count].type) >= 0)
                    ++count;
                if (count > 0)
                {
                    FusedColorPrefix prefix;
                    if (bloom)
                    {
                        const ScopedGpuTiming timing(commands, PostProcessScopeNames[static_cast<std::size_t>(bloom->type)]);
                        prefix.bloom = RenderBloom(m_outputColor, *bloom, false);
                        prefix.bloomIntensity = bloom->parameters[0].x;
                    }
                    if (exposure)
                    {
                        const ScopedGpuTiming timing(commands, PostProcessScopeNames[static_cast<std::size_t>(exposure->type)]);
                        (void)RenderAutoExposure(m_outputColor, *exposure, commands, targetIndex, &prefix.exposure,
                                                 prefix.bloom, prefix.bloomIntensity);
                    }
                    m_frameStats.fusedPostPasses += (prefix.bloom ? 1u : 0u) + (prefix.exposure ? 1u : 0u);
                    const ScopedGpuTiming timing(commands, "RHI Fused Tone and Color");
                    m_outputColor = RenderFusedColor(m_outputColor, postProcessEffects.subspan(cursor, count),
                                                     commands, fusedBufferIndex++, targetIndex, prefix);
                    effectCursor = cursor + count - 1;
                    continue;
                }
            }
            if (m_fusedColorPipeline && ColorOperationCode(effect.type) >= 0)
            {
                std::size_t count = 1;
                while (count < kMaxFusedColorOperations && effectCursor + count < postProcessEffects.size() &&
                       ColorOperationCode(postProcessEffects[effectCursor + count].type) >= 0)
                    ++count;
                if (count > 1)
                {
                    const ScopedGpuTiming timing(commands, "RHI Fused Tone and Color");
                    m_outputColor = RenderFusedColor(m_outputColor, postProcessEffects.subspan(effectCursor, count),
                                                     commands, fusedBufferIndex++, targetIndex);
                    effectCursor += count - 1;
                    continue;
                }
            }
            const auto scopeIndex = static_cast<std::size_t>(effect.type);
            if (scopeIndex >= PostProcessScopeNames.size())
                continue;
            const ScopedGpuTiming effectTiming(commands, PostProcessScopeNames[scopeIndex]);
            if (effect.type == BasicPostProcessEffectType::Bloom)
            {
                m_outputColor = RenderBloom(m_outputColor, effect);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::AutoExposure)
            {
                m_outputColor = RenderAutoExposure(m_outputColor, effect, commands, targetIndex);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::SSAO)
            {
                m_outputColor = RenderSsao(m_outputColor, effect, commands);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::SSR)
            {
                m_outputColor = RenderSsr(m_outputColor, effect, temporalClipOffset.z > 0.5f, lighting,
                                          giDraws.empty() ? draws : giDraws, commands);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::DDGI)
            {
                m_outputColor = RenderDdgi(m_outputColor, effect, lighting, giDraws.empty() ? draws : giDraws, commands);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::SSGI)
            {
                m_outputColor = RenderSsgi(m_outputColor, effect, commands);
                continue;
            }
            if (effect.type == BasicPostProcessEffectType::VCTGI)
            {
                m_outputColor = RenderVctgi(m_outputColor, effect, CloudShadedGiLighting(lighting),
                                            giDraws.empty() ? draws : giDraws, commands);
                continue;
            }
            const auto effectIndex = static_cast<std::size_t>(effect.type);
            if (effectIndex >= m_postProcessPipelines.size())
                continue;
            auto pipeline = m_postProcessPipelines[effectIndex].Get();
            // A Physically Based sky draws from the tables this frame drew (AtmosphereLuts.h).
            const bool skyAtmosphere = effect.type == BasicPostProcessEffectType::PhysicalSky &&
                                       effect.atmosphere.x > 0.5f && m_atmosphereLutsDrawn;
            if (skyAtmosphere)
                pipeline = m_skyAtmospherePipeline.Get();
            const bool volumetric = effect.type == BasicPostProcessEffectType::VolumetricFog ||
                                    effect.type == BasicPostProcessEffectType::VolumetricCloud;
            const std::size_t volumeIndex = effect.type == BasicPostProcessEffectType::VolumetricFog ? 0 : 1;
            // Clouds trace separately even at full resolution when their temporal filter runs.
            const bool cloudTemporal = effect.type == BasicPostProcessEffectType::VolumetricCloud && m_cloudTemporal;
            const bool reducedVolume = volumetric && (effect.volumetricResolutionDivisor > 1 || cloudTemporal) &&
                                       m_volumetricCompositePipeline && m_volumetricTracePipelines[volumeIndex];
            const auto divisor = reducedVolume ? std::clamp(effect.volumetricResolutionDivisor, 1u, 4u) : 1u;
            const std::size_t cloudVolume = effect.type == BasicPostProcessEffectType::VolumetricCloud ? cloudVolumes++ : 0;
            const auto passWidth = (m_postProcessWidth + divisor - 1u) / divisor;
            const auto passHeight = (m_postProcessHeight + divisor - 1u) / divisor;
            if (reducedVolume)
                pipeline = m_volumetricTracePipelines[volumeIndex].Get();
            // The view's fog volumes and light glow (FogMedia.slang): the nearest volumes in view within the draw limit,
            // the froxels carrying those within the fog's Volumetric Distance (lane 1.z) and the analytic tail the
            // rest, and the packet's Local Light Contribution (lane 6.y, before the froxel grid replaces lane 6).
            FogMediaParameters fogMedia;
            std::vector<FogMediaFootprint> fogMediaFootprints;
            if (effect.type == BasicPostProcessEffectType::VolumetricFog)
            {
                const auto volumes = SelectFogVolumes(lighting.fogVolumes, glm::vec3(m_postProcessCameraPosition),
                                                      m_postProcessProjection * m_postProcessView,
                                                      FogVolumeDrawDistance, PLUTO_FOG_MAX_VOLUMES);
                fogMedia = PackFogMedia(volumes, lighting, effect.parameters[6].y, glm::vec3(m_postProcessCameraPosition),
                                        effect.parameters[1].z);
                fogMediaFootprints = FogMediaFootprints(volumes, lighting, effect.parameters[6].y);
                // Haze under the woods' canopy layer is a medium of its own within the volumetric distance.
                ApplyForestHaze(fogMedia, lighting.forestHaze,
                                m_canopyOcclusionTexture.Present() ? &m_canopyOcclusionTexture.grid : nullptr,
                                glm::vec3(m_postProcessCameraPosition), effect.parameters[1].z);
                // Views with media take the media passes, which views without compile away; without them media do
                // not draw.
                if (fogMedia.Active() && m_fogMediaMarchPipelines[reducedVolume ? 1 : 0])
                    pipeline = m_fogMediaMarchPipelines[reducedVolume ? 1 : 0].Get();
                else
                {
                    fogMedia = FogMediaParameters{};
                    fogMediaFootprints.clear();
                }
            }
            const bool fogMediaPass = fogMedia.Active();
            // The fog's DDGI block (FogProbeLighting.slang): the volume's lookup lanes when DDGI ran this frame (none
            // otherwise: the fog keeps the open sky's light, less Shadow Sky Occlusion), and the packet's sky occlusion
            // settings (lane 7.xy, HeightFog.h PackHeightFogEffect).
            FogDdgiGpuParameters fogDdgi;
            DdgiFogResources fogDdgiResources;
            if (effect.type == BasicPostProcessEffectType::VolumetricFog)
            {
                if (m_ddgiLightsFog && m_ddgi)
                    fogDdgiResources = m_ddgi->FogResources();
                if (fogDdgiResources.Valid())
                    fogDdgi.lookup = fogDdgiResources.lookup;
                fogDdgi.fogSky = {std::clamp(effect.parameters[7].x, 0.0f, 1.0f),
                                  std::clamp(effect.parameters[7].y, 0.0f, 1.0f), 0.0f, 0.0f};
            }
            // Fog lighting through the froxel volume: light it, then march reading it (FogFroxels.slang).
            std::optional<FogFroxelVolume::Frame> fogFroxels;
            // The haze's sky share is averaged for the froxel march (drawn with the probe light volume, when the fog
            // has horizon haze).
            bool fogHazeShare = false;
            const auto &froxelMarchPipelines = fogMediaPass ? m_fogFroxelMediaMarchPipelines : m_fogFroxelMarchPipelines;
            if (effect.type == BasicPostProcessEffectType::VolumetricFog && m_fogFroxels && m_fogFroxelPipeline &&
                (!fogMediaPass || m_fogFroxelMediumPipeline) && froxelMarchPipelines[reducedVolume ? 1 : 0])
            {
                FogFroxelHistory::Appearance appearance;
                std::copy_n(effect.parameters.begin(), appearance.size(), appearance.begin());
                FogFroxelLighting froxelLighting{
                    .sunDirection = lighting.directionalDirection,
                    .sunRadiance = lighting.directionalColor * lighting.directionalIntensity,
                    .ambient = lighting.ambientIntensity,
                    .shadows = lighting.shadowsEnabled,
                    .cloudShadows = m_frameCloudOcclusion.shadowLight.w > 0.0f,
                    .physicalSky = lighting.physicalSkyEnabled,
                    .terrainShadow = m_terrainOcclusionTexture.Present(),
                    .probeLighting = fogDdgi.lookup.volume.x > 0u,
                    .skyOcclusion = fogDdgi.fogSky.x,
                    .shadowSkyOcclusion = fogDdgi.fogSky.y};
                for (int volume = 0; volume < 4 && volume < PLUTO_CLOUD_OCCLUSION_VOLUMES; ++volume)
                    froxelLighting.cloudExtinction[volume] = m_frameCloudOcclusion.volumes[volume].w;
                // Media that moved since the volume's last frame start over where they are and were; too many at once
                // start the whole volume over.
                const auto motion = CompareFogMediaFootprints(m_fogMediaFootprints, fogMediaFootprints);
                if (motion.overflow)
                    m_fogFroxels->DiscardHistory();
                // With probes lighting the fog, their light is evaluated once per probe light cell rather than per
                // froxel (the fog's DDGI block's z lane tells the injection to read it). The injection reads only that
                // volume: without its pipeline, froxel fog keeps the open sky's light.
                const bool probeLightVolume = m_fogProbeLightPipeline && froxelLighting.probeLighting &&
                                              fogDdgi.fogSky.x > 0.0f;
                fogFroxels = m_fogFroxels->Begin(*m_device, m_postProcessWidth, m_postProcessHeight, m_postProcessView,
                                                 appearance, froxelLighting, m_frameIndex, fogMediaPass,
                                                 probeLightVolume);
                if (fogFroxels)
                {
                    pipeline = froxelMarchPipelines[reducedVolume ? 1 : 0].Get();
                    fogMedia.froxels.x = fogFroxels->mediumHistoryWeight;
                    fogDdgi.fogSky.z = fogFroxels->probeLightTarget ? 1.0f : 0.0f;
                    fogHazeShare = fogFroxels->probeLightTarget && m_fogHazeSharePipeline &&
                                   effect.parameters[3].y > 0.0f;
                    fogDdgi.fogSky.w = fogHazeShare ? 1.0f : 0.0f;
                    ApplyFogMediaMotion(fogMedia, motion);
                    m_fogMediaFootprints = std::move(fogMediaFootprints);
                }
            }
            rhi::BufferHandle fogMediaBuffer{}, fogDdgiBuffer{};
            if (effect.type == BasicPostProcessEffectType::VolumetricFog)
            {
                if (m_fogMediaBufferCursor == m_fogMediaBuffers.size())
                    m_fogMediaBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                        {sizeof(FogMediaParameters), rhi::BufferUsage::Uniform, "Fog media parameters"}));
                fogMediaBuffer = m_fogMediaBuffers[m_fogMediaBufferCursor++].Get();
                m_device->UpdateBuffer(fogMediaBuffer, 0, Bytes(fogMedia));
                if (m_fogDdgiBufferCursor == m_fogDdgiBuffers.size())
                    m_fogDdgiBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                        {sizeof(FogDdgiGpuParameters), rhi::BufferUsage::Uniform, "Fog DDGI parameters"}));
                fogDdgiBuffer = m_fogDdgiBuffers[m_fogDdgiBufferCursor++].Get();
                m_device->UpdateBuffer(fogDdgiBuffer, 0, Bytes(fogDdgi));
                // Glass and particles, composited after the fog, take the same media (the first fog pass's).
                if (!m_frameFogMediaBuffer)
                    m_frameFogMediaBuffer = fogMediaBuffer;
            }
            // Clouds with a temporal filter trace as it plans: interleaved, a quarter of the pixels, while it reprojects.
            // Native TAA upsampling: without an SDK upscaler, a render size below the output (Render Scale, dynamic
            // resolution) resolves into an output-sized history, and every later pass runs at the output size.
            const bool taaUpsample = effect.type == BasicPostProcessEffectType::TAA &&
                                     m_upscalerOptions.technology == rhi::TemporalUpscaler::None &&
                                     (m_outputWidth != m_postProcessWidth || m_outputHeight != m_postProcessHeight) &&
                                     m_taaHistoryTargets[0] && m_taaHistoryTargets[0].Get() &&
                                     m_taaHistorySize == rhi::Extent2D{m_outputWidth, m_outputHeight};
            CloudTemporalFilter::TracePlan cloudTrace{passWidth, passHeight};
            if (taaUpsample)
                cloudTrace = {m_outputWidth, m_outputHeight};
            if (effect.type == BasicPostProcessEffectType::VolumetricCloud && reducedVolume && cloudTemporal)
            {
                // Lane 1's xyz is the noise's wind drift, which reprojection follows; the rest is the cloud's look.
                const auto &lanes = effect.parameters;
                m_cloudTemporal->ObserveAppearance(cloudVolume, {lanes[0], glm::vec4(0.0f, 0.0f, 0.0f, lanes[1].w),
                                                                 lanes[2], lanes[3], lanes[4], lanes[5]});
                cloudTrace = m_cloudTemporal->PlanTrace(cloudVolume, passWidth, passHeight, static_cast<std::uint32_t>(m_frameIndex));
            }
            if (!pipeline)
                continue;
            auto effectParameters = effect.parameters;
            const auto volumeDepth = volumetric ? oceanVolumeDepth : rhi::TextureHandle{};
            if (effect.type == BasicPostProcessEffectType::VolumetricFog)
            {
                effectParameters[4].x = volumeDepth ? 1.0f : 0.0f;
                effectParameters[5] = glm::vec4(FogNoiseWindOffset(effect), 0.0f);
                if (fogFroxels)
                {
                    effectParameters[6] = fogFroxels->lanes[0];
                    effectParameters[7] = fogFroxels->lanes[1];
                }
                else // lane 7.xy carried the sky occlusion settings, now in the fog's DDGI block
                    effectParameters[7] = glm::vec4(0.0f);
                // Terrain sun occlusion (VolumetricFog.slang fogTerrainSunVisibility): the grid's world XZ origin in
                // 4.w and 5.w, its extent in 7.w (0 turns it off).
                const bool terrainShadow = m_terrainOcclusionTexture.Present();
                effectParameters[4].w = terrainShadow ? m_terrainOcclusionTexture.grid.origin.x : 0.0f;
                effectParameters[5].w = terrainShadow ? m_terrainOcclusionTexture.grid.origin.y : 0.0f;
                effectParameters[7].w = terrainShadow ? m_terrainOcclusionTexture.grid.extent : 0.0f;
            }
            if (effect.type == BasicPostProcessEffectType::VolumetricCloud)
            {
                effectParameters[5].w = volumeDepth ? 1.0f : 0.0f;
                // Lane 7 (VolumetricCloud.slang cloudTemporalJitter, cloudTraceUv): jitter only when the history will
                // reproject; the interleave phase; the pass's resolution divisor.
                const float interleave = cloudTrace.interleaved
                    ? static_cast<float>(1u + cloudTrace.phase.x + 2u * cloudTrace.phase.y) : 0.0f;
                effectParameters[7] = {cloudTrace.jitter ? 1.0f : 0.0f, static_cast<float>(CloudTemporalFilter::TraceJitterFrame(cloudTrace, static_cast<std::uint32_t>(m_frameIndex)) % 1024u),
                                       interleave, static_cast<float>(divisor)};
            }
            // Lane 7.w: the HDR display's headroom (ColorOperations.slang expandToneMapHeadroom), 0 for SDR.
            if (effect.type == BasicPostProcessEffectType::ToneMapping)
                effectParameters[7].w = DisplayHeadroomForPass();
            if (effect.type == BasicPostProcessEffectType::TAA)
            {
                effectParameters[5].w = m_taaHistoryValid ? 1.0f : 0.0f;
                effectParameters[4].w = m_temporalMetadata ? 1.0f : 0.0f;
                // Lane 2.xy carries this frame's jitter in UV units.
                const glm::vec2 jitterPixels = glm::vec2(effect.parameters[2]) *
                    glm::vec2(static_cast<float>(m_postProcessWidth), static_cast<float>(m_postProcessHeight));
                effectParameters[3].y = TaaCurrentSampleWeight(jitterPixels, effect.parameters[1].w);
                // Lane 3.zw: the output's texel size when upsampling (TAA.slang historyInverse), zero otherwise.
                effectParameters[3].z = taaUpsample ? 1.0f / static_cast<float>(m_outputWidth) : 0.0f;
                effectParameters[3].w = taaUpsample ? 1.0f / static_cast<float>(m_outputHeight) : 0.0f;
            }
            BasicPostProcessParameters parameters{
                effect.exposure,
                (std::max)(effect.gamma, 0.001f),
                1u,
                effect.quality,
                glm::vec2(1.0f / static_cast<float>(m_postProcessWidth),
                          1.0f / static_cast<float>(m_postProcessHeight)),
                static_cast<float>((m_frameIndex % 4096u) * (1.0 / 60.0)),
                m_device->UsesZeroToOneClipDepth() ? 1u : 0u,
                effectParameters,
                m_inverseViewProjection,
                m_postProcessView,
                m_postProcessProjection,
                // The Physically Based sky's aerial perspective scale (km per world unit) rides in w.
                skyAtmosphere ? glm::vec4(glm::vec3(m_postProcessCameraPosition), effect.atmosphere.y) : m_postProcessCameraPosition,
                effect.type == BasicPostProcessEffectType::TAA ? m_previousMotionViewProjection
                    : fogFroxels ? fogFroxels->previousView : effect.worldToLocal,
            };
            auto &parameterBuffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
            m_device->UpdateBuffer(parameterBuffer.Get(), 0, Bytes(parameters));
            rhi::Texture *destination = nullptr;
            if (effect.type == BasicPostProcessEffectType::TAA)
                destination = &m_taaHistoryTargets[1u - m_taaHistoryIndex];
            else
                destination = &AcquirePostProcessTarget(targetIndex++, cloudTrace.width, cloudTrace.height);
            if (!destination)
                continue;
            rhi::BufferHandle oceanBuffer{};
            if (effect.type == BasicPostProcessEffectType::Ocean)
            {
                if (!effect.ocean) continue;
                if (m_oceanBufferCursor == m_oceanBuffers.size())
                    m_oceanBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                        {sizeof(OceanParameters), rhi::BufferUsage::Uniform, "Ocean parameters"}));
                oceanBuffer = m_oceanBuffers[m_oceanBufferCursor++].Get();
                m_device->UpdateBuffer(oceanBuffer, 0, Bytes(*effect.ocean));
            }
            rhi::RenderingInfo postInfo;
            const auto colorDestination = destination->Get();
            auto drawParameterBuffer = parameterBuffer.Get();
            // Keep opaque depth intact for refraction and other scene effects.
            // Reuse the ocean intersection in a depth-only draw for fog/clouds,
            // accumulating the nearest surface across all enabled oceans.
            const bool writeOceanDepth = effect.type == BasicPostProcessEffectType::Ocean && needsOceanVolumeDepth;
            // The frame's directional light and shadows, which fog and water read as opaque lighting does.
            const auto bindSceneLighting = [&] { BindSunShadowResources(commands, receiverShadows); };
            // Fog adds the cloud shadow map (sky lighting atlas), terrain sun occlusion, the ambient volumes' sky
            // visibility and the noise lattice of its density variation.
            const auto bindFogLighting = [&]
            {
                BindSunOcclusionMaps(commands);
                commands.BindTexture(FogCanopyOcclusionSlot,
                                     m_canopyOcclusionTexture.Present() ? m_canopyOcclusionTexture.texture.Get() : m_fallbackDataTexture.Get(),
                                     m_shadowSampler.Get());
                commands.BindTexture(15, m_cloudNoise->Texture(), m_cloudNoise->Sampler());
                commands.BindTexture(31, m_frameDiffuseProbeAtlas ? m_frameDiffuseProbeAtlas : m_fallbackTexture.Get(),
                                     m_vctVolumeSampler.Get());
                commands.BindUniformBuffer(PLUTO_FOG_MEDIA_SLOT, fogMediaBuffer);
                // The DDGI probes' light (FogProbeLighting.slang); placeholders without a volume (no cascades in the
                // block, so nothing reads them).
                commands.BindUniformBuffer(PLUTO_FOG_PROBE_PARAMETERS_SLOT, fogDdgiBuffer);
                commands.BindTexture(PLUTO_FOG_PROBE_AMBIENT_SLOT,
                                     fogDdgiResources.Valid() ? fogDdgiResources.ambient : m_fallbackDataTexture.Get(),
                                     m_screenSampler.Get());
                commands.BindStorageBuffer(PLUTO_FOG_PROBE_OCCLUSION_SLOT, fogDdgiResources.Valid()
                                               ? fogDdgiResources.occlusion : m_instanceStoragePlaceholder.Get());
                // Local lights' shadows in the fog (FogLightShadows.slang).
                commands.BindTexture(PLUTO_FOG_POINT_SHADOW_SLOT,
                                     m_pointShadowColor ? m_pointShadowColor.Get() : m_fallbackDataTexture.Get(),
                                     m_shadowSampler.Get());
                bindSceneLighting();
            };
            if (fogFroxels)
            {
                commands.BeginGpuScope("RHI Volumetric Fog / Froxels");
                if (fogFroxels->probeLightTarget)
                {
                    const auto coarse = fogFroxels->grid.Coarse();
                    rhi::RenderingInfo probeLightInfo;
                    probeLightInfo.colorAttachments = {fogFroxels->probeLightTarget, fogFroxels->hazeShareCellsTarget};
                    probeLightInfo.width = coarse.AtlasWidth();
                    probeLightInfo.height = coarse.AtlasHeight();
                    probeLightInfo.clearDepth = false;
                    commands.BeginRendering(probeLightInfo);
                    commands.BindPipeline(m_fogProbeLightPipeline.Get());
                    commands.BindUniformBuffer(0, parameterBuffer.Get());
                    commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                    commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), m_shadowSampler.Get());
                    bindFogLighting();
                    commands.Draw(3);
                    commands.EndRendering();
                    // The haze's share averaged from the camera, for the froxel march (VolumetricFog.slang).
                    if (fogHazeShare)
                    {
                        probeLightInfo.colorAttachments = {fogFroxels->hazeShareTarget};
                        commands.BeginRendering(probeLightInfo);
                        commands.BindPipeline(m_fogHazeSharePipeline.Get());
                        commands.BindUniformBuffer(0, parameterBuffer.Get());
                        commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                        commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), m_shadowSampler.Get());
                        commands.BindTexture(PLUTO_FOG_HAZE_SHARE_CELLS_SLOT, fogFroxels->hazeShareCellsTarget,
                                             m_screenSampler.Get());
                        bindFogLighting();
                        commands.Draw(3);
                        commands.EndRendering();
                    }
                }
                rhi::RenderingInfo froxelInfo;
                const bool froxelMedium = static_cast<bool>(fogFroxels->mediumTarget);
                froxelInfo.colorAttachments = {fogFroxels->target};
                if (froxelMedium) froxelInfo.colorAttachments.push_back(fogFroxels->mediumTarget);
                froxelInfo.width = fogFroxels->grid.AtlasWidth();
                froxelInfo.height = fogFroxels->grid.AtlasHeight();
                froxelInfo.clearDepth = false;
                commands.BeginRendering(froxelInfo);
                commands.BindPipeline(froxelMedium ? m_fogFroxelMediumPipeline.Get() : m_fogFroxelPipeline.Get());
                commands.BindUniformBuffer(0, parameterBuffer.Get());
                commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), m_shadowSampler.Get());
                commands.BindTexture(FogFroxelHistorySlot,
                                     fogFroxels->history ? fogFroxels->history : m_fallbackDataTexture.Get(),
                                     m_screenSampler.Get());
                if (froxelMedium)
                    commands.BindTexture(FogFroxelMediumHistorySlot,
                                         fogFroxels->mediumHistory ? fogFroxels->mediumHistory : m_fallbackDataTexture.Get(),
                                         m_screenSampler.Get());
                commands.BindTexture(PLUTO_FOG_PROBE_LIGHT_SLOT,
                                     fogFroxels->probeLightTarget ? fogFroxels->probeLightTarget : m_fallbackDataTexture.Get(),
                                     m_screenSampler.Get());
                bindFogLighting();
                commands.Draw(3);
                commands.EndRendering();
                commands.EndGpuScope();
                // Transparent surfaces composited after the fog read their camera-to-surface fog from this volume
                // integrated front to back (FogScattering.slang), rather than marching it per pixel.
                const auto &scatteringPipeline = m_fogScatteringPipelines[froxelMedium ? 1 : 0];
                if (transparencyPending && m_fogFroxelSettings.scatteringVolume && m_fogScattering &&
                    scatteringPipeline && !m_frameFogScattering)
                    if (const auto scattering = m_fogScattering->Begin(*m_device, fogFroxels->grid,
                                                                       effectParameters[1].z))
                    {
                        commands.BeginGpuScope("RHI Volumetric Fog / Scattering");
                        rhi::RenderingInfo scatteringInfo;
                        scatteringInfo.colorAttachments = {scattering->target};
                        scatteringInfo.width = fogFroxels->grid.AtlasWidth();
                        scatteringInfo.height = fogFroxels->grid.AtlasHeight();
                        scatteringInfo.clearDepth = false;
                        commands.BeginRendering(scatteringInfo);
                        commands.BindPipeline(scatteringPipeline.Get());
                        commands.BindUniformBuffer(0, parameterBuffer.Get());
                        commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                        commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), m_shadowSampler.Get());
                        commands.BindTexture(FogFroxelSlot, fogFroxels->target, m_screenSampler.Get());
                        if (froxelMedium)
                            commands.BindTexture(FogFroxelMediumSlot, fogFroxels->mediumTarget, m_screenSampler.Get());
                        bindFogLighting();
                        commands.Draw(3);
                        commands.EndRendering();
                        commands.EndGpuScope();
                        m_frameFogScattering = scattering->target;
                        m_frameFogScatteringLayout = scattering->layout;
                    }
            }
            const auto depthDestination = writeOceanDepth
                ? AcquirePostProcessTarget(targetIndex++, passWidth, passHeight, rhi::Format::R32Float).Get() : rhi::TextureHandle{};
            // The ocean first writes its camera state (drawPass -1), which both of its passes read.
            const bool oceanCamera = effect.type == BasicPostProcessEffectType::Ocean;
            // TAA as a compute pass (TAA.slang computeMain): the same resolve, its neighbourhoods loaded per 8x8 group.
            const bool computeTaa = effect.type == BasicPostProcessEffectType::TAA && m_computeTaaEnabled &&
                                    m_taaComputePipeline && !taaUpsample; // the shared tile maps texels 1:1
            if (computeTaa)
            {
                const auto coverageDestination = m_taaCoverageHistoryTargets[1u - m_taaHistoryIndex].Get();
                const auto depthHistoryDestination = m_taaDepthHistoryTargets[1u - m_taaHistoryIndex].Get();
                commands.BindPipeline(m_taaComputePipeline.Get());
                commands.BindUniformBuffer(0, parameterBuffer.Get());
                commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
                commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), m_screenSampler.Get());
                commands.BindTexture(3, m_normalTarget ? m_normalTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                commands.BindTexture(5, m_motionTarget ? m_motionTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                commands.BindTexture(6, m_taaHistoryValid ? m_taaHistoryTargets[m_taaHistoryIndex].Get() : m_outputColor,
                                     m_screenSampler.Get());
                commands.BindTexture(8, m_temporalMetadata ? m_temporalMetadata : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                commands.BindTexture(9, m_taaCoverageHistoryTargets[m_taaHistoryIndex].Get(), m_screenSampler.Get());
                commands.BindTexture(10, m_taaDepthHistoryTargets[m_taaHistoryIndex].Get(), m_screenSampler.Get());
                commands.BindStorageImage(11, colorDestination);
                commands.BindStorageImage(12, coverageDestination);
                commands.BindStorageImage(13, depthHistoryDestination);
                commands.Dispatch((passWidth + 7) / 8, (passHeight + 7) / 8, 1);
                const std::array<rhi::TextureHandle, 3> written{colorDestination, coverageDestination, depthHistoryDestination};
                commands.ComputeImageBarrier(written);
                ++m_frameStats.computeTaaResolves;
            }
            for (int drawPass = oceanCamera ? -1 : 0; !computeTaa && drawPass < (writeOceanDepth ? 2 : 1); ++drawPass)
            {
                if (drawPass == 1)
                {
                    parameters.parameters[4] = {1, oceanVolumeDepth ? 1.0f : 0.0f, 0, 0};
                    auto &depthBuffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
                    m_device->UpdateBuffer(depthBuffer.Get(), 0, Bytes(parameters));
                    drawParameterBuffer = depthBuffer.Get();
                }
                if (drawPass == -1 && !m_oceanCameraPipeline)
                {
                    // Without the camera state shader the camera counts as above the water (Ocean.slang OCEAN_DRY).
                    rhi::RenderingInfo dry;
                    dry.colorAttachments = {m_oceanCameraTarget.Get()};
                    dry.width = dry.height = 1;
                    dry.clearDepth = false;
                    dry.clearColorValues = {{0.0f, 0.0f, 0.0f, -3.0e38f}};
                    commands.BeginRendering(dry);
                    commands.EndRendering();
                    continue;
                }
                postInfo.colorAttachments = {drawPass == -1 ? m_oceanCameraTarget.Get() : drawPass == 0 ? colorDestination : depthDestination};
                if (effect.type == BasicPostProcessEffectType::TAA)
                {
                    postInfo.colorAttachments.push_back(m_taaCoverageHistoryTargets[1u - m_taaHistoryIndex].Get());
                    postInfo.colorAttachments.push_back(m_taaDepthHistoryTargets[1u - m_taaHistoryIndex].Get());
                }
                postInfo.width = drawPass == -1 ? 1u : drawPass == 0 ? cloudTrace.width : passWidth;
                postInfo.height = drawPass == -1 ? 1u : drawPass == 0 ? cloudTrace.height : passHeight;
                postInfo.clearDepth = false;
                commands.BeginRendering(postInfo);
                commands.BindPipeline(drawPass == -1 ? m_oceanCameraPipeline.Get()
                                      : drawPass == 1 ? m_oceanVolumeDepthPipeline.Get() : pipeline);
                commands.BindUniformBuffer(0, drawParameterBuffer);
                if (effect.type == BasicPostProcessEffectType::Ocean) commands.BindUniformBuffer(15, oceanBuffer);
                if (effect.type == BasicPostProcessEffectType::VolumetricCloud ||
                    effect.type == BasicPostProcessEffectType::VolumetricFog)
                    commands.BindTexture(15, m_cloudNoise->Texture(), m_cloudNoise->Sampler());
                commands.BindTexture(1, drawPass == 1 && oceanVolumeDepth ? oceanVolumeDepth : m_outputColor, m_screenSampler.Get());
                const auto inputs = InputsFor(effect.type);
                if (HasInput(inputs, BasicPostProcessInput::Depth))
                    commands.BindTexture(2, volumeDepth ? volumeDepth : m_depthTarget.Get(), reducedVolume || volumeDepth ? m_shadowSampler.Get() : m_screenSampler.Get());
                if (HasInput(inputs, BasicPostProcessInput::Normal))
                    commands.BindTexture(3, m_normalTarget ? m_normalTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                if (HasInput(inputs, BasicPostProcessInput::Material))
                    commands.BindTexture(4, m_materialTarget ? m_materialTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                if (HasInput(inputs, BasicPostProcessInput::Albedo))
                    commands.BindTexture(7, m_albedoTarget ? m_albedoTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                if (HasInput(inputs, BasicPostProcessInput::Motion))
                    commands.BindTexture(5, m_motionTarget ? m_motionTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                if (HasInput(inputs, BasicPostProcessInput::History))
                    commands.BindTexture(6, m_taaHistoryValid ? m_taaHistoryTargets[m_taaHistoryIndex].Get() : m_outputColor,
                                         m_screenSampler.Get());
                if (effect.type == BasicPostProcessEffectType::TAA)
                {
                    commands.BindTexture(8, m_temporalMetadata ? m_temporalMetadata : m_fallbackDataTexture.Get(), m_screenSampler.Get());
                    commands.BindTexture(9, m_taaCoverageHistoryTargets[m_taaHistoryIndex].Get(), m_screenSampler.Get());
                    commands.BindTexture(10, m_taaDepthHistoryTargets[m_taaHistoryIndex].Get(), m_screenSampler.Get());
                }
                if (effect.type == BasicPostProcessEffectType::VolumetricFog)
                    bindFogLighting();
                if (skyAtmosphere)
                {
                    commands.BindTexture(PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT, m_atmosphereLuts->Table(AtmosphereLuts::Transmittance), m_screenSampler.Get());
                    commands.BindTexture(PLUTO_ATMOSPHERE_SKY_VIEW_SLOT, m_atmosphereLuts->Table(AtmosphereLuts::SkyView), m_screenSampler.Get());
                    commands.BindTexture(PLUTO_ATMOSPHERE_AP_SLOT, m_atmosphereLuts->Table(AtmosphereLuts::AerialPerspective), m_screenSampler.Get());
                }
                if (effect.type == BasicPostProcessEffectType::Ocean)
                {
                    bindSceneLighting();
                    commands.BindTexture(OceanCameraSlot, drawPass == -1 ? m_fallbackDataTexture.Get() : m_oceanCameraTarget.Get(),
                                         m_shadowSampler.Get());
                }
                if (fogFroxels && drawPass == 0)
                {
                    commands.BindTexture(FogFroxelSlot, fogFroxels->target, m_screenSampler.Get());
                    if (fogFroxels->mediumTarget)
                        commands.BindTexture(FogFroxelMediumSlot, fogFroxels->mediumTarget, m_screenSampler.Get());
                    // The haze's sky share over the march (VolumetricFog.slang), drawn with the probe light volume.
                    commands.BindTexture(PLUTO_FOG_HAZE_SHARE_SLOT,
                                         fogHazeShare ? fogFroxels->hazeShareTarget : m_fallbackDataTexture.Get(),
                                         m_screenSampler.Get());
                }
                commands.Draw(3);
                commands.EndRendering();
            }
            if (writeOceanDepth) oceanVolumeDepth = depthDestination;
            const auto volumeResult = reducedVolume && cloudTemporal
                ? m_cloudTemporal->Resolve(commands, cloudVolume, colorDestination, cloudTrace, m_screenSampler.Get(),
                                           passWidth, passHeight, effect.worldToLocal,
                                           {volumeDepth ? volumeDepth : m_depthTarget.Get(), m_shadowSampler.Get(),
                                            static_cast<bool>(volumeDepth)})
                : colorDestination;
            m_outputColor = reducedVolume
                ? CompositeVolumetric(m_outputColor, volumeResult, passWidth, passHeight, commands, targetIndex, volumeDepth)
                : colorDestination;
            if (effect.type == BasicPostProcessEffectType::TAA)
            {
                m_taaHistoryIndex = 1u - m_taaHistoryIndex;
                m_taaHistoryValid = true;
                m_outputCoverage = m_taaCoverageHistoryTargets[m_taaHistoryIndex].Get();
                if (taaUpsample)
                {
                    m_postProcessWidth = m_outputWidth;
                    m_postProcessHeight = m_outputHeight;
                    ++m_frameStats.taaUpsampledResolves;
                }
                // Sharpen the resolve's output, never its history: sharpened
                // history would feed back and compound every frame. Native TAA
                // and SDK upscalers never resolve in the same frame, so they
                // share one sharpening pass and target.
                if (m_upscalerSharpening)
                    if (const auto sharpened = m_upscalerSharpening->Record({
                            .source = colorDestination, .sampler = m_screenSampler.Get(), .width = cloudTrace.width,
                            .height = cloudTrace.height, .sharpness = effect.parameters[0].w}))
                        m_outputColor = sharpened;
            }
        }
        if (m_cloudTemporal)
            m_cloudTemporal->EndFrame(cloudVolumes);
        if (m_instanceStorage)
            m_instanceStorage->EndFrame();
        composeTranslucency();
        composeCameras();
        evaluateTemporalUpscaler();
        m_outputHdr = {};
        if (!linearOutput && m_displayPipeline && m_displayTarget)
        {
            // HDR output keeps the highlights in a second target (GetDisplayHdrTexture) while the HDR pipeline is
            // ready; until then the display shows the SDR image at paper white.
            const bool hdrDisplay = m_displayHeadroom > 1.0f && m_displayHdrPipeline &&
                                    m_device->IsPipelineReady(m_displayHdrPipeline.Get());
            if (hdrDisplay && (!m_displayHdrTarget || m_displayHdrSize != glm::uvec2(m_outputWidth, m_outputHeight)))
            {
                m_displayHdrTarget = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_outputWidth, m_outputHeight, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::ColorAttachment,
                     "BasicRenderer display output HDR", true}));
                m_displayHdrSize = {m_outputWidth, m_outputHeight};
            }
            else if (!hdrDisplay && m_displayHdrTarget)
                m_displayHdrTarget.Reset();
            const BasicDebugViewParameters debugParameters{
                m_inverseViewProjection,
                m_postProcessCameraPosition,
                static_cast<std::uint32_t>(debugView),
                1u,
                m_device->UsesZeroToOneClipDepth() ? 1u : 0u,
            };
            m_device->UpdateBuffer(m_debugViewBuffer.Get(), 0, Bytes(debugParameters));
            rhi::RenderingInfo displayInfo;
            displayInfo.colorAttachments = {m_displayTarget.Get()};
            if (m_displayHdrTarget)
                displayInfo.colorAttachments.push_back(m_displayHdrTarget.Get());
            displayInfo.width = m_outputWidth;
            displayInfo.height = m_outputHeight;
            displayInfo.clearDepth = false;
            commands.BeginRendering(displayInfo);
            commands.BindPipeline(m_displayHdrTarget ? m_displayHdrPipeline.Get() : m_displayPipeline.Get());
            commands.BindUniformBuffer(0, m_debugViewBuffer.Get());
            commands.BindTexture(1, m_outputColor, m_screenSampler.Get());
            commands.BindTexture(2, m_depthTarget.Get(), m_screenSampler.Get());
            commands.BindTexture(3, m_normalTarget ? m_normalTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(4, m_albedoTarget ? m_albedoTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(5, m_materialTarget ? m_materialTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(6, m_debugTarget ? m_debugTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.Draw(3);
            commands.EndRendering();
            m_outputColor = m_displayTarget.Get();
            m_outputHdr = m_displayHdrTarget ? m_displayHdrTarget.Get() : rhi::TextureHandle{};
            if (outlineLayerCount > 0)
            {
                const ScopedGpuTiming outlineTiming(commands, "RHI Outlines");
                m_outlines->Composite(commands, m_displayTarget.Get(), m_outputWidth, m_outputHeight,
                                      m_depthTarget.Get(), m_shadowSampler.Get());
            }
        }
        // The outline layers are borrowed for this frame only.
        if (m_outlines)
            m_outlines->EndFrame();
        m_outlineLayers = {};
        commands.EndGpuScope();
        postScope.End();
        const auto postProcessRecordingEnd = std::chrono::steady_clock::now();
        m_timingStats.postProcessRecordingMs = std::max(
            0.0f, elapsedMs(postProcessRecordingStart, postProcessRecordingEnd) -
                      m_timingStats.temporalUpscalerMs - m_timingStats.cameraCompositionMs);
        ++m_frameIndex;
        m_previousMotionViewProjection = currentMotionViewProjection;
        m_previousModels.clear();
        for (const auto &draw : draws)
            if (draw.mesh && draw.mesh->IsValid())
                m_previousModels.push_back(draw.model);
        m_hasPreviousFrame = true;
        m_previousGraphTime = graphTime;
        m_frameStats.geometryParameterCreates = m_geometryParameters->misses;
        m_frameStats.geometryParameterReuses = m_geometryParameters->hits;
        if (submit)
        {
            const auto submitStart = std::chrono::steady_clock::now();
            commands.Submit();
            m_timingStats.submitMs = elapsedMs(submitStart, std::chrono::steady_clock::now());
        }
    }

    BasicLighting BasicRenderer::CloudShadedGiLighting(const BasicLighting &lighting) const
    {
        // GI traces the sun at scene scale, where the deck estimate at the camera stands in for the shadow map.
        // Quantized so drifting clouds do not relight the voxel caches every frame.
        BasicLighting shaded = lighting;
        const float length = glm::length(lighting.directionalDirection);
        if (length > 1.e-6f && lighting.directionalIntensity > 0.0f)
        {
            const auto cloud = EvaluateCloudLighting(m_frameCloudOcclusion, lighting.cameraPosition,
                                                     -lighting.directionalDirection / length);
            shaded.directionalIntensity *= std::round(cloud.sun * 64.0f) / 64.0f;
        }
        return shaded;
    }

    rhi::Buffer &BasicRenderer::AcquirePostProcessBuffer(std::size_t index)
    {
        while (m_postProcessBuffers.size() <= index)
            m_postProcessBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                                                             {sizeof(BasicPostProcessParameters), rhi::BufferUsage::Uniform,
                                                              "BasicRenderer post-process pass parameters"}));
        return m_postProcessBuffers[index];
    }

    rhi::Texture &BasicRenderer::AcquirePostProcessTarget(std::size_t index,
                                                          std::uint32_t width,
                                                          std::uint32_t height,
                                                          rhi::Format format)
    {
        while (m_postProcessPassTargets.size() <= index)
        {
            m_postProcessPassTargets.emplace_back();
            m_postProcessPassTargetDescriptions.emplace_back();
        }
        const PostProcessTargetDescription requested{{width, height}, format};
        if (!m_postProcessPassTargets[index] || m_postProcessPassTargetDescriptions[index] != requested)
        {
            m_postProcessPassTargets[index] = rhi::Texture(
                *m_device, m_device->CreateTexture(
                               {width, height, format,
                                rhi::TextureUsage::ColorAttachment,
                                "Post-process pass output " + std::to_string(index), true}));
            m_postProcessPassTargetDescriptions[index] = requested;
        }
        return m_postProcessPassTargets[index];
    }

    rhi::TextureHandle BasicRenderer::RenderFusedColor(rhi::TextureHandle source,
        std::span<const BasicPostProcessEffect> effects, rhi::ICommandContext &commands,
        std::size_t bufferIndex, std::size_t &targetIndex, const FusedColorPrefix &prefix)
    {
        FusedColorParameters parameters;
        parameters.prefix = {prefix.bloomIntensity, prefix.bloom ? 1.0f : 0.0f, prefix.exposure ? 1.0f : 0.0f, 0.0f};
        parameters.header = {static_cast<float>(effects.size()),
            1.0f,
            static_cast<float>((m_frameIndex % 4096u) * (1.0 / 60.0)), DisplayHeadroomForPass()};
        for (std::size_t index = 0; index < effects.size(); ++index)
        {
            const auto &effect = effects[index];
            parameters.operations[index] = {{static_cast<float>(ColorOperationCode(effect.type)),
                effect.exposure, effect.gamma, 0.0f}, effect.parameters};
        }
        while (m_fusedColorBuffers.size() <= bufferIndex)
            m_fusedColorBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                {sizeof(FusedColorParameters), rhi::BufferUsage::Uniform, "Fused color parameters"}));
        const auto buffer = m_fusedColorBuffers[bufferIndex].Get();
        m_device->UpdateBuffer(buffer, 0, Bytes(parameters));
        const auto destination = AcquirePostProcessTarget(targetIndex++, m_postProcessWidth, m_postProcessHeight).Get();
        rhi::RenderingInfo info;
        info.colorAttachments = {destination};
        info.width = m_postProcessWidth;
        info.height = m_postProcessHeight;
        info.clearDepth = false;
        commands.BeginRendering(info);
        commands.BindPipeline(m_fusedColorPipeline.Get());
        commands.BindUniformBuffer(0, buffer);
        commands.BindTexture(1, source, m_screenSampler.Get());
        // Unused prefix slots still need a texture bound.
        commands.BindTexture(2, prefix.bloom ? prefix.bloom : source, m_screenSampler.Get());
        commands.BindTexture(3, prefix.exposure ? prefix.exposure : source, m_screenSampler.Get());
        commands.Draw(3);
        commands.EndRendering();
        return destination;
    }

    rhi::TextureHandle BasicRenderer::CompositeVolumetric(rhi::TextureHandle source,
        rhi::TextureHandle trace, std::uint32_t traceWidth, std::uint32_t traceHeight,
        rhi::ICommandContext &commands, std::size_t &targetIndex, rhi::TextureHandle oceanVolumeDepth)
    {
        BasicPostProcessParameters parameters;
        parameters.flipY = 1u;
        parameters.zeroToOneDepth = m_device->UsesZeroToOneClipDepth() ? 1u : 0u;
        parameters.inverseViewProjection = m_inverseViewProjection;
        parameters.view = m_postProcessView;
        parameters.parameters[5] = {static_cast<float>(traceWidth), static_cast<float>(traceHeight), 0, 0};
        parameters.inverseResolution = {1.0f / m_postProcessWidth, 1.0f / m_postProcessHeight};
        parameters.parameters[4].x = oceanVolumeDepth ? 1.0f : 0.0f;
        auto &buffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
        m_device->UpdateBuffer(buffer.Get(), 0, Bytes(parameters));
        const auto destination = AcquirePostProcessTarget(targetIndex++, m_postProcessWidth, m_postProcessHeight).Get();
        rhi::RenderingInfo info;
        info.colorAttachments = {destination};
        info.width = m_postProcessWidth;
        info.height = m_postProcessHeight;
        info.clearDepth = false;
        commands.BeginRendering(info);
        commands.BindPipeline(m_volumetricCompositePipeline.Get());
        commands.BindUniformBuffer(0, buffer.Get());
        commands.BindTexture(1, source, m_screenSampler.Get());
        commands.BindTexture(2, oceanVolumeDepth ? oceanVolumeDepth : m_depthTarget.Get(), m_shadowSampler.Get());
        commands.BindTexture(6, trace, m_shadowSampler.Get());
        commands.Draw(3);
        commands.EndRendering();
        return destination;
    }

    rhi::TextureHandle BasicRenderer::RenderAutoExposure(rhi::TextureHandle source,
                                                         const BasicPostProcessEffect &effect,
                                                         rhi::ICommandContext &commands, std::size_t &targetIndex,
                                                         rhi::TextureHandle *meteredExposure,
                                                         rhi::TextureHandle bloomGlow, float bloomIntensity)
    {
        if (meteredExposure) *meteredExposure = {};
        if (!source || !m_autoExposurePipelines[0] || !m_autoExposurePipelines[1] ||
            !m_exposureHistoryTargets[0] || !m_exposureHistoryTargets[1])
            return source;

        auto parameters = effect.parameters;
        parameters[5].w = m_exposureHistoryValid ? 1.0f : 0.0f;
        // Lane 6: a bloom glow the fused pass will composite, which the meter adds to what it measures.
        parameters[6] = {bloomIntensity, bloomGlow ? 1.0f : 0.0f, 0.0f, 0.0f};
        // Histogram metering (AutoExposureHistogram.slang) needs its compute pipelines; without them the meter
        // averages.
        const bool histogram = parameters[2].x > 0.5f && m_autoExposureHistogramPipelines[0] &&
                               m_autoExposureHistogramPipelines[1] && m_autoExposureHistogram;
        if (!histogram)
            parameters[2].x = 0.0f;
        const BasicPostProcessParameters block{
            effect.exposure, std::max(effect.gamma, 0.001f),
            1u, effect.quality,
            glm::vec2(1.0f / static_cast<float>(m_postProcessWidth),
                      1.0f / static_cast<float>(m_postProcessHeight)),
                static_cast<float>((m_frameIndex % 4096u) * (1.0 / 60.0)),
                m_device->UsesZeroToOneClipDepth() ? 1u : 0u, parameters,
            m_inverseViewProjection, m_postProcessView, m_postProcessProjection,
            m_postProcessCameraPosition, effect.worldToLocal};
        auto &meterBuffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
        m_device->UpdateBuffer(meterBuffer.Get(), 0, Bytes(block));

        // Clear the bins, add the image's taps, then the meter reads them.
        if (histogram)
        {
            const ScopedGpuTiming histogramTiming(commands, "RHI Auto Exposure Histogram");
            commands.PipelineBarrier(rhi::BarrierAccess::FragmentShaderRead, rhi::BarrierAccess::ComputeShaderWrite);
            commands.BindPipeline(m_autoExposureHistogramPipelines[0].Get());
            commands.BindStorageBuffer(2, m_autoExposureHistogram.Get());
            commands.Dispatch(1, 1, 1);
            commands.PipelineBarrier(rhi::BarrierAccess::ComputeShaderWrite,
                                     rhi::BarrierAccess::ComputeShaderRead | rhi::BarrierAccess::ComputeShaderWrite);
            commands.BindPipeline(m_autoExposureHistogramPipelines[1].Get());
            commands.BindUniformBuffer(0, meterBuffer.Get());
            commands.BindTexture(1, source, m_screenSampler.Get());
            commands.BindStorageBuffer(2, m_autoExposureHistogram.Get());
            commands.BindTexture(3, bloomGlow ? bloomGlow : source, m_screenSampler.Get());
            commands.Dispatch((PLUTO_EXPOSURE_GRID_X + PLUTO_EXPOSURE_GROUP_X - 1) / PLUTO_EXPOSURE_GROUP_X,
                              (PLUTO_EXPOSURE_GRID_Y + PLUTO_EXPOSURE_GROUP_Y - 1) / PLUTO_EXPOSURE_GROUP_Y, 1);
            commands.PipelineBarrier(rhi::BarrierAccess::ComputeShaderWrite, rhi::BarrierAccess::FragmentShaderRead);
            ++m_frameStats.exposureHistograms;
        }

        auto &writeExposure = m_exposureHistoryTargets[1u - m_exposureHistoryIndex];
        rhi::RenderingInfo meterInfo;
        meterInfo.colorAttachments = {writeExposure.Get()};
        meterInfo.width = 1;
        meterInfo.height = 1;
        meterInfo.clearDepth = false;
        commands.BeginRendering(meterInfo);
        commands.BindPipeline(m_autoExposurePipelines[0].Get());
        commands.BindUniformBuffer(0, meterBuffer.Get());
        commands.BindTexture(1, source, m_screenSampler.Get());
        commands.BindTexture(6, m_exposureHistoryValid ? m_exposureHistoryTargets[m_exposureHistoryIndex].Get() : source,
                             m_screenSampler.Get());
        if (m_autoExposureHistogram)
            commands.BindStorageBuffer(7, m_autoExposureHistogram.Get());
        commands.BindTexture(8, bloomGlow ? bloomGlow : source, m_screenSampler.Get());
        commands.Draw(3);
        commands.EndRendering();

        if (meteredExposure)
        {
            // The fused tone and color pass applies it.
            *meteredExposure = writeExposure.Get();
            m_exposureHistoryIndex = 1u - m_exposureHistoryIndex;
            m_exposureHistoryValid = true;
            return source;
        }
        // Sized like every other pass output: the post-process extent, which is the render size before an upscale.
        rhi::Texture *destination = &AcquirePostProcessTarget(targetIndex++, m_postProcessWidth, m_postProcessHeight);
        auto &applyBuffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
        m_device->UpdateBuffer(applyBuffer.Get(), 0, Bytes(block));
        rhi::RenderingInfo applyInfo;
        applyInfo.colorAttachments = {destination->Get()};
        applyInfo.width = m_postProcessWidth;
        applyInfo.height = m_postProcessHeight;
        applyInfo.clearDepth = false;
        commands.BeginRendering(applyInfo);
        commands.BindPipeline(m_autoExposurePipelines[1].Get());
        commands.BindUniformBuffer(0, applyBuffer.Get());
        commands.BindTexture(1, source, m_screenSampler.Get());
        commands.BindTexture(6, writeExposure.Get(), m_screenSampler.Get());
        commands.Draw(3);
        commands.EndRendering();

        m_exposureHistoryIndex = 1u - m_exposureHistoryIndex;
        m_exposureHistoryValid = true;
        return destination->Get();
    }

    std::uint32_t BasicRenderer::AdvanceVctSecondary(std::uint32_t sliceBudget, float gain,
        rhi::ICommandContext &commands)
    {
        const auto cascadeCount = m_vctCascadeCount;
        const auto resolution = m_vctResolution;
        if (gain == 0.0f) m_vctBounceCascade = 3;
        if (gain > 0.0f && m_vctBounceCascade >= cascadeCount)
        {
            for (std::uint32_t offset = 0; offset < cascadeCount; ++offset)
            {
                const auto index = (m_vctNextBounceCascade + offset) % cascadeCount;
                auto &cascade = m_vctCascades[index];
                if (cascade.rebuilding || !cascade.secondaryDirty ||
                    (!cascade.geometryReady && !cascade.deferredPublication)) continue;
                m_vctBounceCascade = index;
                m_vctBounceLightingSignature = cascade.lightingSignature;
                cascade.nextBounceSlice = 0;
                // Never gather from the published field: it includes secondary
                // light and would introduce unbounded history-dependent bounces.
                PublishVctCascade(index, 0.0f, commands, true);
                break;
            }
        }
        if (m_vctBounceCascade < cascadeCount)
        {
            const ScopedGpuTiming bounceTiming(commands, "RHI VCT Secondary Gather");
            auto &cascade = m_vctCascades[m_vctBounceCascade];
            const auto slices = std::min(sliceBudget, resolution - cascade.nextBounceSlice);
            const glm::uvec4 params(resolution, 0u, 1u, cascade.nextBounceSlice);
            auto &buffer = AcquireVctBuffer(m_vctBufferCursor++);
            m_device->UpdateBuffer(buffer.Get(), 0, Bytes(params));
            commands.BindPipeline(m_vctBouncePipeline.Get());
            commands.BindUniformBuffer(0, buffer.Get());
            commands.BindStorageImage(1, cascade.surfaceRecord.Get());
            commands.BindStorageImage(2, cascade.accumulation[3].Get());
            commands.BindStorageImage(3, m_vctSecondaryScratch.Get());
            for (std::uint32_t direction = 0; direction < 6; ++direction)
                commands.BindTexture(7 + direction, m_vctInjectionAtlases[direction].Get(), m_vctVolumeSampler.Get());
            commands.Dispatch((resolution + 3) / 4, (resolution + 3) / 4, slices / 4);
            commands.ShaderMemoryBarrier();
            cascade.nextBounceSlice += slices;
            m_frameStats.vctSecondarySlices += slices;
            if (cascade.nextBounceSlice == resolution)
            {
                std::swap(cascade.secondaryVolume, m_vctSecondaryScratch);
                // Secondary light can propagate outside the direct relight box.
                cascade.fullPublication = true;
                cascade.secondaryReady = true;
                cascade.secondaryDirty = cascade.relightPending || cascade.lightingSignature != m_vctBounceLightingSignature;
                PublishVctCascade(m_vctBounceCascade, cascade.pendingSecondaryBounce, commands);
                cascade.appliedSecondaryBounce = cascade.pendingSecondaryBounce;
                cascade.geometryReady = true;
                cascade.contentSignature = cascade.pendingSignature;
                cascade.origin = cascade.pendingOrigin;
                cascade.size = cascade.pendingSize;
                cascade.valid = true;
                cascade.deferredPublication = false;
                ++m_frameStats.vctSecondaryPublications;
                m_vctNextBounceCascade = (m_vctBounceCascade + 1) % cascadeCount;
                const auto completed = m_vctBounceCascade;
                m_vctBounceCascade = 3;
                return completed;
            }
        }
        return cascadeCount;
    }

    rhi::Buffer &BasicRenderer::AcquireVctBuffer(std::size_t index)
    {
        constexpr std::size_t vctParameterBufferSize = 4096;
        static_assert(sizeof(VctVoxelParameters) <= vctParameterBufferSize);
        static_assert(sizeof(VctTraceParameters) <= vctParameterBufferSize);
        static_assert(sizeof(VctTemporalParameters) <= vctParameterBufferSize);
        while (m_vctBuffers.size() <= index)
            m_vctBuffers.emplace_back(*m_device, m_device->CreateBuffer(
                {vctParameterBufferSize, rhi::BufferUsage::Uniform, "VCT pass parameters"}));
        return m_vctBuffers[index];
    }

    void BasicRenderer::ResetVctResources()
    {
        for (auto &cascade : m_vctCascades)
        {
            for (auto &texture : cascade.accumulation) texture.Reset();
            cascade = {};
        }
        for (auto &texture : m_vctRadianceAtlases) texture.Reset();
        for (auto &texture : m_vctInjectionAtlases) texture.Reset();
        m_vctSecondaryScratch.Reset();
        m_vctBounceCascade = 3;
        m_vctNextBounceCascade = 0;
        m_vctProbeRadiance.Reset(); m_vctProbeVisibility.Reset();
        m_vctCacheOriginSize = glm::vec4(0.0f); m_vctCacheConfiguration = glm::vec4(0.0f);
        m_vctProbeSchedule.Reset(); m_vctNextCascade = 0; m_vctHistoryOwner = nullptr;
        for (auto &target : m_vctTraceTargets) target.Reset();
        m_vctCompositeTarget.Reset();
        for (auto &texture : m_vctHistoryTargets) texture.Reset();
        for (auto &texture : m_vctMetadataTargets) texture.Reset();
        m_vctResolution = m_vctCascadeCount = 0;
        m_vctHistoryIndex = 0;
        m_vctHistoryValid = false; m_vctReactiveFrames = 0;
    }

    bool BasicRenderer::SurfaceCacheActive() const noexcept
    {
        return m_surfaceCache && m_surfaceCacheFrame == m_frameIndex && m_surfaceCache->Lookup().Valid();
    }

    SurfaceCacheLightingInputs BasicRenderer::SurfaceCacheInputs(const BasicLighting &lighting,
                                                                 const VoxelSceneSettings &settings) const
    {
        // The cache stands in for the voxels' own direct light (VCTRelight.slang), so it lights as their injection does
        // (VctLightingParameters): the scene's sun unless Baked, and local lights only when injected, scaled by the
        // local light bounce. Unlike the voxels, it shades lights by their profiles and shadows them per texel.
        SurfaceCacheLightingInputs inputs;
        std::uint64_t signature = 14695981039346656037ull;
        inputs.sun = lighting.directionalIntensity > 0.0f && !lighting.bakedLighting.DirectionalBaked();
        if (inputs.sun)
        {
            inputs.sunDirection = glm::normalize(lighting.directionalDirection);
            inputs.sunRadiance = lighting.directionalColor * lighting.directionalIntensity;
            HashVctValue(signature, inputs.sunDirection);
            HashVctValue(signature, inputs.sunRadiance);
        }
        if (inputs.sun && lighting.shadowsEnabled)
        {
            inputs.virtualShadows = m_directionalShadowReceivers;
            HashVctValue(signature, bool(inputs.virtualShadows));
            // Beyond the virtual shadow maps' pages: the coarsest finished cascade's injection shadow (the voxels'
            // own), from last frame. Its matrix moves with the cascade; the rolling relight catches up with it.
            for (std::uint32_t index = m_vctCascadeCount; index-- > 0;)
            {
                const auto &cascade = m_vctCascades[index];
                if (!cascade.valid || !cascade.shadowDepth || !cascade.shadowReady || cascade.rebuilding)
                    continue;
                inputs.sunShadow.depth = cascade.shadowDepth.Get();
                inputs.sunShadow.matrix = cascade.pendingShadowMatrix;
                inputs.sunShadow.flipY = true;
                inputs.sunShadow.depthScale = m_device->UsesZeroToOneClipDepth() ? 1.0f : 0.5f;
                inputs.sunShadow.depthBias = m_device->UsesZeroToOneClipDepth() ? 0.0f : 0.5f;
                inputs.sunShadow.resolution = 1024;
                HashVctValue(signature, cascade.pendingSize);
                break;
            }
        }
        if (settings.injectLocalLights)
        {
            // The lights reaching the grid around the camera, in scene order (a stable order relights only the cards
            // of lights that change).
            const float reach = std::max(settings.volumeSize, 4.0f) * std::pow(3.0f, float(std::max(settings.cascades, 1u)) - 1.0f);
            auto &profileSlots = m_lightProfiles->Slots();
            const auto append = [&](const BasicPointLight &light, glm::vec4 directionSpot, glm::vec2 cone, bool profiled)
            {
                if (inputs.localLights.size() >= SurfaceCacheLighting::MaxLocalLights || light.intensity <= 0.0f ||
                    light.range <= 0.0f || glm::length(light.position - lighting.cameraPosition) >= light.range + reach)
                    return;
                SurfaceCacheLocalLight entry;
                entry.positionRange = {light.position, light.range};
                entry.directionSpot = directionSpot;
                entry.cone = {cone, 0.0f, 0.0f};
                const int layer = profiled ? profileSlots.Acquire(light.profile.profile) : -1;
                if (layer >= 0)
                {
                    const auto basis = OrthonormalProfileBasis(light.profile.axis, light.profile.right);
                    entry.colorIntensity = {light.color, light.intensity * settings.localLightBounce};
                    entry.profileAxisLayer = {basis.first, float(layer)};
                    entry.profileRight = {basis.second, 0.0f};
                }
                else
                    entry.colorIntensity = {light.color, light.UnshapedIntensity() * settings.localLightBounce};
                inputs.localLights.push_back(entry);
            };
            for (const auto &light : lighting.pointLights) append(light, glm::vec4(0.0f), glm::vec2(0.0f), true);
            for (const auto &spot : lighting.spotLights) append(spot.light, glm::vec4(spot.direction, 1.0f), spot.cone.Cosines(), true);
            // As the voxels light them: a rectangle as a spot spanning its front hemisphere.
            for (const auto &rect : lighting.rectLights) append(rect.light, glm::vec4(rect.direction, 1.0f), glm::vec2(0.0f), false);
            inputs.profiles = m_lightProfiles->Texture(m_fallbackTexture.Get());
            if (m_lastVoxelScene && m_lastVoxelScene->Valid())
                inputs.voxelScene = *m_lastVoxelScene;
        }
        inputs.signature = signature;
        return inputs;
    }

    void BasicRenderer::RelightVctCascade(std::uint32_t index, const BasicLighting &lighting,
        float localLightBounce, rhi::ICommandContext &commands)
    {
        auto &cascade = m_vctCascades[index];
        const auto resolution = m_vctResolution;
        const ScopedGpuTiming relightTiming(commands, "RHI VCT Surface Relight");
        // Consume the latest local lights even if geometry took
        // multiple frames. Directional shadows match their snapshot.
        auto relevant = VctRelevantLighting(lighting, cascade.pendingOrigin, cascade.pendingSize, localLightBounce);
        cascade.pendingLighting.pointLights = std::move(relevant.pointLights);
        cascade.pendingLighting.spotLights = std::move(relevant.spotLights);
        cascade.pendingLighting.rectLights = std::move(relevant.rectLights);
        const auto params = VctLightingParameters(cascade.pendingLighting, cascade.pendingInjectLocalLights,
            cascade.pendingOrigin, cascade.pendingSize, resolution, cascade.pendingShadowMatrix,
            /*flipY=*/true, m_device->UsesZeroToOneClipDepth());
        const auto previous = VctLightingParameters(cascade.publishedLighting, cascade.publishedInjectLocalLights,
            cascade.pendingOrigin, cascade.pendingSize, resolution, cascade.pendingShadowMatrix,
            /*flipY=*/true, m_device->UsesZeroToOneClipDepth());
        const auto changedRegion = VctChangedLightRegion(
            {previous.localLights.data(), previous.localLightCount.x},
            {params.localLights.data(), params.localLightCount.x}, cascade.pendingOrigin,
            cascade.pendingSize, resolution, cascade.fullRelight);
        // The surface cache's rolling refresh: one slab of the cascade per relight follows the cache's light.
        constexpr std::uint32_t CacheSlabs = 8;
        const bool fromCache = SurfaceCacheActive() && m_vctRelightSurfaceCachePipeline;
        auto region = changedRegion;
        if (fromCache)
        {
            region = VctUnionRegion(region, VctSlabRegion(cascade.cacheSlab, CacheSlabs, resolution));
            cascade.cacheSlab = (cascade.cacheSlab + 1) % CacheSlabs;
            cascade.lastCacheRefreshFrame = m_frameIndex;
        }
        cascade.publicationDirty = VctUnionRegion(cascade.publicationDirty, region);
        if (region.VoxelCount() != 0)
        {
            if (index + 1 == m_vctCascadeCount && cascade.valid && m_vctCacheOriginSize.w > 0)
            {
                const auto low = glm::uvec3(glm::max(glm::ivec3(region.origin) * 16 / int(resolution) - 1, glm::ivec3(0)));
                const auto high = glm::uvec3(glm::min((glm::ivec3(region.origin + region.extent) * 16 + int(resolution) - 1) / int(resolution) + 1, glm::ivec3(16)));
                m_vctProbeSchedule.Prioritize(low, high);
            }
            m_frameStats.vctRelitVoxels += region.VoxelCount();
            ++m_frameStats.vctRelightDispatches;
            auto &buffer = AcquireVctBuffer(m_vctBufferCursor++);
            m_device->UpdateBuffer(buffer.Get(), 0, Bytes(params));
            const auto lightingBufferHandle = buffer.Get();
            auto &regionBuffer = AcquireVctBuffer(m_vctBufferCursor++);
            m_device->UpdateBuffer(regionBuffer.Get(), 0, Bytes(region));
            commands.BindPipeline(fromCache ? m_vctRelightSurfaceCachePipeline.Get() : m_vctRelightPipeline.Get());
            if (fromCache)
                m_surfaceCache->BindLookup(commands);
            commands.BindUniformBuffer(0, lightingBufferHandle); commands.BindUniformBuffer(4, regionBuffer.Get());
            commands.BindStorageImage(1, cascade.surfaceRecord.Get());
            commands.BindStorageImage(2, cascade.accumulation[3].Get());
            commands.BindStorageImage(3, cascade.directVolume.Get());
            for (std::uint32_t slot = 10; slot <= 13; ++slot)
                commands.BindTexture(slot, cascade.shadowDepth ? cascade.shadowDepth.Get() : m_fallbackDataTexture.Get(), m_shadowSampler.Get());
            commands.Dispatch((region.extent.x + 3) / 4, (region.extent.y + 3) / 4, (region.extent.z + 3) / 4);
            commands.ShaderMemoryBarrier();
        }
        cascade.publishedLighting = cascade.pendingLighting;
        if (cascade.valid && (cascade.contentSignature != cascade.pendingSignature ||
            cascade.lightingSignature != VctLightingSignature(cascade.publishedLighting, cascade.pendingInjectLocalLights)))
        {
            // Deferred rebuilds keep a complete old field and then blend to a
            // complete replacement using the configured temporal weight. Fast
            // reactive decay is only needed for immediate direct relighting.
            if (!cascade.deferredPublication) m_vctReactiveFrames = 8;
            // A relight updates pending injection, not publication readiness.
            // Keep rebuilt geometry deferred until its secondary field finishes.
        }
        cascade.publishedInjectLocalLights = cascade.pendingInjectLocalLights;
        cascade.lightingSignature = VctLightingSignature(cascade.publishedLighting, cascade.pendingInjectLocalLights);
        cascade.directionalSignature = VctLightingSignature(cascade.publishedLighting, false);
        cascade.relightPending = false;
    }

    void BasicRenderer::PublishVctCascade(std::uint32_t index, float gain, rhi::ICommandContext &commands, bool staging)
    {
        auto &cascade = m_vctCascades[index];
        auto &destination = staging ? m_vctInjectionAtlases : m_vctRadianceAtlases;
        const auto resolution = m_vctResolution;
        const auto destinationCascade = staging ? 0u : index;
        // The shared staging field has a different owner at each gather. Gain
        // edits and new secondary volumes also have full-volume dependencies.
        auto region = !m_incrementalVctPublication || staging || !cascade.valid || cascade.fullPublication || gain != cascade.appliedSecondaryBounce
            ? VctRelightRegion{{0,0,0,0}, {resolution,resolution,resolution,0}}
            : VctResolveRegion(cascade.publicationDirty, resolution);
        if (!region.VoxelCount()) return;
        ++m_frameStats.vctPublications;
        m_frameStats.vctPublishedVoxels += region.VoxelCount();
        const VctResolveParameters resolve{
            resolution, destinationCascade * resolution, gain, 1, region};
        auto &resolveBuffer = AcquireVctBuffer(m_vctBufferCursor++);
        m_device->UpdateBuffer(resolveBuffer.Get(), 0, Bytes(resolve));
        std::array<rhi::TextureHandle, 6> destinations;
        for (std::size_t direction = 0; direction < destination.size(); ++direction)
            destinations[direction] = destination[direction].Get();
        for (auto &atlas : destination)
        {
            commands.BindPipeline(m_vctResolvePipeline.Get());
            commands.BindUniformBuffer(0, resolveBuffer.Get());
            for (std::size_t channel = 0; channel < 4; ++channel)
                commands.BindStorageImage(static_cast<std::uint32_t>(1 + channel), cascade.accumulation[channel].Get());
            commands.BindStorageImage(5, atlas.Get());
            commands.BindStorageImage(6, cascade.secondaryVolume.Get());
            commands.BindStorageImage(7, cascade.directVolume.Get());
            commands.BindTexture(8, cascade.surfaceRecord.Get(), m_shadowSampler.Get());
            commands.Dispatch((region.extent.x + 3) / 4, (region.extent.y + 3) / 4, (region.extent.z + 3) / 4);
        }
        commands.ComputeImageBarrier(destinations);
        const auto maximumMip = static_cast<std::uint32_t>(std::floor(std::log2(resolution)));
        for (std::uint32_t mip = 1; mip <= maximumMip; ++mip)
        {
            region = VctNextMipRegion(region);
            for (std::size_t direction = 0; direction < destination.size(); ++direction)
            {
                const std::uint32_t mipSize = std::max(1u, resolution >> mip);
                const VctMipParameters params{static_cast<std::uint32_t>(direction / 2),
                    direction % 2 == 0 ? 1 : -1,
                    destinationCascade, mipSize, mip - 1, {}, region};
                auto &buffer = AcquireVctBuffer(m_vctBufferCursor++);
                m_device->UpdateBuffer(buffer.Get(), 0, Bytes(params));
                commands.BindPipeline(m_vctDirectionalMipPipeline.Get());
                commands.BindUniformBuffer(0, buffer.Get());
                commands.BindTexture(1, destination[direction].Get(), m_vctVolumeSampler.Get());
                commands.BindStorageImage(2, destination[direction].Get(), mip);
                commands.Dispatch((region.extent.x + 3) / 4, (region.extent.y + 3) / 4, (region.extent.z + 3) / 4);
            }
            commands.ComputeImageBarrier(destinations);
        }
        if (!staging)
        {
            cascade.publicationDirty = {};
            cascade.fullPublication = false;
        }
    }

    BasicRenderer::VoxelSceneSettings BasicRenderer::VoxelSceneFor(const BasicPostProcessEffect &effect) const
    {
        VoxelSceneSettings settings;
        settings.owner = effect.historyOwner;
        if (effect.type == BasicPostProcessEffectType::DDGI)
        {
            const auto ddgi = DecodeDdgiPacket(effect);
            const auto &voxels = ddgi.voxels;
            settings.resolution = static_cast<std::uint32_t>(voxels.resolution);
            settings.cascades = static_cast<std::uint32_t>(voxels.cascades);
            settings.volumeSize = voxels.volumeSize;
            settings.updateSpeed = VctUpdateSpeed(voxels.updateSpeed);
            settings.commandBudget = static_cast<std::uint32_t>(voxels.commandBudget);
            settings.injectLocalLights = voxels.injectLocalLights;
            settings.localLightBounce = voxels.localLightBounce;
            // DDGI's own bounces replace the voxel scene's secondary bounce, which would count that bounce twice.
            settings.secondaryBounce = ddgi.multipleBounces ? 0.0f : voxels.secondaryBounce;
            settings.surfaceCache = ddgi.surfaceCache.enabled && m_surfaceCache && m_vctRelightSurfaceCachePipeline;
            return settings;
        }
        // VCT GI lanes (RhiPostProcessAdapter): 0.x volume size, 2.x resolution, 2.y cascades, 2.w refresh interval,
        // 3.w voxelization command budget, 4.x world cache, 4.y cache size, 4.w local light injection, 5.x local
        // light bounce minus one, 5.y secondary bounce, 5.z update speed minus one.
        settings.resolution = static_cast<std::uint32_t>(std::clamp(effect.parameters[2].x, 32.0f, 128.0f));
        settings.cascades = static_cast<std::uint32_t>(std::clamp(effect.parameters[2].y, 1.0f, 3.0f));
        settings.volumeSize = effect.parameters[0].x;
        settings.updateSpeed = VctUpdateSpeed(1.0f + effect.parameters[5].z);
        // Strength changes reuse the original injection and cached unit bounce.
        settings.updateInterval = VctUpdateInterval(static_cast<std::uint32_t>(
            std::clamp(effect.parameters[2].w, 1.0f, 1024.0f)), settings.updateSpeed);
        settings.commandBudget = static_cast<std::uint32_t>(std::clamp(effect.parameters[3].w, 1.0f, 256.0f));
        settings.worldCache = effect.parameters[4].x > 0.5f && bool(m_vctProbePipeline);
        settings.cacheSize = effect.parameters[4].y;
        settings.injectLocalLights = effect.parameters[4].w > 0.5f;
        settings.localLightBounce = std::clamp(1.0f + effect.parameters[5].x, 0.0f, 16.0f);
        settings.secondaryBounce = std::clamp(effect.parameters[5].y, 0.0f, 1.0f);
        return settings;
    }

    std::uint32_t BasicRenderer::UpdateVoxelScene(const VoxelSceneSettings &settings, const BasicLighting &lighting,
                                                  std::span<const BasicDraw> draws, rhi::ICommandContext &commands)
    {
        if (!m_vctVoxelizationPipeline || !m_vctResolvePipeline || !m_vctDirectionalMipPipeline ||
            !m_vctBouncePipeline || !m_vctRelightPipeline)
            return 0;
        // VCT GI and DDGI share one field per frame; the first to ask advances it.
        if (m_voxelSceneFrame == m_frameIndex)
            return m_voxelSceneCascades;
        m_voxelSceneFrame = m_frameIndex;
        const ScopedGpuTiming voxelTiming(commands, "RHI Voxel Scene");
        const auto resolution = settings.resolution;
        const bool useCache = settings.worldCache;
        // Keep local voxel detail when enabling the cache. Reserve the last
        // slot for its stationary source, adding a slot when capacity permits.
        const auto cascadeCount = std::min(settings.cascades + (useCache ? 1u : 0u), 3u);
        const glm::vec4 cacheConfiguration(useCache ? 1.0f : 0.0f, settings.cacheSize, settings.volumeSize,
                                           static_cast<float>(settings.cascades));
        if (resolution != m_vctResolution || cascadeCount != m_vctCascadeCount ||
            cacheConfiguration != m_vctCacheConfiguration || settings.owner != m_vctHistoryOwner)
        {
            ResetVctResources();
            m_vctCacheConfiguration = cacheConfiguration; m_vctHistoryOwner = settings.owner;
            m_vctResolution = resolution;
            m_vctCascadeCount = cascadeCount;
            for (std::uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
                for (std::size_t channel = 0; channel < 4; ++channel)
                    m_vctCascades[cascade].accumulation[channel] = rhi::Texture(
                        *m_device, m_device->CreateTexture({.width = resolution, .height = resolution,
                            .format = rhi::Format::R32Uint, .usage = rhi::TextureUsage::Sampled,
                            .debugName = "VCT accumulation", .sampled = true, .depth = resolution,
                            .storage = true, .mipLevels = 1}));
            for (std::uint32_t index = 0; index < cascadeCount; ++index)
            {
                auto &cascade = m_vctCascades[index];
                cascade.surfaceRecord = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = resolution, .height = resolution, .format = rhi::Format::R32Uint,
                     .usage = rhi::TextureUsage::Sampled, .debugName = "VCT surface record",
                     .sampled = true, .depth = resolution, .storage = true}));
                cascade.directVolume = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = resolution, .height = resolution, .format = rhi::Format::R16G16B16A16Float,
                     .usage = rhi::TextureUsage::Sampled, .debugName = "VCT cached direct lighting",
                     .sampled = true, .depth = resolution, .storage = true}));
                cascade.secondaryVolume = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = resolution, .height = resolution, .format = rhi::Format::R16G16B16A16Float,
                     .usage = rhi::TextureUsage::Sampled, .debugName = "VCT cached secondary bounce",
                     .sampled = true, .depth = resolution, .storage = true}));
            }
            const auto mipLevels = 1u + static_cast<std::uint32_t>(std::floor(std::log2(resolution)));
            for (std::size_t direction = 0; direction < m_vctRadianceAtlases.size(); ++direction)
                m_vctRadianceAtlases[direction] = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = resolution, .height = resolution,
                     .format = rhi::Format::R16G16B16A16Float, .usage = rhi::TextureUsage::Sampled,
                     .debugName = "VCT directional radiance atlas", .sampled = true,
                     .depth = resolution * cascadeCount, .storage = true, .mipLevels = mipLevels}));
            m_vctSecondaryScratch = rhi::Texture(*m_device, m_device->CreateTexture(
                {.width = resolution, .height = resolution, .format = rhi::Format::R16G16B16A16Float,
                 .usage = rhi::TextureUsage::Sampled, .debugName = "VCT secondary scratch",
                 .sampled = true, .depth = resolution, .storage = true}));
            // Immutable first-bounce snapshot for the active secondary gather.
            for (auto &texture : m_vctInjectionAtlases)
                texture = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = resolution, .height = resolution, .format = rhi::Format::R16G16B16A16Float,
                     .usage = rhi::TextureUsage::Sampled, .debugName = "VCT secondary source snapshot",
                     .sampled = true, .depth = resolution, .storage = true, .mipLevels = mipLevels}));
            for (auto *texture : {&m_vctProbeRadiance, &m_vctProbeVisibility})
                *texture = rhi::Texture(*m_device, m_device->CreateTexture(
                    {.width = 16, .height = 16, .format = rhi::Format::R16G16B16A16Float,
                     .usage = rhi::TextureUsage::Sampled, .debugName = "VCT stationary probes",
                     .sampled = true, .depth = 96, .storage = true}));
        }
        m_vctBufferCursor = 0;
        if (m_vctReactiveFrames) --m_vctReactiveFrames;
        const float baseSize = std::max(settings.volumeSize, 4.0f);
        if (useCache && m_vctCacheOriginSize.w == 0.0f)
        {
            const float size = std::max(std::clamp(settings.cacheSize, 16.0f, 4096.0f), baseSize * std::pow(3.0f, static_cast<float>(settings.cascades) - 1.0f));
            const float snap = size / 16.0f;
            m_vctCacheOriginSize = glm::vec4(glm::floor(lighting.cameraPosition / snap) * snap - glm::vec3(size * 0.5f), size);
        }
        const float localLightBounce = settings.localLightBounce;
        const float secondaryBounce = settings.secondaryBounce;
        auto contentSignature = VctContentSignature(draws, lighting);
        // Progressive jobs borrow meshes from the current scene. Validate their
        // identities using only live draws before touching any queued pointer.
        // Revisions also distinguish a replacement allocated at the same address.
        std::unordered_map<const BasicMesh *, std::uint64_t> liveMeshes;
        // Textures too: a scene texture can be replaced (a reload, a block-compressed upload), after which the old
        // one is released once every renderer has prepared past it, and a queued draw still binding it would fail.
        std::unordered_set<std::uint64_t> liveTextures;
        for (const auto &draw : draws)
            if (draw.mesh && draw.contributesToGi && draw.surfaceType != 1 && draw.alphaMode != 2)
            {
                liveMeshes.emplace(draw.mesh, draw.mesh->GetRevision());
                ForEachDrawTexture(draw, [&](rhi::TextureHandle texture) { liveTextures.insert(VctTextureKey(texture)); });
            }
        const float updateSpeed = settings.updateSpeed;
        // Strength changes reuse the original injection and cached unit bounce.
        const auto updateInterval = settings.updateInterval;
        std::size_t rebuildIndex = cascadeCount;
        for (std::uint32_t index = 0; index < cascadeCount; ++index)
        {
            auto &cascade = m_vctCascades[index];
            if (cascade.rebuilding && (std::ranges::any_of(cascade.pendingMeshes,
                [&](const auto &mesh) {
                    const auto live = liveMeshes.find(mesh.first);
                    return live == liveMeshes.end() || live->second != mesh.second;
                }) || std::ranges::any_of(cascade.pendingTextures, [&](std::uint64_t texture) {
                    return !liveTextures.contains(texture);
                })))
            {
                cascade.pendingDraws.clear();
                cascade.pendingMeshes.clear();
                cascade.pendingTextures.clear();
                cascade.rebuilding = false;
                // Only the pending job borrowed these meshes. The published
                // radiance is independent GPU data and remains usable until a
                // replacement is ready, even if the pending scene changes.
                cascade.geometryReady = false;
                cascade.secondaryDirty = false;
                cascade.deferredPublication = false;
                if (m_vctBounceCascade == index) m_vctBounceCascade = 3;
            }
            const bool stationary = useCache && index + 1 == cascadeCount;
            const float size = stationary ? m_vctCacheOriginSize.w : baseSize * std::pow(3.0f, static_cast<float>(index));
            const glm::vec3 desired = stationary ? glm::vec3(m_vctCacheOriginSize) :
                detail::VctVolumeOrigin(lighting.cameraPosition, size, resolution,
                                        cascade.origin, cascade.valid && cascade.size == size);
            const bool intervalElapsed = !cascade.valid ||
                m_frameIndex - cascade.lastUpdateFrame >= updateInterval;
            auto currentLighting = VctRelevantLighting(lighting, desired, size, localLightBounce);
            const bool injectLocal = settings.injectLocalLights;
            const auto lightSignature = VctLightingSignature(currentLighting, injectLocal);
            const auto directionalSignature = VctLightingSignature(currentLighting, false);
            const bool geometryChanged = !cascade.geometryReady || cascade.size != size ||
                glm::any(glm::notEqual(cascade.origin, desired)) || cascade.contentSignature != contentSignature;
            const bool lightingChanged = cascade.lightingSignature != lightSignature;
            // With the surface cache, valid cascades also refresh a slab of their direct light every few frames: the
            // cache relights its cards progressively, and the voxels follow (RelightVctCascade).
            constexpr std::uint64_t CacheRefreshInterval = 4;
            const bool cacheRefresh = settings.surfaceCache && SurfaceCacheActive() && cascade.valid &&
                cascade.geometryReady && m_frameIndex - cascade.lastCacheRefreshFrame >= CacheRefreshInterval;
            const bool requiresRefresh = geometryChanged || lightingChanged || cacheRefresh;
            // Direct relighting and secondary gathering have independent
            // lifetimes. A light edit must not restart either geometry or gathering.
            if (!cascade.rebuilding && !cascade.deferredPublication && intervalElapsed && requiresRefresh)
            {
                if (geometryChanged) ++m_frameStats.vctGeometryBuilds;
                const bool shadowChanged = geometryChanged || VctShadowSignature(cascade.publishedLighting) != VctShadowSignature(currentLighting);
                // Relocated/rebuilt geometry needs a complete secondary field
                // before replacing the old world-space result. Light or content
                // edits during camera motion must not publish a direct-only gap.
                cascade.deferredPublication = geometryChanged && cascade.valid && secondaryBounce > 0;
                cascade.geometryReady = !geometryChanged;
                cascade.fullRelight = geometryChanged || cascade.directionalSignature != directionalSignature;
                cascade.relightPending = true;
                cascade.pendingOrigin = desired;
                cascade.pendingSize = size;
                cascade.nextDraw = 0;
                cascade.nextVoxelIndex = 0;
                cascade.pendingSignature = contentSignature;
                cascade.pendingGraphTime=ShaderGraphTimeSeconds();
                cascade.pendingDraws.clear();
                cascade.pendingMeshes.clear();
                cascade.pendingTextures.clear();
                // Both passes only draw what reaches the cascade: casters in its injection shadow, which covers its
                // volume. Streamed worlds hold hundreds of thousands of foliage instances, almost all outside it.
                const ClipFrustum queueFrustum(VctInjectionShadowMatrix(desired, size, currentLighting));
                const float voxelSize = size / static_cast<float>(std::max(resolution, 1u));
                if (geometryChanged || shadowChanged) for (const auto &draw : draws)
                {
                    // This queue survives across frames. Animated meshes are
                    // disposable cache entries and must not be retained here,
                    // including for the GI injection shadow pass. Use the same
                    // eligibility as the content signature and voxelization.
                    if (!draw.contributesToGi || draw.surfaceType == 1 || draw.alphaMode == 2 ||
                        !draw.mesh || !draw.mesh->IsValid() || !queueFrustum.Intersects(draw))
                        continue;
                    cascade.pendingMeshes.emplace_back(draw.mesh, draw.mesh->GetRevision());
                    ForEachDrawTexture(draw, [&](rhi::TextureHandle texture) {
                        cascade.pendingTextures.push_back(VctTextureKey(texture));
                    });
                    if (draw.instanceModels && !draw.instanceModels->empty())
                    {
                        // An instance's bounding sphere lies within one radius of its origin (the mesh origin is
                        // inside its bounds), so a sphere of twice that radius about the origin holds it.
                        const float reach = draw.maxInstanceRadius > 0.0f ? draw.maxInstanceRadius * 2.0f : -1.0f;
                        auto lodDraw = draw;
                        ApplyVctInstanceLod(lodDraw, voxelSize);
                        for (const auto &model : *draw.instanceModels)
                        {
                            if (reach > 0.0f)
                            {
                                BasicDraw bounds;
                                bounds.shadowBoundsCenter = glm::vec3(model[3]);
                                bounds.shadowBoundsRadius = reach;
                                if (!queueFrustum.Intersects(bounds))
                                    continue;
                            }
                            auto instance = lodDraw; instance.model = model;
                            instance.instanceModels.reset();
                            instance.shadowBoundsCenter = glm::vec3(model[3]);
                            instance.shadowBoundsRadius = reach;
                            cascade.pendingDraws.push_back(std::move(instance));
                        }
                    }
                    else cascade.pendingDraws.push_back(draw);
                }
                cascade.pendingLighting = std::move(currentLighting);
                cascade.pendingInjectLocalLights = settings.injectLocalLights;
                cascade.pendingSecondaryBounce = secondaryBounce;
                cascade.secondaryPass = false;
                // A cache refresh alone changes direct light by a slab's worth: the secondary field keeps its gather.
                if (geometryChanged || lightingChanged) cascade.secondaryDirty = true;
                if (geometryChanged)
                {
                    cascade.fullPublication = true;
                    cascade.secondaryReady = false;
                    cascade.nextBounceSlice = 0;
                    if (m_vctBounceCascade == index) m_vctBounceCascade = 3;
                }
                if (geometryChanged) commands.ClearStorageImageUint(cascade.surfaceRecord.Get());
                cascade.nextShadowDraw = 0;
                cascade.nextShadowIndex = 0;
                cascade.shadowReady = !lighting.shadowsEnabled || lighting.directionalIntensity <= 0.0f || !shadowChanged;
                if (cascade.geometryReady) cascade.nextDraw = cascade.pendingDraws.size();
                cascade.rebuilding = true;
                if (geometryChanged) for (auto &texture : cascade.accumulation) commands.ClearStorageImageUint(texture.Get());
            }
            if (!cascade.rebuilding && !cascade.deferredPublication && cascade.valid && cascade.appliedSecondaryBounce != secondaryBounce &&
                (cascade.secondaryReady || secondaryBounce == 0.0f))
            {
                cascade.secondaryPass = true;
                cascade.rebuilding = true;
            }
            cascade.pendingSecondaryBounce = secondaryBounce;
        }
        // Speed must also advance small scenes through publication stages;
        // larger draw budgets alone do nothing when there are only a few draws.
        // Share bounded work across all stages/cascades serviced this frame.
        std::uint32_t remainingIndices = VctUpdateBudget(65536, updateSpeed) * 3;
        std::uint32_t remainingCommands = 2 * VctUpdateBudget(
            settings.commandBudget, updateSpeed);
        const auto bounceSliceBudget = VctBounceSlices(resolution, updateSpeed);
        const auto workSteps = static_cast<std::uint32_t>(std::ceil(std::max(1.0f, updateSpeed)));
        for (std::uint32_t step = 0; step < workSteps; ++step)
        {
            rebuildIndex = cascadeCount;
            // Cascades that never published go first, finest first: the GI reads cascades from the finest outward
            // and has none until the finest is valid. Afterwards round-robin publication prevents a moving near field
            // starving the cache source.
            for (std::uint32_t index = 0; index < cascadeCount && rebuildIndex == cascadeCount; ++index)
                if (m_vctCascades[index].rebuilding && !m_vctCascades[index].valid) rebuildIndex = index;
            for (std::uint32_t offset = 0; offset < cascadeCount && rebuildIndex == cascadeCount; ++offset)
            {
                const auto index = (m_vctNextCascade + offset) % cascadeCount;
                if (m_vctCascades[index].rebuilding) rebuildIndex = index;
            }
            // Cached first-bounce relighting takes precedence over geometry and
            // secondary refinement. It never writes the shared staging field.
            for (std::uint32_t offset = 0; offset < cascadeCount; ++offset)
            {
                const auto index = (m_vctNextCascade + offset) % cascadeCount;
                const auto &candidate = m_vctCascades[index];
                if (candidate.rebuilding && candidate.geometryReady && candidate.relightPending)
                    { rebuildIndex = index; break; }
            }
            // The injection shadow is fitted to the voxel volume, never the view
            // frustum. Each cascade caches its shadow map independently.
            constexpr std::uint32_t giShadowResolution = 1024;
            // A draw-count budget cannot bound a large imported mesh. Share a
            // triangle budget between shadow injection and voxelization, and retain
            // an index cursor so every triangle is eventually submitted exactly once.
            constexpr std::uint32_t maxIndicesPerDraw = 32768 * 3;
            if (rebuildIndex < cascadeCount && !m_vctCascades[rebuildIndex].shadowReady)
            {
                auto &cascade = m_vctCascades[rebuildIndex];
                if (!cascade.shadowDepth)
                {
                    cascade.shadowDepth = rhi::Texture(*m_device, m_device->CreateTexture(
                        {giShadowResolution, giShadowResolution, rhi::Format::D32Float,
                         rhi::TextureUsage::DepthStencilAttachment, "VCT world shadow depth", true}));
                    cascade.shadowColor = rhi::Texture(*m_device, m_device->CreateTexture(
                        {giShadowResolution, giShadowResolution, rhi::Format::R32Float,
                         rhi::TextureUsage::ColorAttachment, "VCT world shadow color", true}));
                }
                if (cascade.nextShadowDraw == 0 && cascade.nextShadowIndex == 0)
                    cascade.pendingShadowMatrix = VctInjectionShadowMatrix(cascade.pendingOrigin, cascade.pendingSize,
                                                                           cascade.pendingLighting);
                auto &cameraBuffer = AcquireVctBuffer(m_vctBufferCursor++);
                m_device->UpdateBuffer(cameraBuffer.Get(), 0, Bytes(cascade.pendingShadowMatrix));
                rhi::RenderingInfo shadow;
                shadow.colorAttachments = {cascade.shadowColor.Get()}; shadow.depthAttachment = cascade.shadowDepth.Get();
                shadow.width = shadow.height = giShadowResolution;
                shadow.clearColor = shadow.clearDepth = cascade.nextShadowDraw == 0 && cascade.nextShadowIndex == 0;
                shadow.clearColorValue[0] = shadow.clearDepthValue = 1.0f;
                commands.BeginRendering(shadow); commands.BindPipeline(m_shadowPipeline.Get());
                commands.BindUniformBuffer(0, cameraBuffer.Get());
                const ClipFrustum shadowFrustum(cascade.pendingShadowMatrix);
                const std::size_t budget = std::min<std::size_t>(remainingCommands, VctUpdateBudget(settings.commandBudget, updateSpeed));
                std::size_t submitted = 0;
                while (cascade.nextShadowDraw < cascade.pendingDraws.size() && submitted < budget && remainingIndices > 0)
                {
                    const auto &draw = cascade.pendingDraws[cascade.nextShadowDraw];
                    if (!draw.castsShadow || !draw.mesh || !draw.mesh->IsValid() || draw.surfaceType == 1 || draw.alphaMode == 2 ||
                        !shadowFrustum.Intersects(draw))
                    {
                        ++cascade.nextShadowDraw;
                        cascade.nextShadowIndex = 0;
                        continue;
                    }
                    auto &objectBuffer = AcquireVctBuffer(m_vctBufferCursor++);
                    m_device->UpdateBuffer(objectBuffer.Get(), 0, Bytes(BasicObjectParameters{draw.model, draw.model}));
                    commands.BindUniformBuffer(16, objectBuffer.Get());
                    auto &graphBuffer = AcquireVctBuffer(m_vctBufferCursor++);
                    // Voxel GI lights the rest pose (docs/FOLIAGE_WIND.md), so its cascades draw foliage without wind.
                    m_device->UpdateBuffer(graphBuffer.Get(),0,Bytes(ShadowMaterial(draw,cascade.pendingLighting.cameraPosition,
                                                                                    cascade.pendingGraphTime,FoliageWindFrame{})));
                    commands.BindPipeline(draw.alphaMode==1 ? m_maskedShadowPipeline.Get() : m_shadowPipeline.Get());
                    commands.BindUniformBuffer(8,graphBuffer.Get());
                    commands.BindTexture(9,draw.baseColorTexture ? draw.baseColorTexture : m_fallbackTexture.Get(),m_fallbackSampler.Get());
                    commands.BindTexture(10,draw.normalTexture ? draw.normalTexture : m_fallbackNormalTexture.Get(),m_fallbackSampler.Get());
                    commands.BindTexture(11,draw.metallicTexture ? draw.metallicTexture : m_fallbackDataTexture.Get(),m_fallbackSampler.Get());
                    commands.BindTexture(12,draw.roughnessTexture ? draw.roughnessTexture : m_fallbackDataTexture.Get(),m_fallbackSampler.Get());
                        for(unsigned i=0;i<4;++i)commands.BindTexture(22+i,draw.graphTextures[i]?draw.graphTextures[i]:m_fallbackDataTexture.Get(),m_graphSamplers[draw.graphSamplers[i]&3].Get());
                    BindMeshBuffers(commands, *draw.mesh);
                    const auto available = draw.firstIndex < draw.mesh->m_indexCount ? draw.mesh->m_indexCount - draw.firstIndex : 0u;
                    const auto count = std::min(draw.indexCount == 0 ? available : draw.indexCount, available);
                    const auto triangleIndices = count - count % 3;
                    const auto chunk = std::min({triangleIndices - cascade.nextShadowIndex, maxIndicesPerDraw, remainingIndices});
                    if (chunk)
                    {
                        commands.DrawIndexed(chunk, draw.firstIndex + cascade.nextShadowIndex);
                        cascade.nextShadowIndex += chunk;
                        remainingIndices -= chunk;
                        ++submitted; --remainingCommands;
                    }
                    if (cascade.nextShadowIndex == triangleIndices)
                    {
                        ++cascade.nextShadowDraw;
                        cascade.nextShadowIndex = 0;
                    }
                }
                commands.EndRendering();
                cascade.shadowReady = cascade.nextShadowDraw == cascade.pendingDraws.size();
            }
            if (rebuildIndex < cascadeCount && m_vctCascades[rebuildIndex].shadowReady)
            {
                auto &cascade = m_vctCascades[rebuildIndex];
                if (!cascade.secondaryPass && !cascade.geometryReady)
                {
                    const auto voxel = VctLightingParameters(cascade.pendingLighting, cascade.pendingInjectLocalLights,
                        cascade.pendingOrigin, cascade.pendingSize, resolution, cascade.pendingShadowMatrix,
                        /*flipY=*/true, m_device->UsesZeroToOneClipDepth());
                    auto &voxelBuffer = AcquireVctBuffer(m_vctBufferCursor++);
                    m_device->UpdateBuffer(voxelBuffer.Get(), 0, Bytes(voxel));
                    rhi::RenderingInfo raster;
                    raster.width = raster.height = resolution; raster.clearColor = raster.clearDepth = false;
                    raster.attachmentless = true;
                    commands.BeginRendering(raster);
                    commands.BindPipeline(m_vctVoxelizationPipeline.Get());
                    commands.BindUniformBuffer(0, voxelBuffer.Get());
                    commands.BindStorageImage(0, cascade.surfaceRecord.Get());
                    for (std::size_t channel = 0; channel < 4; ++channel)
                        commands.BindStorageImage(static_cast<std::uint32_t>(4 + channel), cascade.accumulation[channel].Get());
                    const std::size_t budget = std::min<std::size_t>(remainingCommands, VctUpdateBudget(settings.commandBudget, updateSpeed));
                    std::size_t submitted = 0;
                    while (cascade.nextDraw < cascade.pendingDraws.size() && submitted < budget && remainingIndices > 0)
                    {
                        const auto &draw = cascade.pendingDraws[cascade.nextDraw];
                        const glm::vec3 closest = glm::clamp(draw.shadowBoundsCenter, cascade.pendingOrigin,
                                                             cascade.pendingOrigin + glm::vec3(cascade.pendingSize));
                        if (!draw.contributesToGi || draw.surfaceType == 1 || draw.alphaMode == 2 || !draw.mesh || !draw.mesh->IsValid() ||
                            (draw.shadowBoundsRadius >= 0.0f &&
                             glm::dot(draw.shadowBoundsCenter - closest, draw.shadowBoundsCenter - closest) >
                                draw.shadowBoundsRadius * draw.shadowBoundsRadius))
                        {
                            ++cascade.nextDraw;
                            cascade.nextVoxelIndex = 0;
                            continue;
                        }
                        const auto objectBufferIndex = m_vctBufferCursor++;
                        auto &objectBuffer = AcquireVctBuffer(objectBufferIndex);
                        m_device->UpdateBuffer(objectBuffer.Get(), 0, Bytes(VctObjectParameters{draw.model}));
                        const auto materialBufferIndex = m_vctBufferCursor++;
                        auto &materialBuffer = AcquireVctBuffer(materialBufferIndex);
                        VctMaterialParameters material{draw.baseColor, draw.uvScale, draw.metallic,
                            draw.alphaCutoff, glm::max(draw.emission, glm::vec3(0.0f)), draw.alphaMode,
                            draw.baseColorTexture ? 1u : 0u, draw.metallicTexture ? 1u : 0u,
                            draw.metallicChannel, 1u};
                        if(draw.shaderGraphProgram) material.graph=draw.shaderGraphProgram->data;
                        material.graphCameraTime={cascade.pendingLighting.cameraPosition,cascade.pendingGraphTime};
                        material.graphFactors.x=draw.roughness;
                        material.graphFactors.y=draw.diffuseTransmissionAlbedoTint;
                        material.diffuseTransmission=glm::vec4(draw.diffuseTransmissionColor,draw.diffuseTransmission);
                        material.emissionParameters={draw.emissionTexture ? 1u : 0u, draw.emissionTexCoord == 1 ? 1u : 0u, draw.emissionChannelMask ? 1u : 0u, 0u};
                        material.emissionChannels = draw.emissionChannels;
                        commands.BindTexture(20,draw.emissionTexture ? draw.emissionTexture : m_fallbackTexture.Get(),m_fallbackSampler.Get());
                        m_device->UpdateBuffer(materialBuffer.Get(), 0, Bytes(material));
                        commands.BindUniformBuffer(1, m_vctBuffers[objectBufferIndex].Get());
                        commands.BindUniformBuffer(2, m_vctBuffers[materialBufferIndex].Get());
                        commands.BindTexture(3, draw.baseColorTexture ? draw.baseColorTexture : m_fallbackTexture.Get(),
                                             m_fallbackSampler.Get());
                        commands.BindTexture(9, draw.metallicTexture ? draw.metallicTexture : m_fallbackTexture.Get(),
                                             m_fallbackSampler.Get());
                        commands.BindTexture(14,draw.normalTexture ? draw.normalTexture : m_fallbackNormalTexture.Get(),m_fallbackSampler.Get());
                        commands.BindTexture(15,draw.roughnessTexture ? draw.roughnessTexture : m_fallbackDataTexture.Get(),m_fallbackSampler.Get());
                        for(unsigned i=0;i<4;++i)commands.BindTexture(16+i,draw.graphTextures[i]?draw.graphTextures[i]:m_fallbackDataTexture.Get(),m_graphSamplers[draw.graphSamplers[i]&3].Get());
                        const auto fallbackShadow = m_fallbackDataTexture.Get();
                        for (std::uint32_t shadowCascade = 0; shadowCascade < 4; ++shadowCascade)
                            commands.BindTexture(10 + shadowCascade,
                                cascade.shadowDepth ? cascade.shadowDepth.Get() : fallbackShadow,
                                m_shadowSampler.Get());
                        BindMeshBuffers(commands, *draw.mesh);
                        const auto available = draw.firstIndex < draw.mesh->m_indexCount
                                                   ? draw.mesh->m_indexCount - draw.firstIndex : 0u;
                        const auto count = std::min(draw.indexCount == 0 ? available : draw.indexCount, available);
                        const auto triangleIndices = count - count % 3;
                        const auto chunk = std::min({triangleIndices - cascade.nextVoxelIndex, maxIndicesPerDraw, remainingIndices});
                        if (chunk)
                        {
                            commands.DrawIndexed(chunk, draw.firstIndex + cascade.nextVoxelIndex);
                            m_frameStats.vctVoxelizedTriangles += chunk / 3;
                            cascade.nextVoxelIndex += chunk;
                            remainingIndices -= chunk;
                            ++submitted; --remainingCommands;
                        }
                        if (cascade.nextVoxelIndex == triangleIndices)
                        {
                            ++cascade.nextDraw;
                            cascade.nextVoxelIndex = 0;
                        }
                    }
                    commands.EndRendering();
                    commands.ShaderMemoryBarrier();
                }
                if (cascade.secondaryPass || cascade.nextDraw >= cascade.pendingDraws.size())
                {
                    const ScopedGpuTiming publishTiming(commands, "RHI VCT Volume Publish");
                    if (cascade.relightPending)
                        RelightVctCascade(static_cast<std::uint32_t>(rebuildIndex), lighting, localLightBounce, commands);
                    const float gain = cascade.secondaryReady ? cascade.pendingSecondaryBounce : 0.0f;
                    if (!cascade.deferredPublication || cascade.pendingSecondaryBounce == 0.0f)
                    {
                        PublishVctCascade(static_cast<std::uint32_t>(rebuildIndex), gain, commands);
                        cascade.geometryReady = true;
                        cascade.contentSignature = cascade.pendingSignature;
                        cascade.origin = cascade.pendingOrigin;
                        cascade.size = cascade.pendingSize;
                        cascade.valid = true;
                        cascade.lastUpdateFrame = m_frameIndex;
                        cascade.appliedSecondaryBounce = gain;
                        cascade.deferredPublication = false;
                        if (useCache && rebuildIndex + 1 == cascadeCount) m_vctProbeSchedule.Refresh();
                    }
                    // Secondary work is scheduled separately, so continuously
                    // changing direct lighting cannot restart or starve it.
                    if (!cascade.secondaryReady) cascade.secondaryDirty = true;
                    cascade.pendingDraws.clear();
                    cascade.pendingMeshes.clear();
                    cascade.pendingTextures.clear();
                    cascade.rebuilding = false;
                    cascade.secondaryPass = false;
                    m_vctNextCascade = (std::uint32_t(rebuildIndex) + 1) % cascadeCount;
                }
            }
        }
        const auto completedSecondary = AdvanceVctSecondary(bounceSliceBudget, secondaryBounce, commands);
        if (useCache && completedSecondary + 1 == cascadeCount) m_vctProbeSchedule.Refresh();
        std::uint32_t availableCascades = 0;
        while (availableCascades < cascadeCount && m_vctCascades[availableCascades].valid) ++availableCascades;
        m_voxelSceneCascades = availableCascades;
        return availableCascades;
    }

    rhi::TextureHandle BasicRenderer::RenderVctgi(rhi::TextureHandle source,
                                                  const BasicPostProcessEffect &effect,
                                                  const BasicLighting &lighting,
                                                  std::span<const BasicDraw> draws,
                                                  rhi::ICommandContext &commands)
    {
        if (!source || std::ranges::any_of(m_vctPostProcessPipelines, [](const auto &pipeline) { return !pipeline; }))
            return source;
        const auto settings = VoxelSceneFor(effect);
        const auto availableCascades = UpdateVoxelScene(settings, lighting, draws, commands);
        const auto resolution = m_vctResolution;
        const auto cascadeCount = m_vctCascadeCount;
        const bool useCache = settings.worldCache;
        const float updateSpeed = settings.updateSpeed;
        const auto traceDivisor = effect.parameters[3].x != 0.0f ? 1u :
            static_cast<std::uint32_t>(std::clamp(effect.parameters[2].z, 1.0f, 4.0f));
        const auto traceWidth = std::max(1u, (m_width + traceDivisor - 1) / traceDivisor);
        const auto traceHeight = std::max(1u, (m_height + traceDivisor - 1) / traceDivisor);
        if (traceWidth != m_vctTraceWidth || traceHeight != m_vctTraceHeight)
        {
            for (auto &target : m_vctTraceTargets) target.Reset(); m_vctHistoryValid = false;
            m_vctTraceWidth = traceWidth; m_vctTraceHeight = traceHeight;
        }
        if (!m_vctTraceTargets[0])
        {
            m_vctCompositeTarget = rhi::Texture(*m_device, m_device->CreateTexture(
                {m_width, m_height, rhi::Format::R16G16B16A16Float,
                 rhi::TextureUsage::ColorAttachment, "VCT scene composite", true}));
            // Checkerboard halves of the trace grid, each compacted to half width.
            for (std::size_t parity = 0; parity < m_vctTraceTargets.size(); ++parity)
                m_vctTraceTargets[parity] = rhi::Texture(*m_device, m_device->CreateTexture(
                    {(traceWidth + 1) / 2, traceHeight, rhi::Format::R16G16B16A16Float,
                     rhi::TextureUsage::ColorAttachment, parity == 0 ? "VCT cone trace (even)" : "VCT cone trace (odd)", true}));
            for (std::size_t index = 0; index < 2; ++index)
            {
                m_vctHistoryTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_width, m_height, rhi::Format::R16G16B16A16Float,
                     rhi::TextureUsage::ColorAttachment, "VCT temporal history", true}));
                m_vctMetadataTargets[index] = rhi::Texture(*m_device, m_device->CreateTexture(
                    {m_width, m_height, rhi::Format::R16G16B16A16Float,
                     rhi::TextureUsage::ColorAttachment, "VCT metadata history", true}));
            }
        }
        if (availableCascades == 0 || (useCache && availableCascades < cascadeCount)) return source;
        if (useCache && availableCascades == cascadeCount)
        {
            const ScopedGpuTiming probeTiming(commands, "RHI VCT GI / Probe update");
            const auto dispatch = [&](std::uint32_t first, std::uint32_t count, bool clear, bool linear = false)
            {
                VctProbeParameters params{m_vctCacheOriginSize,
                    glm::uvec4(cascadeCount - 1, cascadeCount, resolution, std::uint32_t(std::log2(resolution))),
                    glm::uvec4(first, count, (clear ? 1u : 0u) | (linear ? 2u : 0u), glm::floatBitsToUint(VctHistoryWeight(.75f, updateSpeed)))};
                auto &buffer = AcquireVctBuffer(m_vctBufferCursor++);
                m_device->UpdateBuffer(buffer.Get(), 0, Bytes(params));
                commands.BindPipeline(m_vctProbePipeline.Get()); commands.BindUniformBuffer(0, buffer.Get());
                commands.BindStorageImage(1, m_vctProbeRadiance.Get());
                commands.BindStorageImage(2, m_vctProbeVisibility.Get());
                for (std::uint32_t direction = 0; direction < 6; ++direction)
                    commands.BindTexture(7 + direction, m_vctRadianceAtlases[direction].Get(), m_vctVolumeSampler.Get());
                commands.Dispatch((count + 63) / 64, 1, 1); commands.ShaderMemoryBarrier();
            };
            if (m_vctProbeSchedule.clear) { dispatch(0, 4096, true); m_vctProbeSchedule.clear = false; }
            const auto budget = m_vctProbeSchedule.Budget(int(effect.parameters[4].z), updateSpeed);
            if (budget)
            {
                // Reserve half for the regular interleaved sweep so distant
                // probes still progress under continuous local-light motion.
                const auto priority = m_vctProbeSchedule.UpdatePriority(budget / 2,
                    [&](auto first, auto count) { dispatch(first, count, false, true); });
                m_vctProbeSchedule.remaining -= priority;
                dispatch(m_vctProbeSchedule.cursor, budget - priority, false);
                m_vctProbeSchedule.Advance(budget - priority, updateSpeed);
            }
        }
        VctTraceParameters trace;
        trace.inverseViewProjection = m_inverseViewProjection; trace.view = m_postProcessView;
        for (std::size_t index = 0; index < 3; ++index)
        {
            const auto sourceIndex = std::min<std::size_t>(index, availableCascades - 1);
            trace.cascadeOriginSize[index] = glm::vec4(m_vctCascades[sourceIndex].origin,
                                                       m_vctCascades[sourceIndex].size);
        }
        trace.cacheOriginSize = m_vctCacheOriginSize;
        // Interleave reduced-resolution tracing once a stable history can fill
        // the untraced half: alternate checkerboard halves each frame. Trace
        // both halves while lighting reacts, without history, after a settings
        // change (the stale half would keep old settings), or debugging.
        const bool settingsStable = m_vctTraceSettings == effect.parameters && m_vctTraceQuality == effect.quality;
        m_vctTraceSettings = effect.parameters; m_vctTraceQuality = effect.quality;
        const bool interleaveTrace = traceDivisor > 1 && m_vctHistoryValid && m_vctReactiveFrames == 0 &&
                                     settingsStable && effect.parameters[3].x == 0.0f;
        m_vctTraceParity ^= 1u;
        const std::uint32_t traceInterleave = interleaveTrace ? m_vctTraceParity + 1u : 0u;
        trace.traceSettings = {effect.parameters[0].y, effect.parameters[0].z,
                               effect.parameters[0].w, effect.parameters[1].x};
        trace.traceCounts = {availableCascades, cascadeCount, effect.quality,
                             static_cast<std::uint32_t>(std::floor(std::log2(resolution)))};
        trace.flipY = 1u;
        trace.zeroToOneDepth = m_device->UsesZeroToOneClipDepth() ? 1u : 0u;
        trace.debugView = static_cast<std::uint32_t>(std::clamp(effect.parameters[3].x, 0.0f, 2.0f));
        // History must contain only GI. Accumulating the scene color here
        // averages away its jittered detail before FSR/TAA can reconstruct it.
        trace.indirectOnly = 1u;
        commands.BeginGpuScope("RHI VCT GI / Cone trace");
        for (std::uint32_t parity = 0; parity < m_vctTraceTargets.size(); ++parity)
        {
            if (interleaveTrace && parity != m_vctTraceParity) continue;
            trace.cacheSettings = {useCache ? 1.0f : 0.0f, m_vctProbeSchedule.blend, float(parity), float(traceWidth)};
            auto &traceBuffer = AcquireVctBuffer(m_vctBufferCursor++);
            m_device->UpdateBuffer(traceBuffer.Get(), 0, Bytes(trace));
            rhi::RenderingInfo traceInfo; traceInfo.colorAttachments = {m_vctTraceTargets[parity].Get()};
            traceInfo.width = (traceWidth + 1) / 2; traceInfo.height = traceHeight; traceInfo.clearDepth = false;
            commands.BeginRendering(traceInfo); commands.BindPipeline(m_vctPostProcessPipelines[0].Get());
            commands.BindUniformBuffer(0, traceBuffer.Get()); commands.BindTexture(1, source, m_screenSampler.Get());
            commands.BindTexture(2, m_depthTarget.Get(), m_screenSampler.Get());
            commands.BindTexture(3, m_normalTarget ? m_normalTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(4, m_materialTarget ? m_materialTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            commands.BindTexture(5, m_albedoTarget ? m_albedoTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
            for (std::size_t direction = 0; direction < 6; ++direction)
                commands.BindTexture(static_cast<std::uint32_t>(7 + direction), m_vctRadianceAtlases[direction].Get(), m_vctVolumeSampler.Get());
            commands.BindTexture(13, m_vctProbeRadiance.Get(), m_vctVolumeSampler.Get());
            commands.BindTexture(14, m_vctProbeVisibility.Get(), m_vctVolumeSampler.Get());
            commands.Draw(3); commands.EndRendering();
        }
        commands.EndGpuScope();
        const auto next = static_cast<std::uint8_t>(1u - m_vctHistoryIndex);
        VctTemporalParameters temporal{m_inverseViewProjection, m_postProcessView, m_vctPreviousView,
            {1.0f / m_width, 1.0f / m_height}, effect.parameters[1].y, effect.parameters[1].z,
            effect.parameters[1].w, trace.flipY, m_vctHistoryValid ? 1u : 0u,
            effect.parameters[3].x == 3.0f ? 1u : 0u, trace.zeroToOneDepth,
            effect.parameters[3].z > 0.5f || effect.parameters[3].x != 0.0f ? 1u : 0u,
            effect.parameters[3].x == 0.0f ? 1u : 0u};
        temporal.lightingChanged = m_vctReactiveFrames > 0 ? 1u : 0u;
        temporal.traceInterleave = traceInterleave;
        temporal.traceWidth = traceWidth;
        auto &temporalBuffer = AcquireVctBuffer(m_vctBufferCursor++);
        m_device->UpdateBuffer(temporalBuffer.Get(), 0, Bytes(temporal));
        rhi::RenderingInfo temporalInfo;
        temporalInfo.colorAttachments = {m_vctHistoryTargets[next].Get(), m_vctCompositeTarget.Get(), m_vctMetadataTargets[next].Get()};
        temporalInfo.width = m_width; temporalInfo.height = m_height; temporalInfo.clearDepth = false;
        commands.BeginGpuScope("RHI VCT GI / Temporal resolve");
        commands.BeginRendering(temporalInfo); commands.BindPipeline(m_vctPostProcessPipelines[1].Get());
        commands.BindUniformBuffer(0, temporalBuffer.Get()); commands.BindTexture(1, m_vctTraceTargets[0].Get(), m_screenSampler.Get());
        commands.BindTexture(10, m_vctTraceTargets[1].Get(), m_screenSampler.Get());
        commands.BindTexture(2, m_depthTarget.Get(), m_screenSampler.Get()); commands.BindTexture(3, m_normalTarget ? m_normalTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
        commands.BindTexture(5, m_motionTarget ? m_motionTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get()); commands.BindTexture(6, m_vctHistoryTargets[m_vctHistoryIndex].Get(), m_screenSampler.Get());
        commands.BindTexture(7, m_vctMetadataTargets[m_vctHistoryIndex].Get(), m_screenSampler.Get());
        commands.BindTexture(8, source, m_screenSampler.Get());
        commands.BindTexture(4, m_materialTarget ? m_materialTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get());
        commands.BindTexture(9, m_albedoTarget ? m_albedoTarget.Get() : m_fallbackDataTexture.Get(), m_screenSampler.Get()); commands.Draw(3); commands.EndRendering();
        commands.EndGpuScope();
        m_vctHistoryIndex = next; m_vctHistoryValid = true; m_vctPreviousView = m_postProcessView;
        return m_vctCompositeTarget.Get();
    }

    void BasicRenderer::ResetTemporalHistory() noexcept
    {
        m_taaHistoryValid = false;
        if (m_ambientOcclusion) m_ambientOcclusion->InvalidateHistory();
        if (m_reflections) m_reflections->InvalidateHistory();
        if (m_globalIllumination) m_globalIllumination->InvalidateHistory();
        for (auto &guide : m_screenSpaceGuides)
            if (guide) guide->InvalidateHistory();
    }

    ILightOcclusionSource *BasicRenderer::SelectLightOcclusionSource()
    {
        // Scenes are stamped with the frame after the one that traced them; one traced last frame (or earlier this
        // frame) is current, an older one may hold geometry that has since moved or gone.
        const auto current = [&](std::uint64_t stamp) { return stamp != 0 && m_frameIndex + 1 - stamp <= 1; };
        if (m_rayQueryLightOcclusion && m_rayTracingScene && current(m_lastRayTracingSceneFrame))
        {
            m_rayQueryLightOcclusion->SetScene(m_rayTracingScene.get());
            if (m_rayQueryLightOcclusion->Ready())
                return m_rayQueryLightOcclusion.get();
        }
        // The voxel scene's atlases must still be VCT's: they are recreated when its resolution changes.
        if (m_voxelLightOcclusion && m_lastVoxelScene && current(m_lastVoxelSceneFrame) &&
            m_lastVoxelScene->atlases[0] == m_vctRadianceAtlases[0].Get())
        {
            m_voxelLightOcclusion->SetScene(*m_lastVoxelScene);
            if (m_voxelLightOcclusion->Ready())
                return m_voxelLightOcclusion.get();
        }
        return nullptr;
    }

    bool BasicRenderer::PrepareLightVisibility(const BasicLighting &lighting, std::span<const bool> shadowMaps)
    {
        m_frameStats.lightVisibilitySlots = m_frameStats.tracedShadowLights = 0;
        m_frameStats.lightOcclusionSource = "";
        if (!m_lightVisibility)
            return false;
        LightVisibilityMask::Settings settings;
        settings.occlusion = lighting.tracedShadowLights > 0 ? SelectLightOcclusionSource() : nullptr;
        LocalShadowMapFlags flags{};
        std::copy_n(shadowMaps.begin(), std::min(shadowMaps.size(), flags.size()), flags.begin());
        const LightVisibilityBudget budget{.contactLights = 3,
                                           .tracedLights = settings.occlusion ? lighting.tracedShadowLights : 0u};
        settings.slots = SelectLightVisibilitySlots(lighting, budget, flags);
        if (!m_lightVisibility->Prepare(MakeScreenSpaceView(m_width, m_height), settings))
            return false;
        m_frameStats.lightVisibilitySlots = settings.slots.size();
        m_frameStats.tracedShadowLights = m_lightVisibility->TracedSlots();
        if (const auto *source = m_lightVisibility->OcclusionSource())
            m_frameStats.lightOcclusionSource = source->Name();
        return true;
    }

    ScreenSpaceView BasicRenderer::MakeScreenSpaceView(std::uint32_t width, std::uint32_t height) const
    {
        const auto target = [&](const rhi::Texture &texture)
        { return texture ? texture.Get() : m_fallbackDataTexture.Get(); };
        ScreenSpaceView view;
        view.depth = m_depthTarget.Get();
        view.normal = target(m_normalTarget);
        view.material = target(m_materialTarget);
        view.albedo = target(m_albedoTarget);
        view.motion = target(m_motionTarget);
        view.environmentSpecular = m_lightingEnvironmentSpecular ? m_lightingEnvironmentSpecular : m_environmentSpecularTarget.Get();
        view.linearSampler = m_screenSampler.Get();
        view.pointSampler = m_shadowSampler.Get();
        view.width = width;
        view.height = height;
        view.view = m_postProcessView;
        view.projection = m_postProcessProjection;
        view.inverseViewProjection = m_inverseViewProjection;
        view.previousViewProjection = m_framePreviousViewProjection;
        view.cameraPosition = m_postProcessCameraPosition;
        view.frameIndex = m_frameIndex;
        view.time = static_cast<float>((m_frameIndex % 4096u) * (1.0 / 60.0));
        view.flipY = true;
        view.zeroToOneDepth = m_device->UsesZeroToOneClipDepth();
        return view;
    }

    rhi::TextureHandle BasicRenderer::RenderSsao(rhi::TextureHandle source,
                                                 const BasicPostProcessEffect &effect,
                                                 rhi::ICommandContext &commands)
    {
        // Effect lanes (RhiPostProcessAdapter): 0 radius, bias, intensity, power; 1 blur, AO only, temporal blend,
        // half resolution; 2 history depth and normal thresholds; 3.y estimator, 3.z thickness. Quality is the sample
        // budget.
        const ScreenSpaceAmbientOcclusion::Settings settings{
            .radius = effect.parameters[0].x, .bias = effect.parameters[0].y,
            .intensity = effect.parameters[0].z, .power = effect.parameters[0].w,
            .samples = effect.quality,
            .denoisePasses = static_cast<std::uint32_t>(std::max(effect.parameters[1].x, 0.0f)),
            .historyWeight = effect.parameters[1].z,
            .historyDepthThreshold = effect.parameters[2].x, .historyNormalThreshold = effect.parameters[2].y,
            .estimator = effect.parameters[3].y > 0.5f ? ScreenSpaceAmbientOcclusion::Estimator::Horizon
                                                       : ScreenSpaceAmbientOcclusion::Estimator::Spiral,
            .specularOcclusion = effect.parameters[2].z,
            .thickness = effect.parameters[3].z,
            .halfResolution = effect.parameters[1].w > 0.5f,
            .aoOnly = effect.parameters[1].y > 0.5f};
        auto *guide = PrepareScreenSpaceGuide(ScreenSpaceAmbientOcclusion::GuideDivisor(settings), m_width, m_height,
                                              commands);
        if (!m_ambientOcclusion || !guide)
            return source;
        const auto lit = m_ambientOcclusion->Record(commands, MakeScreenSpaceView(m_width, m_height), settings,
            {source, m_lightingIndirect, m_lightingColor, m_lightingEnvironmentSpecular}, *guide);
        // SSR falls back to the occluded reflection.
        m_lightingEnvironmentSpecular = lit.environmentSpecular;
        return lit.color;
    }

    ScreenSpaceGuide *BasicRenderer::PrepareScreenSpaceGuide(std::uint32_t divisor, std::uint32_t width,
                                                             std::uint32_t height, rhi::ICommandContext &commands)
    {
        auto &guide = m_screenSpaceGuides[divisor - 1];
        if (!guide)
            return nullptr;
        const float falloff = m_screenSpaceHierarchyFalloff[divisor - 1];
        guide->Prepare(commands, MakeScreenSpaceView(width, height),
                       {.hierarchy = falloff > 0.0f && guide->SupportsHierarchy(), .hierarchyFalloff = falloff});
        return guide.get();
    }

    DdgiForwardResources BasicRenderer::FrameDdgiForwardResources() const noexcept
    {
        if (m_ddgiLightsTransparency && m_ddgi)
            if (auto resources = m_ddgi->ForwardResources(); resources.Valid())
                return resources;
        return {.parameters = m_ddgiForwardPlaceholder.Get(), .states = m_fallbackDataTexture.Get(),
                .irradiance = m_fallbackDataTexture.Get(), .distance = m_fallbackDataTexture.Get(),
                .pointSampler = m_screenSampler.Get(), .linearSampler = m_screenSampler.Get()};
    }

    IReflectionRaySource *BasicRenderer::PrepareRayTracedReflections(const BasicPostProcessEffect &effect,
                                                                      const BasicLighting &frameLighting,
                                                                      std::span<const BasicDraw> draws,
                                                                      rhi::ICommandContext &commands)
    {
        // Effect lanes (RhiPostProcessAdapter AdaptSsr): 7 x enabled, y max distance.
        if (effect.parameters[7].x <= 0.5f)
            return nullptr;
        auto &status = m_frameStats.rayTracedReflectionStatus;
        if (!m_rayTracedReflections || !m_rayTracingScene)
        {
            status = "Unavailable: the device has no ray query support or the trace shader did not load";
            return nullptr;
        }
        const float maxDistance = effect.parameters[7].y;
        // Reuse the scene DDGI's hardware rays built this frame or last (static geometry: last frame's is still right),
        // so the shared scene is not rebuilt twice a frame to two sets of settings; its hits must carry the textures
        // this pass samples. Otherwise trace what lies within reach of the camera, re-centred every so often.
        const bool ddgiScene = m_lastDdgiRayTracingSceneFrame != 0 && m_frameIndex + 1 - m_lastDdgiRayTracingSceneFrame <= 1 &&
            m_rayTracingScene->GetSettings().texturedHits == m_rayTracedReflections->TexturedHits();
        if (!ddgiScene && m_lastRayTracingSceneFrame != m_frameIndex + 1)
        {
            const ScopedGpuTiming timing(commands, "RHI Ray-Traced Reflections / Acceleration structures");
            constexpr float DefaultReach = 250.0f, Snap = 32.0f;
            const float reach = maxDistance > 0.0f ? maxDistance : DefaultReach;
            m_rayTracingScene->SetSettings({.minimumInstanceRadius = std::max(frameLighting.rayTracedMinimumInstanceRadius, 0.0f),
                                            .center = glm::round(frameLighting.cameraPosition / Snap) * Snap,
                                            .range = reach + Snap,
                                            .detail = frameLighting.rayTracedGeometryDetail,
                                            .texturedHits = m_rayTracedReflections->TexturedHits()});
            if (!m_rayTracingScene->Update(commands, draws, m_movingTracedDraws))
            {
                status = "Skipped: the traced scene failed to build";
                return nullptr;
            }
            m_lastRayTracingSceneFrame = m_frameIndex + 1;
            m_frameStats.rayTracedInstances = m_rayTracingScene->InstanceCount();
        }
        const RayTracedReflections::Environment environment{
            .physicalSky = frameLighting.physicalSkyEnabled,
            .skyExposure = frameLighting.physicalSkyExposure,
            .skyParameters = frameLighting.physicalSkyParameters,
            .skyAtlas = m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(),
            .skyAtlasFilled = m_skyQuadratureTexture && m_skyEnvironmentValid,
            .ambientIntensity = frameLighting.ambientIntensity,
            .clouds = m_frameCloudOcclusion,
            .ddgi = FrameDdgiForwardResources()};
        if (const char *reason = m_rayTracedReflections->SkipReason(*m_rayTracingScene, environment))
        {
            status = reason;
            return nullptr;
        }
        m_rayTracedReflections->Prepare({.maxDistance = maxDistance}, *m_rayTracingScene, frameLighting, environment);
        status = std::string(ddgiScene ? "Tracing DDGI's scene (" : "Tracing (") +
                 std::to_string(m_rayTracingScene->InstanceCount()) + " instances" +
                 (m_rayTracedReflections->TexturedHits() ? ", textured hits)" : ")");
        return m_rayTracedReflections.get();
    }

    rhi::TextureHandle BasicRenderer::RenderSsr(rhi::TextureHandle source,
                                                const BasicPostProcessEffect &effect,
                                                bool temporalResolve,
                                                const BasicLighting &frameLighting,
                                                std::span<const BasicDraw> draws,
                                                rhi::ICommandContext &commands)
    {
        if (!m_reflections)
            return source;
        auto *raySource = PrepareRayTracedReflections(effect, frameLighting, draws, commands);
        ScreenSpaceReflections::Settings settings{
            .technique = effect.parameters[3].y > 0.5f ? ScreenSpaceReflections::Technique::Reference
                                                       : ScreenSpaceReflections::Technique::Stochastic,
            .steps = effect.quality,
            .fullResolution = effect.parameters[4].w > 0.5f,
            .temporalResolve = temporalResolve};
        std::copy_n(effect.parameters.begin(), settings.lanes.size(), settings.lanes.begin());
        auto *guide = settings.technique == ScreenSpaceReflections::Technique::Stochastic && !settings.fullResolution
            ? PrepareScreenSpaceGuide(ScreenSpaceReflections::GuideDivisor, m_postProcessWidth, m_postProcessHeight,
                                      commands)
            : nullptr;
        const auto result = m_reflections->Record(commands, MakeScreenSpaceView(m_postProcessWidth, m_postProcessHeight),
                                                  settings, source, guide, raySource);
        if (raySource && !m_reflections->UsedRaySource())
            m_frameStats.rayTracedReflectionStatus =
                settings.lanes[0].x <= 0.0f ? "Off: SSR's intensity is 0"
                : m_reflections->Resolve(settings, guide) != ScreenSpaceReflections::Technique::Stochastic
                    ? "Skipped: needs SSR's Stochastic technique at half resolution"
                    : "Skipped: the ray source could not trace";
        return result;
    }

    rhi::TextureHandle BasicRenderer::RenderSsgi(rhi::TextureHandle source,
                                                 const BasicPostProcessEffect &effect,
                                                 rhi::ICommandContext &commands)
    {
        if (!m_globalIllumination || !source || !m_lightingIndirect || !m_ambientRelightingTargets)
            return source;
        // Effect lanes (RhiPostProcessAdapter): 0 intensity, ray distance, thickness, temporal blend; 1 rays per
        // pixel, denoise passes, debug view, half resolution; 2 history depth and normal thresholds. Quality is the
        // march step count.
        const ScreenSpaceGlobalIllumination::Settings settings{
            .intensity = effect.parameters[0].x, .rayDistance = effect.parameters[0].y,
            .thickness = effect.parameters[0].z, .historyWeight = effect.parameters[0].w,
            .historyDepthThreshold = effect.parameters[2].x, .historyNormalThreshold = effect.parameters[2].y,
            .rays = static_cast<std::uint32_t>(std::max(effect.parameters[1].x, 1.0f)), .steps = effect.quality,
            .denoisePasses = static_cast<std::uint32_t>(std::max(effect.parameters[1].y, 0.0f)),
            .debugView = static_cast<std::uint32_t>(std::max(effect.parameters[1].z, 0.0f)),
            .halfResolution = effect.parameters[1].w > 0.5f};
        auto *guide = PrepareScreenSpaceGuide(ScreenSpaceGlobalIllumination::GuideDivisor(settings), m_width, m_height,
                                              commands);
        if (!guide)
            return source;
        const auto lit = m_globalIllumination->Record(commands, MakeScreenSpaceView(m_width, m_height), settings,
                                                      {source, m_lightingIndirect}, *guide);
        m_lightingColor = lit.color;
        m_lightingIndirect = lit.indirect;
        return lit.color;
    }

    rhi::TextureHandle BasicRenderer::RenderDdgi(rhi::TextureHandle source,
                                                 const BasicPostProcessEffect &effect,
                                                 const BasicLighting &frameLighting,
                                                 std::span<const BasicDraw> draws,
                                                 rhi::ICommandContext &commands)
    {
        if (!m_ddgi || !m_ddgiRays || !source || !m_lightingIndirect || !m_ambientRelightingTargets)
            return source;
        // Hardware rays shade each hit with the clouds over it (the cloud shadow map), so they take the sun without
        // clouds. The voxel scene and surface cache are cached lighting: they take one cloud factor for the scene.
        const BasicLighting lighting = CloudShadedGiLighting(frameLighting);        // Probe history belongs to one effect (one camera's scene); another owner starts from scratch.
        if (effect.historyOwner != m_ddgiOwner)
        {
            m_ddgi->InvalidateHistory();
            m_ddgiOwner = effect.historyOwner;
        }
        const auto settings = DecodeDdgiPacket(effect);
        // Hardware rays when asked for (or on Auto) and the device has them; voxels otherwise, and whenever the traced
        // scene is empty this frame.
        IDdgiRaySource *rays = m_ddgiRays.get();
        m_frameStats.ddgiHardwareRays = false;
        if (settings.raySource != DdgiRaySource::Voxels && m_rayTracingScene && m_rayQueryDdgiRays)
        {
            const ScopedGpuTiming buildTiming(commands, "RHI DDGI / Acceleration structures");
            auto sceneSettings = RayTracedSceneSettings(settings.grid, lighting);
            sceneSettings.texturedHits = m_rayQueryDdgiRays->TexturedHits();
            m_rayTracingScene->SetSettings(sceneSettings);
            if (m_rayTracingScene->Update(commands, draws, m_movingTracedDraws))
            {
                m_rayQueryDdgiRays->SetScene(*m_rayTracingScene, frameLighting,
                                             m_skyQuadratureTexture ? m_skyQuadratureTexture.Get() : m_fallbackDataTexture.Get(),
                                             m_screenSampler.Get());
                rays = m_rayQueryDdgiRays.get();
                m_frameStats.ddgiHardwareRays = true;
                m_lastRayTracingSceneFrame = m_lastDdgiRayTracingSceneFrame = m_frameIndex + 1;
            }
            m_frameStats.rayTracedInstances = m_rayTracingScene->InstanceCount();
            m_frameStats.rayTracedSkippedInstances = m_rayTracingScene->SkippedInstanceCount();
            m_frameStats.rayTracedOutOfRangeInstances = m_rayTracingScene->OutOfRangeInstanceCount();
            m_frameStats.rayTracedSceneRebuilt = m_rayTracingScene->Rebuilt();
            m_frameStats.rayTracedTexturedRecords = m_rayTracingScene->TexturedRecordCount();
            m_frameStats.rayTracedHitTextures = m_rayTracingScene->HitTextureCount();
        }
        // Probe states and light belong to the scene representation that traced them: positions relocated out of one
        // source's geometry (up to the relocation cap) and probes it classified inactive would otherwise stay stuck,
        // dark or inside the other's surfaces.
        if (rays != m_ddgiHistoryRays)
        {
            m_ddgi->InvalidateHistory();
            m_ddgiHistoryRays = rays;
        }
        DdgiVoxelScene scene;
        if (m_frameVoxelScene && rays == m_ddgiRays.get())
        {
            // The surface cache first: the voxel scene's relight reads it this frame.
            if (m_frameVoxelScene->surfaceCache)
            {
                const ScopedGpuTiming cacheTiming(commands, "RHI Surface Cache");
                const auto &voxels = *m_frameVoxelScene;
                const float largest = std::max(voxels.volumeSize, 4.0f) * std::pow(3.0f, float(std::max(voxels.cascades, 1u)) - 1.0f);
                SurfaceCacheRenderer::Settings cacheSettings;
                cacheSettings.scene.minimumRadius = settings.surfaceCache.minimumRadius;
                cacheSettings.scene.range = settings.surfaceCache.distance;
                // VCT adds its own bounce and the voxels carry emission: the cache feeds them direct light.
                cacheSettings.lighting.bounce = false;
                // The grid spans the voxel cascades; lookups reach a coarsest voxel outside an object's box.
                cacheSettings.grid.extent = largest;
                cacheSettings.grid.margin = largest / float(std::max(voxels.resolution, 1u));
                m_surfaceCache->Update(commands, draws, lighting.cameraPosition, cacheSettings,
                                       SurfaceCacheInputs(lighting, voxels));
                m_surfaceCacheFrame = m_frameIndex;
                const auto &cacheStats = m_surfaceCache->FrameStats();
                m_frameStats.surfaceCacheObjects = cacheStats.scene.objects;
                m_frameStats.surfaceCacheResident = cacheStats.scene.resident;
                m_frameStats.surfaceCacheCaptured = cacheStats.scene.capturedCards;
                m_frameStats.surfaceCacheLit = cacheStats.lighting.litCards;
                m_frameStats.surfaceCacheGridObjects = cacheStats.gridObjects;
            }
            scene.validCascades = UpdateVoxelScene(*m_frameVoxelScene, lighting, draws, commands);
            for (std::size_t direction = 0; direction < scene.atlases.size(); ++direction)
                scene.atlases[direction] = m_vctRadianceAtlases[direction].Get();
            for (std::uint32_t cascade = 0; cascade < scene.validCascades; ++cascade)
            {
                scene.cascades[cascade] = glm::vec4(m_vctCascades[cascade].origin, m_vctCascades[cascade].size);
                scene.surfaceRecords[cascade] = m_vctCascades[cascade].surfaceRecord.Get();
            }
            scene.atlasCascades = m_vctCascadeCount;
            scene.resolution = m_vctResolution;
            scene.sampler = m_vctVolumeSampler.Get();
        }
        m_ddgiRays->SetScene(scene);
        if (scene.Valid())
        {
            if (!m_lastVoxelScene)
                m_lastVoxelScene = std::make_unique<DdgiVoxelScene>();
            *m_lastVoxelScene = scene;
            m_lastVoxelSceneFrame = m_frameIndex + 1;
        }
        const DdgiEnvironment environment{.physicalSky = lighting.physicalSkyEnabled,
                                          .skyParameters = lighting.physicalSkyParameters,
                                          .skyExposure = lighting.physicalSkyExposure,
                                          .ambientIntensity = lighting.ambientIntensity,
                                          .clouds = m_frameCloudOcclusion};
        {
            const ScopedGpuTiming updateTiming(commands, "RHI DDGI / Probe update");
            m_ddgi->Update(commands, settings, environment, lighting.cameraPosition, *rays);
        }
        m_ddgiLightsTransparency = m_ddgi->ForwardResources().Valid();
        m_ddgiLightsFog = m_ddgi->FogResources().Valid();
        const auto &stats = m_ddgi->FrameStats();
        m_frameStats.ddgiProbesTraced = stats.probesTraced;
        m_frameStats.ddgiProbesReset = stats.probesReset;
        m_frameStats.ddgiRaysScheduled = stats.raysScheduled;
        m_frameStats.ddgiFramesPerSweep = stats.framesPerSweep;
        const auto view = MakeScreenSpaceView(m_width, m_height);
        const auto lit = m_ddgi->Apply(commands, view, {source, m_lightingIndirect, m_lightingEnvironmentSpecular});
        m_lightingColor = lit.color;
        m_lightingIndirect = lit.indirect;
        m_lightingEnvironmentSpecular = lit.environmentSpecular;
        // The surface cache's debug views replace the image (DDGIApply passes it through for them).
        if (m_surfaceCache && settings.debugView >= PLUTO_DDGI_VIEW_SURFACE_CACHE_ATLAS &&
            settings.debugView <= PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE)
        {
            const auto mode = static_cast<SurfaceCacheRenderer::DebugView>(settings.debugView - PLUTO_DDGI_VIEW_SURFACE_CACHE_ATLAS);
            const float threshold = m_frameVoxelScene ? std::max(m_frameVoxelScene->volumeSize, 4.0f) /
                                                            float(std::max(m_frameVoxelScene->resolution, 1u)) : 0.25f;
            if (!SurfaceCacheActive())
                m_surfaceCache->Disable();
            const auto debug = m_surfaceCache->DrawDebug(commands, view, lit.color, mode, threshold, effect.exposure);
            m_lightingColor = debug;
            return debug;
        }
        return lit.color;
    }

    rhi::TextureHandle BasicRenderer::RenderBloom(rhi::TextureHandle source,
                                                  const BasicPostProcessEffect &effect, bool composite)
    {
        if (!source || !m_postProcessResourcePool ||
            std::ranges::any_of(m_bloomPipelines, [](const auto &pipeline)
                                { return !pipeline; }))
            return composite ? source : rhi::TextureHandle{};

        const auto levelCount = std::clamp(effect.quality, 1u, 8u);
        PostProcessGraph graph;
        const auto scene = graph.AddResource({.name = "Bloom scene", .lifetime = PostProcessResourceLifetime::External});
        std::vector<PostProcessResourceId> levels;
        levels.reserve(levelCount);
        for (std::uint32_t level = 0; level < levelCount; ++level)
        {
            const float scale = 1.0f / static_cast<float>(1u << (std::min)(level + 1u, 12u));
            levels.push_back(graph.AddResource({.name = "Bloom level " + std::to_string(level),
                                                .format = rhi::Format::R16G16B16A16Float,
                                                .widthScale = scale,
                                                .heightScale = scale}));
        }
        graph.AddPass({.name = "Bloom prefilter", .implementation = "prefilter", .inputs = {{PostProcessPassDescriptor::InputSemantic::SceneColor, scene}}, .writes = {levels.front()}});
        for (std::uint32_t level = 1; level < levelCount; ++level)
            graph.AddPass({.name = "Bloom downsample " + std::to_string(level), .implementation = "downsample", .inputs = {{PostProcessPassDescriptor::InputSemantic::SceneColor, levels[level - 1]}}, .writes = {levels[level]}});

        auto reconstructed = levels.back();
        for (std::uint32_t level = levelCount - 1; level > 0; --level)
        {
            const float scale = 1.0f / static_cast<float>(1u << level);
            const auto output = graph.AddResource({.name = "Bloom upsample " + std::to_string(level - 1),
                                                   .format = rhi::Format::R16G16B16A16Float,
                                                   .widthScale = scale,
                                                   .heightScale = scale});
            graph.AddPass({.name = "Bloom upsample " + std::to_string(level - 1), .implementation = "upsample", .inputs = {{PostProcessPassDescriptor::InputSemantic::SceneColor, levels[level - 1]}, {PostProcessPassDescriptor::InputSemantic::Auxiliary0, reconstructed}}, .writes = {output}});
            reconstructed = output;
        }
        // Without the composite, the reconstructed glow is the graph's output (the fused pass composites it).
        auto result = reconstructed;
        if (composite)
        {
            result = graph.AddResource({.name = "Bloom result", .format = rhi::Format::R16G16B16A16Float});
            graph.AddPass({.name = "Bloom composite", .implementation = "composite", .inputs = {{PostProcessPassDescriptor::InputSemantic::SceneColor, scene}, {PostProcessPassDescriptor::InputSemantic::Auxiliary0, reconstructed}}, .writes = {result}});
        }

        const auto compiled = graph.Compile();
        m_postProcessResourcePool->Prepare(graph, compiled, m_postProcessWidth, m_postProcessHeight);
        m_postProcessResourcePool->Import(scene, source);
        PostProcessGraphExecutor executor;
        const auto registerStage = [&](const char *name, std::size_t pipelineIndex)
        {
            executor.Register(name, [&, pipelineIndex](const PostProcessPassContext &context)
                              {
                const BasicPostProcessParameters parameters{
                    effect.exposure, (std::max)(effect.gamma, 0.001f),
                    1u, effect.quality,
                    glm::vec2(1.0f / static_cast<float>(context.width), 1.0f / static_cast<float>(context.height)),
                    static_cast<float>((m_frameIndex % 4096u) * (1.0 / 60.0)),
                    m_device->UsesZeroToOneClipDepth() ? 1u : 0u, effect.parameters,
                    m_inverseViewProjection, m_postProcessView, m_postProcessProjection,
                    m_postProcessCameraPosition, effect.worldToLocal};
                auto &buffer = AcquirePostProcessBuffer(m_postProcessBufferCursor++);
                m_device->UpdateBuffer(buffer.Get(), 0, Bytes(parameters));
                rhi::RenderingInfo info;
                info.colorAttachments.assign(context.outputs.begin(), context.outputs.end());
                info.width = context.width;
                info.height = context.height;
                info.clearDepth = false;
                auto &commands = m_device->GetImmediateContext();
                commands.BeginRendering(info);
                try
                {
                    commands.BindPipeline(m_bloomPipelines[pipelineIndex].Get());
                    commands.BindUniformBuffer(0, buffer.Get());
                    for (const auto &input : context.inputs)
                        commands.BindTexture(input.slot, input.texture, m_screenSampler.Get());
                    commands.Draw(3);
                    commands.EndRendering();
                }
                catch (...)
                {
                    // Restore command-context invariants before propagating the
                    // original recording failure to the scene renderer.
                    commands.EndRendering();
                    throw;
                } });
        };
        registerStage("prefilter", 0);
        registerStage("downsample", 1);
        registerStage("upsample", 2);
        registerStage("composite", 3);
        executor.Execute(graph, compiled, *m_postProcessResourcePool,
                         m_postProcessWidth, m_postProcessHeight);
        return m_postProcessResourcePool->Get(result);
    }

    void BasicTerrainLayers::SetGroundCover(std::span<const TerrainGroundCover> covers)
    {
        groundCoverCount = 0;
        groundCover.fill(glm::vec4(0.0f));
        float start = std::numeric_limits<float>::max();
        for (const auto &cover : covers.first(std::min(covers.size(), kMaxTerrainGroundCover)))
        {
            auto *vectors = &groundCover[groundCoverCount * kTerrainGroundCoverVectors];
            const float maxSlope = std::clamp(cover.maxSlopeDegrees, 0.0f, 90.0f);
            const bool onLayer = cover.terrainLayer >= 0 && cover.terrainLayer < static_cast<int>(layerCount);
            vectors[0] = glm::vec4(cover.color, std::clamp(cover.dryAmount, 0.0f, 1.0f));
            vectors[1] = glm::vec4(cover.dryColor, std::clamp(cover.roughness, 0.04f, 1.0f));
            // x packs the layer (+1, 0 for none) in its low four bits and the excluded layers' bits above them.
            const std::uint32_t excluded = cover.excludedLayers & ((1u << std::min<std::uint32_t>(layerCount, kMaxTerrainLayers)) - 1u);
            const auto where = static_cast<float>((onLayer ? static_cast<std::uint32_t>(cover.terrainLayer) + 1u : 0u) | (excluded << 4u));
            vectors[2] = glm::vec4(where, std::clamp(cover.weightThreshold, 0.0f, 0.95f),
                                   std::cos(glm::radians(maxSlope)), std::cos(glm::radians(std::max(maxSlope - 10.0f, 0.0f))));
            vectors[3] = glm::vec4(cover.minAltitude, cover.maxAltitude, std::max(cover.altitudeFade, 1.0e-3f),
                                   std::clamp(cover.clustering, 0.0f, 1.0f));
            vectors[4] = glm::vec4(1.0f / std::max(cover.patchSize, 0.01f), std::max(cover.sideDepth, 0.0f),
                                   std::max(cover.topDepth, 0.0f), std::max(cover.drawDistance, 0.0f));
            vectors[5] = glm::vec4(std::clamp(cover.groundTint, 0.0f, 1.0f) * 0.25f, std::clamp(cover.occlusion, 0.0f, 1.0f),
                                   static_cast<float>(cover.seed & 0xffffu), static_cast<float>(cover.seed >> 16u));
            // The grass shrinks away over the last share of its draw distance; the cover fades in over the same band.
            start = std::min(start, std::max(cover.drawDistance, 0.0f) * (1.0f - static_cast<float>(PLUTO_DETAIL_GRASS_DISTANCE_FADE)));
            ++groundCoverCount;
        }
        groundCoverStart = groundCoverCount > 0 ? start : 0.0f;
    }

    void BasicRenderer::BindTerrainLayers(rhi::ICommandContext &commands, const BasicTerrainLayers &terrain)
    {
        // Weight maps cover the terrain once (clamped); the layer arrays tile (repeat, mips, anisotropy).
        for (std::uint32_t index = 0; index < terrain.weights.size(); ++index)
            commands.BindTexture(TerrainTextureSlot + index,
                terrain.weights[index] ? terrain.weights[index] : m_fallbackDataTexture.Get(), m_screenSampler.Get());
        const std::array arrays{terrain.albedo, terrain.normal};
        for (std::uint32_t index = 0; index < arrays.size(); ++index)
            commands.BindTexture(TerrainTextureSlot + static_cast<std::uint32_t>(terrain.weights.size()) + index,
                arrays[index], m_fallbackSampler.Get());
        BasicTerrainLayerParameters parameters;
        parameters.tiling = terrain.tiling;
        parameters.tint = terrain.tint;
        parameters.farRoughness = terrain.farRoughness;
        parameters.cover = glm::vec4(float(terrain.groundCoverCount), std::max(m_groundCoverDistanceScale, 0.0f),
                                     terrain.groundCoverStart, 0.0f);
        parameters.coverData = terrain.groundCover;
        if (!m_terrainAntiTiling)
            for (auto &tint : parameters.tint)
                tint.w = 0.0f;
        parameters.parameters = glm::vec4(float(terrain.layerCount), std::max(terrain.heightBlend, 0.0f),
                                          std::max(terrain.detailDistance, 0.0f), std::max(terrain.detailFade, 0.0f));
        parameters.mapping = glm::vec4(terrain.vertexLayers ? 1.0f : 0.0f, terrain.triplanar ? 1.0f : 0.0f,
                                       std::max(terrain.triplanarSharpness, 1.0f), 0.0f);
        commands.BindUniformBuffer(TerrainParameterSlot, m_geometryParameters->Acquire(*m_device, Bytes(parameters)));
    }
}
