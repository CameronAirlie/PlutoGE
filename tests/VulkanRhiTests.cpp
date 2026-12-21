#include "SsaoRenderingChecks.h"
#include "ContactShadowRenderingChecks.h"
#include "AreaLightRenderingChecks.h"
#include "MaterialOcclusionRenderingChecks.h"
#include "SurfaceWetnessChecks.h"
#include "TwoSidedShadingChecks.h"
#include "FoliageTransmissionChecks.h"
#include "SurfaceLayerRenderingChecks.h"
#include "RectLightRenderingChecks.h"
#include "RayTracingChecks.h"
#include "SurfaceCacheRenderingChecks.h"
#include "IblRenderingChecks.h"
#include "AdaptiveProbeRenderingChecks.h"
#include "ReflectionCaptureBenchmark.h"
#include "AdaptiveProbeBenchmark.h"
#include "ProbeDebugRenderingChecks.h"
#include "OrthographicUpscalerChecks.h"
#include "CameraStackRenderingChecks.h"
#include "RenderTextureRenderingChecks.h"
#include "FogRenderingChecks.h"
#include "FogAmbientVolumeChecks.h"
#include "FogSkyOcclusionChecks.h"
#include "FogMediaChecks.h"
#include "DistantShadowChecks.h"
#include "CloudShadowChecks.h"
#include "CloudTemporalChecks.h"
#include "InstanceLodChecks.h"
#include "FoliageWindRenderingChecks.h"
#include "DetailGrassRenderingChecks.h"
#include "ImpostorChecks.h"
#include "EditorFoliageChecks.h"
#include "GpuInstanceCullingChecks.h"
#include "GpuInstanceBatchingChecks.h"
#include "CloudTransformChecks.h"
#include "Fsr2RenderingChecks.h"
#include "GeometryDiagnosticChecks.h"
#include "LightmapDebugViewChecks.h"
#include "GlassRenderingChecks.h"
#include "TransparencyDepthRenderingChecks.h"
#include "EmissionTextureRenderingChecks.h"
#include "TerrainLayerRenderingChecks.h"
#include "OcclusionRenderingChecks.h"
#include "OpaqueBatchingChecks.h"
#include "ParallelRecordingChecks.h"
#include "RenderThreadChecks.h"
#include "GeometryArenaChecks.h"
#include "SurfaceSpecializationChecks.h"
#include "PipelineStandInChecks.h"
#include "DirectionalShadowMaskChecks.h"
#include "OutlineRenderingChecks.h"
#include "SceneOutlineRenderingChecks.h"
#include "ParticlePointRenderingChecks.h"
#include "ParticleScatteringRenderingChecks.h"
#include "DecalRenderingChecks.h"
#include "AnisotropyRenderingChecks.h"
#include "AutoExposureChecks.h"
#include "LensFlareChecks.h"
#include "SeeThroughRenderingChecks.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PreparationCacheChecks.h"
#include "RenderOptimizationChecks.h"
#include "ShaderGraphRenderingChecks.h"
#include "SourceTextureRefreshRenderingChecks.h"
#include "TextureStreamingRenderingChecks.h"
#include "MeshReplacementRenderingChecks.h"
#include "StreamedLightmapUploadChecks.h"
#include "ShaderGraphVariantChecks.h"
#include "ShadowFilteringChecks.h"
#include "OpaqueShadowBatchingChecks.h"
#include "LightClusterChecks.h"
#include "GpuDrivenOpaqueChecks.h"
#include "SkinningRenderingChecks.h"
#include "GpuSkinningChecks.h"
#include "BufferUploadChecks.h"
#include "SkyQuadratureChecks.h"
#include "NightSkyChecks.h"
#include "AtmosphereChecks.h"
#include "HdrOutputChecks.h"
#include "ShadowFaceCullingChecks.h"
#include "PostPassFusionChecks.h"
#include "ComputeTaaChecks.h"
#include "SsrRenderingChecks.h"
#include "TemporalMotionRenderingChecks.h"
#include "TextureMipRenderingChecks.h"
#include "CompressedTextureRenderingChecks.h"
#include "RenderScaleChecks.h"
#include "DeferredCaptureChecks.h"
#include "DeferredLocalLightChecks.h"
#include "PrepassedCoverageChecks.h"
#include "GlobalIlluminationRenderingChecks.h"
#include "RayTracedReflectionChecks.h"
#include "LightOcclusionRenderingChecks.h"
#include "VoxelSceneChecks.h"
#include "VirtualShadowPerformanceChecks.h"
#include "VirtualShadowStaticLayerChecks.h"
#include "VsmOnlyRenderingChecks.h"
#include "ContactHardeningShadowChecks.h"
#include "LightProfileRenderingChecks.h"
#include "DisabledEffectRenderingChecks.h"
#include "VsmMembershipChecks.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include <glm/gtc/matrix_transform.hpp>

namespace
{
    std::vector<std::uint32_t> ReadSpirv(const char *name, const std::filesystem::path &directory = PLUTO_RHI_TEST_SHADER_DIR)
    {
        auto path=directory/name;
        if (directory==std::filesystem::path(PLUTO_RHI_TEST_SHADER_DIR))
            if (const char *reference=std::getenv("PLUTO_TEST_SHADER_REFERENCE"); reference && std::filesystem::exists(std::filesystem::path(reference)/name))
                path=std::filesystem::path(reference)/name;
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            return {};
        const auto size = input.tellg();
        std::vector<std::uint32_t> words(static_cast<std::size_t>(size) / sizeof(std::uint32_t));
        input.seekg(0);
        input.read(reinterpret_cast<char *>(words.data()), size);
        return words;
    }
}

int main(int argc, char **argv)
{
    using namespace PlutoGE::render;
    try
    {
        rhi::vulkan::VulkanDevice device;
        if (argc > 1 && std::string_view(argv[1]) == "--prepared-normal-mips")
        {
            // A complete packed normal mip chain (2x2 then 1x1) uploads as given; a chain one byte short is
            // rejected instead of being read past its end.
            std::vector<std::byte> packed(16, std::byte{0});
            packed.resize(20, std::byte{128});
            const rhi::TextureDescriptor descriptor{2, 2, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled,
                "Prepared mip upload", false, 1, false, 0, true, true};
            {
                rhi::Texture texture(device, device.CreateTexture(descriptor, packed));
                if (!texture.Get()) return 4;
            }
            packed.pop_back();
            try { rhi::Texture invalid(device, device.CreateTexture(descriptor, packed)); }
            catch (const std::invalid_argument &) { return 0; }
            return 5;
        }
        BasicRendererShaderPackage shaders;
        shaders.vertex.spirv = ReadSpirv("BasicLit.vertex.spv");
        shaders.skyQuadrature = { { .spirv = ReadSpirv("SkyQuadrature.vertex.spv") }, { .spirv = ReadSpirv("SkyQuadrature.fragment.spv") } };
        shaders.skyAtmosphere = { { .spirv = ReadSpirv("PhysicalSkyAtmosphere.vertex.spv") }, { .spirv = ReadSpirv("PhysicalSkyAtmosphere.fragment.spv") } };
        shaders.atmosphereLuts = { { { .spirv = ReadSpirv("AtmosphereTransmittance.fragment.spv") }, { .spirv = ReadSpirv("AtmosphereMultipleScattering.fragment.spv") },
                                     { .spirv = ReadSpirv("AtmosphereSkyView.fragment.spv") }, { .spirv = ReadSpirv("AtmosphereAerialPerspective.fragment.spv") } } };
        shaders.cloudShadow = { { .spirv = ReadSpirv("CloudShadow.vertex.spv") }, { .spirv = ReadSpirv("CloudShadow.fragment.spv") } };
        shaders.cloudTemporal = { { .spirv = ReadSpirv("CloudTemporal.vertex.spv") }, { .spirv = ReadSpirv("CloudTemporal.fragment.spv") } };
        shaders.directionalShadowMask = { { .spirv = ReadSpirv("DirectionalShadowMask.vertex.spv") },
                                          { .spirv = ReadSpirv("DirectionalShadowMask.fragment.spv") } };
        shaders.deferredSurfaceLighting = { { .spirv = ReadSpirv("DeferredSurfaceLighting.vertex.spv") },
                                            { .spirv = ReadSpirv("DeferredSurfaceLighting.fragment.spv") } };
        shaders.deferredSurfaceLightingReflections = { { .spirv = ReadSpirv("DeferredSurfaceLightingReflections.vertex.spv") },
                                                       { .spirv = ReadSpirv("DeferredSurfaceLightingReflections.fragment.spv") } };
        shaders.ssrStages[0] = {{.spirv = ReadSpirv("SSRTrace.vertex.spv")}, {.spirv = ReadSpirv("SSRTrace.fragment.spv")}};
        shaders.ssrStages[1] = {{.spirv = ReadSpirv("SSRResolve.vertex.spv")}, {.spirv = ReadSpirv("SSRResolve.fragment.spv")}};
        shaders.ssrStages[2] = {{.spirv = ReadSpirv("SSRFilter.vertex.spv")}, {.spirv = ReadSpirv("SSRFilter.fragment.spv")}};
        shaders.ssrStages[4] = {{.spirv = ReadSpirv("SSRFilterVertical.vertex.spv")}, {.spirv = ReadSpirv("SSRFilterVertical.fragment.spv")}};
        shaders.ssrStages[3] = {{.spirv = ReadSpirv("SSRTraceReduced.vertex.spv")}, {.spirv = ReadSpirv("SSRTraceReduced.fragment.spv")}};
        shaders.ssrTrace.spirv = ReadSpirv("SSRStochasticTrace.compute.spv");
        shaders.reflectionCapturePrefilter.spirv = ReadSpirv("ReflectionCapturePrefilter.compute.spv");
        shaders.rayTracedReflections.spirv = ReadSpirv("RayTracedReflections.compute.spv");
        shaders.rayTracedReflectionsTextured.spirv = ReadSpirv("RayTracedReflectionsTextured.compute.spv");
        shaders.ssrReuse = {{.spirv = ReadSpirv("SSRReuse.vertex.spv")}, {.spirv = ReadSpirv("SSRReuse.fragment.spv")}};
        shaders.ssrTemporal = {{.spirv = ReadSpirv("SSRTemporal.vertex.spv")}, {.spirv = ReadSpirv("SSRTemporal.fragment.spv")}};
        shaders.ssrComposite = {{.spirv = ReadSpirv("SSRComposite.vertex.spv")}, {.spirv = ReadSpirv("SSRComposite.fragment.spv")}};
        shaders.instancedVertex.spirv = ReadSpirv("BasicLitInstanced.vertex.spv");
        shaders.fragment.spirv = ReadSpirv("BasicLit.fragment.spv");
        shaders.transparentFragment.spirv = ReadSpirv("Glass.fragment.spv");
        shaders.particleBoundaryFragment.spirv = ReadSpirv("ParticleBoundary.fragment.spv");
        shaders.glassSceneCopy.vertex.spirv = ReadSpirv("GlassSceneCopy.vertex.spv");
        shaders.glassSceneCopy.fragment.spirv = ReadSpirv("GlassSceneCopy.fragment.spv");
        shaders.glassColorCopy.vertex.spirv = ReadSpirv("GlassColorCopy.vertex.spv");
        shaders.glassColorCopy.fragment.spirv = ReadSpirv("GlassColorCopy.fragment.spv");
        shaders.glassDepthCopy.vertex.spirv = ReadSpirv("GlassDepthCopy.vertex.spv");
        shaders.glassDepthCopy.fragment.spirv = ReadSpirv("GlassDepthCopy.fragment.spv");

        shaders.shadowVertex.spirv = ReadSpirv("DirectionalShadow.vertex.spv");
        shaders.shadowInstancedVertex.spirv = ReadSpirv("DirectionalShadowInstanced.vertex.spv");
        shaders.shadowFragment.spirv = ReadSpirv("DirectionalShadow.fragment.spv");
        shaders.maskedShadowFragment.spirv = ReadSpirv("DirectionalShadowMasked.fragment.spv");
        shaders.occlusion.vertex.spirv = ReadSpirv("OcclusionDepth.vertex.spv");
        shaders.occlusion.fragment.spirv = ReadSpirv("OcclusionDepth.fragment.spv");
        shaders.occlusion.reduce.spirv = ReadSpirv("OcclusionReduce.compute.spv");
        shaders.occlusion.test.spirv = ReadSpirv("OcclusionTest.compute.spv");
        shaders.lightClusterCulling.spirv = ReadSpirv("LightClusterCulling.compute.spv");
        shaders.bindless.vertex.spirv = ReadSpirv("BasicLitBindless.vertex.spv");
        shaders.bindless.colorVertex.spirv = ReadSpirv("BasicLitBindlessColor.vertex.spv");
        shaders.bindless.fragments[0].spirv = ReadSpirv("BasicLitBindless.fragment.spv");
        shaders.bindless.fragments[1].spirv = ReadSpirv("BasicLitBindlessColor.fragment.spv");
        shaders.bindless.fragments[2].spirv = ReadSpirv("BasicLitBindlessColorMotion.fragment.spv");
        shaders.bindless.fragments[3].spirv = ReadSpirv("BasicLitBindlessIndirect.fragment.spv");
        shaders.bindless.visibility.spirv = ReadSpirv("GpuDrivenVisibility.compute.spv");
        shaders.detailGrass.generate.spirv = ReadSpirv("DetailGrassGenerate.compute.spv");
        shaders.detailGrass.vertex.spirv = ReadSpirv("BasicLitGrass.vertex.spv");
        shaders.detailGrass.colorVertex.spirv = ReadSpirv("BasicLitGrassColor.vertex.spv");
        shaders.detailGrass.fragment.spirv = ReadSpirv("BasicLitGrass.fragment.spv");
        shaders.detailGrass.coverageFragment.spirv = ReadSpirv("BasicLitGrassCoverage.fragment.spv");
        shaders.detailGrass.indirectFragment.spirv = ReadSpirv("BasicLitGrassIndirect.fragment.spv");
        shaders.detailGrass.compactFragments[0].spirv = ReadSpirv("BasicLitGrassColor.fragment.spv");
        shaders.detailGrass.compactFragments[1].spirv = ReadSpirv("BasicLitGrassColorMotion.fragment.spv");
        const std::array<const char *, 7> vsmCompute{"VSMReset", "VSMRequest", "VSMAllocate", "VSMSignature", "VSMBudget", "VSMBin", "VSMPublish"};
        for (std::size_t index = 0; index < vsmCompute.size(); ++index)
            shaders.virtualShadows.compute[index].spirv = ReadSpirv((std::string(vsmCompute[index]) + ".compute.spv").c_str());
        const auto &vsmRaster = VirtualShadowShaders::RasterModules;
        for (std::size_t index = 0; index < vsmRaster.size(); ++index)
        {
            shaders.virtualShadows.raster[index * 2].spirv = ReadSpirv((std::string(vsmRaster[index]) + ".vertex.spv").c_str());
            shaders.virtualShadows.raster[index * 2 + 1].spirv = ReadSpirv((std::string(vsmRaster[index]) + ".fragment.spv").c_str());
        }
        shaders.displayOutput.vertex.spirv = ReadSpirv("DisplayOutput.vertex.spv");
        shaders.displayOutput.fragment.spirv = ReadSpirv("DisplayOutput.fragment.spv");
        shaders.displayOutputHdr = { { .spirv = ReadSpirv("DisplayOutputHdr.vertex.spv") }, { .spirv = ReadSpirv("DisplayOutputHdr.fragment.spv") } };
        shaders.outline = {{.spirv = ReadSpirv("SelectionOutline.vertex.spv")}, {.spirv = ReadSpirv("SelectionOutline.fragment.spv")}};
        shaders.backgroundMotion = {{.spirv = ReadSpirv("BackgroundMotion.vertex.spv")}, {.spirv = ReadSpirv("BackgroundMotion.fragment.spv")}};
        shaders.upscalerSharpening = {{.spirv = ReadSpirv("UpscalerSharpening.vertex.spv")}, {.spirv = ReadSpirv("UpscalerSharpening.fragment.spv")}};
        const auto loadPostProcess = [&](BasicPostProcessEffectType type, const char *module)
        {
            auto &shader = shaders.postProcess[static_cast<std::size_t>(type)];
            shader.vertex.spirv = ReadSpirv((std::string(module) + ".vertex.spv").c_str());
            shader.fragment.spirv = ReadSpirv((std::string(module) + ".fragment.spv").c_str());
        };
        loadPostProcess(BasicPostProcessEffectType::TAA, "TAA");
        const auto fullscreen = [&](const char *module) -> BasicPostProcessShaderPackage
        {
            return {{.spirv = ReadSpirv((std::string(module) + ".vertex.spv").c_str())},
                    {.spirv = ReadSpirv((std::string(module) + ".fragment.spv").c_str())}};
        };
        shaders.ssgiTrace.spirv = ReadSpirv("SSGITrace.compute.spv");
        shaders.ssgiFilter = fullscreen("SSGIFilter");
        shaders.ssgiTemporal = fullscreen("SSGITemporal");
        shaders.ssgiComposite = fullscreen("SSGIComposite");
        shaders.ddgi = {.trace = {.spirv = ReadSpirv("DDGIVoxelTrace.compute.spv")},
                        .visibility = {.spirv = ReadSpirv("DDGIVoxelVisibility.compute.spv")},
                        .reset = {.spirv = ReadSpirv("DDGIProbeReset.compute.spv")},
                        .state = {.spirv = ReadSpirv("DDGIProbeState.compute.spv")},
                        .blendIrradiance = {.spirv = ReadSpirv("DDGIBlendIrradiance.compute.spv")},
                        .blendDistance = {.spirv = ReadSpirv("DDGIBlendDistance.compute.spv")},
                        .blendRadiance = {.spirv = ReadSpirv("DDGIBlendRadiance.compute.spv")},
                        .apply = fullscreen("DDGIApply"), .probes = fullscreen("DDGIProbes"),
                        .gather = fullscreen("DDGIGather"), .upsampledApply = fullscreen("DDGIUpsampledApply"),
                        .rayQueryTrace = {.spirv = ReadSpirv("DDGIRayQueryTrace.compute.spv")},
                        .rayQueryTraceTextured = {.spirv = ReadSpirv("DDGIRayQueryTraceTextured.compute.spv")},
                        .rayQueryVisibility = {.spirv = ReadSpirv("DDGIRayQueryVisibility.compute.spv")},
                        .reflectionTrace = {.spirv = ReadSpirv("DDGIReflectionTrace.compute.spv")}};
        loadPostProcess(BasicPostProcessEffectType::SSR, "SSR");
        loadPostProcess(BasicPostProcessEffectType::VolumetricFog, "VolumetricFog");
        loadPostProcess(BasicPostProcessEffectType::PhysicalSky, "PhysicalSky");
        shaders.volumetricTrace[0].vertex.spirv = ReadSpirv("VolumetricFogTrace.vertex.spv");
        shaders.volumetricTrace[0].fragment.spirv = ReadSpirv("VolumetricFogTrace.fragment.spv");
        shaders.fogFroxels = {{.spirv = ReadSpirv("VolumetricFogFroxels.vertex.spv")}, {.spirv = ReadSpirv("VolumetricFogFroxels.fragment.spv")}};
        shaders.fogFroxelMarch[0] = {{.spirv = ReadSpirv("VolumetricFogFroxelApply.vertex.spv")}, {.spirv = ReadSpirv("VolumetricFogFroxelApply.fragment.spv")}};
        shaders.fogFroxelMarch[1] = {{.spirv = ReadSpirv("VolumetricFogFroxelTrace.vertex.spv")}, {.spirv = ReadSpirv("VolumetricFogFroxelTrace.fragment.spv")}};
        const auto spirvPass = [&](const char *name) -> BasicPostProcessShaderPackage
        {
            const std::string module(name);
            return {{.spirv = ReadSpirv((module + ".vertex.spv").c_str())}, {.spirv = ReadSpirv((module + ".fragment.spv").c_str())}};
        };
        shaders.fogMedia.march = {spirvPass("VolumetricFogMedia"), spirvPass("VolumetricFogTraceMedia")};
        shaders.fogMedia.froxels = spirvPass("VolumetricFogFroxelsMedia");
        shaders.fogMedia.froxelMarch = {spirvPass("VolumetricFogFroxelApplyMedia"), spirvPass("VolumetricFogFroxelTraceMedia")};
        shaders.fogScattering = spirvPass("VolumetricFogScattering");
        shaders.fogProbeLight = spirvPass("VolumetricFogProbeLight");
        shaders.fogHazeShare = spirvPass("VolumetricFogHazeShare");
        shaders.fogMedia.scattering = spirvPass("VolumetricFogScatteringMedia");
        shaders.volumetricComposite.vertex.spirv = ReadSpirv("VolumetricComposite.vertex.spv");
        shaders.volumetricComposite.fragment.spirv = ReadSpirv("VolumetricComposite.fragment.spv");
        loadPostProcess(BasicPostProcessEffectType::ToneMapping, "ToneMapping");
        loadPostProcess(BasicPostProcessEffectType::GammaCorrection, "GammaCorrection");
        loadPostProcess(BasicPostProcessEffectType::FXAA, "FXAA");
        loadPostProcess(BasicPostProcessEffectType::ColorGrading, "ColorGrading");
        loadPostProcess(BasicPostProcessEffectType::ChromaticAberration, "ChromaticAberration");
        loadPostProcess(BasicPostProcessEffectType::MotionBlur, "MotionBlur");
        // The shipped package fuses tone and color passes; other checks here compare against separate passes.
        if (argc > 1 && std::string_view(argv[1]) == "--post-pass-fusion")
            shaders.fusedColor = spirvPass("FusedColor");
        constexpr std::array<const char *, 4> bloomModules{
            "BloomPrefilter", "BloomDownsample", "BloomUpsample", "BloomComposite"};
        for (std::size_t index = 0; index < bloomModules.size(); ++index)
        {
            shaders.bloom[index].vertex.spirv = ReadSpirv((std::string(bloomModules[index]) + ".vertex.spv").c_str());
            shaders.bloom[index].fragment.spirv = ReadSpirv((std::string(bloomModules[index]) + ".fragment.spv").c_str());
        }
        constexpr std::array<const char *, 6> lensFlareModules{
            "LensFlarePrefilter", "LensFlareDownsample", "LensFlareSprites", "LensFlareStreak", "LensFlareGhosts",
            "LensFlareComposite"};
        for (std::size_t index = 0; index < lensFlareModules.size(); ++index)
            shaders.lensFlare[index] = spirvPass(lensFlareModules[index]);
        shaders.indirectFragments[0].spirv = ReadSpirv("BasicLitIndirect.fragment.spv");
        shaders.indirectFragments[1].spirv = ReadSpirv("BasicLitStandardIndirect.fragment.spv");
        shaders.ssaoDenoise.vertex.spirv=ReadSpirv("SSAODenoise.vertex.spv");
        shaders.ssaoDenoise.fragment.spirv=ReadSpirv("SSAODenoise.fragment.spv");
        shaders.ssaoUpsample.vertex.spirv=ReadSpirv("SSAOUpsample.vertex.spv");
        shaders.ssaoUpsample.fragment.spirv=ReadSpirv("SSAOUpsample.fragment.spv");
        shaders.lightVisibility = {.contact = {.spirv = ReadSpirv("LightVisibility.compute.spv")},
                                   .voxel = {.spirv = ReadSpirv("LightVisibilityVoxel.compute.spv")},
                                   .rayQuery = {.spirv = ReadSpirv("LightVisibilityRayQuery.compute.spv")}};
        shaders.screenSpaceGuide.spirv = ReadSpirv("ScreenSpaceGuide.compute.spv");
        shaders.screenSpaceGuideHierarchy.spirv = ReadSpirv("ScreenSpaceGuideHierarchy.compute.spv");
        constexpr std::array<const char *, 3> ssaoModules{
            "SSAO", "SSAOResolve", "SSAOHorizon"};
        for (std::size_t index = 0; index < ssaoModules.size(); ++index)
        {
            shaders.ssao[index].vertex.spirv = ReadSpirv((std::string(ssaoModules[index]) + ".vertex.spv").c_str());
            shaders.ssao[index].fragment.spirv = ReadSpirv((std::string(ssaoModules[index]) + ".fragment.spv").c_str());
        }
        shaders.vctCompute[0].spirv = ReadSpirv("VCTResolve.compute.spv");
        shaders.vctCompute[1].spirv = ReadSpirv("VCTDirectionalMip.compute.spv");
        shaders.vctCompute[2].spirv = ReadSpirv("VCTBounceUpdate.compute.spv");
        shaders.vctCompute[3].spirv = ReadSpirv("VCTRelight.compute.spv");
        // DDGI's surface cache (off unless a check turns DdgiSettings::surfaceCache on).
        shaders.surfaceCache.captureVertex.spirv = ReadSpirv("SurfaceCacheCapture.vertex.spv");
        shaders.surfaceCache.captureFragment.spirv = ReadSpirv("SurfaceCacheCapture.fragment.spv");
        shaders.surfaceCache.lighting.spirv = ReadSpirv("SurfaceCacheLighting.compute.spv");
        shaders.surfaceCache.vctRelight.spirv = ReadSpirv("VCTRelightSurfaceCache.compute.spv");
        shaders.surfaceCache.debug = {{.spirv = ReadSpirv("SurfaceCacheDebug.vertex.spv")},
                                      {.spirv = ReadSpirv("SurfaceCacheDebug.fragment.spv")}};
        shaders.vctVoxelization.vertexShader.spirv = ReadSpirv("VCTVoxelize.vertex.spv");
        shaders.vctVoxelization.geometryShader.spirv = ReadSpirv("VCTVoxelize.geometry.spv");
        shaders.vctVoxelization.fragmentShader.spirv = ReadSpirv("VCTVoxelize.fragment.spv");
        shaders.particles.vertexShader.spirv = ReadSpirv("Particles.vertex.spv");
        shaders.particleInstancedVertex.spirv = ReadSpirv("ParticlesInstanced.vertex.spv");
        shaders.decals = { { .spirv = ReadSpirv("Decals.vertex.spv") }, { .spirv = ReadSpirv("Decals.fragment.spv") } };
        shaders.decalSnapshot = { { .spirv = ReadSpirv("DecalSnapshot.vertex.spv") }, { .spirv = ReadSpirv("DecalSnapshot.fragment.spv") } };
        shaders.lightCookieCopy = { { .spirv = ReadSpirv("LightCookieCopy.vertex.spv") }, { .spirv = ReadSpirv("LightCookieCopy.fragment.spv") } };
        shaders.autoExposure[0] = {{.spirv = ReadSpirv("AutoExposureMeter.vertex.spv")}, {.spirv = ReadSpirv("AutoExposureMeter.fragment.spv")}};
        shaders.autoExposure[1] = {{.spirv = ReadSpirv("AutoExposureApply.vertex.spv")}, {.spirv = ReadSpirv("AutoExposureApply.fragment.spv")}};
        shaders.autoExposureHistogram[0].spirv = ReadSpirv("AutoExposureHistogramClear.compute.spv");
        shaders.taaCompute.spirv = ReadSpirv("TAACompute.compute.spv");
        shaders.autoExposureHistogram[1].spirv = ReadSpirv("AutoExposureHistogramBuild.compute.spv");
        shaders.decalBuffer = { { .spirv = ReadSpirv("DecalBuffer.vertex.spv") }, { .spirv = ReadSpirv("DecalBuffer.fragment.spv") } };
        shaders.particles.fragmentShader.spirv = ReadSpirv("Particles.fragment.spv");
        LoadRenderOptimizationShaders(shaders);
        if (argc > 1 && std::string_view(argv[1]) == "--source-texture-refresh")
        {
            CheckSourceTextureRefreshRendering(device, shaders, [&](auto texture, unsigned, unsigned)
            { return device.ReadTextureRgba8(texture); });
            CheckTextureResolutionRendering(device, shaders, [&](auto texture, unsigned, unsigned)
            { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--texture-streaming")
        {
            CheckTextureStreamingRendering(device, shaders, [&](auto texture, unsigned, unsigned)
            { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--mesh-replacement")
        {
            CheckMeshReplacementRendering(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--streamed-lightmap-upload")
        {
            CheckStreamedLightmapUpload(device, shaders);
            return 0;
        }
        BasicRenderer renderer;
        if (argc > 2 && std::string_view(argv[2]) == "--geometry-reference")
            renderer.SetGeometryOptimizations(false, false, false);
        if (argc > 2 && std::string_view(argv[2]) == "--geometry-no-prepass")
            renderer.SetGeometryOptimizations(true, false, true);
        if (argc > 3 && std::string_view(argv[3]) == "--reference-stages") shaders.ssrStages = {};
        if (!renderer.Initialize(device, shaders) || !renderer.Resize(96, 64))
            return 1;

        if (argc > 1 && std::string_view(argv[1]) == "--pipeline-stand-ins")
        {
            CheckPipelineStandIns(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--shadow-mask")
        {
            CheckDirectionalShadowMask(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }

        // Before the other checks: parallel and streamed recording must match serial, bound recording exactly.
        if (argc <= 1)
        {
            CheckParallelRecording(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            CheckRenderThreadRecording(device, shaders);
            CheckGeometryArena(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            CheckSurfaceSpecialization(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            CheckDirectionalShadowMask(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
        }

        if (argc > 1 && std::string_view(argv[1]) == "--geometry-diagnostics")
        {
            CheckGeometryDiagnostics(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--occlusion")
        {
            CheckOcclusionRendering(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--shader-graphs")
        {
            CheckShaderGraphRendering(renderer, device, [&](auto texture)
            {
                return device.ReadTextureRgba8(texture);
            });
            CheckShaderGraphVariantRendering(device, shaders, [&](auto texture)
            {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--outline")
        {
            CheckOutlineRendering(renderer, [&](rhi::TextureHandle texture)
            {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--scene-outline")
        {
            CheckSceneOutlineRendering(device, shaders, [&](rhi::TextureHandle texture)
            {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--screen-outline")
        {
            CheckScreenOutlineRendering(renderer, [&](rhi::TextureHandle texture)
            {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssao-only")
        {
            CheckSsaoRendering(renderer,device);
            CheckSsaoThickness(renderer,device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssgi-only")
        {
            CheckSsgiRendering(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--gi-performance")
        {
            CheckGlobalIlluminationPerformance(renderer, device, {1920, 1080});
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--foliage-transmission")
        {
            CheckFoliageDirectTransmission(renderer, device);
            CheckFoliageCrownNormals(renderer, device);
            CheckFoliageCanopyGi(renderer, device, DdgiRaySource::Voxels);
            if (device.GetRayTracingSupport().supported)
                CheckFoliageCanopyGi(renderer, device, DdgiRaySource::Hardware);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-leakage")
        {
            CheckDdgiLeakage(renderer, device, true);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-surface-cache-leak")
        {
            CheckDdgiSurfaceCacheLeak(renderer, device, true);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ray-traced-scene")
        {
            CheckRayTracedSceneReuse(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ray-traced-reflections")
        {
            CheckRayTracedReflections(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-cloud-bounce")
        {
            CheckDdgiCloudShadedBounce(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-moving-camera")
        {
            CheckDdgiMovingCamera(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--traced-shadows")
        {
            // Hardware rays where the device has them, and voxels everywhere.
            (void)CheckTracedLightShadows(renderer, device, DdgiRaySource::Hardware);
            return CheckTracedLightShadows(renderer, device, DdgiRaySource::Voxels) ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-only")
        {
            CheckDdgiRendering(renderer, device);
            CheckDdgiFallbackProbes(renderer, device);
            CheckDdgiProbeReactivation(renderer, device);
            CheckDdgiViewIndependence(renderer, device);
            CheckDdgiLeakage(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssao-performance")
        {
            // ThirdPersonProject's FSR2 Quality input at 720p, and the SSR capture size.
            for (const auto extent : {rhi::Extent2D{853, 480}, rhi::Extent2D{1690, 934}})
                CheckSsaoPerformance(renderer, device, extent);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--adaptive-probe-bench")
        {
            auto resolveShaders = shaders;
            for (auto [package, name] : {std::pair{&resolveShaders.diffuseProbeTrace, "DiffuseProbeTrace"},
                                         std::pair{&resolveShaders.diffuseProbeComposite, "DiffuseProbeComposite"},
                                         std::pair{&resolveShaders.diffuseProbeTraceReflections, "DiffuseProbeTraceReflections"},
                                         std::pair{&resolveShaders.diffuseProbeCompositeReflections, "DiffuseProbeCompositeReflections"}})
                *package = {{.spirv = ReadSpirv((std::string(name) + ".vertex.spv").c_str())},
                            {.spirv = ReadSpirv((std::string(name) + ".fragment.spv").c_str())}};
            BenchmarkAdaptiveProbes(device, resolveShaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--reflection-capture-bench")
        {
            BenchmarkReflectionCaptures(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ibl-only")
        {
            auto reference = shaders;
            if (argc > 2)
            {
                const std::filesystem::path directory(argv[2]);
                reference.fragment.spirv = ReadSpirv("BasicLit.fragment.spv", directory);
                reference.standardFragment.spirv = ReadSpirv("BasicLitStandard.fragment.spv", directory);
                reference.transparentFragment.spirv = ReadSpirv("Glass.fragment.spv", directory);
                reference.compactFragments[0][0].spirv = ReadSpirv("BasicLitColor.fragment.spv", directory);
                reference.compactFragments[0][1].spirv = ReadSpirv("BasicLitColorMotion.fragment.spv", directory);
                reference.compactFragments[1][0].spirv = ReadSpirv("BasicLitStandardColor.fragment.spv", directory);
                reference.compactFragments[1][1].spirv = ReadSpirv("BasicLitStandardColorMotion.fragment.spv", directory);
                if (reference.fragment.spirv.empty() || reference.standardFragment.spirv.empty())
                    throw std::runtime_error("Reference ambient shaders are missing");
                shaders.standardFragment.spirv = ReadSpirv("BasicLitStandard.fragment.spv");
            }
            CheckIblRendering(device, shaders, argc > 2 ? &reference : nullptr);
            // The deferred probe resolve is exercised only here; other checks keep the forward path.
            auto resolveShaders = shaders;
            for (auto [package, name] : {std::pair{&resolveShaders.diffuseProbeTrace, "DiffuseProbeTrace"},
                                         std::pair{&resolveShaders.diffuseProbeComposite, "DiffuseProbeComposite"},
                                         std::pair{&resolveShaders.diffuseProbeTraceReflections, "DiffuseProbeTraceReflections"},
                                         std::pair{&resolveShaders.diffuseProbeCompositeReflections, "DiffuseProbeCompositeReflections"}})
                *package = {{.spirv = ReadSpirv((std::string(name) + ".vertex.spv").c_str())},
                            {.spirv = ReadSpirv((std::string(name) + ".fragment.spv").c_str())}};
            CheckBakedEnvironmentRendering(device, resolveShaders, [&](rhi::TextureHandle texture) {
                return std::to_integer<unsigned>(device.ReadTextureRgba8(texture).at((16*32+16)*4+3)) / 255.0f; });
            CheckAdaptiveProbeRendering(device, resolveShaders, [&](rhi::TextureHandle texture) {
                return std::to_integer<unsigned>(device.ReadTextureRgba8(texture).at((16*32+16)*4+3)) / 255.0f; });
            CheckProbeDebugSpheres(device, resolveShaders);
            CheckRealtimeReflectionCaptures(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--adaptive-probes")
        {
            auto resolveShaders = shaders;
            for (auto [package, name] : {std::pair{&resolveShaders.diffuseProbeTrace, "DiffuseProbeTrace"},
                                         std::pair{&resolveShaders.diffuseProbeComposite, "DiffuseProbeComposite"},
                                         std::pair{&resolveShaders.diffuseProbeTraceReflections, "DiffuseProbeTraceReflections"},
                                         std::pair{&resolveShaders.diffuseProbeCompositeReflections, "DiffuseProbeCompositeReflections"}})
                *package = {{.spirv = ReadSpirv((std::string(name) + ".vertex.spv").c_str())},
                            {.spirv = ReadSpirv((std::string(name) + ".fragment.spv").c_str())}};
            CheckAdaptiveProbeRendering(device, resolveShaders, [&](rhi::TextureHandle texture) {
                return std::to_integer<unsigned>(device.ReadTextureRgba8(texture).at((16*32+16)*4+3)) / 255.0f; });
            std::cout << "PASS adaptive probe volume rendering\n";
            CheckProbeDebugSpheres(device, resolveShaders);
            std::cout << "PASS probe debug spheres\n";
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--realtime-captures")
        {
            CheckRealtimeReflectionCaptures(device, shaders);
            return 0;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--transparency-only" ||
                         std::string_view(argv[1]) == "--glass-only"))
        {
            const auto read = [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); };
            CheckGlassRendering(renderer, read);
            if (std::string_view(argv[1]) == "--glass-only") return 0;
            CheckTransparencyDepth(renderer, device, read);
            CheckEmissionTexture(renderer, device, read);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--terrain-layers")
        {
            const auto load = [](const char *module, const char *stage) {
                return rhi::GraphicsPipelineDescriptor::ShaderCode{.spirv = ReadSpirv((std::string(module) + "." + stage + ".spv").c_str())};
            };
            shaders.terrain = {
                .vertices = {load("BasicLitTerrain", "vertex"), load("BasicLitTerrainInstanced", "vertex")},
                .colorVertices = {load("BasicLitTerrainColor", "vertex"), load("BasicLitTerrainColorInstanced", "vertex")},
                .fragment = load("BasicLitTerrain", "fragment"),
                .coverageFragment = load("BasicLitTerrainCoverage", "fragment"),
                .indirectFragment = load("BasicLitTerrainIndirect", "fragment"),
                .compactFragments = {load("BasicLitTerrainColor", "fragment"), load("BasicLitTerrainColorMotion", "fragment")}};
            if (!shaders.terrain.Available() || !renderer.Initialize(device, shaders) || !renderer.Resize(96, 64))
                throw std::runtime_error("Terrain layer shaders failed to initialize");
            CheckTerrainLayers(renderer, device, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--render-optimizations")
        {
            CheckRenderOptimizations(renderer, device, shaders,
                [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--editor-foliage")
        {
            CheckEditorFoliage(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--preparation-cache")
        {
            CheckPreparationCache(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--camera-stack")
        {
            CheckCameraStackComposite(device, shaders);
            CheckCameraLightFiltering(device, shaders);
            CheckShadowOnlyCommands(device, shaders, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--disabled-effects")
        {
            CheckDisabledPostProcessEffects(device, shaders, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); }, true);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--render-texture")
        {
            CheckRenderTextureMaterial(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--opaque-batching")
        {
            CheckOpaqueBatching(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fsr2-soak")
        {
            CheckTemporalMotionRendering(renderer, device, true,
                [&](auto texture) { return device.ReadTextureRgba8(texture); }, 4800);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--orthographic-upscalers")
        {
            CheckOrthographicUpscalers(renderer, device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fsr2-only")
        {
            CheckFsr2Rendering(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fsr3-only")
        {
            // Accumulation and GI history, moving and reordered edges, translucent reactive masks and the
            // orthographic fallback, through AMD's FSR 3.1 runtime.
            const auto readColor = [&](auto texture) { return device.ReadTextureRgba8(texture); };
            CheckFsr2Rendering(renderer, device, rhi::TemporalUpscaler::Fsr3);
            CheckTemporalMotionRendering(renderer, device, true, readColor, 48, rhi::TemporalUpscaler::Fsr3);
            CheckUpscalerTranslucentTrail(renderer, device, readColor, rhi::TemporalUpscaler::Fsr3);
            CheckFsr3OrthographicFallback(device, shaders);
            return 0;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--skinning" || std::string_view(argv[1]) == "--gpu-skinning"))
        {
            if (std::string_view(argv[1]) == "--gpu-skinning")
            {
                shaders.skinning.spirv = ReadSpirv("GpuSkinning.compute.spv");
                CheckGpuSkinning(device,shaders.skinning);
            }
            CheckSkinningRendering(device, shaders);
            if(argc>2) CheckImportedSkinning(device,shaders,argv[2],argc>3?argv[3]:nullptr);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--temporal-motion")
        {
            CheckTemporalMotionRendering(renderer, device, false, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            if (device.GetTemporalUpscalerSupport(rhi::TemporalUpscaler::Fsr2).supported)
            {
                CheckTemporalMotionRendering(renderer, device, true, [&](auto texture) { return device.ReadTextureRgba8(texture); });
                CheckUpscalerTranslucentTrail(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            }
            CheckUpscalerSharpening(device, shaders, [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            CheckTaaSharpening(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            CheckBackgroundMotion(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); },
                                  [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--particles-points-only")
        {
            CheckParticlePointRendering(renderer, [&](rhi::TextureHandle texture) {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--particle-scattering")
        {
            CheckParticleScattering(renderer, [&](rhi::TextureHandle texture) {
                return device.ReadTextureRgba8(texture);
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--buffer-uploads")
        {
            CheckLargeBufferUploads(device);
            CheckBatchedBufferUploads(device);
            CheckTextureRowWrites(device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--see-through-only")
        {
            CheckSeeThroughRendering(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--hdr-output")
        {
            CheckHdrSurfaceSelection();
            CheckHdrEncoder(device, { .spirv = ReadSpirv("DisplayEncode.vertex.spv") },
                            { .spirv = ReadSpirv("DisplayEncode.fragment.spv") });
            CheckHdrHeadroom(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--atmosphere")
        {
            CheckAtmosphere(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); },
                            [&] { return device.GetTimingStats("Scene"); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--auto-exposure")
        {
            CheckAutoExposureHistogram(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--lens-flare")
        {
            CheckLensFlare(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--decals-only")
        {
            CheckDecalRendering(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vct-removed-character")
        {
            CheckVctRemovedCharacter(renderer);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-view-independence")
        {
            CheckDdgiViewIndependence(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-reflection-trace")
        {
            CheckDdgiReflectionTrace(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vct-publication")
        {
            CheckVctIncrementalPublication(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }

        if (argc > 1 && std::string_view(argv[1]) == "--vsm-membership")
        {
            CheckVsmMembership(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vsm-only")
        {
            PlutoGE::scene::LightComponent light;
            light.GetLight().type = PlutoGE::scene::LightType::Directional;
            light.GetLight().castsShadows = true;
            if (light.GetLight().directionalShadowSettings.method != ShadowMethod::Virtual)
                throw std::runtime_error("Directional light did not default to VSM");
            CheckVsmOnlyRendering(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--light-profiles")
        {
            CheckLightProfileSettings();
            CheckLightProfileRendering(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--contact-hardening")
        {
            CheckContactHardeningSettings();
            CheckContactHardeningShadows(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vsm-reuse")
        {
            const auto readPixels = [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); };
            CheckVsmReceiverReuse(renderer, device, shaders, readPixels);
            CheckVsmCoverageDepthPlanning(renderer, readPixels);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vsm-static-layer")
        {
            CheckVirtualShadowStaticLayer(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vsm-performance")
        {
            CheckVirtualShadowPerformance(renderer, device, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--sky-quadrature")
        {
            CheckSkyQuadrature(device, shaders, [&](auto texture, auto, auto) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--night-sky")
        {
            CheckNightSky(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--instance-lods")
        {
            CheckInstanceLods(renderer);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--foliage-wind")
        {
            CheckFoliageWind(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--detail-grass")
        {
            CheckDetailGrass(renderer, device, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--gpu-instance-culling")
        {
            CheckGpuInstanceCulling(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--gpu-instance-batching")
        {
            // Vulkan draws with indirect first instances, so cells must share batches.
            CheckGpuInstanceBatching(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); },
                                     device.GetImmediateContext().MaxIndexedIndirectBatchSize() > 0);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--impostors")
        {
            CheckImpostors(renderer, device, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-temporal")
        {
            CheckCloudTemporal(device, shaders, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-shadows")
        {
            CheckCloudShadows(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-sky-occlusion-bench")
        {
            BenchmarkFogSkyOcclusion(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-sky-occlusion")
        {
            CheckFogSkyOcclusion(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-ambient-volumes")
        {
            CheckFogAmbientVolumes(renderer, device, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            CheckFogAdaptiveVolume(device, shaders);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--distant-shadows")
        {
            CheckDistantCanopySky(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-only")
        {
            CheckFogRendering(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-media-bench")
        {
            BenchmarkFogMedia(renderer, device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-media")
        {
            CheckFogMedia(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-transforms")
        {
            CheckCloudTransforms(device, shaders,
                {{.spirv = ReadSpirv("CloudTransformReference.vertex.spv")}, {.spirv = ReadSpirv("CloudTransformReference.fragment.spv")}},
                {{.spirv = ReadSpirv("CloudTransformTraceReference.vertex.spv")}, {.spirv = ReadSpirv("CloudTransformTraceReference.fragment.spv")}},
                [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssr-only")
        {
            // Exercise odd extents and replacement of pooled trace/resolve
            // targets when the editor viewport changes size.
            for (const auto size : {rhi::Extent2D{127, 95}, rhi::Extent2D{256, 192}})
            {
                renderer.Resize(size.width, size.height);
                CheckSsrStageSpecialisation(renderer, device, shaders, [&](rhi::TextureHandle texture)
                {
                    return device.ReadTextureRgba8(texture);
                });
                CheckSsrAdaptiveRays(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); });
                CheckSsrRendering(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); },
                                  nullptr, false, false, &device, SsrTechnique::Stochastic);
            }
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssr-adaptive-performance")
        {
            // The capture-sized trace (1690 x 934 output) with project settings, per floor roughness.
            renderer.Resize(1690, 934);
            CheckSsrAdaptiveRays(renderer, [&](rhi::TextureHandle texture) { return device.ReadTextureRgba8(texture); },
                                 &device);
            return 0;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--ssr-performance" ||
                         std::string_view(argv[1]) == "--ssr-project-performance" ||
                         std::string_view(argv[1]) == "--ssr-capture-performance"))
        {
            const bool captureSettings = std::string_view(argv[1]) == "--ssr-capture-performance";
            const bool projectSettings = captureSettings || std::string_view(argv[1]) == "--ssr-project-performance";
            renderer.Resize(captureSettings ? 1690 : (projectSettings ? 603 : 1222),
                            captureSettings ? 934 : (projectSettings ? 346 : 796));
            // Optional raw RGBA8 snapshots support before/after shader comparisons.
            std::ofstream snapshots;
            if (argc > 2)
            {
                snapshots.open(argv[2], std::ios::binary);
                if (!snapshots) throw std::runtime_error("Cannot open SSR snapshot output");
            }
            CheckSsrRendering(renderer, [&](rhi::TextureHandle texture)
            {
                auto pixels = device.ReadTextureRgba8(texture);
                if (snapshots.is_open())
                    snapshots.write(reinterpret_cast<const char *>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
                return pixels;
            }, &device, projectSettings, captureSettings);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--shadow-face-culling")
        {
            CheckClosedSurfaceDetection();
            CheckShadowFaceCulling(renderer, [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--compute-taa")
        {
            CheckComputeTaa(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            CheckTaaUpsampling(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--post-pass-fusion")
        {
            CheckPostPassFusion(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--shadow-position-stream")
        {
            CheckShadowPositionStream(renderer, [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--opaque-shadow-batching")
        {
            CheckOpaqueShadowBatching(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
            return 0;
        }
        CheckTextureMipRendering(renderer, device, [&](rhi::TextureHandle texture) {
            return device.ReadTextureRgba8(texture);
        }, argc > 1 && std::string_view(argv[1]) == "--texture-mips");
        if (argc > 1 && std::string_view(argv[1]) == "--texture-mips") return 0;
        CheckCompressedTextureRendering(renderer, device, [&](rhi::TextureHandle texture) {
            return device.ReadTextureRgba8(texture);
        });
        if (argc > 1 && std::string_view(argv[1]) == "--compressed-textures") return 0;
        CheckRenderScaleOutput(renderer, device, [&](rhi::TextureHandle texture) {
            return device.ReadTextureRgba8(texture);
        });
        if (argc > 1 && std::string_view(argv[1]) == "--render-scale") return 0;
        CheckShadowFiltering(renderer, [&](rhi::TextureHandle texture)
        {
            return device.ReadTextureRgba8(texture);
        });
        CheckLightClusters(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); },
                           device.GetImmediateContext().SupportsAsyncCompute());
        CheckManyLocalLights(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        CheckLightCookiesAndChannels(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--light-clusters")
            return 0;
        CheckDeferredLocalLights(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--deferred-local-lights")
            return 0;
        CheckDeferredCaptures(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--deferred-captures")
            return 0;
        CheckPrepassedCoverage(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--prepassed-coverage")
            return 0;
        CheckContactShadows(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--contact-shadows")
            return 0;
        CheckAreaLights(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--area-lights")
            return 0;
        CheckLightmapDebugViews(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--lightmap-debug-views")
            return 0;
        CheckMaterialOcclusion(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        CheckTwoSidedShading(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--material-occlusion")
            return 0;
        CheckSurfaceWetness(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--surface-wetness")
            return 0;
        CheckSurfaceLayers(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--surface-layers")
            return 0;
        CheckAnisotropy(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--anisotropy")
            return 0;
        CheckRectLights(renderer, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--rect-lights")
            return 0;
        CheckRayTracing(device, {.spirv = ReadSpirv("RayQueryProbe.compute.spv")});
        CheckBindlessCompute(device, {.spirv = ReadSpirv("BindlessComputeProbe.compute.spv")});
        CheckSurfaceCacheCapture(renderer, device,
                                 {.captureVertex = {ReadSpirv("SurfaceCacheCapture.vertex.spv")},
                                  .captureFragment = {ReadSpirv("SurfaceCacheCapture.fragment.spv")}},
                                 [&](auto texture) { return device.ReadTextureRgba8(texture); });
        CheckSurfaceCacheLighting(renderer, device,
                                  {.captureVertex = {ReadSpirv("SurfaceCacheCapture.vertex.spv")},
                                   .captureFragment = {ReadSpirv("SurfaceCacheCapture.fragment.spv")}},
                                  {.lighting = {ReadSpirv("SurfaceCacheLighting.compute.spv")}},
                                  [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
        CheckSurfaceCacheLookup(renderer, device,
                                {.scene = {.captureVertex = {ReadSpirv("SurfaceCacheCapture.vertex.spv")},
                                           .captureFragment = {ReadSpirv("SurfaceCacheCapture.fragment.spv")}},
                                 .lighting = {.lighting = {ReadSpirv("SurfaceCacheLighting.compute.spv")}},
                                 .debug = {{ReadSpirv("SurfaceCacheDebug.vertex.spv")}, {ReadSpirv("SurfaceCacheDebug.fragment.spv")}}},
                                [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--surface-cache")
            return 0;
        if (argc > 1 && std::string_view(argv[1]) == "--ray-tracing")
            return 0;
        CheckGpuDrivenOpaque(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        CheckGpuClusterCulling(renderer, device, [&](auto texture) { return device.ReadTextureRgba8(texture); });
        if (argc > 1 && std::string_view(argv[1]) == "--gpu-driven")
            return 0;
        if (argc > 1 && std::string_view(argv[1]) == "--shadows-only")
            return 0;

        // Nested effect timings must preserve parent end queries, including
        // when deeply nested instrumentation exhausts the query budget.
        {
            auto &commands = device.GetImmediateContext();
            for (int frame = 0; frame < 6; ++frame)
            {
                commands.BeginFrame("NestedTimingTest");
                commands.BeginGpuScope("parent");
                for (int depth = 0; depth < 70; ++depth) commands.BeginGpuScope("child");
                for (int depth = 0; depth < 70; ++depth) commands.EndGpuScope();
                commands.EndGpuScope();
                commands.Submit();
            }
            const auto timing = device.GetTimingStats("NestedTimingTest");
            if (!timing.hasGpuResult || timing.gpuScopes.size() < 2 || timing.gpuScopes.back().name != "parent")
                throw std::runtime_error("Nested GPU timing lost its parent or failed to resolve");
            commands.SetGpuProfilingEnabled(false);
            for (int frame = 0; frame < 6; ++frame)
            {
                commands.BeginFrame("NestedTimingTest");
                commands.BeginGpuScope("disabled");
                commands.EndGpuScope();
                commands.Submit();
                const auto disabledTiming = device.GetTimingStats("NestedTimingTest");
                if (disabledTiming.hasGpuResult || !disabledTiming.gpuScopes.empty() || disabledTiming.frameGpuMs != 0.0f)
                    throw std::runtime_error("Disabled GPU profiling published stale timings");
            }
            commands.SetGpuProfilingEnabled(true);
            for (int frame = 0; frame < 6; ++frame)
            {
                commands.BeginFrame("NestedTimingTest");
                commands.BeginGpuScope("restored");
                commands.EndGpuScope();
                commands.Submit();
            }
            const auto restoredTiming = device.GetTimingStats("NestedTimingTest");
            if (!restoredTiming.hasGpuResult || restoredTiming.gpuScopes.size() != 1 || restoredTiming.gpuScopes.front().name != "restored")
                throw std::runtime_error("GPU profiling failed to resume");
        }

        // Particle points and glass run in their own modes (--particles-points-only, --transparency-only).

        // The Vulkan editor host owns its presentation renderer and creates
        // independent off-screen renderers for its viewports on the same device.
        // Keep this lifecycle covered so pipeline creation and cache invalidation
        // cannot make switching the editor default backend unsafe.
        {
            BasicRenderer viewportRenderer;
            if (!viewportRenderer.Initialize(device, shaders))
                return 11;
        }

        // Post-process graph changes can retire last frame's transient images
        // while the next frame is being recorded. Cache invalidation must defer
        // recycling that active frame's descriptor pool rather than throwing
        // from a noexcept resource destructor.
        const auto retiredTexture = device.CreateTexture(
            {4, 4, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::ColorAttachment,
             "Descriptor invalidation regression", true});
        device.GetImmediateContext().BeginFrame();
        device.DestroyTexture(retiredTexture);
        device.GetImmediateContext().Submit();

        constexpr std::array<BasicVertex, 8> vertices = {{
            {{{-0.5f, -0.5f, -0.5f}}, {{-0.577f, -0.577f, -0.577f}}, {{0, 0}}},
            {{{0.5f, -0.5f, -0.5f}}, {{0.577f, -0.577f, -0.577f}}, {{1, 0}}},
            {{{0.5f, 0.5f, -0.5f}}, {{0.577f, 0.577f, -0.577f}}, {{1, 1}}},
            {{{-0.5f, 0.5f, -0.5f}}, {{-0.577f, 0.577f, -0.577f}}, {{0, 1}}},
            {{{-0.5f, -0.5f, 0.5f}}, {{-0.577f, -0.577f, 0.577f}}, {{0, 0}}},
            {{{0.5f, -0.5f, 0.5f}}, {{0.577f, -0.577f, 0.577f}}, {{1, 0}}},
            {{{0.5f, 0.5f, 0.5f}}, {{0.577f, 0.577f, 0.577f}}, {{1, 1}}},
            {{{-0.5f, 0.5f, 0.5f}}, {{-0.577f, 0.577f, 0.577f}}, {{0, 1}}},
        }};
        constexpr std::array<std::uint32_t, 36> indices = {
            0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
            1, 2, 6, 1, 6, 5, 3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4};
        auto cube = renderer.CreateMesh({vertices, indices});
        constexpr std::array<BasicVertex, 8> cornerVertices = {{
            {{{-2.0f, 0.0f, 0.0f}}, {{0, 1, 0}}, {{0, 0}}},
            {{{2.0f, 0.0f, 0.0f}}, {{0, 1, 0}}, {{1, 0}}},
            {{{2.0f, 0.0f, 2.0f}}, {{0, 1, 0}}, {{1, 1}}},
            {{{-2.0f, 0.0f, 2.0f}}, {{0, 1, 0}}, {{0, 1}}},
            {{{-2.0f, 0.0f, 0.0f}}, {{0, 0, 1}}, {{0, 0}}},
            {{{2.0f, 0.0f, 0.0f}}, {{0, 0, 1}}, {{1, 0}}},
            {{{2.0f, 3.0f, 0.0f}}, {{0, 0, 1}}, {{1, 1}}},
            {{{-2.0f, 3.0f, 0.0f}}, {{0, 0, 1}}, {{0, 1}}},
        }};
        constexpr std::array<std::uint32_t, 12> cornerIndices = {
            0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7};
        auto corner = renderer.CreateMesh({cornerVertices, cornerIndices});

        glm::mat4 projection(0.0f);
        constexpr float nearPlane = 0.1f, farPlane = 100.0f;
        const float focal = 1.0f / glm::tan(glm::radians(50.0f) * 0.5f);
        projection[0][0] = focal / (96.0f / 64.0f);
        projection[1][1] = focal;
        projection[2][2] = nearPlane / (farPlane - nearPlane);
        projection[2][3] = -1.0f;
        projection[3][2] = farPlane * nearPlane / (farPlane - nearPlane);
        const glm::mat4 view = glm::lookAtRH(glm::vec3(2.5f, 1.8f, 3.0f), glm::vec3(0), glm::vec3(0, 1, 0));
        const auto cubeInstances = std::make_shared<const std::vector<glm::mat4>>(
            std::vector<glm::mat4>{
                glm::translate(glm::mat4(1), glm::vec3(-0.65f, 0, 0)),
                glm::translate(glm::mat4(1), glm::vec3(0.65f, 0, 0))});
        const std::array draws{
            BasicDraw{.mesh = &cube, .instanceModels = cubeInstances},
            BasicDraw{.mesh = &corner},
        };
        BasicLighting neutralLighting;
        neutralLighting.shadowMethod = ShadowMethod::Cascaded; // Explicit legacy cache coverage.
        neutralLighting.view = view;
        neutralLighting.cameraPosition = glm::vec3(glm::inverse(view)[3]);
        neutralLighting.ambientIntensity = 1.0f;
        neutralLighting.directionalIntensity = 0.0f;
        neutralLighting.shadowsEnabled = true;
        // Keep AO validation independent of unrelated shadow/statistics checks.
        if (argc > 1 && std::string_view(argv[1]) == "--benchmark")
        {
            std::vector<BasicDraw> manyDraws(1532, BasicDraw{.mesh = &cube});
            double geometryMs = 0.0, shadowMs = 0.0;
            for (int frame = 0; frame < 120; ++frame)
            {
                renderer.Render(projection * view, neutralLighting, manyDraws);
                if (frame >= 20)
                {
                    geometryMs += renderer.GetTimingStats().geometryRecordingMs;
                    shadowMs += renderer.GetTimingStats().shadowRecordingMs;
                }
            }
            const auto stats = device.GetTimingStats();
            std::cout << "1532 shared-material draws: geometry CPU " << geometryMs / 100.0
                      << " ms, shadow CPU " << shadowMs / 100.0 << " ms, uniform bytes "
                      << stats.uniformBytesUploaded << ", descriptor binds " << stats.descriptorBindCalls << "\n";
            return 0;
        }
        // Per-object shadow uploads are shared by every cascade. Opaque batches upload per cascade
        // instead and are covered by OpaqueShadowBatchingChecks.
        renderer.SetOpaqueShadowBatchingEnabled(false);
        renderer.Render(projection * view, neutralLighting, draws);
        const auto &frameStats = renderer.GetFrameStats();
        if (frameStats.geometryDraws != draws.size() || frameStats.geometryInstances != 3 ||
            frameStats.shadowCandidates != draws.size() || frameStats.shadowObjectUploads > 3)
        {
            std::cerr << "BasicRenderer reported inconsistent recorded-work statistics: geometry draws "
                      << frameStats.geometryDraws << "/" << draws.size() << ", instances "
                      << frameStats.geometryInstances << "/3, shadow candidates " << frameStats.shadowCandidates
                      << ", shadow object uploads " << frameStats.shadowObjectUploads << "\n";
            return 12;
        }
        const auto deviceStats = device.GetTimingStats();
        if (deviceStats.indexedDrawCalls < frameStats.geometryDraws ||
            deviceStats.descriptorBindCalls == 0)
        {
            std::cerr << "Vulkan RHI did not report recorded draw and descriptor bind counts\n";
            return 13;
        }
        renderer.Render(projection * view, neutralLighting, draws);
        const auto &cachedFrameStats = renderer.GetFrameStats();
        if (cachedFrameStats.shadowCascadeCacheHits != neutralLighting.shadowCascadeCount ||
            cachedFrameStats.shadowCascadeUpdates != 0 || cachedFrameStats.ShadowDraws() != 0 ||
            cachedFrameStats.shadowObjectUploads != 0)
        {
            std::cerr << "BasicRenderer did not reuse unchanged directional shadow cascades\n";
            return 14;
        }
        renderer.SetOpaqueShadowBatchingEnabled(true);
        auto movedDraws = draws;
        movedDraws[1].model[3][0] += 0.125f;
        renderer.Render(projection * view, neutralLighting, movedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount)
        {
            std::cerr << "Moving a shadow caster did not invalidate cached cascades\n";
            return 16;
        }
        auto movedInstances = std::make_shared<std::vector<glm::mat4>>(*cubeInstances);
        movedDraws[0].instanceModels = movedInstances;
        renderer.Render(projection * view, neutralLighting, movedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != 0)
        {
            std::cerr << "Equivalent instance transforms invalidated cached shadows\n";
            return 18;
        }
        // Mutate the same allocation: pointer identity is not a content version.
        (*movedInstances)[0][3][0] += 0.125f;
        renderer.Render(projection * view, neutralLighting, movedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount)
        {
            std::cerr << "Moving a shadow instance did not invalidate cached cascades\n";
            return 17;
        }
        renderer.Render(projection * view, neutralLighting, draws);
        auto movedShadowLighting = neutralLighting;
        movedShadowLighting.shadowMatrices[0][3][0] += 0.25f;
        renderer.Render(projection * view, movedShadowLighting, draws);
        const auto &invalidatedFrameStats = renderer.GetFrameStats();
        if (invalidatedFrameStats.shadowCascadeUpdates != 1 ||
            invalidatedFrameStats.shadowCascadeCacheHits + invalidatedFrameStats.shadowCascadeUpdates !=
                neutralLighting.shadowCascadeCount)
        {
            std::cerr << "BasicRenderer shadow cache invalidation was not cascade-local\n";
            return 15;
        }
        neutralLighting.requiredGeometryInputs = BasicPostProcessInput::Normal | BasicPostProcessInput::Material | BasicPostProcessInput::Motion;
        renderer.Render(projection * view, neutralLighting, draws);
        const auto pixels = device.ReadTextureRgba8(renderer.GetColorTexture());
        const auto normalPixels = device.ReadTextureRgba8(renderer.GetNormalTexture());
        const auto materialPixels = device.ReadTextureRgba8(renderer.GetMaterialTexture());
        const auto motionPixels = device.ReadTextureRgba8(renderer.GetMotionTexture());
        if (normalPixels.size() != pixels.size() || materialPixels.size() != pixels.size() || motionPixels.size() != pixels.size())
        {
            std::cerr << "Vulkan G-buffer attachments returned inconsistent extents\n";
            return 7;
        }

        std::size_t changed = 0;
        std::uint64_t red = 0, green = 0, blue = 0;
        for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
        {
            const auto r = std::to_integer<unsigned char>(pixels[i]);
            const auto g = std::to_integer<unsigned char>(pixels[i + 1]);
            const auto b = std::to_integer<unsigned char>(pixels[i + 2]);
            if (r > 30 || g > 30 || b > 35)
            {
                ++changed;
                red += r;
                green += g;
                blue += b;
            }
        }
        if (changed < 100)
        {
            std::cerr << "Vulkan BasicRenderer produced a blank image (" << changed << " changed pixels)\n";
            return 2;
        }
        // A white material under white lighting must remain neutral. This
        // catches channel/order and constant-buffer layout regressions that can
        // otherwise make every Vulkan viewport mesh appear red.
        if (red > green + changed * 3 || red > blue + changed * 3)
        {
            std::cerr << "Vulkan BasicRenderer introduced a red channel bias ("
                      << red << ", " << green << ", " << blue << ")\n";
            return 4;
        }
        renderer.Render(projection * view, neutralLighting, draws, {}, {}, PostProcessDebugView::Lod);
        const auto lodDebugPixels = device.ReadTextureRgba8(renderer.GetColorTexture());
        std::size_t blueLodPixels = 0;
        for (std::size_t i = 0; i + 3 < lodDebugPixels.size(); i += 4)
        {
            const auto r = std::to_integer<unsigned char>(lodDebugPixels[i]);
            const auto g = std::to_integer<unsigned char>(lodDebugPixels[i + 1]);
            const auto b = std::to_integer<unsigned char>(lodDebugPixels[i + 2]);
            if (b > r + 40 && b > g + 20)
                ++blueLodPixels;
        }
        if (blueLodPixels < 100)
        {
            std::cerr << "Vulkan RHI LOD debug view did not produce diagnostic output ("
                      << blueLodPixels << " blue pixels)\n";
            return 10;
        }
        auto ssao = BasicPostProcessEffect{BasicPostProcessEffectType::SSAO};
        ssao.quality = 32;
        ssao.parameters[0] = {1.5f, 0.02f, 3.0f, 1.0f};
        ssao.parameters[1] = {1.0f, 1.0f, 0.0f, 0.0f};
        ssao.parameters[2] = {0.02f, 0.85f, 0.0f, 0.0f};
        // Exercise resolution changes, odd extents, and switching back with
        // temporal history enabled, where stale AO resources can survive.
        for (const auto extent : {rhi::Extent2D{96, 64}, rhi::Extent2D{95, 63}})
        {
            renderer.Resize(extent.width, extent.height);
            for (float halfResolution : {0.0f, 1.0f, 0.0f})
            {
                ssao.parameters[1].w = halfResolution;
                ssao.parameters[1].z = 0.9f;
                for (int frame = 0; frame < 2; ++frame)
                    renderer.Render(projection * view, neutralLighting, draws, std::span(&ssao, 1));
                const auto aoPixels = device.ReadTextureRgba8(renderer.GetColorTexture());
                if (aoPixels.size() != std::size_t(extent.width) * extent.height * 4)
                    throw std::runtime_error("Vulkan SSAO changed output resolution");
                std::size_t occludedPixels = 0;
                for (std::size_t i = 0; i + 3 < aoPixels.size(); i += 4)
                    if (std::to_integer<unsigned char>(aoPixels[i]) < 254)
                        ++occludedPixels;
                if (occludedPixels < 10)
                {
                    std::cerr << "Vulkan SSAO produced an all-white AO diagnostic ("
                              << occludedPixels << " occluded pixels, half resolution "
                              << halfResolution << ")\n";
                    return 8;
                }
            }
        }
        renderer.Resize(96, 64);
        auto fog = BasicPostProcessEffect{BasicPostProcessEffectType::VolumetricFog};
        fog.quality = 16;
        fog.parameters[0] = {0.8f, 0.85f, 0.9f, 0.02f};
        fog.parameters[1] = {0.05f, 0.0f, 40.0f, 0.65f};
        fog.parameters[2] = {0.2f, 1.0f, 6.0f, 0.92f};
        fog.parameters[3].x = 2.0f;
        auto fogLighting = neutralLighting;
        fogLighting.directionalIntensity = 2.0f;
        renderer.Render(projection * view, fogLighting, draws, std::span(&fog, 1));
        if (device.ReadTextureRgba8(renderer.GetColorTexture()).size() != 96u * 64u * 4u)
        {
            std::cerr << "Vulkan volumetric fog returned an invalid image\n";
            return 17;
        }
        // The retired VCT GI slot: nothing produces it, and a stray packet is skipped.
        auto vctgi = BasicPostProcessEffect{BasicPostProcessEffectType::VCTGI};
        vctgi.quality = 3;
        renderer.Render(projection * view, neutralLighting, draws, std::span(&vctgi, 1));
        if (device.ReadTextureRgba8(renderer.GetColorTexture()).size() != 96u * 64u * 4u)
        {
            std::cerr << "Vulkan retired VCTGI packet returned an invalid image\n";
            return 9;
        }
        auto colorGrading = BasicPostProcessEffect{BasicPostProcessEffectType::ColorGrading};
        colorGrading.parameters[0] = {0.0f, 1.05f, 1.05f, 0.04f};
        colorGrading.parameters[1] = {0.0f, 0.05f, 0.0f, 1.0f};
        colorGrading.parameters[2] = {1.0f, 0.0f, 0.1f, 0.01f};
        auto chromaticAberration = BasicPostProcessEffect{BasicPostProcessEffectType::ChromaticAberration};
        chromaticAberration.parameters[0].x = 0.003f;
        auto bloom = BasicPostProcessEffect{BasicPostProcessEffectType::Bloom};
        bloom.quality = 4;
        bloom.parameters[0] = {0.35f, 0.8f, 0.5f, 1.0f};
        auto lensFlare = BasicPostProcessEffect{BasicPostProcessEffectType::LensFlare};
        lensFlare.parameters[0] = {0.2f, 0.8f, 1.0f, 0.55f};
        auto motionBlur = BasicPostProcessEffect{BasicPostProcessEffectType::MotionBlur};
        motionBlur.parameters[0] = {1.0f, 0.5f, 20.0f, 0.35f};
        motionBlur.parameters[1].x = 1.0f;
        const std::array postEffects{
            bloom,
            lensFlare,
            motionBlur,
            BasicPostProcessEffect{BasicPostProcessEffectType::ToneMapping, 1.0f, 2.2f},
            BasicPostProcessEffect{BasicPostProcessEffectType::GammaCorrection, 1.0f, 2.2f},
            BasicPostProcessEffect{BasicPostProcessEffectType::FXAA, 1.0f, 2.2f, 1},
            colorGrading,
            chromaticAberration,
        };
        renderer.Render(projection * view, neutralLighting, draws, postEffects);
        const auto postProcessedPixels = device.ReadTextureRgba8(renderer.GetColorTexture());
        if (postProcessedPixels.size() != 96u * 64u * 4u)
        {
            std::cerr << "Vulkan post-process chain returned an invalid image\n";
            return 6;
        }

        // Input-cache hits must notice changes to bounds and caster eligibility,
        // even when neither transforms nor cascade matrices have changed.
        std::array boundedDraws{BasicDraw{.mesh = &cube, .shadowBoundsRadius = 0.1f}};
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != 0) return 21;
        boundedDraws[0].shadowBoundsCenter = glm::vec3(100.0f);
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount) return 22;
        boundedDraws[0].shadowBoundsCenter = glm::vec3(0.0f);
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount) return 23;
        boundedDraws[0].castsShadow = false;
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount) return 24;
        boundedDraws[0].castsShadow = true;
        renderer.Render(projection * view, neutralLighting, boundedDraws);
        if (renderer.GetFrameStats().shadowCascadeUpdates != neutralLighting.shadowCascadeCount) return 25;

        // Shared submesh uniforms must reduce uploads without changing pixels.
        // Different UV scales are an equivalent reference for untextured draws
        // but force separate material allocations. These are bound-path material
        // uniforms; GPU-driven draws keep materials in a storage table instead.
        renderer.SetGpuDrivenOpaqueEnabled(false);
        auto sharedLighting = neutralLighting;
        sharedLighting.shadowsEnabled = false;
        std::vector<BasicDraw> sharedDraws(32, BasicDraw{.mesh = &cube});
        renderer.Render(projection * view, sharedLighting, sharedDraws);
        const auto sharedUploadBytes = device.GetTimingStats().uniformBytesUploaded;
        const auto sharedPixels = device.ReadTextureRgba8(renderer.GetColorTexture());
        auto separateMaterials = sharedDraws;
        for (std::size_t index = 0; index < separateMaterials.size(); ++index)
            separateMaterials[index].uvScale = glm::vec2(float(index + 1));
        renderer.Render(projection * view, sharedLighting, separateMaterials);
        const auto separateUploadBytes = device.GetTimingStats().uniformBytesUploaded;
        if (sharedUploadBytes >= separateUploadBytes ||
            renderer.GetFrameStats().geometryDraws != sharedDraws.size() ||
            device.ReadTextureRgba8(renderer.GetColorTexture()) != sharedPixels)
        {
            std::cerr << "Shared material uniforms did not preserve rendering and reduce uploads\n";
            return 19;
        }
        renderer.SetGpuDrivenOpaqueEnabled(true);
        // Reuse must not overwrite earlier draws or retain last frame's values.
        std::array coloredDraws{
            BasicDraw{.mesh = &cube, .model = (*cubeInstances)[0], .baseColor = {1, 0, 0, 1}},
            BasicDraw{.mesh = &cube, .model = (*cubeInstances)[1], .baseColor = {0, 0, 1, 1}}};
        renderer.Render(projection * view, sharedLighting, coloredDraws);
        const auto coloredPixels = device.ReadTextureRgba8(renderer.GetColorTexture());
        std::swap(coloredDraws[0], coloredDraws[1]);
        renderer.Render(projection * view, sharedLighting, coloredDraws);
        if (device.ReadTextureRgba8(renderer.GetColorTexture()) != coloredPixels || coloredPixels == sharedPixels)
        {
            std::cerr << "Per-draw material or transform data changed with draw order\n";
            return 20;
        }

        CheckSsrRendering(renderer, [&](rhi::TextureHandle texture)
        {
            return device.ReadTextureRgba8(texture);
        });

        // Exercise the editor's persistent readback allocation across a
        // render-target resize. This also verifies that retiring the old
        // texture waits for its targeted copy without violating VMA's
        // persistent-map ownership.
        (void)device.ReadTextureRgba8Buffered(renderer.GetColorTexture());
        if (!renderer.Resize(64, 48))
            return 5;
        renderer.Render(projection * view, neutralLighting, draws);
        (void)device.ReadTextureRgba8Buffered(renderer.GetColorTexture());
        std::cout << "Vulkan mesh rendered on " << device.GetDeviceName() << " (" << changed << " changed pixels)\n";
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 3;
    }
    return 0;
}
