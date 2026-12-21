add_library(PlutoGERender
    src/RetainedRenderScene.cpp
    src/RenderSceneFrontend.cpp
    src/DebugDraw.cpp
    src/BasicRenderer.cpp
    src/PreparedMeshUpload.cpp
    src/GeometryRendering.cpp
    src/VirtualShadowMaps.cpp
    src/OcclusionCulling.cpp
    src/LightClusterGrid.cpp
    src/LtcTable.cpp
    src/bake/GpuLightmapBaker.cpp
    src/reflections/BakedCapturePrefilter.cpp
    src/reflections/RealtimeReflectionCaptures.cpp
    src/raytracing/RayTracedLighting.cpp
    src/raytracing/RayTracedReflections.cpp
    src/raytracing/RayTracedSurface.cpp
    src/surfacecache/AtlasAllocator.cpp
    src/surfacecache/CardLayout.cpp
    src/surfacecache/CardResidency.cpp
    src/surfacecache/SurfaceCacheGrid.cpp
    src/surfacecache/SurfaceCacheLighting.cpp
    src/surfacecache/SurfaceCacheObjects.cpp
    src/surfacecache/SurfaceCacheRelight.cpp
    src/surfacecache/SurfaceCacheRenderer.cpp
    src/surfacecache/SurfaceCacheScene.cpp
    src/raytracing/RayTracingScene.cpp
    src/gi/RayQueryDdgiRaySource.cpp
    src/GpuDrivenOpaque.cpp
    src/RenderGraph.cpp
    src/ParallelRecording.cpp
    src/GeometryArena.cpp
    src/SceneEnvironment.cpp
    src/LightmapUvs.cpp
    src/SceneOutline.cpp
    src/FoliageWind.cpp
    src/PhysicalSkyModel.cpp
    src/atmosphere/AtmosphereLuts.cpp
    src/DisplayOutputEncoder.cpp
    src/SkyIrradiance.cpp
    src/RhiRenderService.cpp
    src/LoadingScreenTarget.cpp
    src/RmlLoadingDocument.cpp
    src/RhiSkinning.cpp
    src/RhiGpuSkinning.cpp
    src/DeferredProbeIrradiance.cpp
    src/TemporalReconstructionPasses.cpp
    src/screenspace/ScreenSpacePass.cpp
    src/screenspace/ScreenSpaceGuide.cpp
    src/screenspace/ScreenSpaceAmbientOcclusion.cpp
    src/screenspace/ScreenSpaceReflections.cpp
    src/screenspace/ScreenSpaceGlobalIllumination.cpp
    src/lighting/LightVisibilityMask.cpp
    src/lighting/LightVisibilitySlots.cpp
    src/lighting/LightProfile.cpp
    src/lighting/LightProfileAtlas.cpp
    src/lighting/LightCookieAtlas.cpp
    src/lighting/LocalShadowAtlasLayout.cpp
    src/lighting/LocalLightSelection.cpp
    src/lighting/LocalLightPacking.cpp
    src/lighting/WorldLightOcclusionSources.cpp
    src/gi/DdgiProbeGrid.cpp
    src/gi/DdgiSettings.cpp
    src/gi/DdgiVolume.cpp
    src/gi/VoxelDdgiRaySource.cpp
    src/gi/VoxelSceneBinding.cpp
    src/CloudNoiseVolume.cpp
    src/CloudOcclusion.cpp
    src/CloudShadowMap.cpp
    src/atmosphere/CloudTemporalFilter.cpp
    src/atmosphere/FogFroxelVolume.cpp
    src/atmosphere/FogMedia.cpp
    src/atmosphere/FogScatteringVolume.cpp
    src/DirectionalShadowMask.cpp
    src/DeferredSurfaceLighting.cpp
    src/OutlinePass.cpp
    src/InstanceStorage.cpp
    src/InstanceBinning.cpp
    src/ImpostorDraws.cpp
    src/DirectionalShadowCascades.cpp
    src/GpuInstanceCulling.cpp
    src/DetailGrass.cpp
    src/DetailGrassRenderer.cpp
    src/RhiDetailGrass.cpp
    src/SunOcclusion.cpp
    src/SunOcclusionBuilder.cpp
    src/HeightFog.cpp
    src/FogVolume.cpp
    src/SkinningLodLayout.cpp
    src/RhiSceneRenderer.cpp
    src/AmbientProbeDebug.cpp
    src/AdaptiveProbeTextures.cpp
    src/RhiTerrainLayerCache.cpp
    src/RhiCameraStack.cpp
    src/RhiRenderTextureRenderer.cpp
    src/RenderTexture.cpp
    src/ScenePortrait.cpp
    src/RhiOcean.cpp
    src/RhiPostProcessAdapter.cpp
    src/PostProcessGraph.cpp
    src/PostProcessResourcePool.cpp
    src/PostProcessGraphExecutor.cpp
    src/TextureManager.cpp
    src/TextureDecodeQueue.cpp
    src/ImageDecoding.cpp
    src/TextureCooking.cpp
    src/TextureBlockDecoding.cpp
    src/TextureSourceIndex.cpp
    src/TextureCompression.cpp
    src/TextureResolution.cpp
    src/CompressedTextureStore.cpp
    src/TextureCompressionQueue.cpp
    src/RhiTextureCompression.cpp
    src/RhiTextureStreaming.cpp
    src/TextureStreaming.cpp
    src/DynamicResolution.cpp
    src/ShaderArtifacts.cpp
    src/Texture.cpp
    src/TerrainLayers.cpp
    src/ShaderGraph.cpp
    src/ShaderGraphProgram.cpp
    src/ShaderGraphCodegen.cpp
    src/ShaderGraphVariants.cpp
    src/SlangShaderGraphCompiler.cpp
    src/ShaderGraphCpu.cpp
    src/ShaderGraphTessellation.cpp
    src/rhi/DeferredCommandList.cpp
    src/rhi/RenderDeviceFactory.cpp
    src/rhi/vulkan/VulkanBootstrap.cpp
    src/rhi/vulkan/VulkanDevice.cpp
    src/rhi/vulkan/VulkanPipelines.cpp
    src/Mesh.cpp
    src/postprocess/AutoExposureEffect.cpp
    src/postprocess/BloomEffect.cpp
    src/postprocess/ColorGradingEffect.cpp
    src/postprocess/ChromaticAberrationEffect.cpp
    src/postprocess/SceneCompositeEffect.cpp
    src/postprocess/ToneMappingEffect.cpp
    src/postprocess/SSAOEffect.cpp
    src/postprocess/SSGIEffect.cpp
    src/postprocess/DDGIEffect.cpp
    src/postprocess/SSREffect.cpp
    src/postprocess/TAAEffect.cpp
    src/postprocess/MotionBlurEffect.cpp
    src/postprocess/DepthOfFieldEffect.cpp
    src/postprocess/LensFlareEffect.cpp
    src/postprocess/FXAAEffect.cpp
    src/postprocess/GammaCorrectionEffect.cpp
    src/postprocess/PostProcessEffectFactory.cpp
    src/RmlUiRuntime.cpp
    src/RmlUiRhiRenderer.cpp
    src/UIRhiRenderer.cpp
    src/NativeUIRenderer.cpp
    src/NativeUIPreview.cpp
)

add_library(PlutoGE::Render ALIAS PlutoGERender)

find_program(PLUTO_SLANGC_EXECUTABLE NAMES slangc)
if (PLUTO_SLANGC_EXECUTABLE)
    set(PLUTO_RHI_SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")

    set(PLUTO_VCT_SHARED_SHADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTLightingParameters.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTLighting.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTVoxelOpacity.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang")
    function(pluto_add_slang_graphics_shader MODULE SOURCE VERTEX_ENTRY FRAGMENT_ENTRY)
        set(vct_dependencies)
        if (MODULE MATCHES "^VCT")
            set(vct_dependencies ${PLUTO_VCT_SHARED_SHADERS})
        endif()
        set(material_dependencies)
        if (MODULE MATCHES "^SSR")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochasticRays.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang")
        endif()
        if (MODULE MATCHES "^SSGI")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang")
        endif()
        if (MODULE MATCHES "^DDGI")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VoxelSceneSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIReflection.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SkyEnvironmentConfig.h")
        endif()
        # Fog reads the DDGI probes' ambient light (FogProbeLighting.slang).
        if (MODULE MATCHES "^VolumetricFog")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogProbeLighting.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h")
        endif()
        if (MODULE MATCHES "^SSAO")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAO.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOHorizonSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOResolve.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang")
        endif()
        if (MODULE MATCHES "^DiffuseProbe")
            list(APPEND material_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SceneLightingParameters.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientProbeSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AdaptiveProbeSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AdaptiveProbeLookup.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BakedEnvironment.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceNormalMarks.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AmbientProbeConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightVisibilityConfig.h")
        endif()
        # Every module whose source includes BasicLit.slang (directly or through BasicLitStandard.slang): its object
        # and vertex layouts must rebuild with it, or depth and shading passes disagree about them.
        if (MODULE MATCHES "^(BasicLit|GeometryDepth|DeferredSurfaceLighting|DirectionalShadowMask)" OR MODULE STREQUAL "Glass" OR
            MODULE STREQUAL "ParticleBoundary")
            set(material_dependencies
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitStandard.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightmapSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/TerrainLayers.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SceneLightingParameters.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightClusters.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LocalLightRecords.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightCookieConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BindlessMaterials.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightClusterConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightVisibilityConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientProbeSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AdaptiveProbeSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AdaptiveProbeLookup.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BakedEnvironment.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceBrdf.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceWetness.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceLayers.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceFeatures.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/TranslucencyFeatures.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceSunOcclusion.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FoliageCrown.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderCodeSize.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceNormalMarks.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowTent.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShadowPenumbra.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightProfileSampling.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightProfileConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIForward.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AmbientProbeConfig.h")
        endif()
        set(outputs
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.vertex.spv"
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.fragment.spv")
        add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUTO_RHI_SHADER_OUTPUT_DIR}"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${VERTEX_ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.vertex.spv"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${FRAGMENT_ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.fragment.spv"
        DEPENDS ${vct_dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogIntegration.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxelLayout.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogScattering.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudNoise.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/CloudOcclusionLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogLightingParameters.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogAmbientVolumes.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogLightShadows.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LocalShadowConfig.h" "${SOURCE}" ${ARGN} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphEvaluation.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FoliageWind.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FoliageWindLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTSecondaryBounce.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalVolumeShadow.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SunOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/VirtualShadowConfig.h" ${material_dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCoverage.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyModel.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyCelestial.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PhysicalSkyLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AtmosphereCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AtmosphereConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PostProcessLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SkyEnvironmentConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Fullscreen.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang"
        COMMENT "Compiling ${MODULE} Slang shader for Vulkan"
        VERBATIM)
        set_property(GLOBAL APPEND PROPERTY PLUTO_RHI_SHADER_OUTPUTS ${outputs})
    endfunction()

    function(pluto_add_slang_compute_shader MODULE SOURCE ENTRY)
        set(vct_dependencies)
        if (MODULE MATCHES "^VCT")
            set(vct_dependencies ${PLUTO_VCT_SHARED_SHADERS})
        endif()
        if (MODULE MATCHES "^AutoExposure")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AutoExposureConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang")
        endif()
        if (MODULE MATCHES "^LightCluster")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightClusterConfig.h")
        endif()
        if (MODULE MATCHES "^SSGI")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang")
        endif()
        if (MODULE MATCHES "^DDGI")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIVoxelHits.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTVoxelOpacity.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheLayers.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SurfaceCacheConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ReflectionLobes.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VoxelSceneSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIReflection.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseResponse.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AmbientOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SkyEnvironmentConfig.h")
        endif()
        if (MODULE MATCHES "^ReflectionCapture")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentSampling.slang")
        endif()
        if (MODULE MATCHES "^LightVisibility")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityPass.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VoxelSceneSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightVisibilityConfig.h")
        endif()
        if (MODULE MATCHES "SurfaceCache")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VoxelSceneSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightProfileSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightProfileConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTRelight.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheLayers.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SurfaceCacheConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIForward.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h")
        endif()
        if (MODULE MATCHES "^DetailGrass")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DetailGrassCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DetailGrassLayout.h")
        endif()
        if (MODULE MATCHES "^SSR|^ScreenSpace")
            list(APPEND vct_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuide.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochastic.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochasticRays.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang")
        endif()
        set(outputs
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.compute.spv")
        add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUTO_RHI_SHADER_OUTPUT_DIR}"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.compute.spv"
        DEPENDS ${vct_dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogIntegration.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxelLayout.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogScattering.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudNoise.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/CloudOcclusionLayout.h" "${SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyModel.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyCelestial.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PhysicalSkyLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PostProcessLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphEvaluation.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FoliageWind.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FoliageWindLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTSecondaryBounce.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalVolumeShadow.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SunOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/VirtualShadowConfig.h"
        COMMENT "Compiling ${MODULE} Slang compute shader for Vulkan"
        VERBATIM)
        set_property(GLOBAL APPEND PROPERTY PLUTO_RHI_SHADER_OUTPUTS ${outputs})
    endfunction()

    # Hardware ray tracing compute shaders (RayQuery): SPIR-V 1.4. Optional DEFINES name preprocessor macros for
    # variants and must come after the dependencies, which are the remaining arguments.
    function(pluto_add_slang_ray_query_shader MODULE SOURCE ENTRY)
        cmake_parse_arguments(PARSE_ARGV 3 RAY_QUERY "" "" "DEFINES")
        set(dependencies "${SOURCE}" ${RAY_QUERY_UNPARSED_ARGUMENTS})
        set(defines)
        foreach(define IN LISTS RAY_QUERY_DEFINES)
            list(APPEND defines -D ${define})
        endforeach()
        set(outputs "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.compute.spv")
        add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUTO_RHI_SHADER_OUTPUT_DIR}"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" ${defines} -entry ${ENTRY} -stage compute -target spirv -profile spirv_1_4+spvRayQueryKHR+spvRayQueryPositionFetchKHR -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.compute.spv"
        DEPENDS ${dependencies}
        COMMENT "Compiling ${MODULE} Slang ray query shader for Vulkan"
        VERBATIM)
        set_property(GLOBAL APPEND PROPERTY PLUTO_RHI_SHADER_OUTPUTS ${outputs})
    endfunction()

    function(pluto_add_slang_geometry_shader MODULE SOURCE VERTEX_ENTRY GEOMETRY_ENTRY FRAGMENT_ENTRY)
        set(vct_dependencies)
        if (MODULE MATCHES "^VCT")
            set(vct_dependencies ${PLUTO_VCT_SHARED_SHADERS})
        endif()
        set(outputs
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.vertex.spv"
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.geometry.spv"
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.fragment.spv")
        add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUTO_RHI_SHADER_OUTPUT_DIR}"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${VERTEX_ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.vertex.spv"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${GEOMETRY_ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.geometry.spv"
        COMMAND ${PLUTO_SLANGC_EXECUTABLE} "${SOURCE}" -entry ${FRAGMENT_ENTRY} -target spirv -profile spirv_1_3 -matrix-layout-column-major -o "${PLUTO_RHI_SHADER_OUTPUT_DIR}/${MODULE}.fragment.spv"
        DEPENDS ${vct_dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogIntegration.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxelLayout.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogScattering.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogEnvironment.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudNoise.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/CloudOcclusionLayout.h" "${SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyModel.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyCelestial.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PhysicalSkyLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PostProcessLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphEvaluation.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FoliageWind.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FoliageWindLayout.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTSecondaryBounce.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTCoverage.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalVolumeShadow.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SunOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/VirtualShadowConfig.h"
        COMMENT "Compiling ${MODULE} Slang geometry pipeline for Vulkan"
        VERBATIM)
        set_property(GLOBAL APPEND PROPERTY PLUTO_RHI_SHADER_OUTPUTS ${outputs})
    endfunction()

    pluto_add_slang_graphics_shader(ThumbnailCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ThumbnailCopy.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(LightCookieCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightCookieCopy.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(PortraitCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PortraitCopy.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(RenderTextureResolve "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RenderTextureResolve.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(CameraStackComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CameraStackComposite.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(CameraStackTemporalComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CameraStackTemporalComposite.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(CameraStackTemporalMetadata "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CameraStackTemporalComposite.slang" vertexMain metadataMain)
    pluto_add_slang_graphics_shader(CameraStackTemporalTransparency "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CameraStackTemporalComposite.slang" vertexMain transparencyMain)
    pluto_add_slang_graphics_shader(ParticlesInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Particles.slang" instancedVertexMain fragmentMain)
    pluto_add_slang_graphics_shader(VolumetricFogTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain traceMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogTraceMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain traceMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    # The froxel lighting volume's injection, and the march that reads it (FogFroxels.slang).
    pluto_add_slang_graphics_shader(VolumetricFogFroxels "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain froxelMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogProbeLight "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain probeLightMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogHazeShare "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain hazeShareMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogFroxelsMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain froxelMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogFroxelTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain traceFroxelMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogFroxelTraceMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain traceFroxelMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogFroxelApply "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain fragmentFroxelMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogFroxelApplyMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain fragmentFroxelMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    # The froxel volume integrated front to back for transparent surfaces (FogScattering.slang).
    pluto_add_slang_graphics_shader(VolumetricFogScattering "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain scatteringMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogScatteringMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain scatteringMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricCloudTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudBaked.slang" vertexMain traceMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloud.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudDensity.slang")
    pluto_add_slang_graphics_shader(VolumetricComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricComposite.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(FusedColor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FusedColor.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ColorOperations.slang")
    pluto_add_slang_graphics_shader(Particles "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Particles.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(Decals "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Decals.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(DecalSnapshot "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Decals.slang" vertexMain snapshotMain)
    pluto_add_slang_graphics_shader(DecalBuffer "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Decals.slang" vertexMain bufferMain "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DecalBufferConfig.h")
    pluto_add_slang_graphics_shader(BasicLit "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitStandard "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitStandard.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitColorInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang" colorInstancedVertexMain colorMain)
    pluto_add_slang_graphics_shader(BasicLitStandardInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitStandard.slang" instancedVertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitStandardColorInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitStandard.slang" colorInstancedVertexMain colorMain)
    pluto_add_slang_graphics_shader(BasicLitTerrain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitTerrain.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitTerrainInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitTerrain.slang" instancedVertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitTerrainColorInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitTerrain.slang" colorInstancedVertexMain colorMain)
    pluto_add_slang_graphics_shader(BasicLitTerrainIndirect "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitTerrain.slang" vertexMain indirectMain)
    foreach(pass Count Scan Scatter)
        string(TOLOWER "${pass}" entry)
        pluto_add_slang_compute_shader(InstanceCulling${pass} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/InstanceCulling.slang" ${entry}Main)
    endforeach()
    # Impostor cards: vertex stages only matter; they pair with the BasicLitStandard fragments.
    pluto_add_slang_graphics_shader(BasicLitImpostor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitImpostor.slang" impostorVertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ImpostorLayout.slang")
    pluto_add_slang_graphics_shader(BasicLitImpostorColor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitImpostor.slang" impostorColorVertexMain colorMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ImpostorLayout.slang")
    # Detail grass (docs/DETAIL_GRASS.md): the generation pass, and the BasicLitGrass variant's vertex stages with the
    # fragments of every geometry layout.
    pluto_add_slang_compute_shader(DetailGrassGenerate "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DetailGrassGenerate.slang" generateMain)
    set(PLUTO_DETAIL_GRASS_SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DetailGrassCommon.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DetailGrassLayout.h")
    pluto_add_slang_graphics_shader(BasicLitGrass "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitGrass.slang" grassVertexMain fragmentMain
        ${PLUTO_DETAIL_GRASS_SHADERS})
    pluto_add_slang_graphics_shader(BasicLitGrassColor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitGrass.slang" grassColorVertexMain colorMain
        ${PLUTO_DETAIL_GRASS_SHADERS})
    pluto_add_slang_graphics_shader(BasicLitGrassColorMotion "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitGrass.slang" grassVertexMain colorMotionMain
        ${PLUTO_DETAIL_GRASS_SHADERS})
    pluto_add_slang_graphics_shader(BasicLitGrassCoverage "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitGrass.slang" grassColorVertexMain coverageMain
        ${PLUTO_DETAIL_GRASS_SHADERS})
    pluto_add_slang_graphics_shader(BasicLitGrassIndirect "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitGrass.slang" grassVertexMain indirectMain
        ${PLUTO_DETAIL_GRASS_SHADERS})
    foreach(material IN ITEMS BasicLit BasicLitStandard BasicLitTerrain)
        pluto_add_slang_graphics_shader(${material}Color "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${material}.slang" colorVertexMain colorMain)
        pluto_add_slang_graphics_shader(${material}ColorMotion "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${material}.slang" vertexMain colorMotionMain)
        pluto_add_slang_graphics_shader(${material}Coverage "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${material}.slang" vertexMain coverageMain)
    endforeach()
    # Bindless standard materials for GPU-driven opaque draws; one module per geometry output layout family.
    pluto_add_slang_graphics_shader(BasicLitBindless "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitBindless.slang" bindlessVertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BasicLitBindlessColor "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitBindless.slang" bindlessColorVertexMain colorMain)
    pluto_add_slang_graphics_shader(BasicLitBindlessColorMotion "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitBindless.slang" bindlessVertexMain colorMotionMain)
    pluto_add_slang_graphics_shader(BasicLitBindlessIndirect "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitBindless.slang" bindlessVertexMain indirectMain)
    pluto_add_slang_graphics_shader(GeometryDepth "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GeometryDepth.slang" depthVertexMain depthFragmentMain)
    pluto_add_slang_graphics_shader(GeometryDepthInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GeometryDepth.slang" depthInstancedVertexMain depthInstancedFragmentMain)
    pluto_add_slang_graphics_shader(Glass "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Glass.slang" vertexMain transparentMain)
    pluto_add_slang_graphics_shader(ParticleBoundary "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Glass.slang" vertexMain particleBoundaryMain)
    pluto_add_slang_graphics_shader(GlassSceneCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GlassSceneCopy.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(GlassColorCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GlassSceneCopy.slang" vertexMain colorFragment)
    pluto_add_slang_graphics_shader(GlassDepthCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GlassSceneCopy.slang" vertexMain depthFragment)
    pluto_add_slang_graphics_shader(BasicLitInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang" instancedVertexMain fragmentMain)
    foreach(stage Reset Request Allocate Signature Budget Bin Publish)
        string(TOLOWER "${stage}" entry)
        pluto_add_slang_compute_shader(VSM${stage} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowCompute.slang" ${entry}Main)
    endforeach()
    pluto_add_slang_graphics_shader(VSMReceiverRigid "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRigid.slang" receiverVertex receiverFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang")
    pluto_add_slang_graphics_shader(VSMReceiverRigidOpaque "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRigid.slang" receiverVertex receiverOpaqueFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang")
    pluto_add_slang_graphics_shader(VSMPageRigid "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRigid.slang" pageVertex pageFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang")
    pluto_add_slang_graphics_shader(VSMPageBatch "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowBatch.slang" pageVertex pageFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang")
    pluto_add_slang_graphics_shader(OcclusionDepth "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OcclusionDepth.slang" vertexMain fragmentMain)
    pluto_add_slang_compute_shader(GpuDrivenVisibility "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GpuDrivenVisibility.slang" visibilityMain)
    pluto_add_slang_compute_shader(LightClusterCulling "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightClusterCulling.slang" cullMain)
    pluto_add_slang_compute_shader(OcclusionReduce "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Occlusion.slang" reduceMain)
    pluto_add_slang_compute_shader(OcclusionTest "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Occlusion.slang" testMain)
    pluto_add_slang_compute_shader(GpuSkinning "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GpuSkinning.slang" computeMain)
    pluto_add_slang_graphics_shader(VSMReceiver "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang" receiverVertex receiverFragment)
    pluto_add_slang_graphics_shader(VSMReceiverOpaque "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang" receiverVertex receiverOpaqueFragment)
    pluto_add_slang_graphics_shader(VSMPage "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang" pageVertex pageFragment)
    pluto_add_slang_graphics_shader(VSMClear "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang" clearVertex clearFragment)
    pluto_add_slang_graphics_shader(VSMRestore "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VirtualShadowRaster.slang" restoreVertex restoreFragment)
    pluto_add_slang_graphics_shader(DirectionalShadow "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalShadow.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(OpaqueShadow "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OpaqueShadow.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(ShadowDepthSeed "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShadowDepthSeed.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(DirectionalShadowInstanced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalShadow.slang" instancedVertexMain fragmentMain)
    pluto_add_slang_graphics_shader(DirectionalShadowMasked "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalShadow.slang" vertexMain maskedFragmentMain)
    pluto_add_slang_graphics_shader(DisplayOutput "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DisplayOutput.slang" vertexMain fragmentMain)
    # HDR output (docs/HDR_OUTPUT.md): the display pass with the highlights kept, and the encoder before present.
    pluto_add_slang_graphics_shader(DisplayOutputHdr "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DisplayOutput.slang" vertexMain hdrMain)
    pluto_add_slang_graphics_shader(DisplayEncode "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DisplayEncode.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(SelectionOutline "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SelectionOutline.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(RmlUi "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RmlUi.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(NativeUI "${CMAKE_CURRENT_SOURCE_DIR}/shaders/NativeUI.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(ToneMapping "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ToneMapping.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ColorOperations.slang")
    pluto_add_slang_graphics_shader(GammaCorrection "${CMAKE_CURRENT_SOURCE_DIR}/shaders/GammaCorrection.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(FXAA "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FXAA.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(ColorGrading "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ColorGrading.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ColorOperations.slang")
    pluto_add_slang_graphics_shader(ChromaticAberration "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ChromaticAberration.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(LensFlarePrefilter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" vertexMain prefilterMain)
    pluto_add_slang_graphics_shader(LensFlareDownsample "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" vertexMain downsampleMain)
    pluto_add_slang_graphics_shader(LensFlareSprites "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" spriteVertex spriteFragment)
    pluto_add_slang_graphics_shader(LensFlareStreak "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" vertexMain streakMain)
    pluto_add_slang_graphics_shader(LensFlareGhosts "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" vertexMain ghostsMain)
    pluto_add_slang_graphics_shader(LensFlareComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LensFlare.slang" vertexMain compositeMain)
    pluto_add_slang_graphics_shader(MotionBlur "${CMAKE_CURRENT_SOURCE_DIR}/shaders/MotionBlur.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(DepthOfField "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DepthOfField.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(TAA "${CMAKE_CURRENT_SOURCE_DIR}/shaders/TAA.slang" vertexMain fragmentMain)
    pluto_add_slang_compute_shader(TAACompute "${CMAKE_CURRENT_SOURCE_DIR}/shaders/TAA.slang" computeMain)
    pluto_add_slang_graphics_shader(AutoExposureMeter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AutoExposure.slang" vertexMain meterMain "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AutoExposureConfig.h")
    pluto_add_slang_graphics_shader(AutoExposureApply "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AutoExposure.slang" vertexMain applyMain "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/AutoExposureConfig.h")
    pluto_add_slang_compute_shader(AutoExposureHistogramClear "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AutoExposureHistogram.slang" clearMain)
    pluto_add_slang_compute_shader(AutoExposureHistogramBuild "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AutoExposureHistogram.slang" buildMain)
    pluto_add_slang_graphics_shader(SSAODenoise "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOResolve.slang" vertexMain denoiseMain)
    pluto_add_slang_graphics_shader(SSAOUpsample "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOUpsample.slang" vertexMain fragmentMain)
    pluto_add_slang_compute_shader(LightVisibility "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibility.slang" computeMain)
    pluto_add_slang_compute_shader(LightVisibilityVoxel "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityVoxel.slang" computeMain)
    pluto_add_slang_graphics_shader(DirectionalShadowMask "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DirectionalShadowMask.slang" shadowMaskVertex shadowMaskFragment
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang")
    pluto_add_slang_graphics_shader(DeferredSurfaceLighting "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DeferredSurfaceLighting.slang"
        deferredSurfaceLightingVertex deferredSurfaceLightingFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DepthReceiver.slang")
    pluto_add_slang_graphics_shader(DeferredSurfaceLightingReflections "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DeferredSurfaceLighting.slang"
        deferredSurfaceLightingVertex deferredSurfaceLightingReflectionsFragment "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DepthReceiver.slang")
    pluto_add_slang_graphics_shader(DiffuseProbeTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseProbeResolve.slang" vertexMain traceMain)
    pluto_add_slang_graphics_shader(DiffuseProbeComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseProbeResolve.slang" vertexMain compositeMain)
    pluto_add_slang_graphics_shader(DiffuseProbeTraceReflections "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseProbeResolve.slang" vertexMain traceReflectionsMain)
    pluto_add_slang_graphics_shader(DiffuseProbeCompositeReflections "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DiffuseProbeResolve.slang" vertexMain compositeReflectionsMain)
    pluto_add_slang_compute_shader(ScreenSpaceGuide "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuide.slang" buildMain)
    pluto_add_slang_compute_shader(ScreenSpaceGuideHierarchy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideHierarchy.slang" buildMain)
    pluto_add_slang_graphics_shader(BasicLitIndirect "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLit.slang" vertexMain indirectMain)
    pluto_add_slang_graphics_shader(BasicLitStandardIndirect "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BasicLitStandard.slang" vertexMain indirectMain)
    pluto_add_slang_graphics_shader(SSAO "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAO.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(SSAOResolve "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOResolve.slang" vertexMain resolveMain)
    pluto_add_slang_graphics_shader(SSAOHorizon "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSAOHorizon.slang" vertexMain fragmentMain)
    pluto_add_slang_compute_shader(SSGITrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSGI.slang" traceMain)
    pluto_add_slang_graphics_shader(SSGIFilter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSGI.slang" vertexMain filterMain)
    pluto_add_slang_graphics_shader(SSGITemporal "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSGI.slang" vertexMain temporalMain)
    pluto_add_slang_graphics_shader(SSGIComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSGI.slang" vertexMain compositeMain)
    # Realtime reflection captures (RealtimeReflectionCaptures.h): face copy and GGX prefilter.
    pluto_add_slang_compute_shader(ReflectionCaptureCopy "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ReflectionCapturePrefilter.slang" copyFaceMain)
    pluto_add_slang_compute_shader(ReflectionCapturePrefilter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ReflectionCapturePrefilter.slang" prefilterMain)
    pluto_add_slang_compute_shader(DDGIVoxelTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIVoxelTrace.slang" traceMain)
    pluto_add_slang_compute_shader(DDGIVoxelVisibility "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIVoxelTrace.slang" visibilityMain)
    pluto_add_slang_compute_shader(DDGIReflectionTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIReflectionTrace.slang" traceMain)
    set(pluto_ddgi_ray_query_dependencies
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGICommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyEnvironment.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyModel.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSkyCelestial.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SkyEnvironmentConfig.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PhysicalSkyLayout.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/RayTracingConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayTracedScene.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudOcclusion.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/CloudOcclusionLayout.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayTracedHitShading.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheSampling.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheLayers.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SurfaceCacheConfig.h")
    pluto_add_slang_ray_query_shader(DDGIRayQueryTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIRayQueryTrace.slang" traceMain
        ${pluto_ddgi_ray_query_dependencies})
    # Textured hits (rhi::RayTracingSupport::texturedHits): base colour and emission sampled through the bindless table.
    # DEFINES comes last: as a multi-value keyword it would take the dependencies after it as defines, and the variant
    # would then miss every change to the files it includes.
    pluto_add_slang_ray_query_shader(DDGIRayQueryTraceTextured "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIRayQueryTrace.slang" traceMain
        ${pluto_ddgi_ray_query_dependencies} DEFINES PLUTO_RT_TEXTURED_HITS)
    pluto_add_slang_ray_query_shader(DDGIRayQueryVisibility "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIRayQueryTrace.slang" visibilityMain
        ${pluto_ddgi_ray_query_dependencies})
    # Ray-traced reflections (RayTracedReflections.h): the plain build, and textured hits (DEFINES last, as above).
    set(pluto_rt_reflection_dependencies ${pluto_ddgi_ray_query_dependencies}
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIForward.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIReflection.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ReflectionLobes.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/EnvironmentBRDF.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceNormalMarks.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PostProcessLayout.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochasticRays.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang")
    pluto_add_slang_ray_query_shader(RayTracedReflections "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayTracedReflections.slang" traceMain
        ${pluto_rt_reflection_dependencies})
    pluto_add_slang_ray_query_shader(RayTracedReflectionsTextured "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayTracedReflections.slang" traceMain
        ${pluto_rt_reflection_dependencies} DEFINES PLUTO_RT_TEXTURED_HITS)
    # The GPU lightmap integrator (GpuLightmapBaker.h): a scene bake's texels traced with ray queries.
    pluto_add_slang_ray_query_shader(LightmapBakeIntegrate "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightmapBakeIntegrate.slang" integrateMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphEvaluation.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphCommon.slang")
    # Its probe volume entry point: the probes of a scene bake.
    pluto_add_slang_ray_query_shader(LightmapBakeProbes "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightmapBakeIntegrate.slang" probeMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphEvaluation.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShaderGraphCommon.slang")
    pluto_add_slang_ray_query_shader(LightVisibilityRayQuery "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityRayQuery.slang" computeMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayTracedScene.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/LightVisibilityPass.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceGuideCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PostProcessParameters.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/LightVisibilityConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/RayTracingConfig.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/PostProcessLayout.h")
    pluto_add_slang_ray_query_shader(RayQueryProbe "${CMAKE_CURRENT_SOURCE_DIR}/shaders/RayQueryProbe.slang" main)
    pluto_add_slang_graphics_shader(SurfaceCacheCapture "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheCapture.slang" vertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheLayers.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SurfaceCacheConfig.h")
    pluto_add_slang_compute_shader(SurfaceCacheLighting "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheLighting.slang" computeMain)
    pluto_add_slang_graphics_shader(SurfaceCacheDebug "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheDebug.slang" vertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SurfaceCacheSampling.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SurfaceCacheConfig.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/DdgiConfig.h")
    pluto_add_slang_compute_shader(BindlessComputeProbe "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BindlessComputeProbe.slang" main)
    pluto_add_slang_compute_shader(DDGIProbeReset "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIProbeUpdate.slang" resetMain)
    pluto_add_slang_compute_shader(DDGIProbeState "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIProbeUpdate.slang" stateMain)
    pluto_add_slang_compute_shader(DDGIBlendIrradiance "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIProbeUpdate.slang" blendIrradianceMain)
    pluto_add_slang_compute_shader(DDGIBlendDistance "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIProbeUpdate.slang" blendDistanceMain)
    pluto_add_slang_compute_shader(DDGIBlendRadiance "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIProbeUpdate.slang" blendRadianceMain)
    pluto_add_slang_graphics_shader(DDGIApply "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIApply.slang" vertexMain applyMain)
    pluto_add_slang_graphics_shader(DDGIProbes "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIApply.slang" probeVertexMain probeFragmentMain)
    pluto_add_slang_graphics_shader(DDGIGather "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIApply.slang" vertexMain gatherMain)
    pluto_add_slang_graphics_shader(DDGIUpsampledApply "${CMAKE_CURRENT_SOURCE_DIR}/shaders/DDGIApply.slang" vertexMain upsampledApplyMain)
    pluto_add_slang_graphics_shader(SSR "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(SSRTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRTrace.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang")
    pluto_add_slang_graphics_shader(SSRTraceReduced "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRTraceReduced.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang")
    pluto_add_slang_graphics_shader(SSRResolve "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRResolve.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang")
    pluto_add_slang_graphics_shader(SSRFilter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRFilter.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang")
    pluto_add_slang_graphics_shader(SSRFilterVertical "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRFilterVertical.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSR.slang")
    pluto_add_slang_compute_shader(SSRStochasticTrace "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochastic.slang" traceMain)
    pluto_add_slang_graphics_shader(SSRReuse "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochastic.slang" vertexMain reuseMain)
    pluto_add_slang_graphics_shader(SSRTemporal "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochastic.slang" vertexMain temporalMain)
    pluto_add_slang_graphics_shader(SSRComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SSRStochastic.slang" vertexMain compositeMain)
    pluto_add_slang_graphics_shader(VolumetricFog "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(VolumetricFogMedia "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricFog.slang" vertexMain fragmentMediaMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogFroxels.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/FogMedia.slang" "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/FogMediaConfig.h")
    pluto_add_slang_graphics_shader(Ocean "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Ocean.slang" vertexMain fragmentMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanLighting.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanSceneEffects.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanWaves.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanRipples.slang")
    pluto_add_slang_graphics_shader(OceanCamera "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Ocean.slang" vertexMain cameraMain "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanLighting.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanSceneEffects.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanWaves.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanRipples.slang")
    if(BUILD_TESTING)
        pluto_add_slang_graphics_shader(CloudTransformReference "${PROJECT_SOURCE_DIR}/tests/shaders/CloudTransformReference.slang" vertexMain fragmentMain
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloud.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudDensity.slang")
        pluto_add_slang_graphics_shader(CloudTransformTraceReference "${PROJECT_SOURCE_DIR}/tests/shaders/CloudTransformReference.slang" vertexMain traceMain
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloud.slang")
        pluto_add_slang_graphics_shader(CloudNoiseProbe "${PROJECT_SOURCE_DIR}/tests/shaders/CloudNoiseProbe.slang" vertexMain noiseProbeMain
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloud.slang")
        pluto_add_slang_graphics_shader(OceanNoiseProbe "${PROJECT_SOURCE_DIR}/tests/shaders/OceanWaveProbe.slang" vertexMain noiseProbeMain
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Ocean.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanWaves.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanRipples.slang")
        pluto_add_slang_graphics_shader(OceanWaveProbe "${PROJECT_SOURCE_DIR}/tests/shaders/OceanWaveProbe.slang" vertexMain probeMain
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Ocean.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanWaves.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanRipples.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanLighting.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/OceanSceneEffects.slang")
    endif()
    pluto_add_slang_graphics_shader(PhysicalSky "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSky.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(SkyQuadrature "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SkyQuadrature.slang" vertexMain fragmentMain)
    # The Physically Based atmosphere (AtmosphereConfig.h): its look-up tables and the sky pass that reads them.
    pluto_add_slang_graphics_shader(PhysicalSkyAtmosphere "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PhysicalSky.slang" vertexMain atmosphereMain)
    pluto_add_slang_graphics_shader(AtmosphereTransmittance "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AtmosphereLuts.slang" vertexMain transmittanceMain)
    pluto_add_slang_graphics_shader(AtmosphereMultipleScattering "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AtmosphereLuts.slang" vertexMain multiScatteringMain)
    pluto_add_slang_graphics_shader(AtmosphereSkyView "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AtmosphereLuts.slang" vertexMain skyViewMain)
    pluto_add_slang_graphics_shader(AtmosphereAerialPerspective "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AtmosphereLuts.slang" vertexMain aerialPerspectiveMain)
    pluto_add_slang_graphics_shader(VolumetricCloud "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudBaked.slang" vertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloud.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudDensity.slang")
    pluto_add_slang_graphics_shader(CloudTemporal "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudTemporal.slang" vertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenSpaceCommon.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Fullscreen.slang")
    pluto_add_slang_graphics_shader(CloudShadow "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudShadow.slang" vertexMain fragmentMain
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VolumetricCloudDensity.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/CloudNoise.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/CloudOcclusionLayout.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/SkyEnvironmentConfig.h")
    pluto_add_slang_graphics_shader(SceneComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SceneComposite.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(BloomPrefilter "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Bloom.slang" vertexMain prefilterMain)
    pluto_add_slang_graphics_shader(BloomDownsample "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Bloom.slang" vertexMain downsampleMain)
    pluto_add_slang_graphics_shader(BloomUpsample "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Bloom.slang" vertexMain upsampleMain)
    pluto_add_slang_graphics_shader(BloomComposite "${CMAKE_CURRENT_SOURCE_DIR}/shaders/Bloom.slang" vertexMain compositeMain)
    pluto_add_slang_compute_shader(VCTRelight "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTRelight.slang" computeMain rgba16f)
    pluto_add_slang_compute_shader(VCTRelightSurfaceCache "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTRelightSurfaceCache.slang" computeMain rgba16f)
    pluto_add_slang_compute_shader(VCTBounceUpdate "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTBounceUpdate.slang" computeMain rgba16f)
    pluto_add_slang_compute_shader(VCTResolve "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTResolve.slang" computeMain rgba16f)
    pluto_add_slang_compute_shader(VCTDirectionalMip "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTDirectionalMip.slang" computeMain rgba16f)
    pluto_add_slang_geometry_shader(VCTVoxelize "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VCTVoxelize.slang" vertexMain geometryMain fragmentMain)
    pluto_add_slang_graphics_shader(BackgroundMotion "${CMAKE_CURRENT_SOURCE_DIR}/shaders/BackgroundMotion.slang" vertexMain fragmentMain)
    pluto_add_slang_graphics_shader(UpscalerSharpening "${CMAKE_CURRENT_SOURCE_DIR}/shaders/UpscalerSharpening.slang" vertexMain fragmentMain)
    # Runtime shader-graph specialisation recompiles BasicLit.slang with
    # per-graph generated code (ShaderGraphVariantCache), so the package
    # carries its sources in the layout their relative includes expect.
    file(GLOB PLUTO_RHI_SHADER_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang")
    # Headers shared with shaders are named *Config.h or *Layout.h.
    file(GLOB PLUTO_RHI_SHADER_SOURCE_HEADERS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/*Config.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/PlutoGE/render/*Layout.h")
    set(PLUTO_RHI_SHADER_SOURCE_STAMP "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source/.stamp")
    add_custom_command(
        OUTPUT "${PLUTO_RHI_SHADER_SOURCE_STAMP}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source/shaders"
            "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source/include/PlutoGE/render"
        COMMAND ${CMAKE_COMMAND} -E copy ${PLUTO_RHI_SHADER_SOURCES} "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy ${PLUTO_RHI_SHADER_SOURCE_HEADERS} "${PLUTO_RHI_SHADER_OUTPUT_DIR}/source/include/PlutoGE/render"
        COMMAND ${CMAKE_COMMAND} -E touch "${PLUTO_RHI_SHADER_SOURCE_STAMP}"
        DEPENDS ${PLUTO_RHI_SHADER_SOURCES} ${PLUTO_RHI_SHADER_SOURCE_HEADERS}
        COMMENT "Staging Slang sources for runtime shader-graph specialisation"
        VERBATIM)
    set_property(GLOBAL APPEND PROPERTY PLUTO_RHI_SHADER_OUTPUTS "${PLUTO_RHI_SHADER_SOURCE_STAMP}")
    get_property(PLUTO_RHI_SHADER_OUTPUTS GLOBAL PROPERTY PLUTO_RHI_SHADER_OUTPUTS)
    add_custom_target(PlutoGERhiShaders DEPENDS ${PLUTO_RHI_SHADER_OUTPUTS})
    set_property(TARGET PlutoGERhiShaders PROPERTY PLUTO_SHADER_DIRECTORY "${PLUTO_RHI_SHADER_OUTPUT_DIR}")
    add_dependencies(PlutoGERender PlutoGERhiShaders)
else()
    message(WARNING "slangc was not found; RHI shader artifacts will not be built")
endif()

target_include_directories(PlutoGERender PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(PlutoGERender PRIVATE
    PLUTO_RHI_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders")

option(PLUTO_ENABLE_FSR2 "Enable AMD FidelityFX FSR2 for the Vulkan RHI" OFF)
if (PLUTO_ENABLE_FSR2)
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_FSR2=1)
    target_link_libraries(PlutoGERender PRIVATE PlutoGE::fsr2)
else()
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_FSR2=0)
endif()

# AMD FidelityFX Super Resolution 3.1 ships only as AMD-signed DLLs behind the
# FidelityFX API (ffx_api). The renderer loads amd_fidelityfx_loader_vk.dll at
# runtime, so nothing links against the SDK: the build needs four C headers and
# the two signed Vulkan modules, which are downloaded individually from the
# pinned SDK commit (the full repository is over 500 MB). See docs/FSR3.md.
if (WIN32)
    set(_pluto_fsr3_default ON)
else()
    set(_pluto_fsr3_default OFF)
endif()
option(PLUTO_ENABLE_FSR3 "Enable AMD FidelityFX Super Resolution 3.1 for the Vulkan RHI" ${_pluto_fsr3_default})
set(PLUTO_FSR3_SDK_ROOT "" CACHE PATH
    "Path to an AMD FSR SDK (FidelityFX SDK 2.x) checkout or extract; empty downloads the pinned files")
if (PLUTO_ENABLE_FSR3)
    if (NOT WIN32)
        message(FATAL_ERROR "PlutoGE's FSR 3.1 integration loads AMD's Windows DLLs and supports Windows only")
    endif()
    # FSR SDK v2.4.0: FSR 3.1.6 on Vulkan. Paths keep the SDK layout, which the
    # headers' relative includes rely on.
    set(_pluto_fsr3_commit 7539ae8b6568ad29ed78a753404351daf3b5cca7)
    set(_pluto_fsr3_files
        "Kits/FidelityFX/api/include/ffx_api.h|4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf"
        "Kits/FidelityFX/api/include/ffx_api_types.h|53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c"
        "Kits/FidelityFX/api/include/vk/ffx_api_vk.h|09ac1855bc4c2f711243d6982909385072ca3f8d30db44d1a82ee5bd637832ad"
        "Kits/FidelityFX/upscalers/include/ffx_upscale.h|13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d"
        "Kits/FidelityFX/docs/license.md|32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb"
        "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll|38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9"
        "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll|4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7")
    if (PLUTO_FSR3_SDK_ROOT STREQUAL "")
        # Under _deps so CI's dependency cache keeps the 36 MB upscaler module.
        set(_pluto_fsr3_root "${CMAKE_BINARY_DIR}/_deps/fsr_sdk-src")
        foreach(entry IN LISTS _pluto_fsr3_files)
            string(REPLACE "|" ";" entry "${entry}")
            list(GET entry 0 relative_path)
            list(GET entry 1 expected_hash)
            set(destination "${_pluto_fsr3_root}/${relative_path}")
            if (EXISTS "${destination}")
                file(SHA256 "${destination}" existing_hash)
                if (existing_hash STREQUAL expected_hash)
                    continue()
                endif()
            endif()
            message(STATUS "Downloading AMD FSR SDK file ${relative_path}")
            file(DOWNLOAD
                "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/${_pluto_fsr3_commit}/${relative_path}"
                "${destination}"
                EXPECTED_HASH SHA256=${expected_hash}
                TLS_VERIFY ON
                STATUS download_status)
            list(GET download_status 0 download_code)
            if (NOT download_code EQUAL 0)
                file(REMOVE "${destination}")
                message(FATAL_ERROR "Downloading ${relative_path} from the AMD FSR SDK failed: ${download_status}. "
                    "Set PLUTO_FSR3_SDK_ROOT to a local SDK or configure with -DPLUTO_ENABLE_FSR3=OFF.")
            endif()
        endforeach()
    else()
        set(_pluto_fsr3_root "${PLUTO_FSR3_SDK_ROOT}")
    endif()
    foreach(entry IN LISTS _pluto_fsr3_files)
        string(REPLACE "|" ";" entry "${entry}")
        list(GET entry 0 relative_path)
        if (NOT EXISTS "${_pluto_fsr3_root}/${relative_path}")
            message(FATAL_ERROR "PLUTO_FSR3_SDK_ROOT is missing ${relative_path}; it must be an AMD FSR SDK 2.x tree")
        endif()
    endforeach()
    target_include_directories(PlutoGERender PRIVATE
        "${_pluto_fsr3_root}/Kits/FidelityFX/api/include"
        "${_pluto_fsr3_root}/Kits/FidelityFX/upscalers/include")
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_FSR3=1)
    set(_pluto_fsr3_runtime_dlls
        "${_pluto_fsr3_root}/Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll"
        "${_pluto_fsr3_root}/Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll")
    install(FILES ${_pluto_fsr3_runtime_dlls} DESTINATION . COMPONENT Runtime)
    install(FILES "${_pluto_fsr3_root}/Kits/FidelityFX/docs/license.md"
            DESTINATION Licenses/ThirdParty RENAME FSR3-LICENSE.md COMPONENT Runtime)
    # Executables declared after engine/render copy these beside themselves.
    set(PLUTO_FSR3_RUNTIME_DLLS "${_pluto_fsr3_runtime_dlls}"
        CACHE INTERNAL "Resolved AMD FSR 3.1 runtime modules" FORCE)
else()
    set(PLUTO_FSR3_RUNTIME_DLLS "" CACHE INTERNAL "Resolved AMD FSR 3.1 runtime modules" FORCE)
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_FSR3=0)
endif()

# DLSS is compiled into every Windows build. Whether it is used is decided at
# runtime: unsupported adapters, drivers or missing modules fall back to the
# regular Vulkan path.
if (WIN32)
    set(_pluto_streamline_default ON)
else()
    set(_pluto_streamline_default OFF)
endif()
option(PLUTO_ENABLE_STREAMLINE "Enable NVIDIA Streamline/DLSS for the Vulkan RHI" ${_pluto_streamline_default})
set(PLUTO_STREAMLINE_SDK_ROOT "" CACHE PATH
    "Path to an extracted NVIDIA Streamline SDK release; empty downloads the pinned release")
set(_pluto_streamline_default_project_id "cb4d8370-925d-4b0a-b4bc-30bbde158074")
set(PLUTO_STREAMLINE_PROJECT_ID "${_pluto_streamline_default_project_id}" CACHE STRING
    "NVIDIA Streamline project GUID")
if (PLUTO_ENABLE_STREAMLINE)
    if (NOT WIN32)
        message(FATAL_ERROR "PlutoGE's Streamline integration currently supports Windows only")
    endif()
    if (PLUTO_STREAMLINE_SDK_ROOT STREQUAL "")
        include(FetchContent)
        FetchContent_Declare(
            streamline_sdk
            URL      https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.12.0/streamline-sdk-v2.12.0.zip
            URL_HASH SHA256=f5c0a3d870707dddc3570fb4bcd3655cf48a8a68c3a9d342910cfa21b77dcf48
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            # The release ships NVIDIA's own CMake project; only its headers
            # and signed runtime modules are consumed.
            SOURCE_SUBDIR _pluto_no_cmake
        )
        FetchContent_MakeAvailable(streamline_sdk)
        set(PLUTO_STREAMLINE_SDK_ROOT "${streamline_sdk_SOURCE_DIR}")
    endif()
    if (NOT EXISTS "${PLUTO_STREAMLINE_SDK_ROOT}/include/sl.h")
        message(FATAL_ERROR "PLUTO_STREAMLINE_SDK_ROOT must point to an extracted Streamline SDK release")
    endif()
    if (PLUTO_STREAMLINE_PROJECT_ID STREQUAL "")
        set(PLUTO_STREAMLINE_PROJECT_ID "${_pluto_streamline_default_project_id}")
    endif()
    target_include_directories(PlutoGERender PRIVATE "${PLUTO_STREAMLINE_SDK_ROOT}/include")
    target_compile_definitions(PlutoGERender PRIVATE
        PLUTO_HAS_STREAMLINE=1
        PLUTO_STREAMLINE_PROJECT_ID="${PLUTO_STREAMLINE_PROJECT_ID}")

    # Keep discovery results local while validating the SDK. The public cache
    # entry is consumed by executable targets later in the configure pass and
    # may contain results from an earlier configure.
    set(_pluto_streamline_runtime_dlls)
    set(_pluto_streamline_missing_dlls)
    set(_pluto_streamline_required_dll_names
        sl.interposer.dll sl.common.dll sl.dlss.dll nvngx_dlss.dll)
    foreach(runtime_dll IN LISTS _pluto_streamline_required_dll_names)
        if (EXISTS "${PLUTO_STREAMLINE_SDK_ROOT}/bin/x64/${runtime_dll}")
            list(APPEND _pluto_streamline_runtime_dlls
                 "${PLUTO_STREAMLINE_SDK_ROOT}/bin/x64/${runtime_dll}")
        else()
            list(APPEND _pluto_streamline_missing_dlls "${runtime_dll}")
        endif()
    endforeach()
    if (NOT _pluto_streamline_runtime_dlls)
        message(WARNING
            "The Streamline SDK has no runtime DLLs under bin/x64; "
            "DLSS will compile but remain unavailable at runtime. Missing: "
            "${_pluto_streamline_missing_dlls}")
    elseif (_pluto_streamline_missing_dlls)
        message(FATAL_ERROR
            "The Streamline release is incomplete. Missing from bin/x64: "
            "${_pluto_streamline_missing_dlls}")
    else()
        install(FILES ${_pluto_streamline_runtime_dlls} DESTINATION . COMPONENT Runtime)
    endif()
    # Cache the resolved list so the top-level executable targets, which are
    # declared after engine/render, can attach their post-build copy steps.
    set(PLUTO_STREAMLINE_RUNTIME_DLLS "${_pluto_streamline_runtime_dlls}"
        CACHE INTERNAL "Resolved Streamline runtime modules" FORCE)
    if (EXISTS "${PLUTO_STREAMLINE_SDK_ROOT}/LICENSE.txt")
        install(FILES "${PLUTO_STREAMLINE_SDK_ROOT}/LICENSE.txt"
                DESTINATION Licenses/ThirdParty RENAME Streamline-LICENSE.txt COMPONENT Runtime)
    elseif (EXISTS "${PLUTO_STREAMLINE_SDK_ROOT}/license.txt")
        install(FILES "${PLUTO_STREAMLINE_SDK_ROOT}/license.txt"
                DESTINATION Licenses/ThirdParty RENAME Streamline-LICENSE.txt COMPONENT Runtime)
    endif()
    if (EXISTS "${PLUTO_STREAMLINE_SDK_ROOT}/bin/x64/nvngx_dlss.license.txt")
        install(FILES "${PLUTO_STREAMLINE_SDK_ROOT}/bin/x64/nvngx_dlss.license.txt"
                DESTINATION Licenses/ThirdParty RENAME DLSS-LICENSE.txt COMPONENT Runtime)
    endif()
else()
    set(PLUTO_STREAMLINE_RUNTIME_DLLS ""
        CACHE INTERNAL "Resolved Streamline runtime modules" FORCE)
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_STREAMLINE=0)
endif()

target_link_libraries(PlutoGERender PUBLIC
    # Add dependencies here
    PlutoGE::Platform
    PlutoGE::Assets
    PlutoGE::Core
    PlutoGE::Scene
    PlutoGE::UI
    PlutoGE::stb_image
    PlutoGE::rmlui
    PlutoGE::vulkan
)


# Optional Slang runtime for shader-graph specialisation. It is loaded
# dynamically, so only its headers are needed to build; executables copy the
# DLLs beside themselves (pluto_attach_slang_runtime).
if (PLUTO_SLANGC_EXECUTABLE)
    get_filename_component(_pluto_slang_bin "${PLUTO_SLANGC_EXECUTABLE}" DIRECTORY)
endif()
find_path(PLUTO_SLANG_INCLUDE_DIR slang.h HINTS "${_pluto_slang_bin}/../include")
set(_pluto_slang_runtime_dlls)
if (PLUTO_SLANG_INCLUDE_DIR AND WIN32)
    # slang-llvm (CPU targets) and slang-rt are not needed for SPIR-V.
    foreach(runtime_dll IN ITEMS slang.dll slang-compiler.dll slang-glslang.dll slang-glsl-module.dll)
        if (EXISTS "${_pluto_slang_bin}/${runtime_dll}")
            list(APPEND _pluto_slang_runtime_dlls "${_pluto_slang_bin}/${runtime_dll}")
        endif()
    endforeach()
endif()
if (PLUTO_SLANG_INCLUDE_DIR)
    target_include_directories(PlutoGERender PRIVATE "${PLUTO_SLANG_INCLUDE_DIR}")
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_SLANG_RUNTIME=1)
else()
    message(STATUS "slang.h was not found; shader graphs will always be interpreted")
    target_compile_definitions(PlutoGERender PRIVATE PLUTO_HAS_SLANG_RUNTIME=0)
endif()
set(PLUTO_SLANG_RUNTIME_DLLS "${_pluto_slang_runtime_dlls}"
    CACHE INTERNAL "Slang runtime modules for shader-graph specialisation" FORCE)

# Keep the vertex math kernel optimized even in editor debugging builds. Skip
# the PCH because MSVC requires matching optimization/runtime-check options.
set_source_files_properties(src/RhiSkinning.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
if(MSVC)
    set_source_files_properties(src/RhiSkinning.cpp PROPERTIES COMPILE_OPTIONS "/O2;/Ob2;/Zi"
        VS_SETTINGS "BasicRuntimeChecks=Default")
else()
    set_source_files_properties(src/RhiSkinning.cpp PROPERTIES COMPILE_OPTIONS "-O3")
endif()
