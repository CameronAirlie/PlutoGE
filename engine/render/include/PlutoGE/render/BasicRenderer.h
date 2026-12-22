#pragma once

#include "PlutoGE/render/AmbientProbeConfig.h"
#include "PlutoGE/render/ReflectionCaptureConfig.h"
#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/render/RayTracedGeometryDetail.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/CloudShadowMap.h"
#include "PlutoGE/render/GeometryDiagnostics.h"
#include "PlutoGE/render/ShadowCasterLods.h"
#include "PlutoGE/render/ShadowGeometry.h"
#include "PlutoGE/render/ShadowFaceCache.h"
#include <optional>
#include "PlutoGE/render/DetailGrass.h"
#include "PlutoGE/render/FoliageWind.h"
#include "PlutoGE/render/SceneWeather.h"
#include "PlutoGE/render/FogVolume.h"
#include "PlutoGE/render/ForestHaze.h"
#include "PlutoGE/render/ImpostorLayout.h"
#include "PlutoGE/render/LightProfile.h"
#include "PlutoGE/render/LightCookieConfig.h"
#include "PlutoGE/render/LocalShadowConfig.h"
#include "PlutoGE/render/DecalBufferConfig.h"
#include "PlutoGE/render/AutoExposureConfig.h"
#include "PlutoGE/render/LocalLight.h"
#include "PlutoGE/render/LodDistanceScale.h"
#include "PlutoGE/render/Outline.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/TerrainLayerLimits.h"
#include "PlutoGE/render/TextureCompression.h"
#include "PlutoGE/render/DeferredCapturePolicy.h"
#include "PlutoGE/render/DeferredLocalLightPolicy.h"
#include "PlutoGE/render/FogFroxels.h"
#include "PlutoGE/render/QualityDetail.h"
#include "PlutoGE/render/SunOcclusion.h"
#include "PlutoGE/render/OceanParameters.h"
#include "PlutoGE/render/PhysicalSkyLayout.h"
#include "PlutoGE/render/SkyIrradiance.h"

#include "PlutoGE/render/VctRelighting.h"
#include "PlutoGE/render/RenderDebugView.h"
#include "PlutoGE/render/ShadowMethod.h"
#include "PlutoGE/render/VirtualShadowMaps.h"
#include "PlutoGE/render/OcclusionCulling.h"
#include "PlutoGE/render/PipelineStandIns.h"

#include "PlutoGE/render/rhi/Resource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

namespace PlutoGE::render
{
    class RhiGpuSkinning;
    class DeferredProbeIrradiance;
    class BackgroundMotion;
    class UpscalerSharpening;
    class CloudTemporalFilter;
    class FogFroxelVolume;
    class FogScatteringVolume;
    struct FogMediaFootprint;
    class InstanceStorage;
    class InstanceBinning;
    class CloudNoiseVolume;
    class ScreenSpaceGuide;
    class ScreenSpaceAmbientOcclusion;
    class ScreenSpaceReflections;
    class ScreenSpaceGlobalIllumination;
    class LightVisibilityMask;
    class ILightOcclusionSource;
    class VoxelLightOcclusionSource;
    class RayQueryLightOcclusionSource;
    struct DdgiVoxelScene;
    struct DdgiForwardResources;
    class DirectionalShadowMask;
    class AtmosphereLuts;
    class DeferredSurfaceLighting;
    class OutlinePass;
    class DdgiVolume;
    class VoxelDdgiRaySource;
    class SurfaceCacheRenderer;
    struct SurfaceCacheLightingInputs;
    class RayQueryDdgiRaySource;
    class RayTracedReflections;
    class IReflectionRaySource;
    class RayTracingScene;
    struct ScreenSpaceView;
    struct RhiGpuSkinningSource;
    struct RhiGpuSkinningState;
    struct RhiGpuSkinningDispatch;
    class Mesh;
    class PostProcessResourcePool;
    class PersistentParameterCache;
    class MaterialPreparationCache;
    class GeometryObjectStream;
    class ShaderGraphVariantCache;
    class OpaqueShadowBatches;
    class GeometryArena;
    class CascadedShadowLayers;
    class PointShadowLayers;
    class LightClusterGrid;
    struct LocalLightRecord;
    class LightProfileAtlas;
    class LightCookieAtlas;
    class GpuDrivenOpaque;
    class GpuInstanceCulling;
    class DetailGrassRenderer;
    struct BindlessMaterialFallbacks;

    enum class BasicPostProcessEffectType : std::uint8_t
    {
        ToneMapping,
        GammaCorrection,
        FXAA,
        ColorGrading,
        ChromaticAberration,
        Bloom,
        LensFlare,
        MotionBlur,
        DepthOfField,
        AutoExposure,
        TAA,
        SSAO,
        SSGI,
        SSR,
        VolumetricFog,
        PhysicalSky,
        VolumetricCloud,
        SceneComposite,
        // Retired (Voxel Cone Traced GI, renderer parity step 17): nothing produces it and the renderer skips it. The
        // slot stays so the types after it keep their indices.
        VCTGI,
        Ocean,
        DDGI,
        Count,
    };

    enum class BasicPostProcessInput : std::uint8_t
    {
        None = 0,
        Depth = 1u << 0u,
        Normal = 1u << 1u,
        Material = 1u << 2u,
        Motion = 1u << 3u,
        History = 1u << 4u,
        Albedo = 1u << 5u,
        Indirect = 1u << 6u,
        EnvironmentSpecular = 1u << 7u,
    };

    // Reference spiral remains available for controlled AO comparisons.
    enum class BasicSsaoEstimator : std::uint8_t { Spiral, GTAO };

    enum class GeometryOutputLayout : std::uint8_t
    {
        Color, ColorMotion, Surface, SurfaceIndirect, SurfaceAllIndirect, SurfaceReflections, Diagnostics
    };

    enum class BasicPostProcessStage : std::uint8_t
    {
        // Replaces the geometry pass's ambient diffuse light; screen-space GI and AO build on the result.
        ProbeLighting,
        LightingComposite,
        AmbientOcclusion,
        ScreenSpaceAtmosphere,
        WaterComposite,
        CloudComposite,
        FogComposite,
        TemporalResolve,
        CameraOptics,
        Exposure,
        ToneAndColor,
    };

    [[nodiscard]] constexpr BasicPostProcessStage StageFor(BasicPostProcessEffectType type) noexcept
    {
        switch (type)
        {
        case BasicPostProcessEffectType::DDGI:
            return BasicPostProcessStage::ProbeLighting;
        case BasicPostProcessEffectType::SSGI:
        case BasicPostProcessEffectType::SceneComposite:
            return BasicPostProcessStage::LightingComposite;
        case BasicPostProcessEffectType::SSAO:
            return BasicPostProcessStage::AmbientOcclusion;
        case BasicPostProcessEffectType::SSR:
        case BasicPostProcessEffectType::PhysicalSky:
            return BasicPostProcessStage::ScreenSpaceAtmosphere;
        case BasicPostProcessEffectType::Ocean:
            return BasicPostProcessStage::WaterComposite;
        case BasicPostProcessEffectType::VolumetricCloud:
            return BasicPostProcessStage::CloudComposite;
        case BasicPostProcessEffectType::VolumetricFog:
            return BasicPostProcessStage::FogComposite;
        case BasicPostProcessEffectType::TAA:
            return BasicPostProcessStage::TemporalResolve;
        case BasicPostProcessEffectType::MotionBlur:
        case BasicPostProcessEffectType::DepthOfField:
        case BasicPostProcessEffectType::Bloom:
        case BasicPostProcessEffectType::LensFlare:
            return BasicPostProcessStage::CameraOptics;
        case BasicPostProcessEffectType::AutoExposure:
            return BasicPostProcessStage::Exposure;
        default:
            return BasicPostProcessStage::ToneAndColor;
        }
    }

    [[nodiscard]] constexpr BasicPostProcessInput operator|(BasicPostProcessInput lhs,
                                                            BasicPostProcessInput rhs) noexcept
    {
        return static_cast<BasicPostProcessInput>(static_cast<std::uint8_t>(lhs) |
                                                  static_cast<std::uint8_t>(rhs));
    }

    [[nodiscard]] constexpr bool HasInput(BasicPostProcessInput inputs,
                                          BasicPostProcessInput input) noexcept
    {
        return (static_cast<std::uint8_t>(inputs) & static_cast<std::uint8_t>(input)) != 0;
    }

    [[nodiscard]] constexpr BasicPostProcessInput InputsFor(BasicPostProcessEffectType type) noexcept
    {
        switch (type)
        {
        case BasicPostProcessEffectType::MotionBlur:
            return BasicPostProcessInput::Motion;
        case BasicPostProcessEffectType::Ocean:
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal;
        case BasicPostProcessEffectType::DepthOfField:
            return BasicPostProcessInput::Depth;
        case BasicPostProcessEffectType::TAA:
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal |
                   BasicPostProcessInput::Motion | BasicPostProcessInput::History;
        case BasicPostProcessEffectType::SSAO:
            // Material roughness and the environment reflection, for specular occlusion (GeometryInputsFor drops
            // them when it is off).
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal | BasicPostProcessInput::Motion |
                   BasicPostProcessInput::Indirect | BasicPostProcessInput::Material |
                   BasicPostProcessInput::EnvironmentSpecular;
        case BasicPostProcessEffectType::SSGI:
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal | BasicPostProcessInput::Material |
                   BasicPostProcessInput::Albedo | BasicPostProcessInput::Motion | BasicPostProcessInput::Indirect;
        case BasicPostProcessEffectType::DDGI:
            // The environment reflection, whose sky share DDGI occludes.
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal | BasicPostProcessInput::Material |
                   BasicPostProcessInput::Albedo | BasicPostProcessInput::Indirect |
                   BasicPostProcessInput::EnvironmentSpecular;
        case BasicPostProcessEffectType::SSR:
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal | BasicPostProcessInput::Motion |
                   BasicPostProcessInput::Material | BasicPostProcessInput::Albedo | BasicPostProcessInput::EnvironmentSpecular;
        case BasicPostProcessEffectType::VolumetricFog:
        case BasicPostProcessEffectType::PhysicalSky:
        case BasicPostProcessEffectType::VolumetricCloud:
            return BasicPostProcessInput::Depth;
        case BasicPostProcessEffectType::SceneComposite:
            return BasicPostProcessInput::Depth | BasicPostProcessInput::Normal |
                   BasicPostProcessInput::Material | BasicPostProcessInput::Motion;
        default:
            return BasicPostProcessInput::None;
        }
    }

    struct BasicPostProcessShaderPackage
    {
        rhi::GraphicsPipelineDescriptor::ShaderCode vertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode fragment;
    };

    struct BasicVertex
    {
        std::array<float, 3> position{};
        std::array<float, 3> normal{};
        std::array<float, 2> uv{};
        // A valid fallback avoids undefined normalization for procedural or legacy meshes
        // that do not provide tangent data. Imported meshes overwrite this value.
        std::array<float, 4> tangent{1.0f, 0.0f, 0.0f, 1.0f};
        // w=1 carries an explicitly deformed previous position. Static mesh
        // aggregates keep w=0 and use position for object-only motion.
        std::array<float, 4> previousPosition{};
        std::array<float, 2> uv2{};
    };

    struct BasicMeshData
    {
        std::span<const BasicVertex> vertices;
        std::span<const std::uint32_t> indices;
    };

    // The BasicLitTerrain variant: the standard material path with terrain layer blending. Draws carrying
    // BasicDraw::terrainLayers use it for every geometry layout; without it they fall back to the standard path.
    struct BasicTerrainShaderPackage
    {
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> vertices, colorVertices; // plain, instanced
        rhi::GraphicsPipelineDescriptor::ShaderCode fragment, coverageFragment, indirectFragment;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> compactFragments;        // colour, colour+motion
        [[nodiscard]] bool Available() const
        {
            return !fragment.spirv.empty() && !vertices[0].spirv.empty();
        }
    };

    // Impostor cards (BasicLitImpostor.slang): vertex stages that place a camera-facing card per instance and pick its
    // atlas frame, the second for colour-only layouts and coverage depth. They pair with the standard fragments, so
    // impostors shade exactly as standard materials do. Without them draws carrying BasicDraw::impostor are skipped.
    struct BasicImpostorShaderPackage
    {
        rhi::GraphicsPipelineDescriptor::ShaderCode vertex, colorVertex;
        [[nodiscard]] bool Available() const
        {
            return !vertex.spirv.empty() && !colorVertex.spirv.empty();
        }
    };

    // Detail grass (docs/DETAIL_GRASS.md): the generation pass (DetailGrassGenerate.slang) and the BasicLitGrass variant,
    // the standard material path drawn from generated clumps: vertex stages for shading and for colour-only layouts and
    // coverage depth, and the fragments of each geometry layout. Without them SetDetailGrass draws nothing.
    struct BasicDetailGrassShaderPackage
    {
        rhi::ComputePipelineDescriptor::ShaderCode generate;
        rhi::GraphicsPipelineDescriptor::ShaderCode vertex, colorVertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode fragment, coverageFragment, indirectFragment;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> compactFragments; // colour, colour+motion
        [[nodiscard]] bool Available() const
        {
            const auto present = [](const auto &code) { return !code.spirv.empty(); };
            return present(generate) && present(vertex) && present(colorVertex) && present(fragment) &&
                   present(coverageFragment) && present(indirectFragment) && present(compactFragments[0]) &&
                   present(compactFragments[1]);
        }
    };

    // GPU instance culling (InstanceCulling.slang, GpuInstanceCulling): count, scan and scatter passes that bin instanced
    // draws' instances by LOD on the GPU. Without them the renderer bins on the CPU.
    struct BasicInstanceCullingShaderPackage
    {
        rhi::ComputePipelineDescriptor::ShaderCode count, scan, scatter;
        [[nodiscard]] bool Available() const
        {
            const auto present = [](const auto &code) { return !code.spirv.empty(); };
            return present(count) && present(scan) && present(scatter);
        }
    };

    // GPU-driven opaque draws (BasicLitBindless.slang, GpuDrivenOpaque): the vertex stage for every geometry layout
    // but Color, and Color's; fragments for Surface and wider layouts, Color, ColorMotion and SurfaceIndirect; and
    // the pass copying occlusion results into the multi-draw commands. Without them every draw binds its material.
    struct BasicBindlessShaderPackage
    {
        rhi::GraphicsPipelineDescriptor::ShaderCode vertex, colorVertex;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 4> fragments;
        rhi::ComputePipelineDescriptor::ShaderCode visibility;
        [[nodiscard]] bool Available() const noexcept;
    };

    // Dynamic diffuse GI (src/gi): the voxel ray source's trace, the probe update stages (DDGIProbeUpdate.slang), the
    // screen-space apply and the debug view's probe impostors (DDGIApply.slang). Without them DDGI leaves frames as
    // they are.
    struct BasicDdgiShaderPackage
    {
        rhi::ComputePipelineDescriptor::ShaderCode trace, visibility, reset, state, blendIrradiance, blendDistance;
        // The radiance atlas' blend (DdgiSettings::glossyReflections); optional.
        rhi::ComputePipelineDescriptor::ShaderCode blendRadiance;
        BasicPostProcessShaderPackage apply, probes;
        // Half-resolution gather and interpolating apply (DdgiSettings::applyResolutionDivisor); optional.
        BasicPostProcessShaderPackage gather, upsampledApply;
        // The hardware ray tracing source (DDGIRayQueryTrace.slang): SPIR-V only. The textured trace samples hit
        // materials' textures (rhi::RayTracingSupport::texturedHits); optional.
        rhi::ComputePipelineDescriptor::ShaderCode rayQueryTrace, rayQueryTraceTextured, rayQueryVisibility;
        // The reflection trace (DdgiSettings::reflectionTrace, DDGIReflectionTrace.slang); optional.
        rhi::ComputePipelineDescriptor::ShaderCode reflectionTrace;
    };


    struct BasicRendererShaderPackage
    {
        rhi::GraphicsPipelineDescriptor::ShaderCode vertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode instancedVertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode fragment;
        rhi::GraphicsPipelineDescriptor::ShaderCode standardFragment;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> indirectFragments;
        rhi::GraphicsPipelineDescriptor::ShaderCode colorVertex, colorInstancedVertex;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> standardVertices, standardColorVertices;
        // Color-only and color+motion entry points, for graph and standard materials.
        std::array<std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2>, 2> compactFragments;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> coverageFragments;
        std::array<BasicPostProcessShaderPackage, 2> opaqueDepth;
        BasicTerrainShaderPackage terrain;
        BasicImpostorShaderPackage impostor;
        BasicDetailGrassShaderPackage detailGrass;
        BasicInstanceCullingShaderPackage instanceCulling;
        BasicBindlessShaderPackage bindless;
        // Optional per-graph specialisations of fragment, compactFragments[0]
        // and coverageFragments[0]. Null keeps graphs interpreted.
        std::shared_ptr<ShaderGraphVariantCache> graphVariants;
        rhi::GraphicsPipelineDescriptor::ShaderCode transparentFragment, particleBoundaryFragment;
        BasicPostProcessShaderPackage glassSceneCopy;
        BasicPostProcessShaderPackage glassColorCopy, glassDepthCopy;
        BasicPostProcessShaderPackage decals, decalSnapshot;
        // Draws spot light cookies into their atlas layers (LightCookieCopy.slang).
        BasicPostProcessShaderPackage lightCookieCopy;
        // Decals into the decal buffer before surfaces shade (Decals.slang bufferMain).
        BasicPostProcessShaderPackage decalBuffer;
        BasicPostProcessShaderPackage skyQuadrature;
        // The Physically Based atmosphere (AtmosphereConfig.h): the sky pass that reads its look-up tables
        // (PhysicalSky.slang atmosphereMain) and the tables' fragment entries in AtmosphereLuts::Pass order, which
        // share skyAtmosphere's vertex shader. Without them such skies draw with the analytic model.
        BasicPostProcessShaderPackage skyAtmosphere;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 4> atmosphereLuts;
        BasicPostProcessShaderPackage cloudShadow;
        BasicPostProcessShaderPackage cloudTemporal;
        // Reference SSR: trace, upsample and composite, horizontal filter, the trace for fewer than 16 rays per
        // pixel, and the vertical filter. The filters and traces run at trace resolution.
        std::array<BasicPostProcessShaderPackage, 5> ssrStages;
        // Stochastic SSR (SSRStochastic.slang): trace (compute), ray reuse, temporal accumulation and the guided
        // composite. Without them SSR uses the reference technique.
        rhi::ComputePipelineDescriptor::ShaderCode ssrTrace;
        BasicPostProcessShaderPackage ssrReuse, ssrTemporal, ssrComposite;
        // Ray-traced reflections (RayTracedReflections.slang, SPIR-V only): the plain trace and the one sampling hit
        // textures (rhi::RayTracingSupport::texturedHits; optional). SSR's Ray Traced option runs them.
        rhi::ComputePipelineDescriptor::ShaderCode rayTracedReflections, rayTracedReflectionsTextured;
        // Realtime reflection captures (ReflectionCapturePrefilter.slang): face copy and GGX prefilter. Read by
        // RealtimeReflectionCaptures from the package it loads for its nested renderer.
        rhi::ComputePipelineDescriptor::ShaderCode reflectionCaptureCopy, reflectionCapturePrefilter;
        // Surface guide shared by screen-space effects, and its variant that also builds a depth hierarchy.
        rhi::ComputePipelineDescriptor::ShaderCode screenSpaceGuide, screenSpaceGuideHierarchy;
        rhi::GraphicsPipelineDescriptor::ShaderCode shadowVertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode shadowInstancedVertex;
        rhi::GraphicsPipelineDescriptor::ShaderCode shadowFragment;
        rhi::GraphicsPipelineDescriptor::ShaderCode maskedShadowFragment;
        BasicPostProcessShaderPackage opaqueShadow;
        BasicPostProcessShaderPackage shadowDepthSeed;
        VirtualShadowShaders virtualShadows;
        OcclusionShaders occlusion;
        // Clustered local-light culling (LightClusterCulling.slang). Without it every light is evaluated.
        rhi::ComputePipelineDescriptor::ShaderCode lightClusterCulling;
        BasicPostProcessShaderPackage displayOutput;
        // HDR output (docs/HDR_OUTPUT.md): the display pass that also keeps the highlights (DisplayOutput.slang
        // hdrMain). Without it HDR displays show the SDR image at paper white.
        BasicPostProcessShaderPackage displayOutputHdr;
        // Optional screen-space outlines composited over the display output (SelectionOutline.slang, OutlinePass).
        BasicPostProcessShaderPackage outline;
        std::array<BasicPostProcessShaderPackage,
                   static_cast<std::size_t>(BasicPostProcessEffectType::Count)>
            postProcess;
        std::array<BasicPostProcessShaderPackage, 4> bloom;
        // Lens flare (LensFlare.slang): prefilter, sprite downsample, cookie sprites, streak, ghosts, composite.
        std::array<BasicPostProcessShaderPackage, 6> lensFlare;
        std::array<BasicPostProcessShaderPackage, 2> autoExposure;
        // Histogram metering (AutoExposureHistogram.slang): clear, build. Without them Histogram meters as Average.
        std::array<rhi::ComputePipelineDescriptor::ShaderCode, 2> autoExposureHistogram;
        // The TAA resolve as a compute pass over shared 8x8 tiles (TAA.slang computeMain). Without it TAA draws.
        rhi::ComputePipelineDescriptor::ShaderCode taaCompute;
        // Raw AO (spiral), denoise + temporal resolve, raw AO (horizons); then the extra denoise passes and the
        // full-resolution upsample and composite.
        std::array<BasicPostProcessShaderPackage, 3> ssao;
        BasicPostProcessShaderPackage ssaoDenoise, ssaoUpsample;
        // The light visibility mask after the depth prepass (src/lighting/LightVisibilityMask.h): contact shadows only
        // (LightVisibility.slang), with world occlusion through the voxel scene (LightVisibilityVoxel.slang), and
        // through hardware ray queries (LightVisibilityRayQuery.slang, SPIR-V only). The world variants are optional.
        struct LightVisibilityShaders
        {
            rhi::ComputePipelineDescriptor::ShaderCode contact, voxel, rayQuery;
        } lightVisibility;
        // The directional shadow mask (DirectionalShadowMask.slang, Vulkan); without it surfaces filter in place.
        BasicPostProcessShaderPackage directionalShadowMask;
        // Deferred surface lighting (DeferredSurfaceLighting.slang, Vulkan): local lights and reflection captures from
        // the G-buffer, adding to the scene colour, and to the environment reflection target too. Without them surfaces
        // light every term in place.
        BasicPostProcessShaderPackage deferredSurfaceLighting, deferredSurfaceLightingReflections;
        // Reduced-resolution trace and full-resolution composite of deferred probe irradiance.
        BasicPostProcessShaderPackage diffuseProbeTrace, diffuseProbeComposite;
        // Optional: the resolve that also applies baked reflection terms (DiffuseProbeResolve.slang).
        BasicPostProcessShaderPackage diffuseProbeTraceReflections, diffuseProbeCompositeReflections;
        // Temporal reconstruction inputs/outputs: background camera motion and upscaler sharpening.
        BasicPostProcessShaderPackage backgroundMotion, upscalerSharpening;
        // The ocean's per-frame camera state (Ocean.slang cameraMain): whether the camera is underwater, the water
        // above it and the light reaching it, which every ocean pixel would otherwise compute. Optional: without it the
        // camera always counts as above the water.
        BasicPostProcessShaderPackage oceanCamera;
        // The voxel scene DDGI's rays march: accumulation resolve, directional mips, secondary bounce, relight.
        std::array<rhi::ComputePipelineDescriptor::ShaderCode, 4> vctCompute;
        // The surface cache (docs/dev/surface-cache-plan.md): card capture, card lighting, VCT's relight reading the
        // cache, and its debug views. Optional: without them DDGI's Surface Cache setting does nothing.
        struct SurfaceCacheShaders
        {
            rhi::GraphicsPipelineDescriptor::ShaderCode captureVertex, captureFragment;
            rhi::ComputePipelineDescriptor::ShaderCode lighting, vctRelight;
            BasicPostProcessShaderPackage debug;
        } surfaceCache;
        rhi::GraphicsPipelineDescriptor particles;
        rhi::GraphicsPipelineDescriptor::ShaderCode particleInstancedVertex;
        std::array<BasicPostProcessShaderPackage, 2> volumetricTrace; // fog, clouds
        BasicPostProcessShaderPackage volumetricComposite;
        // Optional: the fog's froxel lighting volume (FogFroxels.slang): its injection, and the march reading it at
        // full resolution and as the reduced-resolution trace. Without them fog evaluates its lighting per step.
        BasicPostProcessShaderPackage fogFroxels;
        std::array<BasicPostProcessShaderPackage, 2> fogFroxelMarch; // full resolution, trace
        // Optional: the DDGI probes' light on the froxel grid at half resolution, which the injection reads
        // (FogFroxels.slang). Without it the injection looks the probes up per froxel.
        BasicPostProcessShaderPackage fogProbeLight;
        // Optional: the horizon haze's sky share averaged from the camera over the probe light volume, which the froxel
        // march reads. Without it the haze near the camera keeps the horizon's light.
        BasicPostProcessShaderPackage fogHazeShare;
        // Optional: the integration of the froxel volume into the scattering volume transparent surfaces read
        // (FogScattering.slang). Without it they march the fog per pixel.
        BasicPostProcessShaderPackage fogScattering;
        // Optional: the same fog passes for views with local fog media (FogMedia.slang: fog volumes, light glow). The
        // passes above compile the media away; without these, fog media do not draw.
        struct FogMediaShaders
        {
            std::array<BasicPostProcessShaderPackage, 2> march; // full resolution, trace (per step)
            BasicPostProcessShaderPackage froxels;              // injection writing the lighting and the medium
            std::array<BasicPostProcessShaderPackage, 2> froxelMarch; // full resolution, trace
            BasicPostProcessShaderPackage scattering;           // integration including the medium
        } fogMedia;
        BasicPostProcessShaderPackage fusedColor;
        rhi::GraphicsPipelineDescriptor vctVoxelization;
        // Screen-space GI (SSGI.slang): trace (compute), edge-aware filter, temporal accumulation and composite.
        rhi::ComputePipelineDescriptor::ShaderCode ssgiTrace;
        BasicPostProcessShaderPackage ssgiFilter, ssgiTemporal, ssgiComposite;
        BasicDdgiShaderPackage ddgi;
        rhi::ComputePipelineDescriptor::ShaderCode skinning;
    };

    class BasicMesh
    {
    public:
        BasicMesh() = default;
        BasicMesh(BasicMesh &&) noexcept = default;
        BasicMesh &operator=(BasicMesh &&) noexcept = default;
        BasicMesh(const BasicMesh &) = delete;
        BasicMesh &operator=(const BasicMesh &) = delete;
        [[nodiscard]] bool IsValid() const noexcept { return m_vertexBuffer && m_indexBuffer && m_indexCount != 0; }
        [[nodiscard]] std::uint32_t GetIndexCount() const noexcept { return m_indexCount; }
        [[nodiscard]] std::uint64_t GetRevision() const noexcept { return m_revision; }
        [[nodiscard]] std::span<const ShadowGeometryCluster> GetShadowClusters() const noexcept { return m_shadowClusters; }
        // DrawClusterTriangleCount-triangle index ranges with object-space bounds, for GPU cluster culling. Empty for
        // meshes of one cluster, skinned meshes and meshes whose vertices were rewritten.
        [[nodiscard]] std::span<const ShadowGeometryCluster> GetDrawClusters() const noexcept { return m_drawClusters; }
        // Where the geometry lives: buffers of the mesh's own, or a range of a geometry arena page shared with other
        // meshes. Either way indices are stored rebased by the mesh's first vertex, so draws use a vertex offset of
        // zero, and the mesh's indices start at BaseIndex in IndexBuffer: bind the index buffer at that offset to draw
        // with mesh-relative first indices, or at zero and add BaseIndex to batch draws of several meshes.
        [[nodiscard]] rhi::BufferHandle VertexBuffer() const noexcept { return m_vertexBuffer; }
        [[nodiscard]] rhi::BufferHandle IndexBuffer() const noexcept { return m_indexBuffer; }
        // Packed float3 positions at the same vertex indices as VertexBuffer (geometry arena meshes), for depth-only
        // passes; null for meshes without one and once a mesh's vertices have been rewritten.
        [[nodiscard]] rhi::BufferHandle PositionBuffer() const noexcept { return m_positionBuffer; }
        [[nodiscard]] std::uint32_t BaseIndex() const noexcept { return m_baseIndex; }
        // The mesh's first vertex in VertexBuffer, and how many it has.
        [[nodiscard]] std::uint32_t BaseVertex() const noexcept { return m_baseVertex; }
        [[nodiscard]] std::size_t VertexCount() const noexcept { return m_vertexCount; }
        // Whether the GPU vertices hold the mesh's geometry and keep it: uploaded, and not rewritten by skinning.
        [[nodiscard]] bool HasStaticGpuVertices() const noexcept
        {
            return m_pendingVertices.empty() && !m_pendingSharedVertices && !m_gpuSkinningState;
        }

    private:
        friend class BasicRenderer;
        // Owned buffers, or the arena range (kept alive here) for meshes in a geometry arena.
        rhi::Buffer m_ownedVertexBuffer, m_ownedIndexBuffer;
        std::shared_ptr<const void> m_arenaRange;
        rhi::BufferHandle m_vertexBuffer, m_indexBuffer, m_positionBuffer;
        std::uint32_t m_baseVertex = 0, m_baseIndex = 0;
        std::uint32_t m_indexCount = 0;
        std::size_t m_vertexCount = 0;
        std::uint64_t m_revision = 0;
        mutable std::vector<BasicVertex> m_pendingVertices;
        mutable std::shared_ptr<const std::vector<BasicVertex>> m_pendingSharedVertices;
        std::shared_ptr<RhiGpuSkinningState> m_gpuSkinningState;
        std::vector<std::uint32_t> m_shadowIndices;
        std::vector<ShadowGeometryCluster> m_shadowClusters;
        std::vector<ShadowGeometryCluster> m_drawClusters;
    };

    // A terrain draw's layers on the GPU (RhiSceneRenderer builds them from a TerrainLayerSet): two weight maps
    // over the terrain's UVs and two 2D arrays with one layer per terrain layer (see TerrainLayerArrayPixels).
    struct BasicTerrainLayers
    {
        std::array<rhi::TextureHandle, kTerrainWeightMaps> weights{};
        rhi::TextureHandle albedo, normal;
        std::uint32_t layerCount = 0;
        float heightBlend = 0.0f;
        float detailDistance = 0.0f; // 0 = layers at every distance
        float detailFade = 0.0f;     // band beyond detailDistance over which the layers fade out
        std::array<glm::vec4, kMaxTerrainLayers> tiling{}; // x 1 / tile size, y normal strength, z roughness, w metallic
        std::array<glm::vec4, kMaxTerrainLayers> tint{};   // rgb tint, w anti-tiling (0 or 1)
        // Each layer's roughness past the detail distance (TerrainLayerSurface::meanRoughness), four layers a vector.
        std::array<glm::vec4, kMaxTerrainLayers / 4> farRoughness{};
        // Ground cover past the grass's draw distance (TerrainLayerSet::groundCover; TerrainLayers.slang
        // applyTerrainGroundCover), kTerrainGroundCoverVectors per cover: rgb colour + dry share; rgb dry colour +
        // roughness; terrain layer (-1 everywhere), threshold, cos max slope, cos where the slope fade ends; altitude
        // band (min, max, fade) + bare share; 1 / patch size, side depth, top depth, draw distance; root tint, mean
        // occlusion, seed low and high 16 bits.
        static constexpr std::size_t kTerrainGroundCoverVectors = 6;
        std::uint32_t groundCoverCount = 0;
        float groundCoverStart = 0.0f; // the nearest distance any cover fades in at (before the quality's distance scale)
        std::array<glm::vec4, kMaxTerrainGroundCover * kTerrainGroundCoverVectors> groundCover{};
        // Packs `covers` (the first kMaxTerrainGroundCover; a terrain layer past layerCount grows everywhere).
        void SetGroundCover(std::span<const TerrainGroundCover> covers);
        bool vertexLayers = false; // TerrainLayerWeights::VertexLayer
        bool triplanar = false;    // TerrainLayerProjection::Triplanar
        float triplanarSharpness = 4.0f;
        // Owns the arrays (RhiTerrainLayerCache) while any draw refers to them.
        std::shared_ptr<const void> owner;

        bool operator==(const BasicTerrainLayers &) const = default;
    };

    // Optional material maps beyond the core set (base colour, normal, metallic, roughness, emission). They bind
    // as a group from BasicRenderer::SurfaceTextureSlot (set 1 bindings from 26 in BasicLit.slang); the material
    // parameters record which are present and which channel each samples. Append new maps before Count.
    enum class BasicSurfaceTexture : std::uint8_t
    {
        Occlusion,
        ClearCoat,
        ClearCoatRoughness,
        SheenColor,
        SheenRoughness,
        DiffuseTransmission,
        Count,
    };
    inline constexpr std::size_t BasicSurfaceTextureCount = static_cast<std::size_t>(BasicSurfaceTexture::Count);

    // An instanced draw's LOD chain (foliage), so each instance chunk takes the LOD its nearest instance needs
    // rather than the LOD of the whole cluster: a 64 m foliage cell beside the camera would otherwise draw every
    // tree in it at full detail. Index ranges are in the draw's mesh; thresholds follow Mesh::SelectSubmeshLod.
    struct BasicInstanceLod
    {
        std::uint32_t firstIndex = 0;
        std::uint32_t indexCount = 0;
        float maxScreenRadiusPixels = 0.0f;
    };
    // The factor an instance at `position` (its model's translation) scales its projected radius by before LOD
    // selection, for a chain with this switch spread: 2^(spread * (u - 0.5)) with u a hash of the position's bits.
    // InstanceCulling.slang (instanceSwitchScale) mirrors it bit for bit, so CPU and GPU binning agree, as do a mesh
    // draw and its impostor draw, which share their instances.
    inline float InstanceSwitchScale(float spread, const glm::vec3 &position)
    {
        if (!(spread > 0.0f)) return 1.0f;
        std::uint32_t hash = std::bit_cast<std::uint32_t>(position.x) * 0x8da6b343u ^
                             std::bit_cast<std::uint32_t>(position.y) * 0xd8163841u ^
                             std::bit_cast<std::uint32_t>(position.z) * 0xcb1ab31fu;
        hash ^= hash >> 16u;
        hash *= 0x7feb352du;
        hash ^= hash >> 15u;
        hash *= 0x846ca68bu;
        hash ^= hash >> 16u;
        const float unit = static_cast<float>(hash >> 8u) * (1.0f / 16777216.0f);
        return std::exp2(spread * (unit - 0.5f));
    }

    struct BasicInstanceLodChain
    {
        std::vector<BasicInstanceLod> lods;
        glm::vec3 boundsCenter{0.0f}; // the mesh's bounding sphere, in its own space
        float boundsRadius = 0.0f;
        std::uint32_t minimumLod = 0;
        // Multiplies every projected radius before selection (LodDistanceScale.h). All of this chain's radii and its
        // triangle budget are compared with the scaled radius, so they all move with it. A mesh chain and its impostor's
        // must share it for their hand-over to meet (MakeImpostorDraw).
        float distanceScale = DefaultLodDistanceScale;
        // How widely instances' switches are spread, in octaves of distance: each instance moves every switch (its
        // LODs, the hand-over to its impostor and the chain's covered range) by up to half of this either way, by a
        // hash of its position (InstanceSwitchScale). A field of instances then changes detail across a zone rather
        // than along one ring around the camera; each instance still crossfades over TransitionWidth. 0 switches every
        // instance at the same size. A mesh chain and its impostor's must share it (MakeImpostorDraw).
        float switchSpread = 0.0f;
        // Scene foliage's spread: switches fall between 0.66 and 1.52 times their distance. Narrower spreads leave the
        // darker far band of cards visible as a line; wider ones turn trees to cards ever closer.
        static constexpr float SceneSwitchSpread = 1.2f;
        // The projected radii this draw covers, [minimum, maximum): a mesh with an impostor hands instances smaller
        // than the impostor's threshold to its impostor draw, whose chain covers just those.
        float minScreenRadiusPixels = 0.0f;
        float maxScreenRadiusPixels = std::numeric_limits<float>::infinity();
        // Most triangles a LOD may spend per pixel of the instance's projected bounding disc. The importer's
        // screen-radius thresholds are shared by every mesh of a profile, so they suit no mesh in particular: a
        // multi-million-triangle scan would keep tens of thousands of triangles on a tree a few dozen pixels across,
        // while a 60k-triangle tree would leave full detail while still filling much of the screen. 0.15 keeps Verdant's
        // canopy close to full detail at about a third of its triangles (BasicLighting::foliageDetail scales it).
        static constexpr float MaxTrianglesPerPixel = 0.15f;
        // Replaces the mesh's switch radii with this density's: each LOD is kept until it would spend more than
        // MaxTrianglesPerPixel, so a mesh changes detail where its own triangle counts say it should. `triangles[lod]`
        // is the whole mesh's at that LOD, so a tree's bark and leaf submeshes switch together. Select, SelectBlend and
        // GPU binning all read the result.
        void ApplyTriangleDensity(std::span<const float> triangles)
        {
            for (std::size_t lod = 1; lod < lods.size() && lod <= triangles.size(); ++lod)
            {
                const float density = std::sqrt(triangles[lod - 1] / (MaxTrianglesPerPixel * std::numbers::pi_v<float>));
                lods[lod].maxScreenRadiusPixels = std::min(density, lods[lod - 1].maxScreenRadiusPixels);
            }
        }
        // The LOD index (into lods) for an instance whose bounding sphere projects to `pixels` in radius, or
        // NotDrawn() when this draw does not cover that size.
        [[nodiscard]] std::uint32_t NotDrawn() const { return static_cast<std::uint32_t>(lods.size()); }
        [[nodiscard]] std::uint32_t Select(float pixels) const
        {
            pixels *= distanceScale;
            if (lods.empty() || pixels < minScreenRadiusPixels || pixels >= maxScreenRadiusPixels) return NotDrawn();
            const auto last = static_cast<std::uint32_t>(lods.size() - 1);
            std::uint32_t selected = 0;
            for (std::uint32_t lod = 0; lod < lods.size(); ++lod)
                if (pixels <= lods[lod].maxScreenRadiusPixels) selected = lod;
            selected = std::min(std::max(selected, minimumLod), last);
            const float budget = MaxTrianglesPerPixel * std::numbers::pi_v<float> * pixels * pixels;
            while (selected < last && static_cast<float>(lods[selected].indexCount / 3) > budget) ++selected;
            return selected;
        }

        // Instances within this fraction of a switch radius draw both sides of the switch, dithered against each
        // other (BasicLit.slang lodDitherDiscards), so a LOD or impostor change fades in instead of popping.
        static constexpr float TransitionWidth = 0.15f;
        // Dither codes in an instance bin entry's top byte (InstanceStorage::StageBins): the low seven bits are the
        // fade (1..126 of 127), and the top bit marks the coarser side, which draws where the finer one does not.
        static constexpr std::uint32_t DitherShift = 24, IndexMask = (1u << DitherShift) - 1;
        static constexpr std::uint8_t DitherCoarser = 0x80, DitherSteps = 127;
        struct Blend
        {
            std::array<std::uint32_t, 2> lods{};
            std::array<std::uint8_t, 2> codes{};
            std::uint32_t count = 0;
        };
        // Where this draw's LODs switch, as SelectBlend fades between them: switch k sits between levels k - 1 and k
        // (levels run from -1, above the draw's range, through the LODs to lods.size(), below it) at the projected
        // radius below which level k is taken (Select's rules, MaxTrianglesPerPixel included), clamped into the draw's
        // range and non-increasing; equal switches enclose empty levels and act as one, so `coarser[k]` is the
        // coarsest level switch k leads to. GPU instance culling uploads these to fade exactly as the CPU does.
        static constexpr std::uint32_t MaxSwitches = 16;
        struct Switches
        {
            std::array<float, MaxSwitches> radius{};
            std::array<std::uint32_t, MaxSwitches> coarser{};
            // lods.size() + 1, or 0 when the chain has too many LODs to fade (SelectBlend then uses Select).
            std::uint32_t count = 0;
            // The finest LOD drawn (minimumLod, within the chain).
            std::uint32_t first = 0;
        };
        [[nodiscard]] Switches BlendSwitches() const
        {
            Switches result;
            const auto count = static_cast<std::uint32_t>(lods.size());
            if (count == 0 || count + 1 > MaxSwitches) return result;
            result.count = count + 1;
            result.first = std::min(minimumLod, count - 1);
            float bound = maxScreenRadiusPixels;
            for (std::uint32_t k = 0; k <= count; ++k)
            {
                float radius = maxScreenRadiusPixels;
                if (k == count) radius = minScreenRadiusPixels;
                else if (k > result.first)
                    // The finer level also needs enough pixels for its triangles (MaxTrianglesPerPixel).
                    radius = std::max(lods[k].maxScreenRadiusPixels,
                                      std::sqrt(static_cast<float>(lods[k - 1].indexCount / 3) /
                                                (MaxTrianglesPerPixel * std::numbers::pi_v<float>)));
                bound = std::min(bound, std::max(radius, minScreenRadiusPixels));
                result.radius[k] = bound;
            }
            for (std::uint32_t k = 0; k <= count; ++k)
            {
                auto level = k;
                while (level < count && result.radius[level + 1] == result.radius[level]) ++level;
                result.coarser[k] = level;
            }
            return result;
        }
        // The LODs (at most two) this draw bins an instance of radius `pixels` into, with their dither codes; 0 is
        // drawn whole. Sides another draw covers (a mesh's impostor-sized instances) are left out: both draws derive
        // the same fade from the same switch radius, so their dithers complement each other.
        [[nodiscard]] Blend SelectBlend(float pixels) const
        {
            Blend result;
            if (lods.empty() || !(pixels > 0.0f)) return result;
            const auto switches = BlendSwitches();
            if (switches.count == 0)
            {
                if (const auto lod = Select(pixels); lod != NotDrawn()) result = {{lod, 0}, {0, 0}, 1};
                return result;
            }
            pixels *= distanceScale;
            const auto count = static_cast<std::uint32_t>(lods.size());
            const auto add = [&](std::int64_t level, std::uint8_t code)
            {
                if (level < 0 || level >= count) return;
                result.lods[result.count] = static_cast<std::uint32_t>(std::max<std::int64_t>(level, switches.first));
                result.codes[result.count++] = code;
            };
            for (std::uint32_t k = 0; k < switches.count; ++k)
            {
                const float radius = switches.radius[k];
                if (!std::isfinite(radius) || !(radius > 0.0f)) continue;
                const float upper = radius * (1.0f + TransitionWidth);
                if (pixels > upper || pixels < radius * (1.0f - TransitionWidth)) continue;
                const float fade = std::clamp((upper - pixels) / (2.0f * TransitionWidth * radius), 0.0f, 1.0f);
                const auto steps = static_cast<std::uint32_t>(std::lround(fade * DitherSteps));
                const auto finer = static_cast<std::int64_t>(k) - 1;
                const auto coarser = static_cast<std::int64_t>(switches.coarser[k]);
                if (steps == 0) add(finer, 0);
                else if (steps >= DitherSteps) add(coarser, 0);
                else
                {
                    add(finer, static_cast<std::uint8_t>(steps));
                    add(coarser, static_cast<std::uint8_t>(DitherCoarser | steps));
                }
                return result;
            }
            // Outside every band: the last level whose switch the radius is below.
            std::int64_t level = -1;
            for (std::uint32_t k = 0; k < switches.count; ++k)
                if (pixels < switches.radius[k]) level = k;
            add(level, 0);
            return result;
        }
    };

    // An instanced draw's octahedral impostor (ImpostorLayout.h): the layout and the uploaded atlases. A draw that
    // carries one as BasicDraw::impostor draws its instances as camera-facing cards (BasicLitImpostor.slang) through
    // the standard surface shading, with the atlases bound as its base colour and normal maps and, when the impostor was
    // baked with one, the surface atlas as its occlusion, roughness, metallic and diffuse transmission maps.
    struct BasicImpostor
    {
        impostor::Parameters parameters;
        rhi::TextureHandle albedo;
        rhi::TextureHandle normalDepth;
        rhi::TextureHandle surface; // invalid for impostors baked without one
    };

    // A detail grass draw's generated clumps (DetailGrassRenderer): where this frame's generation pass wrote them and
    // their indirect draws, one per LOD, and the layer's shading constants (BasicLitGrass.slang).
    struct BasicDetailGrassDraw
    {
        rhi::BufferHandle instances, arguments;
        std::size_t argumentOffset = 0; // bytes; LOD l's draw is at argumentOffset + l * 20
        std::array<std::uint32_t, DetailGrassLodCount> firstInstance{};
        glm::vec4 shading{0.0f}; // normal bend, root occlusion, ground tint, align to ground
    };

    struct BasicDraw;
    // One detail grass layer over one terrain for a frame (BasicRenderer::SetDetailGrass). The renderer generates its
    // clumps on the GPU around the camera and draws them through the geometry passes with `material`'s surface.
    struct BasicDetailGrassField
    {
        // Stable across frames: seeds the layer and keys the renderer's caches.
        std::uint64_t id = 0;
        glm::mat4 terrainToWorld{1.0f};
        std::shared_ptr<const DetailGrassHeightField> heights;
        // Where the layer grows: dot(texel, densityChannel) of this RGBA8 map over the terrain's 0..1 UVs (a terrain
        // weight map and its layer's channel). Without one it grows everywhere.
        rhi::TextureHandle density;
        glm::vec4 densityChannel{1.0f, 0.0f, 0.0f, 0.0f};
        // Added to the dot product: 1 with negative channels grows everywhere but on those layers (Exclude Layers).
        float densityBias = 0.0f;
        // The ground's colour over the same UVs (the terrain's macro albedo, sRGB), for the roots; optional.
        rhi::TextureHandle groundAlbedo;
        DetailGrassLayer layer;
        // The surface the clumps shade with: a BasicDraw's material fields (its mesh, model and instances are
        // ignored). DetailGrassDefaultMaterial gives the layer's own.
        std::shared_ptr<const BasicDraw> material;
    };

    struct BasicDraw
    {
        const BasicMesh *mesh = nullptr;
        glm::mat4 model{1.0f};
        glm::vec4 baseColor{1.0f};
        glm::vec2 uvScale{1.0f};
        rhi::TextureHandle baseColorTexture;
        rhi::TextureHandle normalTexture;
        // How normalTexture's channels hold the normal (Xy for block-compressed BC5 normals).
        NormalTextureEncoding normalEncoding = NormalTextureEncoding::Rgb;
        rhi::TextureHandle metallicTexture;
        rhi::TextureHandle roughnessTexture;
        rhi::TextureHandle emissionTexture;
        std::array<rhi::TextureHandle, BasicSurfaceTextureCount> surfaceTextures{};
        std::array<std::uint32_t, BasicSurfaceTextureCount> surfaceTextureChannels{};
        float occlusionStrength = 1.0f;
        // Layers over the base (SurfaceLayers.slang): none while clearCoat is 0 and sheenColor black.
        float clearCoat = 0.0f;
        float clearCoatRoughness = 0.0f;
        // Anisotropic highlights (Material::anisotropy): strength 0 to 1 and the direction's turn from the UV
        // tangent in radians. Forward-shaded with the layers.
        float anisotropy = 0.0f;
        float anisotropyRotation = 0.0f;
        glm::vec3 sheenColor{0.0f};
        float sheenRoughness = 0.5f;
        int emissionTexCoord = 0;
        bool emissionChannelMask = false;
        // RGB selects output colour; W is independent channel intensity.
        std::array<glm::vec4, 3> emissionChannels{{{1,0,0,1}, {0,1,0,1}, {0,0,1,1}}};
        std::array<rhi::TextureHandle,4> graphTextures{};
        std::array<std::uint32_t,4> graphSamplers{};
        float metallic = 0.0f;
        float roughness = 1.0f;
        glm::vec3 emission{0.0f};
        float subsurface = 0.0f;
        glm::vec3 subsurfaceColor{1.0f, 0.35f, 0.2f};
        float subsurfaceRadius = 1.0f;
        // MaterialConfig's diffuse transmission. Above zero the surface is also foliage to GI: partly see-through to
        // voxel and hardware rays (docs/FOLIAGE_TRANSMISSION.md).
        float diffuseTransmission = 0.0f;
        glm::vec3 diffuseTransmissionColor{1.0f};
        float diffuseTransmissionAlbedoTint = 0.0f;
        // The light channels this draw receives local lights on (docs/LIGHT_CHANNELS.md): bit i is channel i + 1. A
        // local light lights the draw when their masks share a bit; the sun and ambient light every channel. Draws off
        // the default (1) shade forward, outside the deferred local-light and GPU-driven paths.
        std::uint8_t lightChannels = 1;
        // Whether decals in the decal buffer paint this draw (DecalBufferConfig.h). Off for characters and props that
        // walk through decals, so blood or paint does not slide over them.
        bool receivesDecals = true;
        std::uint32_t surfaceType = 0;
        float transmission = 0.0f;
        float ior = 1.45f;
        float thickness = 0.01f;
        glm::vec3 attenuationColor{1.0f};
        float attenuationDistance = 1.0f;
        bool twoSided = false;
        // The drawn range closes its surface (IsClosedSurface): shadow passes draw only its faces toward the light
        // when the material is opaque and one-sided (ShadowCasterCullMode).
        bool closedSurface = false;
        // A Blend draw tested against no depth: it shows through everything in front of it (MaterialConfig::seeThrough).
        bool seeThrough = false;
        float outlineWidth = 0.0f;
        glm::vec2 probeDebug{0};
        glm::vec3 outlineColor{0.0f};
        bool outlinePass = false;
        std::shared_ptr<const ShaderGraphProgram> shaderGraphProgram;
        unsigned graphPassOrder = 0;
        float alphaCutoff = 0.5f;
        std::uint32_t alphaMode = 0;
        std::uint32_t metallicChannel = 0;
        std::uint32_t roughnessChannel = 0;
        bool flipNormalY = false;
        bool castsShadow = true;
        // Static geometry (RenderCommand::isStatic): an occluder in lighting bakes, so under shadowmask its sun shadow
        // is already baked (BakedLightingFrame::shadowmask).
        bool staticGeometry = false;
        // The object has moved since it was first drawn (RenderCommand::hasMoved): a dynamic caster in virtual shadow maps.
        bool hasMoved = false;
        glm::vec3 shadowBoundsCenter{0.0f};
        float shadowBoundsRadius = -1.0f;
        // World bounding-sphere radius of the draw's largest instance (of the draw itself when not instanced), for
        // size-based culling: casters too small for a shadow cascade's texels, instances too small to matter to
        // ray-traced GI. Negative when unknown, which never culls.
        float maxInstanceRadius = -1.0f;
        // The geometry's bounding sphere in the space `model`, or each of instanceModels, transforms (xyz centre,
        // w radius; w negative when unknown). Bounds each instance where shadowBoundsCenter/Radius bound the group.
        glm::vec4 localBoundingSphere{0.0f, 0.0f, 0.0f, -1.0f};
        std::uint32_t firstIndex = 0;
        std::uint32_t indexCount = 0;
        bool contributesToGi = true;
        // The surface's mean diffuse reflectance and emitted radiance over its textures (base colour times the albedo
        // texture's mean, less the metallic share; emission times the emission texture's mean), for consumers that
        // shade without sampling textures, such as ray-traced GI hits. Negative when unknown: the textures' pixels
        // were not read, and the constant factors are all there is.
        glm::vec3 meanDiffuse{-1.0f};
        glm::vec3 meanEmission{-1.0f};
        // The mean metalness meanDiffuse took out (the metallic factor times its texture's mean), for consumers that
        // sample the base colour but not the metallic texture, such as textured ray-traced hits. Negative when unknown.
        float meanMetalness = -1.0f;
        // The mean of the base colour's alpha (masked surfaces' open share of a card); negative when unknown.
        float meanCoverage = -1.0f;
        float normalizedLod = 0.0f;
        // Where the draw's uv2 lands in BasicLighting::bakedLighting's atlas; invalid when not lightmapped. Object data,
        // not material: lightmapped draws keep their own object parameters and never merge into instanced batches.
        LightmapRect lightmap;
        std::shared_ptr<const std::vector<glm::mat4>> instanceModels;
        std::shared_ptr<const std::vector<glm::mat4>> previousInstanceModels;
        // With instanceModels: per-chunk LOD selection in the camera passes (shadows keep firstIndex/indexCount).
        std::shared_ptr<const BasicInstanceLodChain> instanceLods;
        // On an instanced shadow caster with LODs: the mesh's LOD chain, and the LOD of it that firstIndex/indexCount
        // draw. Virtual shadow maps draw coarser LODs into the clipmap levels too coarse for this one's detail
        // (SelectShadowCasterLodVariants); no other pass reads them.
        std::shared_ptr<const ShadowCasterLodChain> shadowCasterLods;
        std::uint32_t shadowCasterLod = 0;
        // With instanceLods: the camera passes skip instances whose bounds lie wholly beyond this distance (the
        // producer's draw distance, RenderCommand::maxDrawDistance, which otherwise only culls whole clusters).
        float instanceDrawDistance = std::numeric_limits<float>::max();
        // Set on an impostor draw: its instances draw as this impostor's cards rather than as the mesh.
        std::shared_ptr<const BasicImpostor> impostor;
        // Set on the mesh draw that owns a model's impostor; RhiSceneRenderer adds the impostor draw over the same
        // instances (ImpostorDraws.h). Other renderer passes ignore it.
        std::shared_ptr<const BasicImpostor> spawnsImpostor;
        // Authoritative object history survives visibility and draw-order changes.
        std::optional<glm::mat4> previousModel;
        // Optional current world-space AABB. Negative extents select the
        // existing conservative sphere fallback; never reuse for deformed meshes.
        glm::vec3 occlusionBoundsCenter{0.0f};
        glm::vec3 occlusionBoundsExtents{-1.0f};
        // The geometry's box in the space `model` (or each of instanceModels) transforms; min above max when unknown.
        // Set with the occlusion bounds (OcclusionCulling::SetLocalBounds). The surface cache sizes cards from it.
        glm::vec3 localBoundsMin{1.0f};
        glm::vec3 localBoundsMax{-1.0f};
        // Renderer-owned immutable preparation token; zero for externally
        // authored/mutable packets. Consumers must retain mesh-revision checks.
        std::uint64_t preparationRevision = 0;
        std::size_t preparedMaterialHash = 0;
        // Set for terrains with material layers: drawn with the BasicLitTerrain variant.
        std::shared_ptr<const BasicTerrainLayers> terrainLayers;
        // Wind response (RenderCommand::foliageWind). Every pass deforms enabled draws the same way, with the
        // scene's wind from BasicLighting::wind (FoliageWindDraws.h).
        FoliageWindResponse foliageWind{};
        // Crown normals (RenderCommand::foliageCrownNormals): xyz the crown's centre in the mesh's space, w the strength;
        // zero off. Impostor cards keep the strength and rebuild the crown from their atlas depth (BasicLit.slang).
        glm::vec4 foliageCrown{0.0f};
        // The crown's shape: an upright ellipsoid's (horizontal / vertical semi-axis)^2, the weight the crown's normal
        // gives height (FoliageCrown.slang foliageCrownOffset). 1 is a sphere; a tall conifer's is well below 1, so its
        // flanks face out rather than up or down.
        float foliageCrownVerticalScale = 1.0f;
        // Set on detail grass draws (built by the renderer from SetDetailGrass): the mesh is the clump, drawn through
        // the BasicLitGrass vertex stages from the generated instances rather than instanceModels.
        std::shared_ptr<const BasicDetailGrassDraw> detailGrass;
    };

    // The surface a detail grass layer shades with when it names no material: white (the clumps carry the colour),
    // two-sided, with the layer's roughness and translucency.
    BasicDraw DetailGrassDefaultMaterial(const DetailGrassLayer &layer);

    // One outline style and the draws whose silhouette it outlines (BasicRenderer::SetOutlines).
    struct BasicOutlineLayer
    {
        OutlineStyle style;
        std::span<const BasicDraw> draws;
    };

    struct BasicParticleVertex
    {
        glm::vec3 position{0};
        glm::vec4 color{1};
        glm::vec2 uv{0};
        // Age (seconds), volume density scale (1 = authored), random, world size.
        glm::vec4 ageDensityRandomSize{0};
        glm::vec3 center{0};
    };
    struct BasicParticleParameters
    {
        glm::mat4 viewProjection{1};
        glm::mat4 inverseProjection{1};
        glm::mat4 view{1};
        // Lanes: material 0-1, shape/depth 2, flipbook 3, lighting model (4.y) and smoke 4-6,
        // volume 7-8, local positions/ranges 9-12, colors/types 13-16,
        // local directions 17-20, trail 21, spot cone cosines 22, viewport / transparency clipping 23,
        // volumetric fog 24-27 (the VolumetricFog effect's parameters[0-3], filled by BasicRenderer; zero disables),
        // scattering 28 (anisotropy, sun strength, ambient strength, sun shadows), terrain sun shadow grid 29 (world
        // XZ origin, extent; filled by BasicRenderer, extent 0 disables).
        std::array<glm::vec4, 30> values{};
    };
    // Matches the structured buffer in Particles.slang. One record per billboard.
    struct alignas(16) BasicParticleInstance
    {
        glm::vec4 centerRotation{0};
        glm::vec4 color{1};
        // Age (seconds), volume density scale (1 = authored), random, world size.
        glm::vec4 ageDensityRandomSize{0};
    };
    static_assert(sizeof(BasicParticleInstance) == 48);
    struct BasicParticleDraw
    {
        std::vector<BasicParticleVertex> vertices;
        std::vector<BasicParticleInstance> instances;
        BasicParticleParameters parameters;
        rhi::TextureHandle texture;
    };

    struct alignas(16) BasicDecalParameters
    {
        glm::mat4 inverseViewProjection{1}, inverseModel{1};
        glm::vec4 color{1}, projectorNormal{0, 0, 1, 0};
        glm::vec4 material{1, 1, 0, 0.5f}; // UV scale, alpha mode, cutoff.
        glm::vec4 viewport{0}; // inverse size, clip convention bits, texture present.
        // The decal buffer (DecalBufferConfig.h): roughness, metallic, normal strength, and PLUTO_DECAL_* flags (what
        // the decal changes; albedo alone by default). The renderer fills cameraPosition.
        glm::vec4 surface{1.0f, 0.0f, 1.0f, 1.0f};
        glm::vec4 cameraPosition{0.0f};
    };
    static_assert(sizeof(BasicDecalParameters) == 224);
    struct BasicDecalDraw
    {
        BasicDecalParameters parameters;
        rhi::TextureHandle texture;
        // Tangent-space normals (decal buffer only), applied when surface.w has PLUTO_DECAL_AFFECTS_NORMAL.
        rhi::TextureHandle normalTexture;
    };

    struct BasicPointLight
    {
        glm::vec3 position{0.0f};
        float range = 10.0f; // Internal culling/shadow cutoff; scene lights derive this from intensity.
        glm::vec3 color{1.0f};
        float intensity = 1.0f;
        bool castsShadows = false;
        // Whether the light's range reaches the view (LocalLightSelector::ReachesView). Only these count in
        // FrameStats::droppedLocalShadows: a light out of view without a shadow map changes nothing on screen.
        bool reachesView = true;
        // Emitter shape (scene::Light): sphere radius, and for point lights a tube of `sourceLength` along
        // `sourceAxis`. Specular only (SurfaceBrdf.slang).
        float sourceRadius = 0.0f;
        float sourceLength = 0.0f;
        glm::vec3 sourceAxis{0.0f, -1.0f, 0.0f};
        // World length of screen-space contact shadows towards the light (the light visibility mask); 0 disables
        // them. Lights compete for the mask's slots (SelectLightVisibilitySlots).
        float contactShadowLength = 0.0f;
        // Lights without a shadow map are tested against the world (walls, floors, terrain) when the frame has a world
        // representation and a traced shadow budget (BasicLighting::tracedShadowLights). Off lets the light through
        // geometry, as lights without shadows always did.
        bool tracedShadows = true;
        // How much this light glows in volumetric fog, times the fog's Local Light Contribution (FogMedia.slang); 0
        // keeps it out of the fog.
        float volumetricScattering = 1.0f;
        // A photometric profile (docs/LIGHT_PROFILES.md) shaping a point or spot light's intensity by direction;
        // `intensity` is then its peak. Rectangles ignore it.
        LightProfileBinding profile;
        // Bit i lights draws on light channel i + 1 (BasicDraw::lightChannels).
        std::uint8_t lightChannels = 1;
        // A spot light's cookie (docs/LIGHT_COOKIES.md): an image projected over its cone that tints and masks it, with
        // `cookieRight` the image's +x direction (made orthogonal to the spot's axis). Point lights ignore it.
        rhi::TextureHandle cookie;
        glm::vec3 cookieRight{1.0f, 0.0f, 0.0f};
        // The intensity passes that light without the profile's directions use (global illumination): the profile's
        // mean, so they receive the light's whole output.
        [[nodiscard]] float UnshapedIntensity() const noexcept { return intensity * profile.UnshapedScale(); }
    };

    // A one-sided rectangle emitting along `direction` (Lambertian), shaded with linearly transformed cosines
    // (LtcAreaLights.slang). `light.intensity` is its luminous intensity along the normal, so from afar it lights
    // like a point with a cosine falloff; its radiance is that over its area. Sphere and tube shape fields are unused.
    struct BasicRectLight
    {
        BasicPointLight light;
        glm::vec3 direction{0.0f, -1.0f, 0.0f};
        glm::vec3 right{1.0f, 0.0f, 0.0f};
        float width = 1.0f, height = 1.0f;
    };


    struct BasicIblCapture
    {
        rhi::TextureHandle atlas;
        glm::vec3 origin{0}, size{1};
        float intensity = 0, blendDistance = 0, resolution = 1;
        std::array<glm::vec4, 9> irradiance{};
        // Scale reflections by the ambient volume's irradiance relative to the capture's own.
        bool relightFromAmbient = false;
        // Look the capture up by direction alone rather than projecting it onto its box (scene::IblCaptureVolume).
        bool infiniteProjection = false;
        // Reflections only (realtime captures, which have no irradiance): diffuse light under the capture stays the
        // scene's other ambient terms.
        bool specularOnly = false;
        // Changes whenever the atlas' texels do without the handle changing (a realtime capture's prefilter), so the
        // renderer copies it into its capture texture array again. Captures whose atlas is replaced need not set it.
        std::uint64_t revision = 0;
    };

    struct alignas(16) AmbientProbeVolumeParameters
    {
        glm::vec4 origin{}, size{}, resolutionBase{};
        // xyz world-to-grid rows. w: [0] live sky scale (BakedProbeVolume::skyIrradianceScale),
        // [1] reflection occlusion strength (0 without sky visibility), [2] 1 when baked with sky visibility.
        std::array<glm::vec4, 3> worldToGridRows{};
    };
    static_assert(sizeof(AmbientProbeVolumeParameters) == 96);

    // The range of BasicLighting::foliageDetail.
    inline constexpr float MinFoliageDetail = 0.25f, MaxFoliageDetail = 2.0f;

    struct BasicLighting
    {
        // Declare external surface-buffer consumers (for example readback tools).
        BasicPostProcessInput requiredGeometryInputs = BasicPostProcessInput::None;
        GeometryDiagnosticMode geometryDiagnosticMode = GeometryDiagnosticMode::None;
        OcclusionMode occlusionMode = OcclusionMode::Off;
        // Scales instanced draws' projected sizes before their per-instance LOD selection (BasicInstanceLodChain), as
        // foliage detail: below 1, instances take coarser LODs, and hand over to their impostors, from nearer. Clamped
        // to [MinFoliageDetail, MaxFoliageDetail]. GraphicsQuality caps it per player tier.
        float foliageDetail = 1.0f;
        // Multiplies instanced draws' draw distances (BasicDraw::instanceDrawDistance). GraphicsQuality caps it.
        float drawDistanceScale = 1.0f;
        // Each shadowed point light's cube-face size in texels (the point shadow atlas is 6 x 4 faces), a power of two
        // in [MinPointShadowResolution, MaxPointShadowResolution]. A change rebuilds the atlas. GraphicsQuality caps it.
        std::uint32_t pointShadowResolution = 512;
        // Most local lights given a shadow map in the local light shadow atlas (shadowed points, and spots without a
        // virtual shadow map), most important first; the rest are reported in FrameStats::droppedLocalShadows.
        std::size_t localShadowMapLimit = PLUTO_LOCAL_SHADOW_POINTS + PLUTO_LOCAL_SHADOW_SPOTS;
        // The scene's wind (WindComponent, SceneEnvironment.cpp). Calm by default: draws with a foliage wind response
        // then render exactly as rigid geometry.
        SceneWindSettings wind{};
        // The scene's weather (WeatherComponent, SceneEnvironment.cpp). Dry by default: wetness 0 shades as before.
        SceneWeatherSettings weather{};
        // The scene's fog volumes (FogVolumeComponent, SceneEnvironment.cpp). The fog pass selects those within its
        // draw limit in view (SelectFogVolumes, FogVolumeDrawDistance); without a fog pass they draw nothing, which
        // ResolveFogEffects prevents by adding one.
        std::vector<FogVolume> fogVolumes;
        // Haze under forest canopies (the scene's Height Fog, ForestHaze.h), drawn by the fog pass where the canopy
        // layer of the distant shadows covers the woods (FogMedia.h ApplyForestHaze). Off by default.
        ForestHazeSettings forestHaze{};
        std::vector<BasicPointLight> pointLights;
        // Spot sources for voxel GI; direct surface lighting has its own light path.
        struct SpotLight { BasicPointLight light; glm::vec3 direction{0,-1,0}; SpotCone cone; };
        std::vector<SpotLight> spotLights;
        std::vector<BasicRectLight> rectLights;
        // How many of the first lights of each list (points, spots, rectangles) the view shades, when a
        // LocalLightSelector ordered them (the rest stay listed for GI); the default shades in list order up to
        // PLUTO_MAX_LOCAL_LIGHTS. `droppedLocalLights` counts lights that would light the view but missed the budget.
        std::array<std::size_t, 3> shadedLocalLights{SIZE_MAX, SIZE_MAX, SIZE_MAX};
        std::size_t droppedLocalLights = 0;
        glm::vec3 cameraPosition{0.0f};
        glm::mat4 view{1.0f};
        float ambientIntensity = 0.3f;
        // Most specific first (the shaders blend them in this order). Entries without an atlas are unused.
        std::array<BasicIblCapture, PLUTO_MAX_IBL_CAPTURES> iblCaptures{};
        bool localIblEnabled = true;
        rhi::TextureHandle diffuseProbeAtlas;
        // Lightmaps (render/BakedLighting.h, docs/BAKED_LIGHTING.md). Lightmapped draws sample the atlas while
        // `active`; the directional light's realtime direct light is left out when it is Baked, and its shadow takes
        // the atlas' static shadow mask too when `directionalShadowMask`.
        struct BakedLightingFrame
        {
            bool active = false;
            rhi::TextureHandle atlas;
            glm::uvec2 atlasSize{0};
            LightBakeMode directionalMode = LightBakeMode::Realtime;
            bool directionalShadowMask = false;
            // Shadowmask (Mixed Shadows: Moving Objects Only; Shadowmask.h): static geometry's sun shadow comes from
            // the bake alone (the lightmap mask, or ambient volumes' sun visibility for unlightmapped surfaces), so
            // the realtime shadow is filtered only where moving objects' shadows can fall. Implies the mask.
            bool shadowmask = false;
            // Under shadowmask, whether static casters also leave the realtime shadow maps. Decided per frame by
            // PlanShadowmask: kept while spot shadows, volumetric fog or water read the same maps.
            bool excludeStaticCasters = false;
            // The atlas texture's stacked layers (StackLightmapLayers) and where the sky visibility layer is (-1:
            // none). With it, lightmapped surfaces take sky reflection occlusion and capture relighting from their own
            // texels, scaled by reflectionOcclusion, and need nothing from the ambient volumes.
            std::uint32_t layerCount = 1;
            int skyVisibilityLayer = -1;
            float reflectionOcclusion = 1.0f;
            [[nodiscard]] bool HasSkyVisibility() const noexcept { return active && atlas && skyVisibilityLayer >= 0; }
            // Where the directionality layer is (-1: none; LightmapEncoding::Directionality). With it, normal maps on
            // lightmapped surfaces pick up the baked light's dominant direction.
            int directionalityLayer = -1;
            [[nodiscard]] bool HasDirectionality() const noexcept { return active && atlas && directionalityLayer >= 0; }
            // Realtime GI: Off While Baked (scene::RealtimeGiMode): views leave DDGI and SSGI out while this is active.
            bool realtimeGiOff = false;
            // Lightmapped surfaces filter the atlas with a cubic B-spline over 4x4 texels instead of one bilinear read
            // (scene::LightmapFilter::Bicubic).
            bool bicubic = true;
            // The directional light is Baked: its light, shadows included, lives only in lightmaps and probes, so no
            // realtime pass (direct light, shadow maps, contact shadows, realtime GI) adds any of it.
            [[nodiscard]] bool DirectionalBaked() const noexcept
            {
                return active && directionalMode == LightBakeMode::Baked;
            }
        } bakedLighting;
        glm::vec3 diffuseProbeOrigin{0}, diffuseProbeSize{1};
        glm::ivec3 diffuseProbeResolution{0};
        int diffuseProbeVolumeCount = 0, diffuseProbeAtlasWidth = 0;
        std::array<AmbientProbeVolumeParameters, PLUTO_AMBIENT_PROBE_VOLUMES> diffuseProbeVolumes{};
        int diffuseProbeHitPointRow = 0, diffuseProbeSummaryRow = 0;
        // Prepared atlases provide typed volume descriptors.
        bool diffuseProbeVolumesPrepared = false;
        // The scene's adaptive probe volume (docs/ADAPTIVE_PROBE_VOLUMES.md): its lookup index (R32Uint) and probe data
        // (RGBA16F), and the frame lanes AdaptiveProbeSampling.slang reads (adaptiveProbe[1].w 0: none). It fills the
        // coverage the grid volumes above leave.
        rhi::TextureHandle adaptiveProbeIndex, adaptiveProbeData;
        std::array<glm::vec4, 4> adaptiveProbe{};
        [[nodiscard]] bool HasAdaptiveProbeVolume() const noexcept
        {
            return adaptiveProbeIndex && adaptiveProbeData && adaptiveProbe[1].w > 0.0f;
        }
        // A volume occludes sky reflections or a capture relights from volumes
        // (BakedEnvironment.slang); a deferred grid then needs the reflection target.
        bool diffuseProbeReflections = false;
        // Directional environment used by the RHI PBR path. Physical sky
        // parameters share the layout used by the sky post-process pass so
        // the background and surface lighting cannot drift apart.
        bool physicalSkyEnabled = false;
        float physicalSkyExposure = 1.0f;
        std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> physicalSkyParameters{};
        // The sky effect's atmosphere (BasicPostProcessEffect::atmosphere): x 1 for the Physically Based model.
        glm::vec4 physicalSkyAtmosphere{0.0f};
        // The physical sky's current irradiance, for ambient volumes baked with a live sky
        // (SkyIrradiance.h). Unset without a physical sky: such volumes fall back to flat ambient.
        std::optional<SkyIrradianceSH> skyIrradiance;
        // A physical sky may hand the directional light to the moon at night.
        // Atmosphere passes still need the sun: zero means the directional
        // light is the sun, so sunDirection is -directionalDirection.
        glm::vec3 sunDirection{0.0f};
        // The scene's directional light before the physical sky attenuates it,
        // so raised media (clouds) can resolve their own sunlight. Zero intensity: unknown.
        glm::vec3 sunLightColor{1.0f};
        float sunLightIntensity = 0.0f;
        bool directionalIsMoon = false;
        glm::vec3 directionalDirection{0.4f, -0.8f, 0.3f};
        float directionalIntensity = 1.0f;
        glm::vec3 directionalColor{1.0f};
        bool shadowsEnabled = false;
        ShadowMethod shadowMethod = ShadowMethod::Virtual;
        // Whether local lights cast shadows, shadow maps and traced ones alike. Small secondary views (realtime
        // reflection captures) turn them off.
        bool localShadowsEnabled = true;
        std::uint32_t virtualShadowPoolPages = PLUTO_VSM_DEFAULT_POOL_PAGES;
        std::uint32_t virtualShadowSpotResolution = 2048;
        std::uint32_t virtualShadowMaxPageAge = 8;
        // An aged page may exceed the triangle budget once, alone, to guarantee progress.
        bool virtualShadowAllowOversizedPages = true;
        float virtualShadowCoarseMinCasterTexels = 0.5f;
        bool virtualShadowClusterCulling = true;
        std::uint32_t virtualShadowPageBudget = 64;
        std::uint32_t virtualShadowTriangleBudget = 1000000;
        bool virtualShadowBatching = true;
        bool virtualShadowAdaptiveBudget = false;
        std::array<glm::mat4, 4> shadowMatrices{
            glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
        glm::vec4 shadowCascadeSplits{0.0f};
        std::array<glm::vec4, 4> shadowCascadeMetrics{}; // world texel size, depth range
        bool shadowFlipY = false;
        float shadowDepthScale = 1.0f;
        float shadowDepthBias = 0.0f;
        std::uint32_t shadowResolution = 2048;
        std::uint32_t shadowCascadeCount = 4;
        float shadowCascadeResolutionFalloff = 0.75f;
        float shadowNearCascadeDistance = 8.0f;
        float shadowSplitLambda = 0.9f;
        float shadowCascadeBlendDistance = 4.0f;
        float shadowSoftness = 1.5f;
        // The directional light's angular diameter in degrees (the sun's is about 0.53), up to MaxShadowSourceAngle.
        // Above zero, shadows harden towards contacts and soften with the occluder's distance (contact hardening,
        // docs/CONTACT_HARDENING_SHADOWS.md); shadowSoftness stays their minimum width. Zero keeps the fixed width.
        float shadowSourceAngle = 0.0f;
        bool shadowFilterEnabled = true;
        float shadowFilterRenderScale = 0.5f;
        std::uint32_t shadowFilterRadius = 2;
        float shadowFilterDepthScale = 0.015f;
        float shadowFilterMinDepthScale = 0.05f;
        float shadowFilterNormalThreshold = 0.72f;
        float shadowFilterNormalSoftness = 0.26f;
        float shadowDistance = 150.0f;
        float shadowCasterDistance = 0.0f;
        // Cascaded shadow maps skip, per cascade, casters whose largest instance spans fewer texels across than this
        // (BasicDraw::maxInstanceRadius): grass contributes nothing but cost to a far cascade. 0 draws every caster.
        float shadowCasterMinimumTexels = 0.0f;
        // Ray-traced GI leaves out draws whose largest instance's bounding radius is below this, in world units
        // (RayTracingScene). 0 traces every instance.
        float rayTracedMinimumInstanceRadius = 0.0f;
        // Which triangles of a draw ray-traced GI traces (RayTracingScene::TracedRange); as drawn by default, while
        // projects default to each instanced draw's coarsest LOD (RenderingSettings).
        RayTracedGeometryDetail rayTracedGeometryDetail = RayTracedGeometryDetail::AsDrawn;
        // World length of the screen-space contact shadow rays towards the directional light; 0 disables them.
        // Contact shadows (local lights' too: BasicPointLight::contactShadowLength) need the depth prepass and
        // shadowsEnabled (src/lighting/LightVisibilityMask.h).
        float contactShadowLength = 0.0f;
        // Sun occlusion past the shadow distance (docs/DISTANT_SHADOWS.md): terrain and forest canopies shadow distant
        // surfaces through coarse world-space layers (SetSunOcclusion).
        DistantShadowSettings distantShadows;
        // Local lights without a shadow map that may be tested against the world each frame, brightest at the camera
        // first (traced shadows: docs/LIGHT_OCCLUSION.md). They need the depth prepass, shadowsEnabled and a world
        // representation: the ray-traced scene or the voxel scene DDGI keeps. 0 turns them off.
        std::uint32_t tracedShadowLights = 0;
        // Steps each water pixel's screen-space reflection ray takes (RhiOcean; the shader keeps 8..64). Graphics tiers
        // without reflections trace fewer: each step is a dependent depth read.
        std::uint32_t waterReflectionSteps = 48;
        // Terrain layers may tile stochastically (TerrainLayer::antiTiling, which fetches each map twice). Off, every
        // layer tiles plainly whatever it asks for.
        bool terrainAntiTiling = true;
        // Detail grass distances in this view relative to the authored ones (the quality's grass distance): terrain
        // ground cover fades in where the grass fades out. 0 when the view draws no grass, so the ground shows the
        // grass's colour at every distance.
        float groundCoverDistanceScale = 1.0f;
    };

    struct BasicPostProcessEffect
    {
        BasicPostProcessEffectType type = BasicPostProcessEffectType::ToneMapping;
        float exposure = 1.0f;
        float gamma = 2.2f;
        std::uint32_t quality = 0;
        // Effect-specific values are deliberately grouped into aligned lanes.
        // This keeps the GPU ABI stable while new single-input passes are added.
        // SSR reserves lanes 4.xyz, 5 and 6 for its internal passes; lane 3.y
        // selects the technique (0 stochastic, 1 reference) and lane 4.w = 1
        // the full-resolution reference used by GPU benchmarks; lane 7 is its
        // Ray Traced option (x enabled, y max distance).
        // Every depth-reading effect's 5.zw are the camera's clip planes
        // (RhiSceneRenderer): never put effect settings there.
        // VolumetricFog (PackHeightFogEffect, HeightFog.h) uses lanes 0-3 for
        // its medium and haze, 4.y/4.z for noise strength/frequency, 6.xz for
        // wind velocity and 6.y for the local light contribution; the renderer
        // writes 4.x (ocean depth), 5.xyz (wind offset) and the terrain sun
        // shadow's grid (4.w, 5.w origin, 7.w extent) per frame.
        // TAA: 0 = history weights + RCAS sharpness, 1 = rejection thresholds +
        // jitter strength, 2 = current/previous jitter (UV), 3.x jitter debug;
        // the renderer writes 3.y (current-sample weight), 4.w and 5.w.
        std::array<glm::vec4, PLUTO_POST_PROCESS_LANES> parameters{};
        glm::mat4 worldToLocal{1.0f};
        // PhysicalSky: x 1 for the Physically Based atmosphere (AtmosphereConfig.h), y its aerial perspective scale
        // in km per world unit (0 off).
        glm::vec4 atmosphere{0.0f};
        const void *historyOwner = nullptr; // CPU-only identity for persistent effect resources
        // Volumetric trace resolution; 1 retains the full-resolution reference.
        std::uint32_t volumetricResolutionDivisor = 2;
        std::shared_ptr<const OceanParameters> ocean;
        // LensFlare: the cookie (RhiSceneRenderer uploads LensFlareEffect::GetCookieTexture). Without one the flare
        // draws its default aperture.
        rhi::TextureHandle texture;
    };

    // The geometry outputs one effect needs with its settings; InputsFor its type covers every setting.
    [[nodiscard]] inline BasicPostProcessInput GeometryInputsFor(const BasicPostProcessEffect &effect) noexcept
    {
        auto inputs = static_cast<std::uint8_t>(InputsFor(effect.type));
        // SSAO without specular occlusion (lane 2.z) keeps the narrower indirect-only layout.
        if (effect.type == BasicPostProcessEffectType::SSAO && !(effect.parameters[2].z > 0.0f))
            inputs &= static_cast<std::uint8_t>(~static_cast<std::uint8_t>(BasicPostProcessInput::Material |
                                                                           BasicPostProcessInput::EnvironmentSpecular));
        return static_cast<BasicPostProcessInput>(inputs);
    }

    struct BasicRendererFrameStats
    {
        std::size_t gpuSkinningDispatches = 0, gpuSkinningVertices = 0, gpuSkinningPaletteBytes = 0;
        GeometryDiagnosticMode geometryDiagnosticMode = GeometryDiagnosticMode::None;
        std::uint64_t vctVoxelizedTriangles = 0, vctRelitVoxels = 0;
        std::uint32_t vctGeometryBuilds = 0, vctRelightDispatches = 0, vctPublications = 0;
        std::uint64_t vctPublishedVoxels = 0;
        std::uint32_t vctSecondarySlices = 0, vctSecondaryPublications = 0;
        // DDGI probes traced and reset this frame, the rays scheduled for them (inactive probes trace fewer), and the
        // frames one sweep of the whole volume takes.
        std::uint32_t ddgiProbesTraced = 0, ddgiProbesReset = 0, ddgiRaysScheduled = 0, ddgiFramesPerSweep = 0;
        // True when DDGI traced with hardware ray queries this frame, with this many instances; those left out as too
        // small (BasicLighting::rayTracedMinimumInstanceRadius) or beyond the probe volume's reach; whether the top
        // level was rebuilt this frame.
        bool ddgiHardwareRays = false;
        // DDGI's Reflection Trace: half-resolution texels traced this frame, or why a requested trace was skipped (a
        // static string; null when it ran or was not requested).
        std::uint32_t ddgiReflectionTraceTexels = 0;
        const char *ddgiReflectionTraceSkipped = nullptr;
        // The surface cache DDGI's Surface Cache setting runs (docs/dev/surface-cache-plan.md): its objects, those with
        // resident cards, the cards captured and lit this frame, and the objects its lookup grid holds. Zero when off.
        std::size_t surfaceCacheObjects = 0, surfaceCacheResident = 0, surfaceCacheCaptured = 0, surfaceCacheLit = 0,
                    surfaceCacheGridObjects = 0;
        std::size_t rayTracedInstances = 0, rayTracedSkippedInstances = 0, rayTracedOutOfRangeInstances = 0;
        bool rayTracedSceneRebuilt = false;
        // Whether ray-traced reflections (the SSR effect's Ray Traced option) traced this frame, or why not.
        std::string rayTracedReflectionStatus = "Off";
        // Traced draws whose hits sample textures, and the bindless textures they name (RayTracingScene).
        std::size_t rayTracedTexturedRecords = 0, rayTracedHitTextures = 0;
        // Lights the light visibility mask held this frame, those of them tested against the world, and the world
        // representation that tested them ("Hardware", "Voxels", or empty).
        std::size_t lightVisibilitySlots = 0, tracedShadowLights = 0;
        // Moving rigid instances in the traced scene for local light shadows (PLUTO_RT_MASK_MOVING).
        std::size_t rayTracedMovingInstances = 0;
        const char *lightOcclusionSource = "";
        std::size_t geometryDepthDraws = 0;
        std::uint32_t geometryColorOutputs = 0;
        std::size_t geometryParameterCreates = 0, geometryParameterReuses = 0;
        std::size_t geometryDraws = 0;
        std::size_t geometryInstances = 0;
        // Instances of LOD-binned draws left out because their bounds lie outside the camera's view or beyond the
        // draw's instanceDrawDistance.
        std::size_t viewCulledInstances = 0;
        // Instance records uploaded this frame and resident across frames (InstanceStorage).
        std::size_t instanceRecordUploads = 0;
        std::size_t residentInstanceRecords = 0;
        std::size_t glassPanes = 0, glassSnapshots = 0;
        std::size_t glassDepthSnapshots = 0, glassSnapshotReuseHits = 0;
        // Transparent surfaces read their fog from the scattering volume (FogScattering.slang) rather than marching it.
        bool fogScatteringVolume = false;
        float glassBoundsCpuMs = 0, glassGroupingCpuMs = 0, glassDamageCpuMs = 0;
        float glassCopyRecordingCpuMs = 0, glassDrawRecordingCpuMs = 0;
        std::size_t glassFullFootprints = 0;
        std::uint64_t glassSnapshotPixels = 0;
        std::array<std::size_t, 5> glassBoundsReasons{}, glassGroupBoundaries{};
        std::size_t materialPreparations = 0, materialPreparationHits = 0;
        // Graph draws using a generated variant vs the bytecode interpreter.
        std::size_t graphSpecializedDraws = 0, graphInterpretedDraws = 0;
        // Submitted triangles including instances: opaque, alpha-tested, transparent, outline.
        std::array<std::uint64_t, 4> geometryTriangles{};
        std::size_t shadowCandidates = 0;
        VirtualShadowStats virtualShadows;
        OcclusionStats occlusion;
        bool occlusionActive = false;
        // Local lights shading culled through the cluster grid; zero when every fragment evaluated every light.
        std::size_t clusteredLocalLights = 0;
        // Local lights the view shades, and those it leaves out past PLUTO_MAX_LOCAL_LIGHTS (least important first).
        std::size_t shadedLocalLights = 0;
        std::size_t droppedLocalLights = 0;
        // Spot lights this frame whose cookie found no atlas layer (PLUTO_LIGHT_COOKIE_CAPACITY): shone uncookied.
        std::uint32_t overflowedLightCookies = 0;
        // Decals drawn into the decal buffer before lighting (zero when they composite after lighting instead).
        std::uint32_t decalBufferDraws = 0;
        // Auto exposure frames metered by histogram (AutoExposureHistogram.slang).
        std::uint32_t exposureHistograms = 0;
        // TAA resolves this frame that ran as the compute pass (SetComputeTaaEnabled).
        std::uint32_t computeTaaResolves = 0;
        // TAA resolves this frame that upsampled a render smaller than the output (native TAA upsampling).
        std::uint32_t taaUpsampledResolves = 0;
        // Full-screen passes folded into the fused tone and color pass this frame (bloom composite, exposure apply).
        std::uint32_t fusedPostPasses = 0;
        // Local lights with a shadow map in the local light shadow atlas, and shadow-casting lights left without one
        // (past BasicLighting::localShadowMapLimit or the atlas's room).
        std::size_t localShadowMaps = 0;
        std::size_t droppedLocalShadows = 0;
        // Light-cluster culling dispatches; unchanged views and lights reuse the previous masks.
        std::uint32_t lightClusterUpdates = 0;
        // Opaque draws submitted through GPU-driven multi-draw indirect calls, those calls, and live bindless materials.
        std::size_t gpuDrivenDraws = 0, gpuDrivenBatches = 0, gpuDrivenMaterials = 0;
        // GPU-driven multi-draws that took their draw count from the compacted visible commands this frame
        // (SetIndirectCountCompactionEnabled), and the latest read-back command totals (an earlier frame's).
        std::size_t gpuDrivenCountBatches = 0;
        std::size_t gpuDrivenCompactedCommands = 0, gpuDrivenVisibleCommands = 0;
        bool gpuDrivenCompactionValid = false;
        // GPU-driven indirect commands (one per draw, or per draw cluster of a split draw), draws split into draw
        // clusters (SetClusterCullingEnabled), and whether this frame's depth hierarchy tested the clusters.
        std::size_t gpuDrivenCommands = 0, gpuDrivenClusteredDraws = 0;
        bool gpuDrivenClustersTested = false;
        // Instanced draws binned by GpuInstanceCulling (their triangles and instances are not counted), and the
        // multi-draw batches they were binned in (equal to the draws without batching).
        std::size_t gpuBinnedDraws = 0, gpuBinnedBatches = 0;
        // Detail grass this frame: fields generated and the candidates their lattices dispatched; and the latest
        // generated clumps per LOD read back (an earlier frame's; DetailGrassStats).
        std::size_t detailGrassFields = 0, detailGrassCandidates = 0;
        // Pixels the deferred probe resolve covered this frame (DeferredProbePixelBounds); zero when it was skipped.
        std::uint64_t deferredProbePixels = 0;
        // Pixels the directional shadow mask filtered (Shadowmask.h RealtimeShadowRegion); the whole view without
        // shadowmask, zero when the mask pass did not run.
        std::uint64_t realtimeShadowPixels = 0;
        DetailGrassStats detailGrass;
        // Whether GPU instance culling ran its second occlusion phase (GpuInstanceCulling::TwoPhase), and its latest
        // diagnostics (an earlier frame's).
        bool gpuCullingSecondPhase = false;
        InstanceCullingStats instanceCulling;
        // Frame-graph sections run on the async compute queue (zero when its work ran inline or none was needed).
        std::uint32_t asyncComputeSections = 0;
        // The lighting paths this frame's geometry pipelines kept (SurfaceFeature bits, src/SurfaceFeatures.h).
        std::uint32_t surfaceFeatures = 0;
        bool virtualShadowsActive = false;
        // Prepassed surfaces read the directional shadow from the per-pixel mask (DirectionalShadowMask.h).
        bool directionalShadowMask = false;
        // Eligible opaque surfaces took their local lights from the deferred pass (DeferredSurfaceLighting.h).
        bool deferredLocalLights = false;
        // Eligible lightmapped surfaces took capture reflections from the deferred pass (DeferredSurfaceLighting.h),
        // and the pixels it covered (zero when none could defer).
        bool deferredCaptures = false;
        std::uint64_t deferredCapturePixels = 0;
        // Prepassed static surfaces read the exact shadow mask without an in-shader filter (Shadowmask.h
        // DirectionalShadowMaskExact).
        bool directionalShadowMaskOnly = false;
        std::string directionalShadowStatus = "Disabled";
        std::size_t shadowObjectUploads = 0;
        // Distinct cascade caster materials this frame (each shared by every draw using it).
        std::size_t shadowMaterialUploads = 0;
        std::size_t shadowInstances = 0;
        // Cascade caster draws that culled the faces turned from the light (closed meshes; SetShadowFaceCullingEnabled).
        std::size_t shadowFaceCulledDraws = 0;
        // Batched cascade caster draws that fetched only the packed position stream (SetPositionStreamEnabled).
        std::size_t positionStreamShadowDraws = 0;
        std::size_t shadowCascadeUpdates = 0;
        std::size_t shadowCascadeCacheHits = 0;
        // Casters the redrawn cascades skipped as narrower than BasicLighting::shadowCasterMinimumTexels.
        std::size_t shadowCastersBelowTexelSize = 0;
        std::size_t pointShadowAtlasUpdates = 0, pointShadowAtlasCacheHits = 0, pointShadowDraws = 0;
        std::size_t pointShadowFaceUpdates = 0, pointShadowFaceHits = 0, pointShadowObjectUploads = 0, pointShadowMaterialUploads = 0;
        std::size_t pointShadowStaticFaceUpdates = 0; // Static layer faces redrawn (PointShadowLayers).
        std::array<std::size_t, 4> pointShadowInvalidations{}; // initial, projection, caster set/range, content
        std::size_t shadowCascadeTargets = 0;
        std::array<std::size_t, 4> shadowDrawsByCascade{};

        [[nodiscard]] std::size_t ShadowDraws() const noexcept
        {
            std::size_t total = 0;
            for (const auto count : shadowDrawsByCascade)
                total += count;
            return virtualShadows.submittedIndirectCommands + total;
        }
    };

    struct BasicRendererTimingStats
    {
        float beginFrameMs = 0.0f;
        float shadowRecordingMs = 0.0f;
        // Instance record preparation (storage residency and uploads), then per-instance culling and LOD binning.
        float instancePreparationMs = 0.0f;
        float instanceBinningMs = 0.0f;
        float geometryRecordingMs = 0.0f;
        float postProcessRecordingMs = 0.0f;
        float cameraCompositionMs = 0.0f;
        float temporalUpscalerMs = 0.0f;
        float submitMs = 0.0f;
        // Shadows and geometry recorded on worker threads this frame.
        bool parallelRecording = false;
    };

    class BasicRenderer
    {
    public:
        // Terrain layer resources (TerrainLayers.slang): weight maps 0..1 and the albedo and normal arrays in four
        // texture slots from TerrainTextureSlot, the layer parameters in a uniform slot.
        static constexpr std::uint32_t TerrainTextureSlot = 3;
        static constexpr std::uint32_t TerrainParameterSlot = 4;
        // The light visibility mask (BasicLit.slang lightVisibilityMask, set 0 binding 7): contact shadows and traced
        // world occlusion.
        static constexpr std::uint32_t LightVisibilitySlot = 7;
        // The first optional surface texture (BasicSurfaceTexture); each further one takes the next slot (33..39).
        static constexpr std::uint32_t SurfaceTextureSlot = 33;
        // The rectangle-light LTC table (LtcAreaLights.slang ltcTable, set 0 binding 8).
        static constexpr std::uint32_t LtcTableSlot = 8;
        // The lightmap atlas (LightmapSampling.slang lightmapAtlas, set 0 binding 42). Binding and slot are equal, a
        // convention kept from the OpenGL backend (removed), and clear of the material textures' slots 33..39.
        static constexpr std::uint32_t LightmapAtlasSlot = 42;
        // The reflection capture texture array (BasicLit.slang iblAtlases).
        static constexpr std::uint32_t CaptureArraySlot = 27;
        static constexpr std::uint32_t LightmapAtlasBinding = 42;
        // Instanced draws' records (BasicLit.slang instanceRecords, set 3 binding 1).
        static constexpr std::uint32_t InstanceRecordSlot = 1;
        // Instanced draws' per-instance LOD bins (BasicLit.slang instanceIndices, set 3 binding 2).
        static constexpr std::uint32_t InstanceIndexSlot = 2;
        // Instanced draws' storage parameters (BasicLit.slang InstanceStorageParameters, set 3 binding 3).
        static constexpr std::uint32_t InstanceStorageSlot = 18;
        // Detail grass draws' generated clumps (BasicLitGrass.slang grassInstances, set 3 binding 4).
        static constexpr std::uint32_t DetailGrassInstanceSlot = 3;
        // The sky lighting atlas in volumetric fog, for the cloud shadow map (VolumetricFog.slang cloudShadowAtlas).
        static constexpr std::uint32_t CloudShadowAtlasSlot = 16;
        // The terrain sun occlusion layer in volumetric fog, water and particles (DirectionalVolumeShadow.slang
        // sunOcclusionTerrain, SunOcclusion.h).
        static constexpr std::uint32_t TerrainSunOcclusionSlot = 17;
        // The canopy layer in volumetric fog, for its forest haze (VolumetricFog.slang fogCanopyOcclusion).
        static constexpr std::uint32_t FogCanopyOcclusionSlot = 19;
        // The sun occlusion layers on surfaces (SurfaceSunOcclusion.slang; set 0 bindings 46 and 47, equal to the
        // slots). Only vertex stages read them, a layout from the OpenGL backend's 32-sampler limit (removed).
        static constexpr std::uint32_t SurfaceTerrainOcclusionSlot = 46;
        static constexpr std::uint32_t SurfaceCanopyOcclusionSlot = 47;
        // The fog's froxel volume (FogFroxels.slang): this frame's, read by the march, and last frame's, read by the
        // injection. Fog has no normal or material input, so these slots are free.
        static constexpr std::uint32_t FogFroxelSlot = 3, FogFroxelHistorySlot = 4;
        // Its local medium (fog volumes and light glow), this frame's and last frame's.
        static constexpr std::uint32_t FogFroxelMediumSlot = 5, FogFroxelMediumHistorySlot = 6;
        // The fog's integrated scattering volume in the transparency pass (BasicLit.slang fogScatteringVolume, set 0
        // binding 43). Binding and slot are equal and clear of slots 33..39 (material textures) and 42 (the
        // lightmap atlas).
        static constexpr std::uint32_t FogScatteringSlot = 43;
        static constexpr std::uint32_t SurfaceTextureBinding = 26;
        // The local lights' photometric profiles (BasicLit.slang lightProfileAtlas; LightProfileConfig.h).
        static constexpr std::uint32_t LightProfileSlot = PLUTO_LIGHT_PROFILE_SLOT;
        static constexpr std::uint32_t LightProfileAtlasBinding = PLUTO_LIGHT_PROFILE_BINDING;
        static constexpr std::uint32_t LightCookieSlot = PLUTO_LIGHT_COOKIE_SLOT;
        static constexpr std::array<std::uint32_t, 3> DecalBufferSlots{
            PLUTO_DECAL_BUFFER_ALBEDO_SLOT, PLUTO_DECAL_BUFFER_NORMAL_SLOT, PLUTO_DECAL_BUFFER_SURFACE_SLOT};

        // Runs outside a rendering pass with command recording open. The
        // callback may append camera work, but must not begin or submit a frame.
        using BeforeTemporalResolve = std::function<void(BasicRenderer &, glm::vec2)>;
        // Append requires an open command recording, outside a rendering pass.
        // The caller owns its final submission; camera-local resources stay independent.
        enum class RecordingMode { Begin, Append };
        BasicRenderer();
        ~BasicRenderer();
        BasicRenderer(const BasicRenderer &) = delete;
        BasicRenderer &operator=(const BasicRenderer &) = delete;

        bool Initialize(rhi::IRenderDevice &device, const BasicRendererShaderPackage &shaders);
        void Shutdown();
        [[nodiscard]] BasicMesh CreateMesh(const BasicMeshData &data);
        // Takes the indices it keeps for shadow geometry, and their clusters (BuildShadowGeometryClusters) when the caller
        // already built them; it builds them otherwise.
        [[nodiscard]] BasicMesh CreateMesh(std::span<const BasicVertex> vertices, std::vector<std::uint32_t> indices,
                                           std::vector<ShadowGeometryCluster> shadowClusters);
        [[nodiscard]] bool SupportsGpuSkinning() const noexcept { return m_gpuSkinning != nullptr; }
        // Orders the mesh's vertices coarsest-LOD-first so distant actors can
        // deform only the prefix their drawn LODs reference.
        std::shared_ptr<RhiGpuSkinningSource> CreateGpuSkinningSource(const Mesh &);
        // Draws use the source's layout-ordered index buffer.
        BasicMesh CreateGpuSkinnedMesh(std::shared_ptr<const RhiGpuSkinningSource>, std::span<const ShadowGeometryCluster> bounds);
        // Deforms layout slots [firstVertex, endVertex). hasHistory means the
        // mesh still holds this actor's previous-frame deformation for all of
        // those slots; otherwise motion history restarts at the current pose.
        void UpdateGpuSkinnedMesh(BasicMesh &, std::span<const glm::mat4> palette, std::uint32_t firstVertex, std::uint32_t endVertex,
                                  bool hasHistory, bool geometryChanged, std::span<const ShadowGeometryCluster> bounds);
        // Stage CPU-deformed vertices; upload after BeginFrame, before any pass
        // reads the buffer. Topology and index buffers remain unchanged.
        // Supplied clusters must conservatively bound the updated vertices and
        // retain the mesh's contiguous index ranges. Empty uses exact CPU bounds.
        void UpdateMeshVertices(BasicMesh &mesh, std::span<const BasicVertex> vertices, bool geometryChanged = true,
                                std::span<const ShadowGeometryCluster> shadowClusters = {});
        // Retains the completed stream until Render records its upload. The
        // caller must not mutate it before then; no CPU staging copy is made.
        void UpdateSharedMeshVertices(BasicMesh &mesh, std::shared_ptr<const std::vector<BasicVertex>> vertices,
                                      bool geometryChanged = true, std::span<const ShadowGeometryCluster> shadowClusters = {});
        bool Resize(std::uint32_t width, std::uint32_t height,
                    std::uint32_t outputWidth = 0, std::uint32_t outputHeight = 0);
        void SetTemporalUpscalerOptions(rhi::TemporalUpscalerOptions options) noexcept;
        // Device timing statistics are published per submission label. Secondary
        // renderers use their own label so they never replace the main scene's.
        void SetSubmissionLabel(std::string label) { m_submissionLabel = std::move(label); }
        // Reference switches for controlled rendering/performance comparisons.
        // Bins instanced draws' instances on the GPU (GpuInstanceCulling) when its shaders are available; off (the
        // default), they bin on the CPU. The images agree. The GPU path adds occlusion against the previous frame's
        // depth, but issues one indirect draw per LOD whether or not its bin is empty (the RHI has no indirect draw
        // count to compact them), which costs more than CPU binning saves on integrated GPUs (docs/FOLIAGE.md). It
        // leaves triangle and instance statistics of the draws it bins uncounted (it never reads its bins back).
        void SetGpuInstanceCulling(bool enabled) noexcept { m_gpuInstanceCullingEnabled = enabled; }
        // GPU-binned draws that bind the same state (foliage cells of one plant part) share multi-draw batches
        // (GpuInstanceCulling::Batch): a pass records one call per batch and skips the other members' bindings. On by
        // default where indirect first instances allow it; the image is identical, so switching it off is for comparisons.
        void SetGpuInstanceBatching(bool enabled) noexcept { m_gpuInstanceBatchingEnabled = enabled; }
        // Whether the device and shaders allow it (Initialize).
        [[nodiscard]] bool GpuInstanceCullingAvailable() const noexcept { return static_cast<bool>(m_gpuInstanceCulling); }
        void SetGeometryOptimizations(bool compactOutputs, bool depthPrepass, bool materialCulling) noexcept
        { m_compactGeometry = compactOutputs; m_depthPrepass = depthPrepass; m_materialCulling = materialCulling; }
        // Specialises Vulkan geometry pipelines to the lighting paths the frame and material use (src/SurfaceFeatures.h).
        // On by default; the images agree, so switching it off is for comparisons.
        void SetSurfaceSpecialization(bool enabled) noexcept { m_surfaceSpecialization = enabled; }
        // While a draw's specialised pipeline compiles, draws it with a compiled one that renders the same image
        // (PipelineStandIns.h), so a change of the frame's lighting paths (a light, sky or fog switched on or off) never
        // waits for driver compiles. Off by default here, so render checks compare the exact variants they name;
        // RhiSceneRenderer turns it on.
        void SetPipelineStandIns(bool enabled);
        // Whether passes may run on the device's async compute queue (RenderGraph.h PassQueue::AsyncCompute), else inline.
        // Forking the queue submits what is recorded so far, so a small view recorded ahead of a frame turns it off:
        // the GPU would otherwise start, then idle until the rest of the frame is recorded.
        void SetAsyncComputeEnabled(bool enabled) noexcept { m_asyncComputeEnabled = enabled; }
        // Pipeline keys the last frame drew with a stand-in, for checks and diagnostics.
        [[nodiscard]] std::size_t PipelineStandInsInUse() const noexcept
        {
            return m_geometryStandIns.StandInCount() + m_bindlessStandIns.StandInCount() + m_transparentStandIns.StandInCount();
        }
        // Instanced shadow-cascade casters with a LOD chain draw each instance chunk at the camera passes' LOD (on by
        // default; off casts whole draws at their own LOD, as virtual shadow maps still do).
        void SetShadowCasterLods(bool enabled) noexcept { m_shadowLods = enabled; }
        // Volumetric clouds with temporal reconstruction trace a quarter of their pixels a frame once their history
        // reprojects (CloudTemporalFilter). On by default; off traces every pixel every frame, for comparisons.
        void SetCloudTraceInterleave(bool enabled) noexcept { m_cloudTraceInterleave = enabled; }
        // Filters the directional shadow once per pixel into a mask that prepassed surfaces read (src/
        // DirectionalShadowMask.h, Vulkan). On by default; off filters in each surface shader, for comparisons.
        void SetDirectionalShadowMask(bool enabled) noexcept { m_shadowMaskEnabled = enabled; }
        // Lights point, spot and rectangle lights once per pixel from the G-buffer for eligible opaque surfaces
        // (src/DeferredSurfaceLighting.h, Vulkan). The policy decides per frame; enabled = false lights them in each
        // surface shader, for comparisons.
        void SetDeferredLocalLights(const DeferredLocalLightPolicy &policy) noexcept { m_deferredLocalLightPolicy = policy; }
        // Adds reflection captures' reflections once per pixel from the G-buffer for eligible lightmapped surfaces
        // (src/DeferredSurfaceLighting.h, Vulkan). The policy decides per frame; enabled = false blends them in each
        // surface shader, for comparisons.
        void SetDeferredCaptures(const DeferredCapturePolicy &policy) noexcept { m_deferredCapturePolicy = policy; }
        [[nodiscard]] const DeferredCapturePolicy &GetDeferredCaptures() const noexcept { return m_deferredCapturePolicy; }
        // Static prepassed surfaces take the directional shadow from the mask alone where it is exact for them
        // (kSurfaceShadowMaskOnly, Shadowmask.h DirectionalShadowMaskExact). On by default; off keeps the in-shader
        // filter at terminators, for comparisons.
        void SetDirectionalShadowMaskOnly(bool enabled) noexcept { m_shadowMaskOnlyEnabled = enabled; }
        // Prepassed alpha-tested standard surfaces shade with an equal depth test and no discard, so depth is tested
        // before shading (kSurfacePrepassedCoverage, Vulkan). On by default; off keeps the discard, for comparisons.
        void SetPrepassedCoverage(bool enabled) noexcept { m_prepassedCoverage = enabled; }
        // Volumetric fog lighting through a froxel volume (FogFroxels.h); on by default where its shaders exist.
        void SetFogFroxels(const FogFroxelSettings &settings);
        [[nodiscard]] const FogFroxelSettings &GetFogFroxels() const noexcept { return m_fogFroxelSettings; }
        // Scales the froxel grid's resolution along each axis (ScaleFogFroxelDetail) on top of SetFogFroxels; quality
        // tiers set it (GraphicsQuality::fogFroxelDetail). A change starts the volume afresh.
        void SetFogFroxelDetail(float detail);
        // Material texture sampling: the finest mip level and the anisotropic filtering (quality tiers set it from
        // GraphicsQuality). A change recreates the material sampler and the bindless materials holding it.
        void SetMaterialSampling(const MaterialSampling &sampling) noexcept { m_materialSampling = sampling; }
        [[nodiscard]] const MaterialSampling &GetMaterialSampling() const noexcept { return m_materialSampling; }
        [[nodiscard]] float GetFogFroxelDetail() const noexcept { return m_fogFroxelDetail; }
        [[nodiscard]] const DeferredLocalLightPolicy &GetDeferredLocalLights() const noexcept { return m_deferredLocalLightPolicy; }
        // Records shadows and geometry on worker threads when the device supports it. The output is identical;
        // switching it off is for comparisons and debugging.
        void SetParallelRecordingEnabled(bool enabled) noexcept { m_parallelRecording = enabled; }
        // Single objects read their constants from a per-frame stream indexed by first instance (devices that
        // support it). The output is identical; switching it off is for comparisons and debugging.
        void SetObjectStreamingEnabled(bool enabled) noexcept { m_objectStreaming = enabled; }
        // Local lights are culled per view cluster before shading. The image is identical; switching it off
        // evaluates every light per fragment, for comparisons.
        void SetClusteredLightingEnabled(bool enabled) noexcept { m_clusteredLighting = enabled; }
        // Standard opaque draws read bindless materials and draw through multi-draw indirect calls (Vulkan with
        // bindless textures). The image is identical; switching it off binds each draw's material, for comparisons.
        void SetGpuDrivenOpaqueEnabled(bool enabled) noexcept { m_gpuDrivenOpaqueEnabled = enabled; }
        // With GPU occlusion culling, GPU-driven multi-draws read only the commands that survived it, packed by a
        // compute pass, with the draw count from a buffer (step 15 of docs/dev/renderer-parity-plan.md; needs
        // drawIndirectCount). On by default; the image is the same either way.
        void SetIndirectCountCompactionEnabled(bool enabled) noexcept { m_indirectCountCompaction = enabled; }
        // With GPU occlusion culling (Cull), GPU-driven draws of meshes with several draw clusters
        // (BasicMesh::GetDrawClusters, 256 triangles) draw one command per cluster; each cluster's box is tested
        // against the view and this frame's depth hierarchy (step 16 of docs/dev/renderer-parity-plan.md). On by
        // default; the image is the same either way.
        void SetClusterCullingEnabled(bool enabled) noexcept { m_clusterCulling = enabled; }
        // True when the device can draw with count buffers.
        [[nodiscard]] bool IndirectCountCompactionAvailable() const noexcept;
        // Rigid meshes created afterwards share geometry arena buffers (Vulkan), so shadow-page draws of different
        // meshes batch into one indirect draw. The output is identical; switching it off is for comparisons.
        void SetGeometryArenaEnabled(bool enabled);
        // Binds a mesh's vertex and index buffers for draws with mesh-relative first indices.
        static void BindMeshBuffers(rhi::ICommandContext &commands, const BasicMesh &mesh);
        // Batched cascade casters of meshes that have a packed position stream (BasicMesh::PositionBuffer) fetch 12
        // bytes a vertex instead of the whole 72-byte vertex (step 11 of docs/dev/renderer-parity-plan.md). On by
        // default; the shadow maps are the same either way.
        void SetPositionStreamEnabled(bool enabled) noexcept
        {
            if (m_positionStreamEnabled != enabled)
            {
                m_positionStreamEnabled = enabled;
                m_shadowCacheValid.fill(false);
            }
        }
        void SetOpaqueShadowBatchingEnabled(bool enabled) noexcept
        {
            if (m_opaqueShadowBatchingEnabled != enabled)
            {
                m_opaqueShadowBatchingEnabled = enabled;
                m_shadowCacheValid.fill(false);
            }
        }
        // Cascade casters of closed, one-sided opaque meshes draw only their faces toward the light (step 10 of
        // docs/dev/renderer-parity-plan.md). On by default; the shadow maps are the same either way.
        void SetShadowFaceCullingEnabled(bool enabled) noexcept
        {
            if (m_shadowFaceCullingEnabled != enabled)
            {
                m_shadowFaceCullingEnabled = enabled;
                m_shadowCacheValid.fill(false);
            }
        }
        void SetStaticShadowCachingEnabled(bool enabled) noexcept;
        // `sceneDepthPlansShadows`: VSM planning reads the coverage depth prepass, so no receiver depth is drawn.
        [[nodiscard]] const char *VirtualShadowUnavailableReason(std::span<const BasicDraw> draws,
                                                               std::span<const BasicDraw> shadowDraws = {},
                                                               bool sceneDepthPlansShadows = false) const;
        void Render(const glm::mat4 &viewProjection, std::span<const BasicDraw> draws);
        void Render(const glm::mat4 &viewProjection, const BasicLighting &lighting, std::span<const BasicDraw> draws,
                    std::span<const BasicPostProcessEffect> postProcessEffects = {},
                    std::span<const BasicDraw> shadowDraws = {},
                    PostProcessDebugView debugView = PostProcessDebugView::None,
                    const rhi::TemporalUpscalerFrame *upscalerFrame = nullptr,
                    const glm::mat4 *motionViewProjection = nullptr,
                    // Allows a caller to append overlays before one final submit.
                    bool submit = true,
                    // Full scene with GI materials, independent of camera visibility.
                    std::span<const BasicDraw> giDraws = {}, std::span<const BasicParticleDraw> particles = {},
                    const BeforeTemporalResolve &beforeTemporalResolve = {}, bool linearOutput = false,
                    std::optional<glm::vec2> sharedClipJitter = std::nullopt,
                    std::span<const BasicDecalDraw> decals = {},
                    RecordingMode recordingMode = RecordingMode::Begin);

        // Camera composition runs on HDR color and geometry inputs before TAA.
        void SetTemporalMetadata(rhi::TextureHandle metadata) noexcept { m_temporalMetadata = metadata; }
        void ResetTemporalHistory() noexcept;
        [[nodiscard]] const glm::mat4 &GetInverseViewProjection() const noexcept { return m_inverseViewProjection; }
        [[nodiscard]] const glm::mat4 &GetPreviousViewProjection() const noexcept { return m_framePreviousViewProjection; }
        // Directional VSM recorded by the Render in progress (or the last one),
        // empty when this frame used another method. Valid for the same recording.
        [[nodiscard]] VirtualShadowReceivers GetDirectionalShadowReceivers() const noexcept { return m_directionalShadowReceivers; }
        // The next Render samples these directional shadows instead of preparing
        // its own. It records no directional casters and no local-light VSM.
        void ReuseDirectionalShadowsForFrame(VirtualShadowReceivers receivers) noexcept { m_reusedShadowReceivers = receivers; }

        [[nodiscard]] rhi::TextureHandle GetColorTexture() const noexcept { return m_outputColor; }
        // Screen motion in UV units, half precision (4 bytes a pixel; RG32F before 2026-12). Every pass writing or
        // reading the motion target declares this; BasicLit.slang clampMotion keeps writes finite.
        static constexpr rhi::Format MotionVectorFormat = rhi::Format::R16G16Float;
        // HDR output (docs/HDR_OUTPUT.md). The headroom is the display's peak over paper white; above 1 tone mapping
        // spreads highlights up to it and the frame keeps them in GetDisplayHdrTexture, the display target's twin
        // before UI and outlines, for DisplayOutputEncoder. 0 or 1 is SDR.
        void SetDisplayHeadroom(float headroom) noexcept { m_displayHeadroom = headroom; }
        // A bloom composite and auto exposure application directly ahead of tone and color effects run inside the
        // fused tone and color pass, saving a full-screen read and write each (step 12 of
        // docs/dev/renderer-parity-plan.md). On by default; switching it off is for comparisons.
        void SetPostPassFusionEnabled(bool enabled) noexcept { m_postPassFusionEnabled = enabled; }
        // TAA resolves in a compute pass whose 8x8 groups load their 3x3 neighbourhoods into shared memory once
        // (step 13 of docs/dev/renderer-parity-plan.md). On by default; the image is the same either way.
        void SetComputeTaaEnabled(bool enabled) noexcept { m_computeTaaEnabled = enabled; }
        [[nodiscard]] float GetDisplayHeadroom() const noexcept { return m_displayHeadroom; }
        // Empty unless the last frame was rendered for an HDR display.
        [[nodiscard]] rhi::TextureHandle GetDisplayHdrTexture() const noexcept { return m_outputHdr; }
        // A directional shadow cascade's depth (R32Float, light space), for diagnostics and tests; empty before the
        // cascade is first drawn.
        [[nodiscard]] rhi::TextureHandle GetShadowCascadeTexture(std::size_t cascade) const noexcept
        {
            return cascade < m_shadowColorTargets.size() && m_shadowColorTargets[cascade] ? m_shadowColorTargets[cascade].Get()
                                                                                          : rhi::TextureHandle{};
        }
        [[nodiscard]] rhi::TextureHandle GetDepthTexture() const noexcept { return m_depthTarget.Get(); }
        [[nodiscard]] rhi::TextureHandle GetNormalTexture() const noexcept { return m_normalTarget.Get(); }
        [[nodiscard]] rhi::TextureHandle GetMaterialTexture() const noexcept { return m_materialTarget.Get(); }
        [[nodiscard]] rhi::TextureHandle GetMotionTexture() const noexcept { return m_motionTarget.Get(); }
        [[nodiscard]] rhi::TextureHandle GetCoverageTexture() const noexcept { return m_outputCoverage; }
        [[nodiscard]] std::uint32_t GetWidth() const noexcept { return m_width; }
        [[nodiscard]] std::uint32_t GetHeight() const noexcept { return m_height; }
        [[nodiscard]] std::uint32_t GetOutputWidth() const noexcept { return m_outputWidth; }
        [[nodiscard]] std::uint32_t GetOutputHeight() const noexcept { return m_outputHeight; }
        [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
        [[nodiscard]] const BasicRendererFrameStats &GetFrameStats() const noexcept { return m_frameStats; }
        // Diagnostic reference: same scheduling and lighting, full-volume publication.
        void SetIncrementalVctPublicationEnabled(bool enabled) noexcept { m_incrementalVctPublication = enabled; }
        void SetTransparentBackground(bool enabled) noexcept { m_transparentBackground = enabled; }
        // Outlines drawn on the display output of the next Render, in order (later layers on top); layers past
        // MaxOutlineLayers are dropped. The layers and their draws are borrowed and must stay valid until then.
        void SetOutlines(std::span<const BasicOutlineLayer> layers) noexcept { m_outlineLayers = layers; }
        // Detail grass for the next Render (docs/DETAIL_GRASS.md): each field's clumps are generated on the GPU around
        // the camera and drawn with the opaque geometry. Render consumes the span, which (with the fields' shared data)
        // must stay valid until it returns; a Render without a preceding call draws no grass.
        void SetDetailGrass(std::span<const BasicDetailGrassField> fields) noexcept { m_detailGrassFields = fields; }
        // Sun occlusion past the shadow maps for later Renders (SunOcclusion.h, docs/DISTANT_SHADOWS.md): the terrain
        // layer for fog, water, particles and surfaces, the canopy layer for surfaces. Null layers are off; each is
        // uploaded when its revision changes.
        void SetSunOcclusion(SunOcclusionLayers layers) noexcept { m_sunOcclusion = std::move(layers); }
        // Whether the device and shaders allow detail grass (Initialize).
        [[nodiscard]] bool DetailGrassAvailable() const noexcept { return static_cast<bool>(m_detailGrass); }
        void SetVirtualShadowMembershipCachingEnabled(bool enabled) noexcept
        { if (m_virtualShadows) m_virtualShadows->SetMembershipCachingEnabled(enabled); }
        [[nodiscard]] const BasicRendererTimingStats &GetTimingStats() const noexcept { return m_timingStats; }
        [[nodiscard]] bool WasTemporalUpscalerEvaluated() const noexcept
        {
            return m_temporalUpscalerEvaluatedLastFrame;
        }

    private:
        void PrepareMeshVertexUpdate(BasicMesh &mesh, std::span<const BasicVertex> vertices, bool geometryChanged,
                                     std::span<const ShadowGeometryCluster> shadowClusters);
        // The pipelines below return a compiled stand-in while the draw's own variant compiles (PipelineStandIns.h).
        // `prepareStandIn` instead creates, at idle priority, the general variant (every feature, no optimisation
        // constant) that can stand in for any variant of the draw's pipeline state, and returns it.
        [[nodiscard]] rhi::PipelineHandle GeometryPipeline(const BasicDraw &draw, bool instanced,
            GeometryOutputLayout layout, bool depthOnly, bool prepassed, bool prepareStandIn = false);
        // The face culling a surface draw uses: material culling with the model's handedness, or none.
        [[nodiscard]] rhi::CullMode GeometryCullMode(const BasicDraw &draw) const;
        // The GPU-driven (bindless) standard opaque pipeline matching GeometryPipeline for a shading draw.
        [[nodiscard]] rhi::PipelineHandle BindlessGeometryPipeline(const BasicDraw &draw, GeometryOutputLayout layout,
                                                                   bool prepassed, bool prepareStandIn = false);
        // Per-draw halves of this frame's decisions, shared by both pipeline builders: whether a prepassed draw reads
        // the shadow mask without the in-shader fallback (kSurfaceShadowMaskOnly), and whether a shading draw with
        // `features` leaves capture reflections to the deferred pass (kSurfaceDeferredCaptures).
        [[nodiscard]] bool ShadowMaskOnly(const BasicDraw &draw) const noexcept;
        [[nodiscard]] bool DefersCaptures(const BasicDraw &draw, std::uint32_t features, bool shadowMaskOnly,
                                          GeometryOutputLayout layout) const noexcept;
        // The fallback maps and sampler bound-path materials use, for bindless materials.
        [[nodiscard]] BindlessMaterialFallbacks MaterialFallbacks() const;
        // The material texture LOD bias this frame's temporal reconstruction needs (src/TemporalSampling.h).
        [[nodiscard]] float TemporalMipLodBias(std::span<const BasicPostProcessEffect> postProcessEffects) const noexcept;
        // Recreates the material sampler when its LOD bias changes; bindless materials re-register with it.
        void ApplyMaterialMipLodBias(float bias);
        // Binds a terrain draw's weight maps, layer arrays and layer parameters (terrain pipelines only).
        void BindTerrainLayers(rhi::ICommandContext &commands, const BasicTerrainLayers &terrain);
        void EnsureGeometryTargets(GeometryOutputLayout layout);
        bool m_compactGeometry = true, m_depthPrepass = true, m_materialCulling = true;
        bool m_surfaceSpecialization = true;
        bool m_pipelineStandIns = false;
        bool m_asyncComputeEnabled = true;
        bool m_shadowLods = true;
        bool m_cloudTraceInterleave = true;
        bool m_shadowMaskEnabled = true;
        // This frame's SurfaceFeature bits (src/SurfaceFeatures.h); all set is the general shader.
        std::uint32_t m_surfaceFeatures = ~0u;
        // Per-draw narrowing the frame decides (SurfaceFeatures.h SurfaceDrawContext).
        bool m_surfaceLightmapSkyVisibility = false;
        // This frame's BasicLighting::terrainAntiTiling, for BindTerrainLayers.
        bool m_terrainAntiTiling = true;
        // This frame's BasicLighting::groundCoverDistanceScale, for BindTerrainLayers.
        float m_groundCoverDistanceScale = 1.0f;
        std::array<rhi::GraphicsPipelineDescriptor, 2> m_geometryDescriptors;
        std::array<std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2>, 2> m_compactFragments;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> m_coverageFragments;
        std::array<BasicPostProcessShaderPackage, 2> m_opaqueDepth;
        enum class DepthResources { Full, Alpha, Opaque };
        DepthResources GeometryDepthResources(const BasicDraw &draw, bool instanced) const;
        rhi::GraphicsPipelineDescriptor::ShaderCode m_standardFragment;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> m_indirectFragments;
        std::array<rhi::GraphicsPipelineDescriptor::ShaderCode, 2> m_colorVertices, m_standardVertices, m_standardColorVertices;
        BasicTerrainShaderPackage m_terrainShaders;
        BasicImpostorShaderPackage m_impostorShaders;
        // Pipeline state flags plus the specialised graph structure (0 = interpreter or standard).
        struct GeometryPipelineKey
        {
            unsigned state = 0;
            std::uint32_t features = 0; // SurfaceFeature bits (SurfaceFeatures.h)
            std::uint64_t graphStructure = 0;
            bool operator==(const GeometryPipelineKey &) const = default;
        };
        struct GeometryPipelineKeyHash
        {
            std::size_t operator()(const GeometryPipelineKey &key) const noexcept
            {
                const std::uint64_t state = std::uint64_t(key.state) | (std::uint64_t(key.features) << 32);
                return std::hash<std::uint64_t>{}(key.graphStructure ^ (state * 0x9E3779B97F4A7C15ull));
            }
        };
        std::unordered_map<GeometryPipelineKey, rhi::GraphicsPipeline, GeometryPipelineKeyHash> m_geometryPipelines;
        PipelineStandIns<GeometryPipelineKey, GeometryPipelineKeyHash> m_geometryStandIns;
        BasicBindlessShaderPackage m_bindlessShaders;
        std::unordered_map<std::uint64_t, rhi::GraphicsPipeline> m_bindlessGeometryPipelines;
        PipelineStandIns<std::uint64_t> m_bindlessStandIns;
        std::unique_ptr<GpuDrivenOpaque> m_gpuDriven;
        bool m_gpuDrivenOpaqueEnabled = true;
        bool m_indirectCountCompaction = true;
        bool m_clusterCulling = true;
        std::unique_ptr<GpuInstanceCulling> m_gpuInstanceCulling;
        std::unique_ptr<DetailGrassRenderer> m_detailGrass;
        std::span<const BasicDetailGrassField> m_detailGrassFields;
        // Creates the sun occlusion layers' textures when they changed (Render, before any recording).
        void UploadSunOcclusion();
        // Sunlight in the air, shared by volumetric fog, water and scattering particles (DirectionalVolumeShadow.slang):
        // the frame lighting block (7), shadow cascades (8-11) and virtual shadow maps (12-14).
        void BindSunShadowResources(rhi::ICommandContext &commands, const VirtualShadowReceivers &receivers);
        // What dims the sun beyond the shadow maps: the cloud shadow map (16) and terrain sun occlusion (17).
        void BindSunOcclusionMaps(rhi::ICommandContext &commands);
        // One uploaded layer: its texture and the grid and revision it holds.
        struct SunOcclusionTexture
        {
            rhi::Texture texture;
            SunOcclusionGrid grid;
            std::uint64_t revision = 0;
            // The terrain layer's texture also holds its sky horizons (twice as wide).
            bool horizons = false;
            [[nodiscard]] bool Present() const noexcept { return static_cast<bool>(texture); }
        };
        SunOcclusionLayers m_sunOcclusion;
        SunOcclusionTexture m_terrainOcclusionTexture, m_canopyOcclusionTexture;
        // A new revision of the terrain layer, written into a back texture a band of rows per frame and swapped in once
        // complete (UploadTerrainOcclusion). Idle without a layer; the back texture stays for the next revision.
        struct SunOcclusionRefresh
        {
            std::shared_ptr<const TerrainSunOcclusion> layer;
            rhi::Texture texture;
            std::uint32_t nextRow = 0;
            std::vector<glm::vec4> scratch;
        };
        SunOcclusionRefresh m_terrainOcclusionRefresh;
        // Keeps the terrain layer's texture current (UploadSunOcclusion).
        void UploadTerrainOcclusion();
        BasicDetailGrassShaderPackage m_detailGrassShaders;
        bool m_gpuInstanceCullingEnabled = false;
        bool m_gpuInstanceBatchingEnabled = true;
        // Renders so far, and the one whose occlusion hierarchy the next may cull against (GpuInstanceCulling), with
        // its camera position.
        std::uint64_t m_renderCount = 0, m_occlusionHierarchyRender = 0;
        glm::vec3 m_occlusionHierarchyCamera{0.0f};
        std::shared_ptr<ShaderGraphVariantCache> m_graphVariants;
        // Passes RenderFusedColor folds in ahead of its operations.
        struct FusedColorPrefix
        {
            rhi::TextureHandle bloom;      // Bloom's reconstructed glow (RenderBloom without its composite)
            float bloomIntensity = 0.0f;
            rhi::TextureHandle exposure;   // the metered exposure (RenderAutoExposure without its application)
        };
        [[nodiscard]] rhi::TextureHandle RenderFusedColor(rhi::TextureHandle source,
            std::span<const BasicPostProcessEffect> effects, rhi::ICommandContext &commands,
            std::size_t bufferIndex, std::size_t &targetIndex, const FusedColorPrefix &prefix);
        // An overload, not a default argument: GCC rejects `= {}` for a nested struct with member initializers here.
        [[nodiscard]] rhi::TextureHandle RenderFusedColor(rhi::TextureHandle source,
            std::span<const BasicPostProcessEffect> effects, rhi::ICommandContext &commands,
            std::size_t bufferIndex, std::size_t &targetIndex)
        {
            return RenderFusedColor(source, effects, commands, bufferIndex, targetIndex, FusedColorPrefix{});
        }
        [[nodiscard]] rhi::TextureHandle CompositeVolumetric(rhi::TextureHandle source,
            rhi::TextureHandle trace, std::uint32_t traceWidth, std::uint32_t traceHeight,
            rhi::ICommandContext &commands, std::size_t &targetIndex, rhi::TextureHandle oceanVolumeDepth = {});
        // `composite` false: returns the reconstructed glow for the fused pass instead of the composited scene (null
        // when bloom cannot run).
        [[nodiscard]] rhi::TextureHandle RenderBloom(rhi::TextureHandle source,
                                                     const BasicPostProcessEffect &effect, bool composite = true);
        // The image-based lens flare (docs/LENS_FLARE.md). Returns the source unchanged when its pipelines are missing.
        [[nodiscard]] rhi::TextureHandle RenderLensFlare(rhi::TextureHandle source, const BasicPostProcessEffect &effect);
        // With `meteredExposure`, only meters: stores the 1x1 exposure texture there (null when exposure cannot run)
        // and returns the source unchanged. `bloomGlow`: a glow not yet composited into the source, which the meter adds
        // to what it measures.
        [[nodiscard]] rhi::TextureHandle RenderAutoExposure(rhi::TextureHandle source,
                                                            const BasicPostProcessEffect &effect,
                                                            rhi::ICommandContext &commands, std::size_t &targetIndex,
                                                            rhi::TextureHandle *meteredExposure = nullptr,
                                                            rhi::TextureHandle bloomGlow = {}, float bloomIntensity = 0.0f);
        // Screen-space state for this frame's camera and G-buffer (see ScreenSpacePass.h).
        [[nodiscard]] ScreenSpaceView MakeScreenSpaceView(std::uint32_t width, std::uint32_t height) const;
        // Chooses this frame's light visibility slots and prepares the mask; `shadowMaps` flags the packed local lights
        // that have a shadow map. False when the mask has nothing to do.
        bool PrepareLightVisibility(const BasicLighting &lighting, std::span<const bool> shadowMaps);
        // The world representation traced shadows test against this frame: the scene DDGI traced last frame (hardware
        // rays first, then voxels), or null when it kept none.
        [[nodiscard]] ILightOcclusionSource *SelectLightOcclusionSource();
        [[nodiscard]] rhi::TextureHandle RenderSsao(rhi::TextureHandle source,
                                                    const BasicPostProcessEffect &effect,
                                                    rhi::ICommandContext &commands);
        // Builds the guide for `divisor` this frame (once), with any depth hierarchy SSAO needs. Null if unavailable.
        ScreenSpaceGuide *PrepareScreenSpaceGuide(std::uint32_t divisor, std::uint32_t width, std::uint32_t height,
                                                  rhi::ICommandContext &commands);
        [[nodiscard]] rhi::TextureHandle RenderSsr(rhi::TextureHandle source,
                                                   const BasicPostProcessEffect &effect,
                                                   bool temporalResolve,
                                                   const BasicLighting &frameLighting,
                                                   std::span<const BasicDraw> draws,
                                                   rhi::ICommandContext &commands);
        // SSR's Ray Traced option: readies the hardware ray source stochastic SSR traces through
        // (RayTracedReflections), updating the traced scene first when DDGI has not. Null when the option is off or
        // cannot run (m_frameStats.rayTracedReflectionStatus says why).
        [[nodiscard]] IReflectionRaySource *PrepareRayTracedReflections(const BasicPostProcessEffect &effect,
                                                                        const BasicLighting &frameLighting,
                                                                        std::span<const BasicDraw> draws,
                                                                        rhi::ICommandContext &commands);
        // The DDGI volume as forward lookups read it (DDGIForward.slang): this frame's, or placeholders with a zero
        // parameter block when no volume ran, so every lookup reports no coverage.
        [[nodiscard]] DdgiForwardResources FrameDdgiForwardResources() const noexcept;
        [[nodiscard]] rhi::TextureHandle RenderSsgi(rhi::TextureHandle source,
                                                    const BasicPostProcessEffect &effect,
                                                    rhi::ICommandContext &commands);
        [[nodiscard]] rhi::TextureHandle RenderDdgi(rhi::TextureHandle source,
                                                    const BasicPostProcessEffect &effect,
                                                    const BasicLighting &lighting,
                                                    std::span<const BasicDraw> draws,
                                                    rhi::ICommandContext &commands);
        // The voxel scene (progressively voxelized, relit and bounced cascades) that DDGI probes ray-march, configured
        // by DDGI's voxel settings. Its code keeps the VCT names of the retired Voxel Cone Traced GI it came from.
        struct VoxelSceneSettings
        {
            std::uint32_t resolution = 64, cascades = 2, updateInterval = 1, commandBudget = 8;
            float volumeSize = 48.0f, updateSpeed = 1.0f, localLightBounce = 1.0f, secondaryBounce = 1.0f;
            bool injectLocalLights = false;
            // DDGI's Surface Cache: cascades take direct light from the cache, refreshing a slab at a time.
            bool surfaceCache = false;
            const void *owner = nullptr;
        };
        [[nodiscard]] VoxelSceneSettings VoxelSceneFor(const BasicPostProcessEffect &effect) const;
        // Advances the voxel scene at most once per frame; returns how many cascades, finest first, hold a published
        // field. Records its own GPU scopes.
        std::uint32_t UpdateVoxelScene(const VoxelSceneSettings &settings, const BasicLighting &lighting,
                                       std::span<const BasicDraw> draws, rhi::ICommandContext &commands);
        [[nodiscard]] rhi::Buffer &AcquireVctBuffer(std::size_t index);
        void ResetVctResources();
        [[nodiscard]] rhi::Buffer &AcquirePostProcessBuffer(std::size_t index);
        [[nodiscard]] rhi::Texture &AcquirePostProcessTarget(std::size_t index,
                                                            std::uint32_t width,
                                                            std::uint32_t height,
                                                            rhi::Format format = rhi::Format::R16G16B16A16Float);
        void EnsurePointShadowAtlas();
        // Sizes the point shadow atlas's faces from BasicLighting::pointShadowResolution; a change releases the atlases
        // and their face caches, so the next point shadow pass rebuilds them at the new size.
        void ApplyPointShadowResolution(std::uint32_t requested);
        // The atlas's extent: 6 x 4 faces.
        [[nodiscard]] std::uint32_t PointShadowAtlasWidth() const noexcept { return m_pointShadowFaceSize * 6; }
        [[nodiscard]] std::uint32_t PointShadowAtlasHeight() const noexcept { return m_pointShadowFaceSize * 4; }
        void EnsureShadowTargets(const BasicLighting &lighting);
        std::unique_ptr<VirtualShadowMaps> m_virtualShadows;
        VirtualShadowReceivers m_directionalShadowReceivers, m_reusedShadowReceivers;
        std::unique_ptr<OcclusionCulling> m_occlusion;
        std::unique_ptr<LightClusterGrid> m_lightClusters;
        std::vector<LocalLightRecord> m_localLightRecordScratch;
        std::unique_ptr<LightProfileAtlas> m_lightProfiles;
        std::unique_ptr<LightCookieAtlas> m_lightCookies;
        bool m_clusteredLighting = true;
        std::unique_ptr<RhiGpuSkinning> m_gpuSkinning;
        std::unique_ptr<DeferredProbeIrradiance> m_deferredProbeIrradiance;
        std::unique_ptr<BackgroundMotion> m_backgroundMotion;
        std::unique_ptr<UpscalerSharpening> m_upscalerSharpening;
        std::unique_ptr<CloudTemporalFilter> m_cloudTemporal;
        std::unique_ptr<InstanceStorage> m_instanceStorage;
        std::unique_ptr<InstanceBinning> m_instanceBinning;
        rhi::Buffer m_instanceStoragePlaceholder;
        // A zero DdgiForwardGpuParameters (no cascades): what transparent pipelines read without a DDGI volume.
        rhi::Buffer m_ddgiForwardPlaceholder;
        std::unique_ptr<CloudNoiseVolume> m_cloudNoise;
        // Surface guides by resolution divisor (full, half), shared by SSAO and SSR.
        std::array<std::unique_ptr<ScreenSpaceGuide>, 2> m_screenSpaceGuides;
        std::unique_ptr<ScreenSpaceAmbientOcclusion> m_ambientOcclusion;
        std::unique_ptr<ScreenSpaceReflections> m_reflections;
        std::unique_ptr<ScreenSpaceGlobalIllumination> m_globalIllumination;
        std::unique_ptr<LightVisibilityMask> m_lightVisibility;
        // World representations the light visibility mask tests traced shadows against: the ray-traced and voxel scenes
        // DDGI kept last frame (traced before shading, so a frame's tests see the previous frame's scene).
        std::unique_ptr<RayQueryLightOcclusionSource> m_rayQueryLightOcclusion;
        std::unique_ptr<VoxelLightOcclusionSource> m_voxelLightOcclusion;
        std::unique_ptr<DdgiVoxelScene> m_lastVoxelScene;
        std::uint64_t m_lastVoxelSceneFrame = 0, m_lastRayTracingSceneFrame = 0,
                      m_lastDdgiRayTracingSceneFrame = 0;
        std::unique_ptr<DirectionalShadowMask> m_shadowMask;
        // One pass for every deferred term; each term's policy decides whether the frame defers it.
        std::unique_ptr<DeferredSurfaceLighting> m_deferredSurfaceLighting;
        DeferredLocalLightPolicy m_deferredLocalLightPolicy;
        bool m_deferredLocalLightsActive = false;
        DeferredCapturePolicy m_deferredCapturePolicy;
        bool m_deferredCapturesActive = false;
        bool m_prepassedCoverage = true;
        FogFroxelSettings m_fogFroxelSettings;
        float m_fogFroxelDetail = 1.0f;
        std::unique_ptr<FogFroxelVolume> m_fogFroxels;
        // The froxel injection writing the lighting alone, and the lighting and the local medium (views with fog media).
        rhi::GraphicsPipeline m_fogFroxelPipeline;
        rhi::GraphicsPipeline m_fogProbeLightPipeline;
        rhi::GraphicsPipeline m_fogHazeSharePipeline;
        rhi::GraphicsPipeline m_fogFroxelMediumPipeline;
        // The fog's passes for views with local fog media (BasicRendererShaderPackage::fogMedia): per step (full
        // resolution, trace) and through the froxels (full resolution, trace).
        std::array<rhi::GraphicsPipeline, 2> m_fogMediaMarchPipelines;
        std::array<rhi::GraphicsPipeline, 2> m_fogFroxelMediaMarchPipelines;
        std::array<rhi::GraphicsPipeline, 2> m_fogFroxelMarchPipelines; // full resolution, trace
        // The froxel volume integrated for transparent surfaces (FogScattering.slang): its atlas, and the integration
        // from the lighting alone and with the local medium, compiled the first time a frame needs them.
        std::unique_ptr<FogScatteringVolume> m_fogScattering;
        std::array<rhi::GraphicsPipeline, 2> m_fogScatteringPipelines; // lighting, lighting and medium
        // Whether this frame's prepassed shading pipelines read m_shadowMask (BasicRenderer::Render).
        bool m_shadowMaskActive = false;
        // Whether prepassed static surfaces may read it without the in-shader fallback this frame (Shadowmask.h
        // DirectionalShadowMaskExact), and whether that is allowed at all.
        bool m_shadowMaskOnlyActive = false;
        bool m_shadowMaskOnlyEnabled = true;
        // Under shadowmask, the rectangles the directional shadow mask filters this frame (Shadowmask.h
        // RealtimeShadowRegion); empty optional for the whole view.
        std::optional<std::vector<rhi::Scissor>> m_realtimeShadowRectangles;
        std::unique_ptr<DdgiVolume> m_ddgi;
        std::unique_ptr<VoxelDdgiRaySource> m_ddgiRays;
        // Hardware ray tracing, when the device has it: the traced scene, shared by DDGI's hardware source, traced light
        // occlusion and ray-traced reflections (m_lastRayTracingSceneFrame). DDGI builds it to its probe volume's reach
        // every frame it traces (m_lastDdgiRayTracingSceneFrame); reflections then reuse that scene, even last frame's
        // when they run first, and build their own only without it, so the two never rebuild it twice a frame.
        std::unique_ptr<RayTracingScene> m_rayTracingScene;
        // This frame's moving rigid shadow casters, traced by local light shadows only (CollectMovingTracedDraws).
        std::vector<BasicDraw> m_movingTracedDraws;
        std::unique_ptr<RayQueryDdgiRaySource> m_rayQueryDdgiRays;
        // SSR's Ray Traced option; traces m_rayTracingScene.
        std::unique_ptr<RayTracedReflections> m_rayTracedReflections;
        const void *m_ddgiOwner = nullptr;
        // The ray source DDGI's probe history was traced with; another one starts it again.
        const void *m_ddgiHistoryRays = nullptr;
        // DDGI updated this frame with Transparent Surfaces on: transparent draws read its forward resources
        // (DdgiVolume::ForwardResources, TranslucencyGlobalIllumination). Cleared at the start of each frame's lighting stage.
        bool m_ddgiLightsTransparency = false;
        // DDGI updated this frame: volumetric fog reads its probe ambient (DdgiVolume::FogResources,
        // FogProbeLighting.slang). Cleared with m_ddgiLightsTransparency.
        bool m_ddgiLightsFog = false;
        // This frame's scene colour and the ambient light it holds, as DDGI and SSGI leave them; SSAO attenuates
        // that indirect term and SSR replaces the environment reflection where it finds hits. Starts as the geometry
        // pass's colour, indirect and environment specular targets.
        rhi::TextureHandle m_lightingColor, m_lightingIndirect, m_lightingEnvironmentSpecular;
        bool m_ambientRelightingTargets = false;
        // The voxel scene this frame's effects share, and the frame it was last advanced.
        std::optional<VoxelSceneSettings> m_frameVoxelScene;
        std::uint64_t m_voxelSceneFrame = ~0ull;
        std::uint32_t m_voxelSceneCascades = 0;
        // This frame's SSAO hierarchy falloff per guide divisor; zero when no SSAO uses that guide.
        std::array<float, 2> m_screenSpaceHierarchyFalloff{};
        std::vector<RhiGpuSkinningDispatch> m_gpuSkinningDispatches;
        std::uint64_t m_geometrySweepFrame = 0;
        VirtualShadowShaders m_virtualShadowShaders;
        rhi::Texture m_emptyVirtualShadowPageTable;
        std::uint64_t m_nextMeshRevision = 1;
        rhi::Buffer m_emptyVirtualShadowTable;

        rhi::IRenderDevice *m_device = nullptr;
        // Translucent surfaces (Glass.slang transparentMain). Like geometry, each variant is created on first use and
        // specialised to the draw's surface features (SurfaceFeatures.h): a general translucency pipeline carries every
        // lighting path and took the driver several times longer to compile. m_transparentDescriptor is the
        // back-culled, depth-tested base (no fragment shader: no translucency shaders were given). Graph materials
        // use their generated Transparent variant (ShaderGraphVariantStage) once compiled, keyed by graph structure.
        rhi::GraphicsPipelineDescriptor m_transparentDescriptor;
        std::unordered_map<GeometryPipelineKey, rhi::GraphicsPipeline, GeometryPipelineKeyHash> m_transparentPipelines;
        PipelineStandIns<GeometryPipelineKey, GeometryPipelineKeyHash> m_transparentStandIns;
        [[nodiscard]] bool TransparencyAvailable() const noexcept
        {
            return !m_transparentDescriptor.fragmentShader.spirv.empty();
        }
        // The pipeline for a blended draw: its sidedness, MaterialConfig::seeThrough (no depth test) and features.
        // Records on the thread that records translucency; that pass alone uses the map.
        rhi::PipelineHandle TransparentPipeline(const BasicDraw &draw, bool prepareStandIn = false);
        rhi::GraphicsPipeline m_glassSceneCopyPipeline;
        rhi::GraphicsPipeline m_glassColorCopyPipeline, m_glassDepthCopyPipeline;
        rhi::GraphicsPipeline m_skyQuadraturePipeline;
        rhi::Buffer m_skyQuadratureBuffer;
        rhi::Texture m_skyQuadratureTexture;
        // Traces the cloud shadow map into its region of m_skyQuadratureTexture (CloudShadowMap.h).
        rhi::GraphicsPipeline m_cloudShadowPipeline;
        rhi::Buffer m_cloudShadowBuffer;
        // The cloud shadow map as last drawn whole, and the band of rows the next frame refreshes (CloudShadowRefresh).
        CloudShadowPassParameters m_cloudShadowDrawn{};
        bool m_cloudShadowValid = false;
        std::uint32_t m_cloudShadowSlice = 0;
        // This frame's cloud lighting state (CloudOcclusion.h), shared by every pass that lights with the sky.
        CloudOcclusionParameters m_frameCloudOcclusion{};
        // The frame's ambient volume atlas, which fog reads after the geometry (FogAmbientVolumes.slang).
        rhi::TextureHandle m_frameDiffuseProbeAtlas{};
        // The adaptive probe volume's index and data, for fog (FogAmbientVolumes.slang); empty without one.
        rhi::TextureHandle m_frameAdaptiveProbeIndex{}, m_frameAdaptiveProbeData{};
        // lighting with the directional light dimmed by the clouds over the camera, for GI ray sources.
        [[nodiscard]] BasicLighting CloudShadedGiLighting(const BasicLighting &lighting) const;
        // The sky lanes, the frame's sky settings and its atmosphere (SkyQuadrature.slang skyAtmosphere).
        std::array<glm::vec4, PLUTO_SKY_LANE_COUNT + 2> m_skyEnvironmentParameters{};
        bool m_skyEnvironmentValid = false;
        // The Physically Based atmosphere's look-up tables (AtmosphereLuts.h) and the sky pass that reads them;
        // m_atmosphereLutsDrawn: this frame drew them, for its sky.
        std::unique_ptr<AtmosphereLuts> m_atmosphereLuts;
        rhi::GraphicsPipeline m_skyAtmospherePipeline;
        bool m_atmosphereLutsDrawn = false;
        rhi::Texture m_glassDepthCopy;
        rhi::Buffer m_transparencyPassBuffer;
        rhi::GraphicsPipeline m_pipeline;
        rhi::GraphicsPipeline m_shadowPipeline;
        rhi::GraphicsPipeline m_shadowInstancedPipeline;
        rhi::GraphicsPipeline m_maskedShadowPipeline, m_maskedShadowInstancedPipeline;
        // Cascade casters' materials: this frame's handle per draw, and the buffers animated materials upload into.
        std::vector<rhi::BufferHandle> m_shadowMaterials;
        std::vector<rhi::Buffer> m_shadowMaterialBuffers;
        rhi::GraphicsPipeline m_displayPipeline;
        rhi::GraphicsPipeline m_displayHdrPipeline;
        rhi::Texture m_displayHdrTarget;
        glm::uvec2 m_displayHdrSize{0};
        rhi::TextureHandle m_outputHdr;
        float m_displayHeadroom = 0.0f;
        // The headroom tone mapping expands to: only while the HDR display pass will keep it, so an SDR frame (or
        // one rendered before that pipeline compiles) is never brighter than paper white.
        [[nodiscard]] float DisplayHeadroomForPass() const
        {
            return m_displayHeadroom > 1.0f && m_displayHdrPipeline && m_device &&
                           m_device->IsPipelineReady(m_displayHdrPipeline.Get())
                       ? m_displayHeadroom
                       : 0.0f;
        }
        std::unique_ptr<OutlinePass> m_outlines;
        std::span<const BasicOutlineLayer> m_outlineLayers;
        std::array<rhi::GraphicsPipeline, static_cast<std::size_t>(BasicPostProcessEffectType::Count)> m_postProcessPipelines;
        std::array<rhi::GraphicsPipeline, 2> m_volumetricTracePipelines;
        rhi::GraphicsPipeline m_volumetricCompositePipeline;
        rhi::GraphicsPipeline m_oceanVolumeDepthPipeline;
        // The ocean's camera state pass and its 1 x 1 RGBA32F result (Ocean.slang cameraMain, OceanCameraSlot).
        rhi::GraphicsPipeline m_oceanCameraPipeline;
        rhi::Texture m_oceanCameraTarget;
        static constexpr std::uint32_t OceanCameraSlot = 45;
        rhi::GraphicsPipeline m_fusedColorPipeline;
        std::vector<rhi::Buffer> m_fusedColorBuffers;
        rhi::Buffer m_cameraBuffer;
        rhi::Buffer m_debugViewBuffer;
        std::array<rhi::Buffer, 4> m_shadowCameraBuffers;
        // Shadow object transforms are cascade-independent and are uploaded
        // once per caster, then referenced by every intersecting cascade.
        std::vector<rhi::Buffer> m_shadowObjectBuffers;
        std::vector<rhi::Buffer> m_shadowInstanceBuffers;
        rhi::GraphicsPipeline m_opaqueShadowPipeline, m_opaqueShadowPositionPipeline;
        std::unique_ptr<OpaqueShadowBatches> m_opaqueShadowBatches;
        std::vector<rhi::Buffer> m_opaqueShadowInstanceBuffers;
        bool m_opaqueShadowBatchingEnabled = true;
        bool m_shadowFaceCullingEnabled = true;
        bool m_positionStreamEnabled = true;
        bool m_postPassFusionEnabled = true;
        bool m_computeTaaEnabled = true;
        bool m_parallelRecording = true;
        std::unique_ptr<GeometryArena> m_geometryArena;
        bool m_geometryArenaEnabled = true;
        bool m_objectStreaming = true;
        rhi::GraphicsPipeline m_shadowDepthSeedPipeline;
        std::unique_ptr<CascadedShadowLayers> m_shadowLayers;
        // Opt-in: full-resolution depth seeding can cost more than rerasterizing.
        bool m_staticShadowCachingEnabled = false;
        // Reused visibility scratch keeps cascade filtering out of the command-recording
        // loop without introducing per-frame allocations.
        std::array<std::vector<std::size_t>, 4> m_shadowCascadeDrawIndices;
        std::vector<std::uint8_t> m_shadowVisibleInAnyCascade;
        std::vector<std::uint64_t> m_shadowDrawSignatures;
        // The same casters' signatures without the wind's per-frame parameters: what a swaying caster's rest pose
        // casts (VirtualShadowCompute's swayingMask). Equal to m_shadowDrawSignatures for casters that do not sway.
        std::vector<std::uint64_t> m_shadowStillSignatures;
        // Shadow draw signatures by the immutable packet they describe (BasicDraw::preparationRevision), not by list
        // position: the caster list gains and loses draws as the camera moves, and a positional cache then misses for
        // every draw after the change, rehashing each one's instance matrices. Every changed packet takes a new
        // revision and abandons its old entry, so entries unused for a while expire, a share of them each frame.
        struct ShadowSignatureEntry
        {
            std::uint64_t meshRevision = 0, signature = 0;
        };
        // A core::FrameRetainedCache of entries by revision, defined with the renderer so this header stays free of it.
        struct ShadowSignatureCache;
        std::unique_ptr<ShadowSignatureCache> m_shadowSignatureCache;
        // Each recorded draw owns stable parameters until backend submission.
        // Reusing one buffer causes every Vulkan draw to observe the last upload.
        std::vector<rhi::Buffer> m_postProcessBuffers;
        std::vector<rhi::Buffer> m_oceanBuffers;
        std::size_t m_oceanBufferCursor = 0;
        // Each fog pass's media (FogMediaParameters, PLUTO_FOG_MEDIA_SLOT), stable until submission like the above.
        std::vector<rhi::Buffer> m_fogMediaBuffers;
        std::size_t m_fogMediaBufferCursor = 0;
        // Each fog pass's DDGI block (FogDdgiGpuParameters, PLUTO_FOG_PROBE_PARAMETERS_SLOT), stable like the above.
        std::vector<rhi::Buffer> m_fogDdgiBuffers;
        std::size_t m_fogDdgiBufferCursor = 0;
        // The frame's first fog pass's media, which glass and particles read after it; without a fog pass, an empty
        // block (no media).
        rhi::BufferHandle m_frameFogMediaBuffer{};
        rhi::Buffer m_emptyFogMediaBuffer;
        [[nodiscard]] rhi::BufferHandle FrameFogMediaBuffer() const
        {
            return m_frameFogMediaBuffer ? m_frameFogMediaBuffer : m_emptyFogMediaBuffer.Get();
        }
        // The scattering volume the same fog pass integrated for transparent surfaces, when this frame has one; they
        // march the fog per pixel without it.
        rhi::TextureHandle m_frameFogScattering{};
        FogScatteringLayout m_frameFogScatteringLayout;
        // The media the froxel volume last drew (FogMediaFootprints), to find those that moved.
        std::vector<FogMediaFootprint> m_fogMediaFootprints;
        // Vulkan records the complete frame before execution, so every draw
        // needs stable object data until submission completes.
        std::unique_ptr<PersistentParameterCache> m_geometryParameters;
        // The shadow recording job's own parameter cache. The cache is not thread-safe and the shadow and geometry
        // jobs record in parallel (ParallelRecording), so each job acquires only from the cache it owns.
        std::unique_ptr<PersistentParameterCache> m_shadowParameters;
        std::unique_ptr<GeometryObjectStream> m_objectStream;
        std::unique_ptr<MaterialPreparationCache> m_materialPreparation;

        rhi::Texture m_fallbackTexture;
        rhi::Texture m_fallbackNormalTexture;
        rhi::Texture m_fallbackDataTexture;
        // Bound at the adaptive probe index slot without a volume: the shaders declare an unsigned texture there.
        rhi::Texture m_fallbackIndexTexture;
        rhi::Texture m_fallbackLightmapTexture; // a one-slice array for the lightmap atlas slot (and the capture slot)
        // Reflection captures (BasicLighting::iblCaptures), one per layer of an RGBA16F texture array of slots 2S x 6S,
        // copied in on the GPU (ICommandContext::CopyTextureToLayer) when a capture's atlas or revision changes.
        struct CaptureLayer
        {
            rhi::TextureHandle source;
            std::uint64_t revision = 0;
        };
        rhi::Texture m_captureArray;
        std::uint32_t m_captureSlotResolution = 0;
        std::vector<CaptureLayer> m_captureLayers; // per layer of m_captureArray: what it holds
        std::vector<std::pair<rhi::TextureHandle, std::uint32_t>> m_pendingCaptureCopies;
        // Returns the slot resolution (iblParameters.y), queueing the copies this frame records.
        float PrepareCaptureArray(const BasicLighting &lighting, bool copiesSupported);
        rhi::Texture m_ltcTable;
        rhi::Sampler m_fallbackSampler;
        std::array<rhi::Sampler,4> m_graphSamplers;
        rhi::Sampler m_screenSampler;
        rhi::Sampler m_shadowSampler;
        rhi::Sampler m_vctVolumeSampler;
        rhi::Texture m_colorTarget;
        rhi::Texture m_displayTarget;
        rhi::Texture m_normalTarget;
        rhi::Texture m_materialTarget;
        rhi::Texture m_motionTarget;
        rhi::Texture m_albedoTarget;
        rhi::Texture m_indirectTarget;
        rhi::Texture m_environmentSpecularTarget;
        rhi::Texture m_debugTarget;
        // Reusing ping-pong attachments within a recorded Vulkan chain produced
        // screen-tile corruption. Keep one stable output per ordinary pass.
        std::vector<rhi::Texture> m_postProcessPassTargets;
        struct PostProcessTargetDescription
        {
            rhi::Extent2D size;
            rhi::Format format = rhi::Format::Undefined;
            bool operator==(const PostProcessTargetDescription &) const = default;
        };
        std::vector<PostProcessTargetDescription> m_postProcessPassTargetDescriptions;
        std::array<rhi::Texture, 2> m_taaHistoryTargets;
        std::array<rhi::Texture, 2> m_taaCoverageHistoryTargets;
        std::array<rhi::Texture, 2> m_taaDepthHistoryTargets; // Layered NDC depth beside RGBA16F colour history.
        rhi::TextureHandle m_outputCoverage;
        std::array<rhi::GraphicsPipeline, 4> m_bloomPipelines;
        std::array<rhi::GraphicsPipeline, 6> m_lensFlarePipelines;
        // The flare's own transients: sharing Bloom's pool would hand Bloom's result (the flare's input) back out as
        // the flare's output.
        std::unique_ptr<PostProcessResourcePool> m_lensFlareResourcePool;
        rhi::Sampler m_lensFlareCookieSampler;
        std::array<rhi::GraphicsPipeline, 2> m_autoExposurePipelines;
        // Histogram metering: clear and build pipelines and the bins (AutoExposureConfig.h).
        std::array<rhi::GraphicsPipeline, 2> m_autoExposureHistogramPipelines;
        rhi::GraphicsPipeline m_taaComputePipeline;
        rhi::Buffer m_autoExposureHistogram;
        std::array<rhi::Texture, 2> m_exposureHistoryTargets;
        // The voxel scene's volume size and cascades when its cascades were allocated.
        glm::vec4 m_vctSceneConfiguration{0.0f};
        std::uint32_t m_vctNextCascade = 0;
        const void *m_vctHistoryOwner = nullptr;
        rhi::GraphicsPipeline m_vctRelightPipeline;
        // The relight that takes direct light from the surface cache (VCTRelightSurfaceCache.slang).
        rhi::GraphicsPipeline m_vctRelightSurfaceCachePipeline;
        // The surface cache (DDGI's Surface Cache setting), and the frame it last updated: VCT reads it that frame only.
        std::unique_ptr<SurfaceCacheRenderer> m_surfaceCache;
        std::uint64_t m_surfaceCacheFrame = ~0ull;
        [[nodiscard]] bool SurfaceCacheActive() const noexcept;
        [[nodiscard]] SurfaceCacheLightingInputs SurfaceCacheInputs(const BasicLighting &lighting,
                                                                    const VoxelSceneSettings &settings) const;
        void RelightVctCascade(std::uint32_t index, const BasicLighting &lighting, float localLightBounce, rhi::ICommandContext &commands);
        void PublishVctCascade(std::uint32_t index, float secondaryGain, rhi::ICommandContext &commands, bool staging = false);
        std::uint32_t AdvanceVctSecondary(std::uint32_t sliceBudget, float gain, rhi::ICommandContext &commands);
        rhi::GraphicsPipeline m_vctResolvePipeline;
        rhi::GraphicsPipeline m_vctBouncePipeline;
        rhi::GraphicsPipeline m_vctDirectionalMipPipeline;
        rhi::GraphicsPipeline m_vctVoxelizationPipeline;
        struct VctCascade
        {
            std::array<rhi::Texture, 4> accumulation;
            rhi::Texture surfaceRecord, secondaryVolume, directVolume, shadowDepth, shadowColor;
            bool geometryReady = false, relightPending = false, fullRelight = true;
            VctRelightRegion publicationDirty{};
            bool fullPublication = true;
            bool deferredPublication = false;
            std::uint64_t lightingSignature = 0, directionalSignature = 0;
            BasicLighting publishedLighting;
            bool publishedInjectLocalLights = false;
            std::uint32_t nextBounceSlice = 0;
            bool secondaryReady = false, secondaryDirty = false;
            float appliedSecondaryBounce = 0.0f;
            glm::vec3 origin{0.0f};
            float size = 0.0f;
            glm::vec3 pendingOrigin{0.0f};
            float pendingSize = 0.0f;
            std::size_t nextDraw = 0;
            std::uint32_t nextVoxelIndex = 0;
            std::uint64_t contentSignature = 0;
            std::uint64_t pendingSignature = 0;
            std::uint64_t lastUpdateFrame = 0;
            std::vector<BasicDraw> pendingDraws;
            std::vector<std::pair<const BasicMesh *, std::uint64_t>> pendingMeshes;
            // The textures pendingDraws bind (packed handles, VctTextureKey): like the meshes, borrowed from the scene.
            std::vector<std::uint64_t> pendingTextures;
            BasicLighting pendingLighting;
            float pendingGraphTime=0;
            bool pendingInjectLocalLights = false;
            float pendingSecondaryBounce = 0.0f;
            bool secondaryPass = false;
            glm::mat4 pendingShadowMatrix{1.0f};
            std::size_t nextShadowDraw = 0;
            std::uint32_t nextShadowIndex = 0;
            bool shadowReady = false;
            bool valid = false;
            bool rebuilding = false;
            // The surface cache's rolling refresh (VctSlabRegion): the next slab, and the frame of the last refresh.
            std::uint32_t cacheSlab = 0;
            std::uint64_t lastCacheRefreshFrame = 0;
        };
        std::array<VctCascade, 3> m_vctCascades;
        bool m_incrementalVctPublication = true;
        std::array<rhi::Texture, 6> m_vctRadianceAtlases;
        std::array<rhi::Texture, 6> m_vctInjectionAtlases;
        // One immutable direct-light snapshot and scratch output are shared by
        // all cascades. Completed secondary volumes remain readable during work.
        rhi::Texture m_vctSecondaryScratch;
        std::uint32_t m_vctBounceCascade = 3, m_vctNextBounceCascade = 0;
        std::uint64_t m_vctBounceLightingSignature = 0;
        std::vector<rhi::Buffer> m_vctBuffers;
        std::size_t m_vctBufferCursor = 0;
        std::uint32_t m_vctResolution = 0;
        std::uint32_t m_vctCascadeCount = 0;
        std::unique_ptr<PostProcessResourcePool> m_postProcessResourcePool;
        std::size_t m_postProcessBufferCursor = 0;
        std::uint8_t m_taaHistoryIndex = 0;
        rhi::Extent2D m_taaHistorySize{};
        bool m_taaHistoryValid = false;
        bool m_hadCameraComposition = false;
        rhi::TextureHandle m_temporalMetadata;
        glm::mat4 m_framePreviousViewProjection{1.0f};
        std::uint8_t m_exposureHistoryIndex = 0;
        bool m_exposureHistoryValid = false;
        rhi::Texture m_depthTarget;
        rhi::Texture m_temporalUpscalerOutput;
        // Render-resolution reactive mask an upscaler derives from translucent composition.
        rhi::Texture m_upscalerReactiveMask;
        rhi::Extent2D m_upscalerReactiveMaskSize;
        rhi::GraphicsPipeline m_particlePipeline;
        rhi::GraphicsPipeline m_particleBoundaryPipeline, m_particleBoundaryTwoSidedPipeline;
        std::array<rhi::Texture, 2> m_particleTransparencyDepth;
        rhi::GraphicsPipeline m_decalPipeline, m_decalSnapshotPipeline, m_decalBufferPipeline;
        // The decal buffer's albedo, normal and surface targets (DecalBufferConfig.h), at the render size; made on first use.
        std::array<rhi::Texture, 3> m_decalBufferTargets;
        rhi::Extent2D m_decalBufferSize;
        bool m_decalBufferActive = false;
        glm::mat4 m_decalViewProjection{1.0f};
        std::vector<rhi::Buffer> m_decalParameters;
        rhi::Texture m_decalColorSnapshot, m_decalAlbedoSnapshot;
        rhi::Extent2D m_decalSnapshotSize;
        rhi::GraphicsPipeline m_particleInstancedPipeline;
        rhi::Buffer m_particleQuadIndices;
        rhi::Buffer m_impostorCardIndices;
        std::vector<rhi::Buffer> m_particleInstances;
        std::vector<std::size_t> m_particleInstanceCapacities;
        rhi::Texture m_particleDepthCopy;
        rhi::Extent2D m_particleDepthSize;
        std::vector<rhi::Buffer> m_particleVertices;
        std::vector<std::size_t> m_particleVertexCapacities;
        std::vector<rhi::Buffer> m_particleParameters;
        std::uint64_t m_pointShadowSignature = 0;
        bool m_pointShadowCacheValid = false;
        rhi::Texture m_pointShadowColor;
        rhi::Texture m_pointShadowDepth;
        // Face slots of the local light shadow atlas (LocalShadowConfig.h): each shadowed point's six faces, then one per
        // atlas-shadowed spot. Placed per frame by PlanLocalShadowTiles; inactive slots draw nothing.
        std::array<rhi::Buffer, PLUTO_LOCAL_SHADOW_FACES> m_pointShadowCameras;
        std::array<ShadowFaceCache, PLUTO_LOCAL_SHADOW_FACES> m_pointShadowFaces;
        std::array<std::vector<std::size_t>, PLUTO_LOCAL_SHADOW_FACES> m_pointShadowFaceDraws;
        std::array<glm::mat4, PLUTO_LOCAL_SHADOW_FACES> m_localShadowMatrices{};
        std::array<rhi::Scissor, PLUTO_LOCAL_SHADOW_FACES> m_localShadowRegions{};
        std::array<bool, PLUTO_LOCAL_SHADOW_FACES> m_localShadowActive{};
        std::size_t m_localShadowFaceCount = 0;
        std::vector<std::uint32_t> m_localShadowRequestIds;
        // Stationary casters of each face, kept in a static copy of the atlas
        // and seeded in when a moving caster changes the face (PointShadowLayers).
        std::unique_ptr<PointShadowLayers> m_pointShadowLayers;
        rhi::Texture m_pointShadowStaticColor;
        rhi::Texture m_pointShadowStaticDepth;
        std::uint32_t m_pointShadowFaceSize = 512;
        struct PointShadowResources
        {
            rhi::Buffer material;
            std::vector<std::byte> materialBytes;
            std::vector<rhi::Buffer> objects;
            // Instanced draws: one block of up to 64 models per DrawIndexedInstanced.
            std::vector<rhi::Buffer> instanceChunks;
            std::vector<glm::mat4> models;
        };
        std::vector<PointShadowResources> m_pointShadowResources;
        std::array<rhi::Texture, 4> m_shadowColorTargets;
        std::array<rhi::Texture, 4> m_shadowDepthTargets;
        bool m_transparentBackground = false;
        std::array<std::uint32_t, 4> m_shadowResolutions{};
        std::array<std::uint64_t, 4> m_shadowContentSignatures{};
        std::array<std::uint64_t, 4> m_shadowInputSignatures{};
        std::array<bool, 4> m_shadowCacheValid{};
        std::uint32_t m_width = 0;
        std::uint32_t m_height = 0;
        std::uint32_t m_outputWidth = 0;
        std::uint32_t m_outputHeight = 0;
        std::uint32_t m_postProcessWidth = 0;
        std::uint32_t m_postProcessHeight = 0;
        rhi::TemporalUpscalerOptions m_upscalerOptions;
        float m_materialMipLodBias = 0.0f;
        // Requested by SetMaterialSampling, and what the material sampler was last built with.
        MaterialSampling m_materialSampling, m_appliedMaterialSampling;
        bool m_temporalUpscalerEvaluatedLastFrame = false;
        std::uint64_t m_frameIndex = 0;
        glm::mat4 m_inverseViewProjection{1.0f};
        glm::mat4 m_postProcessView{1.0f};
        glm::mat4 m_postProcessProjection{1.0f};
        glm::vec4 m_postProcessCameraPosition{0.0f};
        glm::mat4 m_previousMotionViewProjection{1.0f};
        std::vector<glm::mat4> m_previousModels;
        bool m_hasPreviousFrame = false;
        float m_previousGraphTime = 0.0f;
        // This frame's wind (BasicLighting::wind at the shader-graph clock), set before any pass records.
        FoliageWindFrame m_foliageWind{};
        rhi::TextureHandle m_outputColor;
        std::string m_submissionLabel = "Scene";
        BasicRendererFrameStats m_frameStats;
        BasicRendererTimingStats m_timingStats;
    };
}
