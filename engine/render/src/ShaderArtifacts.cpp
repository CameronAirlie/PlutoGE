#include "PlutoGE/render/ShaderArtifacts.h"
#include "PlutoGE/render/ShaderGraphVariants.h"

#include <fstream>
#include <cstdlib>
#include <stdexcept>
#include <iterator>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace PlutoGE::render
{
    ShaderArtifactLibrary::ShaderArtifactLibrary(std::filesystem::path root)
        : m_root(std::move(root))
    {
    }

    rhi::GraphicsPipelineDescriptor::ShaderCode ShaderArtifactLibrary::Load(
        std::string_view module, std::string_view stage) const
    {
        const std::string stem = std::string(module) + "." + std::string(stage);
        rhi::GraphicsPipelineDescriptor::ShaderCode result;

        std::ifstream binary(m_root / (stem + ".spv"), std::ios::binary | std::ios::ate);
        if (!binary)
            return result;
        const auto byteSize = binary.tellg();
        if (byteSize <= 0 || byteSize % static_cast<std::streamoff>(sizeof(std::uint32_t)) != 0)
            return result;
        result.spirv.resize(static_cast<std::size_t>(byteSize) / sizeof(std::uint32_t));
        binary.seekg(0);
        binary.read(reinterpret_cast<char *>(result.spirv.data()), byteSize);
        if (!binary)
            result.spirv.clear();
        return result;
    }

    BasicRendererShaderPackage ShaderArtifactLibrary::LoadBasicRendererPackage() const
    {
        BasicRendererShaderPackage result{
            .vertex = Load("BasicLit", "vertex"),
            .instancedVertex = Load("BasicLitInstanced", "vertex"),
            .fragment = Load("BasicLit", "fragment"),
            .standardFragment = Load("BasicLitStandard", "fragment"),
            .colorVertex = Load("BasicLitColor", "vertex"),
            .colorInstancedVertex = Load("BasicLitColorInstanced", "vertex"),
            .standardVertices = {Load("BasicLitStandard", "vertex"), Load("BasicLitStandardInstanced", "vertex")},
            .standardColorVertices = {Load("BasicLitStandardColor", "vertex"), Load("BasicLitStandardColorInstanced", "vertex")},
            .compactFragments = {{
                {Load("BasicLitColor", "fragment"), Load("BasicLitColorMotion", "fragment")},
                {Load("BasicLitStandardColor", "fragment"), Load("BasicLitStandardColorMotion", "fragment")}}},
            .coverageFragments = {Load("BasicLitCoverage", "fragment"), Load("BasicLitStandardCoverage", "fragment")},
            .opaqueDepth = {{
                {.vertex = Load("GeometryDepth", "vertex"), .fragment = Load("GeometryDepth", "fragment")},
                {.vertex = Load("GeometryDepthInstanced", "vertex"), .fragment = Load("GeometryDepthInstanced", "fragment")}}},
            .transparentFragment = Load("Glass", "fragment"),
            .particleBoundaryFragment = Load("ParticleBoundary", "fragment"),
            .glassSceneCopy = {.vertex = Load("GlassSceneCopy", "vertex"),
                               .fragment = Load("GlassSceneCopy", "fragment")},
            .glassColorCopy = {.vertex = Load("GlassColorCopy", "vertex"), .fragment = Load("GlassColorCopy", "fragment")},
            .glassDepthCopy = {.vertex = Load("GlassDepthCopy", "vertex"), .fragment = Load("GlassDepthCopy", "fragment")},
            .decals = {.vertex = Load("Decals", "vertex"), .fragment = Load("Decals", "fragment")},
            .decalSnapshot = {.vertex = Load("DecalSnapshot", "vertex"), .fragment = Load("DecalSnapshot", "fragment")},
            .lightCookieCopy = {.vertex = Load("LightCookieCopy", "vertex"), .fragment = Load("LightCookieCopy", "fragment")},
            .decalBuffer = {.vertex = Load("DecalBuffer", "vertex"), .fragment = Load("DecalBuffer", "fragment")},
            .shadowVertex = Load("DirectionalShadow", "vertex"),
            .shadowInstancedVertex = Load("DirectionalShadowInstanced", "vertex"),
            .shadowFragment = Load("DirectionalShadow", "fragment"),
            .maskedShadowFragment = Load("DirectionalShadowMasked", "fragment"),
            .displayOutput = {.vertex = Load("DisplayOutput", "vertex"),
                              .fragment = Load("DisplayOutput", "fragment")}};
        result.outline = {Load("SelectionOutline", "vertex"), Load("SelectionOutline", "fragment")};
        result.displayOutputHdr = {Load("DisplayOutputHdr", "vertex"), Load("DisplayOutputHdr", "fragment")};
        result.particles.vertexShader = Load("Particles", "vertex");
        result.skinning = Load("GpuSkinning", "compute");
        result.particles.fragmentShader = Load("Particles", "fragment");
        result.particleInstancedVertex = Load("ParticlesInstanced", "vertex");
        result.volumetricTrace[0] = {Load("VolumetricFogTrace", "vertex"), Load("VolumetricFogTrace", "fragment")};
        result.volumetricTrace[1] = {Load("VolumetricCloudTrace", "vertex"), Load("VolumetricCloudTrace", "fragment")};
        result.volumetricComposite = {Load("VolumetricComposite", "vertex"), Load("VolumetricComposite", "fragment")};
        result.fogFroxels = {Load("VolumetricFogFroxels", "vertex"), Load("VolumetricFogFroxels", "fragment")};
        result.fogProbeLight = {Load("VolumetricFogProbeLight", "vertex"), Load("VolumetricFogProbeLight", "fragment")};
        result.fogHazeShare = {Load("VolumetricFogHazeShare", "vertex"), Load("VolumetricFogHazeShare", "fragment")};
        result.fogFroxelMarch[0] = {Load("VolumetricFogFroxelApply", "vertex"), Load("VolumetricFogFroxelApply", "fragment")};
        result.fogFroxelMarch[1] = {Load("VolumetricFogFroxelTrace", "vertex"), Load("VolumetricFogFroxelTrace", "fragment")};
        result.fogMedia.march[0] = {Load("VolumetricFogMedia", "vertex"), Load("VolumetricFogMedia", "fragment")};
        result.fogMedia.march[1] = {Load("VolumetricFogTraceMedia", "vertex"), Load("VolumetricFogTraceMedia", "fragment")};
        result.fogMedia.froxels = {Load("VolumetricFogFroxelsMedia", "vertex"), Load("VolumetricFogFroxelsMedia", "fragment")};
        result.fogMedia.froxelMarch[0] = {Load("VolumetricFogFroxelApplyMedia", "vertex"),
                                          Load("VolumetricFogFroxelApplyMedia", "fragment")};
        result.fogMedia.froxelMarch[1] = {Load("VolumetricFogFroxelTraceMedia", "vertex"),
                                          Load("VolumetricFogFroxelTraceMedia", "fragment")};
        result.fogScattering = {Load("VolumetricFogScattering", "vertex"), Load("VolumetricFogScattering", "fragment")};
        result.fogMedia.scattering = {Load("VolumetricFogScatteringMedia", "vertex"),
                                      Load("VolumetricFogScatteringMedia", "fragment")};
        result.fusedColor = {Load("FusedColor", "vertex"), Load("FusedColor", "fragment")};
        result.skyQuadrature = {Load("SkyQuadrature", "vertex"), Load("SkyQuadrature", "fragment")};
        result.skyAtmosphere = {Load("PhysicalSkyAtmosphere", "vertex"), Load("PhysicalSkyAtmosphere", "fragment")};
        result.atmosphereLuts = {Load("AtmosphereTransmittance", "fragment"), Load("AtmosphereMultipleScattering", "fragment"),
                                 Load("AtmosphereSkyView", "fragment"), Load("AtmosphereAerialPerspective", "fragment")};
        result.cloudShadow = {Load("CloudShadow", "vertex"), Load("CloudShadow", "fragment")};
        result.cloudTemporal = {Load("CloudTemporal", "vertex"), Load("CloudTemporal", "fragment")};
        result.opaqueShadow = {Load("OpaqueShadow", "vertex"), Load("OpaqueShadow", "fragment")};
        result.shadowDepthSeed = {Load("ShadowDepthSeed", "vertex"), Load("ShadowDepthSeed", "fragment")};
        result.ssrStages[0] = {Load("SSRTrace", "vertex"), Load("SSRTrace", "fragment")};
        result.ssrStages[1] = {Load("SSRResolve", "vertex"), Load("SSRResolve", "fragment")};
        result.ssrStages[2] = {Load("SSRFilter", "vertex"), Load("SSRFilter", "fragment")};
        result.ssrStages[3] = {Load("SSRTraceReduced", "vertex"), Load("SSRTraceReduced", "fragment")};
        result.ssrStages[4] = {Load("SSRFilterVertical", "vertex"), Load("SSRFilterVertical", "fragment")};
        result.ssrTrace = Load("SSRStochasticTrace", "compute");
        result.rayTracedReflections = Load("RayTracedReflections", "compute");
        result.rayTracedReflectionsTextured = Load("RayTracedReflectionsTextured", "compute");
        result.reflectionCaptureCopy = Load("ReflectionCaptureCopy", "compute");
        result.reflectionCapturePrefilter = Load("ReflectionCapturePrefilter", "compute");
        result.ssrReuse = {Load("SSRReuse", "vertex"), Load("SSRReuse", "fragment")};
        result.ssrTemporal = {Load("SSRTemporal", "vertex"), Load("SSRTemporal", "fragment")};
        result.ssrComposite = {Load("SSRComposite", "vertex"), Load("SSRComposite", "fragment")};
        result.screenSpaceGuide = Load("ScreenSpaceGuide", "compute");
        result.screenSpaceGuideHierarchy = Load("ScreenSpaceGuideHierarchy", "compute");
        result.ssgiTrace = Load("SSGITrace", "compute");
        result.ssgiFilter = {Load("SSGIFilter", "vertex"), Load("SSGIFilter", "fragment")};
        result.ssgiTemporal = {Load("SSGITemporal", "vertex"), Load("SSGITemporal", "fragment")};
        result.ssgiComposite = {Load("SSGIComposite", "vertex"), Load("SSGIComposite", "fragment")};
        result.ddgi = {.trace = Load("DDGIVoxelTrace", "compute"), .visibility = Load("DDGIVoxelVisibility", "compute"),
                       .reset = Load("DDGIProbeReset", "compute"),
                       .state = Load("DDGIProbeState", "compute"),
                       .blendIrradiance = Load("DDGIBlendIrradiance", "compute"),
                       .blendDistance = Load("DDGIBlendDistance", "compute"),
                       .blendRadiance = Load("DDGIBlendRadiance", "compute"),
                       .apply = {Load("DDGIApply", "vertex"), Load("DDGIApply", "fragment")},
                       .probes = {Load("DDGIProbes", "vertex"), Load("DDGIProbes", "fragment")},
                       .gather = {Load("DDGIGather", "vertex"), Load("DDGIGather", "fragment")},
                       .upsampledApply = {Load("DDGIUpsampledApply", "vertex"), Load("DDGIUpsampledApply", "fragment")},
                       .rayQueryTrace = Load("DDGIRayQueryTrace", "compute"),
                       .rayQueryTraceTextured = Load("DDGIRayQueryTraceTextured", "compute"),
                       .rayQueryVisibility = Load("DDGIRayQueryVisibility", "compute"),
                       .reflectionTrace = Load("DDGIReflectionTrace", "compute")};
        const auto addPostProcess = [&](BasicPostProcessEffectType type, std::string_view module)
        {
            result.postProcess[static_cast<std::size_t>(type)] = {
                .vertex = Load(module, "vertex"), .fragment = Load(module, "fragment")};
        };
        addPostProcess(BasicPostProcessEffectType::ToneMapping, "ToneMapping");
        addPostProcess(BasicPostProcessEffectType::GammaCorrection, "GammaCorrection");
        addPostProcess(BasicPostProcessEffectType::FXAA, "FXAA");
        addPostProcess(BasicPostProcessEffectType::ColorGrading, "ColorGrading");
        addPostProcess(BasicPostProcessEffectType::ChromaticAberration, "ChromaticAberration");
        addPostProcess(BasicPostProcessEffectType::MotionBlur, "MotionBlur");
        addPostProcess(BasicPostProcessEffectType::DepthOfField, "DepthOfField");
        addPostProcess(BasicPostProcessEffectType::TAA, "TAA");
        addPostProcess(BasicPostProcessEffectType::SSAO, "SSAO");
        addPostProcess(BasicPostProcessEffectType::SSR, "SSR");
        addPostProcess(BasicPostProcessEffectType::VolumetricFog, "VolumetricFog");
        addPostProcess(BasicPostProcessEffectType::PhysicalSky, "PhysicalSky");
        addPostProcess(BasicPostProcessEffectType::Ocean, "Ocean");
        addPostProcess(BasicPostProcessEffectType::VolumetricCloud, "VolumetricCloud");
        addPostProcess(BasicPostProcessEffectType::SceneComposite, "SceneComposite");
        result.autoExposure[0] = {.vertex = Load("AutoExposureMeter", "vertex"),
                                  .fragment = Load("AutoExposureMeter", "fragment")};
        result.autoExposure[1] = {.vertex = Load("AutoExposureApply", "vertex"),
                                  .fragment = Load("AutoExposureApply", "fragment")};
        result.autoExposureHistogram = {Load("AutoExposureHistogramClear", "compute"),
                                        Load("AutoExposureHistogramBuild", "compute")};
        result.taaCompute = Load("TAACompute", "compute");
        constexpr std::array<std::string_view, 4> bloomModules{
            "BloomPrefilter", "BloomDownsample", "BloomUpsample", "BloomComposite"};
        for (std::size_t index = 0; index < bloomModules.size(); ++index)
            result.bloom[index] = {.vertex = Load(bloomModules[index], "vertex"),
                                   .fragment = Load(bloomModules[index], "fragment")};
        constexpr std::array<std::string_view, 6> lensFlareModules{
            "LensFlarePrefilter", "LensFlareDownsample", "LensFlareSprites", "LensFlareStreak", "LensFlareGhosts",
            "LensFlareComposite"};
        for (std::size_t index = 0; index < lensFlareModules.size(); ++index)
            result.lensFlare[index] = {.vertex = Load(lensFlareModules[index], "vertex"),
                                       .fragment = Load(lensFlareModules[index], "fragment")};
        constexpr std::array<std::string_view, 3> ssaoModules{
            "SSAO", "SSAOResolve", "SSAOHorizon"};
        for (std::size_t index = 0; index < ssaoModules.size(); ++index)
            result.ssao[index] = {.vertex = Load(ssaoModules[index], "vertex"),
                                   .fragment = Load(ssaoModules[index], "fragment")};
        result.indirectFragments = {Load("BasicLitIndirect", "fragment"), Load("BasicLitStandardIndirect", "fragment")};
        result.terrain = {
            .vertices = {Load("BasicLitTerrain", "vertex"), Load("BasicLitTerrainInstanced", "vertex")},
            .colorVertices = {Load("BasicLitTerrainColor", "vertex"), Load("BasicLitTerrainColorInstanced", "vertex")},
            .fragment = Load("BasicLitTerrain", "fragment"),
            .coverageFragment = Load("BasicLitTerrainCoverage", "fragment"),
            .indirectFragment = Load("BasicLitTerrainIndirect", "fragment"),
            .compactFragments = {Load("BasicLitTerrainColor", "fragment"), Load("BasicLitTerrainColorMotion", "fragment")}};
        result.impostor = {.vertex = Load("BasicLitImpostor", "vertex"), .colorVertex = Load("BasicLitImpostorColor", "vertex")};
        result.detailGrass = {.generate = Load("DetailGrassGenerate", "compute"),
                              .vertex = Load("BasicLitGrass", "vertex"),
                              .colorVertex = Load("BasicLitGrassColor", "vertex"),
                              .fragment = Load("BasicLitGrass", "fragment"),
                              .coverageFragment = Load("BasicLitGrassCoverage", "fragment"),
                              .indirectFragment = Load("BasicLitGrassIndirect", "fragment"),
                              .compactFragments = {Load("BasicLitGrassColor", "fragment"), Load("BasicLitGrassColorMotion", "fragment")}};
        result.instanceCulling = {Load("InstanceCullingCount", "compute"), Load("InstanceCullingScan", "compute"),
                                  Load("InstanceCullingScatter", "compute")};
        result.ssaoDenoise = {Load("SSAODenoise", "vertex"),Load("SSAODenoise", "fragment")};
        result.ssaoUpsample = {Load("SSAOUpsample", "vertex"),Load("SSAOUpsample", "fragment")};
        result.lightVisibility = {.contact = Load("LightVisibility", "compute"), .voxel = Load("LightVisibilityVoxel", "compute"),
                                  .rayQuery = Load("LightVisibilityRayQuery", "compute")};
        result.directionalShadowMask = {Load("DirectionalShadowMask", "vertex"), Load("DirectionalShadowMask", "fragment")};
        result.deferredSurfaceLighting = {Load("DeferredSurfaceLighting", "vertex"), Load("DeferredSurfaceLighting", "fragment")};
        result.deferredSurfaceLightingReflections = {Load("DeferredSurfaceLightingReflections", "vertex"),
                                                     Load("DeferredSurfaceLightingReflections", "fragment")};
        result.diffuseProbeTrace = {Load("DiffuseProbeTrace", "vertex"), Load("DiffuseProbeTrace", "fragment")};
        result.diffuseProbeComposite = {Load("DiffuseProbeComposite", "vertex"), Load("DiffuseProbeComposite", "fragment")};
        result.diffuseProbeTraceReflections = {Load("DiffuseProbeTraceReflections", "vertex"), Load("DiffuseProbeTraceReflections", "fragment")};
        result.diffuseProbeCompositeReflections = {Load("DiffuseProbeCompositeReflections", "vertex"), Load("DiffuseProbeCompositeReflections", "fragment")};
        result.backgroundMotion = {Load("BackgroundMotion", "vertex"), Load("BackgroundMotion", "fragment")};
        result.upscalerSharpening = {Load("UpscalerSharpening", "vertex"), Load("UpscalerSharpening", "fragment")};
        result.oceanCamera = {Load("OceanCamera", "vertex"), Load("OceanCamera", "fragment")};
        result.occlusion = {Load("OcclusionDepth", "vertex"), Load("OcclusionDepth", "fragment"),
                            Load("OcclusionReduce", "compute"), Load("OcclusionTest", "compute")};
        result.lightClusterCulling = Load("LightClusterCulling", "compute");
        result.bindless = {.vertex = Load("BasicLitBindless", "vertex"),
                           .colorVertex = Load("BasicLitBindlessColor", "vertex"),
                           .fragments = {Load("BasicLitBindless", "fragment"), Load("BasicLitBindlessColor", "fragment"),
                                         Load("BasicLitBindlessColorMotion", "fragment"),
                                         Load("BasicLitBindlessIndirect", "fragment")},
                           .visibility = Load("GpuDrivenVisibility", "compute")};
        constexpr std::array<std::string_view, 7> virtualCompute{
            "VSMReset", "VSMRequest", "VSMAllocate", "VSMSignature", "VSMBudget", "VSMBin", "VSMPublish"};
        for (std::size_t index = 0; index < virtualCompute.size(); ++index)
            result.virtualShadows.compute[index] = Load(virtualCompute[index], "compute");
        constexpr auto &virtualRaster = VirtualShadowShaders::RasterModules;
        for (std::size_t index = 0; index < virtualRaster.size(); ++index)
        {
            result.virtualShadows.raster[index * 2] = Load(virtualRaster[index], "vertex");
            result.virtualShadows.raster[index * 2 + 1] = Load(virtualRaster[index], "fragment");
        }
        result.vctCompute[0] = Load("VCTResolve", "compute");
        result.vctCompute[1] = Load("VCTDirectionalMip", "compute");
        result.vctCompute[2] = Load("VCTBounceUpdate", "compute");
        result.vctCompute[3] = Load("VCTRelight", "compute");
        result.surfaceCache = {.captureVertex = Load("SurfaceCacheCapture", "vertex"),
                               .captureFragment = Load("SurfaceCacheCapture", "fragment"),
                               .lighting = Load("SurfaceCacheLighting", "compute"),
                               .vctRelight = Load("VCTRelightSurfaceCache", "compute"),
                               .debug = {Load("SurfaceCacheDebug", "vertex"), Load("SurfaceCacheDebug", "fragment")}};
        result.vctVoxelization.vertexShader = Load("VCTVoxelize", "vertex");
        result.vctVoxelization.geometryShader = Load("VCTVoxelize", "geometry");
        result.vctVoxelization.fragmentShader = Load("VCTVoxelize", "fragment");
        result.graphVariants = ShaderGraphVariantCache::ForShaderPackage(m_root);
        return result;
    }

    std::filesystem::path ShaderArtifactLibrary::DefaultRoot()
    {
        // Allow diagnostic captures to pin their shader package as well as the
        // executable. A bad override must fail rather than mix package versions.
        if (const char *root = std::getenv("PLUTOGE_SHADER_ROOT"); root && *root)
        {
            if (!std::filesystem::is_directory(root))
                throw std::runtime_error("PLUTOGE_SHADER_ROOT is not a directory");
            return root;
        }
        // Standalone builds ship the same shader package beside the executable.
        // Resolve against the executable, independent of its working directory.
        std::filesystem::path executable;
#ifdef _WIN32
        std::wstring path(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (size && size < path.size()) { path.resize(size); executable = path; }
#elif defined(__APPLE__)
        std::uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        std::string path(size, '\0');
        if (_NSGetExecutablePath(path.data(), &size) == 0) executable = path.c_str();
#else
        std::error_code error;
        executable = std::filesystem::read_symlink("/proc/self/exe", error);
#endif
        if (!executable.empty())
        {
            const auto shipped = executable.parent_path() / "Shaders";
            if (std::filesystem::is_regular_file(shipped / "BasicLit.vertex.spv")) return shipped;
        }
        return PLUTO_RHI_SHADER_DIR;
    }
}
