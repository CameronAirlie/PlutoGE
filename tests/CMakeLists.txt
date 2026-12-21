add_executable(PlutoGEAuthoringToolsTests AuthoringToolsTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/RmlSourceTools.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ScriptSourceWatch.cpp)
target_include_directories(PlutoGEAuthoringToolsTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
target_compile_features(PlutoGEAuthoringToolsTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEAuthoringToolsTests COMMAND PlutoGEAuthoringToolsTests)
# Editor workflow building blocks (Console model, settings, diagnostics, external editor, script error throttle).
add_executable(PlutoGEEditorWorkflowTests EditorWorkflowTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ConsoleLog.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorDocument.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorSettings.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorCommands.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorCameraNavigation.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ViewportToolPreferences.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EntityNaming.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ExternalScriptEditor.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/SceneRecovery.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ProjectScaffold.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/AssetHotReload.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ScriptDiagnostics.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/SystemShell.cpp
    ${CMAKE_SOURCE_DIR}/engine/scripting/src/ScriptErrors.cpp
    ${CMAKE_SOURCE_DIR}/engine/scripting/src/ScriptLogging.cpp)
target_include_directories(PlutoGEEditorWorkflowTests PRIVATE
    ${CMAKE_SOURCE_DIR}/editor/ui/include
    ${CMAKE_SOURCE_DIR}/engine/scripting/include)
target_compile_features(PlutoGEEditorWorkflowTests PRIVATE cxx_std_20)
target_link_libraries(PlutoGEEditorWorkflowTests PRIVATE PlutoGE::imgui glm::glm)
if (WIN32)
    target_link_libraries(PlutoGEEditorWorkflowTests PRIVATE shell32 ole32 user32)
endif()
add_test(NAME PlutoGEEditorWorkflowTests COMMAND PlutoGEEditorWorkflowTests)
add_executable(PlutoGEScriptBuildProcessTests ScriptBuildProcessTests.cpp
    ${CMAKE_SOURCE_DIR}/engine/scripting/src/ScriptBuildProcess.cpp)
target_include_directories(PlutoGEScriptBuildProcessTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/scripting/include)
target_compile_features(PlutoGEScriptBuildProcessTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEScriptBuildProcessTests COMMAND PlutoGEScriptBuildProcessTests)
# Links the whole engine. GNU linkers need the mutually dependent static libraries
# rescanned; other toolchains resolve them through the transitive link graph.
function(pluto_link_engine target)
    if (CMAKE_LINK_GROUP_USING_RESCAN_SUPPORTED)
        target_link_libraries(${target} PRIVATE
            "$<LINK_GROUP:RESCAN,PlutoGE::Scene,PlutoGE::Render,PlutoGE::Assets,PlutoGE::Core,PlutoGE::Import,PlutoGE::Scripting>")
    else()
        target_link_libraries(${target} PRIVATE PlutoGE::Scene)
    endif()
endfunction()

# Crash reports: runs itself in child processes that crash on purpose (CrashReporterTests.cpp).
add_executable(PlutoGECrashReporterTests CrashReporterTests.cpp)
target_link_libraries(PlutoGECrashReporterTests PRIVATE PlutoGE::Core)
add_test(NAME PlutoGECrashReporterTests COMMAND PlutoGECrashReporterTests)
add_executable(PlutoGECapsuleQueryTests CapsuleQueryTests.cpp)
pluto_link_engine(PlutoGECapsuleQueryTests)
add_test(NAME PlutoGECapsuleQueryTests COMMAND PlutoGECapsuleQueryTests)
add_executable(PlutoGEAnimationSeekTests AnimationSeekTests.cpp)
pluto_link_engine(PlutoGEAnimationSeekTests)
add_test(NAME PlutoGEAnimationSeekTests COMMAND PlutoGEAnimationSeekTests)
add_executable(PlutoGEAnimationPoseBatchTests AnimationPoseBatchTests.cpp)
pluto_link_engine(PlutoGEAnimationPoseBatchTests)
add_test(NAME PlutoGEAnimationPoseBatchTests COMMAND PlutoGEAnimationPoseBatchTests)
# The editor's graph document and canvas view model are ImGui-free, so they
# are compiled in directly rather than linking the whole editor.
add_executable(PlutoGEAnimationGraphTests AnimationGraphTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/animgraph/AnimationGraphDocument.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/animgraph/StateMachineView.cpp)
target_include_directories(PlutoGEAnimationGraphTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
pluto_link_engine(PlutoGEAnimationGraphTests)
add_test(NAME PlutoGEAnimationGraphTests COMMAND PlutoGEAnimationGraphTests)
add_executable(PlutoGEAnimationGraphTool EXCLUDE_FROM_ALL ../tools/AnimationGraphTool.cpp)
pluto_link_engine(PlutoGEAnimationGraphTool)

if (MSVC)
    # Test executables are never distributed. FASTLINK PDBs reference the
    # object files instead of copying their debug info, which keeps relinking
    # every test after an engine change cheap.
    add_link_options("$<$<CONFIG:Debug,RelWithDebInfo>:/DEBUG:FASTLINK>")
endif()

add_executable(PlutoGEContentPackTests ContentPackTests.cpp)
add_executable(PlutoGEProjectBenchmarkTests ProjectBenchmarkTests.cpp)
target_include_directories(PlutoGEProjectBenchmarkTests PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src ${CMAKE_SOURCE_DIR}/engine/render/include)
target_compile_features(PlutoGEProjectBenchmarkTests PRIVATE cxx_std_20)
target_link_libraries(PlutoGEProjectBenchmarkTests PRIVATE glm::glm)
add_test(NAME PlutoGEProjectBenchmarkTests COMMAND PlutoGEProjectBenchmarkTests)
add_executable(PlutoGEInputAxisHistoryTests InputAxisHistoryTests.cpp)
target_include_directories(PlutoGEInputAxisHistoryTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/platform/include)
target_compile_features(PlutoGEInputAxisHistoryTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEInputAxisHistoryTests COMMAND PlutoGEInputAxisHistoryTests)
add_executable(PlutoGEFrameRetainedCacheTests FrameRetainedCacheTests.cpp)
target_include_directories(PlutoGEFrameRetainedCacheTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/core/include)
target_compile_features(PlutoGEFrameRetainedCacheTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEFrameRetainedCacheTests COMMAND PlutoGEFrameRetainedCacheTests)
add_executable(PlutoGEFramePacerTests FramePacerTests.cpp
    ${CMAKE_SOURCE_DIR}/engine/core/src/FramePacer.cpp
    ${CMAKE_SOURCE_DIR}/engine/core/src/PreciseWait.cpp)
target_include_directories(PlutoGEFramePacerTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/core/include)
target_compile_features(PlutoGEFramePacerTests PRIVATE cxx_std_20)
if (WIN32)
    target_link_libraries(PlutoGEFramePacerTests PRIVATE winmm)
endif()
add_test(NAME PlutoGEFramePacerTests COMMAND PlutoGEFramePacerTests)
add_executable(PlutoGETemporalUpscalerChoiceTests TemporalUpscalerChoiceTests.cpp)
target_include_directories(PlutoGETemporalUpscalerChoiceTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/include)
target_compile_features(PlutoGETemporalUpscalerChoiceTests PRIVATE cxx_std_20)
add_test(NAME PlutoGETemporalUpscalerChoiceTests COMMAND PlutoGETemporalUpscalerChoiceTests)
target_link_libraries(PlutoGEContentPackTests PRIVATE PlutoGE::Content)
add_test(NAME PlutoGEContentPackTests COMMAND PlutoGEContentPackTests)

add_executable(PlutoGEGraphicsQualityTests GraphicsQualityTests.cpp)
target_include_directories(PlutoGEGraphicsQualityTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/include)
target_link_libraries(PlutoGEGraphicsQualityTests PRIVATE glm::glm)
target_compile_features(PlutoGEGraphicsQualityTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEGraphicsQualityTests COMMAND PlutoGEGraphicsQualityTests)

add_executable(PlutoGERhiTypesTests RhiTypesTests.cpp)
add_executable(PlutoGESkinningCpuTests SkinningCpuTests.cpp)
target_include_directories(PlutoGESkinningCpuTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGESkinningCpuTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGESkinningCpuTests COMMAND PlutoGESkinningCpuTests)
add_executable(PlutoGESkinningLodLayoutTests SkinningLodLayoutTests.cpp)
target_include_directories(PlutoGESkinningLodLayoutTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGESkinningLodLayoutTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGESkinningLodLayoutTests COMMAND PlutoGESkinningLodLayoutTests)
add_executable(PlutoGESkinWeightAttributeSlotsTests SkinWeightAttributeSlotsTests.cpp)
target_include_directories(PlutoGESkinWeightAttributeSlotsTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/import/src)
target_link_libraries(PlutoGESkinWeightAttributeSlotsTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGESkinWeightAttributeSlotsTests COMMAND PlutoGESkinWeightAttributeSlotsTests)
add_executable(PlutoGEShadowCasterLodTests ShadowCasterLodTests.cpp)
target_link_libraries(PlutoGEShadowCasterLodTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEShadowCasterLodTests COMMAND PlutoGEShadowCasterLodTests)
add_executable(PlutoGECloudNoiseVolumeTests CloudNoiseVolumeTests.cpp)
target_include_directories(PlutoGECloudNoiseVolumeTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGECloudNoiseVolumeTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGECloudNoiseVolumeTests COMMAND PlutoGECloudNoiseVolumeTests)
add_executable(PlutoGEVirtualShadowClipmapTests VirtualShadowClipmapTests.cpp)
target_link_libraries(PlutoGEVirtualShadowClipmapTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEVirtualShadowClipmapTests COMMAND PlutoGEVirtualShadowClipmapTests)
add_executable(PlutoGEVirtualShadowMapCacheTests VirtualShadowMapCacheTests.cpp)
target_include_directories(PlutoGEVirtualShadowMapCacheTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/include)
target_compile_features(PlutoGEVirtualShadowMapCacheTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEVirtualShadowMapCacheTests COMMAND PlutoGEVirtualShadowMapCacheTests)
add_executable(PlutoGENormalMipmapsTests NormalMipmapsTests.cpp)
target_include_directories(PlutoGENormalMipmapsTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_compile_features(PlutoGENormalMipmapsTests PRIVATE cxx_std_20)
add_test(NAME PlutoGENormalMipmapsTests COMMAND PlutoGENormalMipmapsTests)
target_link_libraries(PlutoGERhiTypesTests PRIVATE PlutoGE::Render)
target_include_directories(PlutoGERhiTypesTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGERhiTypesTests COMMAND PlutoGERhiTypesTests)
add_executable(PlutoGEPipelineStandInsTests PipelineStandInsTests.cpp)
target_link_libraries(PlutoGEPipelineStandInsTests PRIVATE PlutoGE::Render)
target_compile_features(PlutoGEPipelineStandInsTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEPipelineStandInsTests COMMAND PlutoGEPipelineStandInsTests)
add_executable(PlutoGETranslucencyFeaturesTests TranslucencyFeaturesTests.cpp)
target_link_libraries(PlutoGETranslucencyFeaturesTests PRIVATE PlutoGE::Render)
target_include_directories(PlutoGETranslucencyFeaturesTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_compile_features(PlutoGETranslucencyFeaturesTests PRIVATE cxx_std_20)
add_test(NAME PlutoGETranslucencyFeaturesTests COMMAND PlutoGETranslucencyFeaturesTests)
add_executable(PlutoGETextureCompressionTests TextureCompressionTests.cpp)
target_include_directories(PlutoGETextureCompressionTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGETextureCompressionTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGETextureCompressionTests COMMAND PlutoGETextureCompressionTests)
add_executable(PlutoGETextureStreamingTests TextureStreamingTests.cpp)
target_link_libraries(PlutoGETextureStreamingTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGETextureStreamingTests COMMAND PlutoGETextureStreamingTests)
add_executable(PlutoGEDynamicResolutionTests DynamicResolutionTests.cpp)
target_link_libraries(PlutoGEDynamicResolutionTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEDynamicResolutionTests COMMAND PlutoGEDynamicResolutionTests)
add_executable(PlutoGESunOcclusionTests SunOcclusionTests.cpp)
target_include_directories(PlutoGESunOcclusionTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
pluto_link_engine(PlutoGESunOcclusionTests)
add_test(NAME PlutoGESunOcclusionTests COMMAND PlutoGESunOcclusionTests)
add_executable(PlutoGEFogFroxelTests FogFroxelTests.cpp)
target_link_libraries(PlutoGEFogFroxelTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEFogFroxelTests COMMAND PlutoGEFogFroxelTests)
add_executable(PlutoGEFogMediaTests FogMediaTests.cpp)
target_link_libraries(PlutoGEFogMediaTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEFogMediaTests COMMAND PlutoGEFogMediaTests)
add_executable(PlutoGERenderGraphTests RenderGraphTests.cpp)
target_link_libraries(PlutoGERenderGraphTests PRIVATE PlutoGE::Render)
target_include_directories(PlutoGERenderGraphTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGERenderGraphTests COMMAND PlutoGERenderGraphTests)

add_executable(PlutoGERhiPostProcessAdapterTests RhiPostProcessAdapterTests.cpp)
pluto_link_engine(PlutoGERhiPostProcessAdapterTests)
add_test(NAME PlutoGERhiPostProcessAdapterTests COMMAND PlutoGERhiPostProcessAdapterTests)

add_executable(PlutoGEDdgiProbeGridTests DdgiProbeGridTests.cpp)
pluto_link_engine(PlutoGEDdgiProbeGridTests)
add_test(NAME PlutoGEDdgiProbeGridTests COMMAND PlutoGEDdgiProbeGridTests)

add_executable(PlutoGEPostProcessGraphTests PostProcessGraphTests.cpp)
target_link_libraries(PlutoGEPostProcessGraphTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEPostProcessGraphTests COMMAND PlutoGEPostProcessGraphTests)

add_executable(PlutoGEPostProcessResourcePoolTests PostProcessResourcePoolTests.cpp)
target_link_libraries(PlutoGEPostProcessResourcePoolTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEPostProcessResourcePoolTests COMMAND PlutoGEPostProcessResourcePoolTests)

add_executable(PlutoGEWindowClientApiTests WindowClientApiTests.cpp)
target_link_libraries(PlutoGEWindowClientApiTests PRIVATE PlutoGE::Platform)
add_test(NAME PlutoGEWindowClientApiTests COMMAND PlutoGEWindowClientApiTests)
add_test(NAME PlutoGEWindowResizeTests COMMAND PlutoGEWindowClientApiTests --resize-only)

add_executable(PlutoGECustomWindowFrameTests CustomWindowFrameTests.cpp)
target_link_libraries(PlutoGECustomWindowFrameTests PRIVATE PlutoGE::Platform)
add_test(NAME PlutoGECustomWindowFrameTests COMMAND PlutoGECustomWindowFrameTests)

add_executable(PlutoGEEngineGraphicsApiTests EngineGraphicsApiTests.cpp)
target_link_libraries(PlutoGEEngineGraphicsApiTests PRIVATE PlutoGE::Core)

add_test(NAME PlutoGEEngineGraphicsApiTests COMMAND PlutoGEEngineGraphicsApiTests)


add_executable(PlutoGEVulkanBootstrapTests VulkanBootstrapTests.cpp)
target_link_libraries(PlutoGEVulkanBootstrapTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEVulkanBootstrapTests COMMAND PlutoGEVulkanBootstrapTests)

add_executable(PlutoGEVulkanRhiTests VulkanRhiTests.cpp)
pluto_attach_slang_runtime(PlutoGEVulkanRhiTests)
pluto_attach_fsr3_runtime(PlutoGEVulkanRhiTests)
# MinGW needs to rescan the render/import cycle for the stb image implementation.
pluto_link_engine(PlutoGEVulkanRhiTests)
target_compile_definitions(PlutoGEVulkanRhiTests PRIVATE
    PLUTO_RHI_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
target_include_directories(PlutoGEVulkanRhiTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
# HdrOutputChecks.h feeds rhi/vulkan/SurfaceFormatSelection.h surface format lists.
target_link_libraries(PlutoGEVulkanRhiTests PRIVATE volk)
add_test(NAME PlutoGEVulkanRhiTests COMMAND PlutoGEVulkanRhiTests)
add_test(NAME PlutoGEVulkanStreamedLightmapUploadTests COMMAND PlutoGEVulkanRhiTests --streamed-lightmap-upload)
add_test(NAME PlutoGEVulkanFoliageTransmissionTests COMMAND PlutoGEVulkanRhiTests --foliage-transmission)
add_test(NAME PlutoGEVulkanOpaqueShadowBatchingTests COMMAND PlutoGEVulkanRhiTests --opaque-shadow-batching)
add_test(NAME PlutoGEVulkanCloudTransformTests COMMAND PlutoGEVulkanRhiTests --cloud-transforms)
# --transparency-only begins with the glass checks (--glass-only runs just those, for local iteration).
add_test(NAME PlutoGEVulkanCompressedTextureTests COMMAND PlutoGEVulkanRhiTests --compressed-textures)
add_test(NAME PlutoGEVulkanRenderScaleTests COMMAND PlutoGEVulkanRhiTests --render-scale)
add_test(NAME PlutoGEVulkanDeferredLocalLightTests COMMAND PlutoGEVulkanRhiTests --deferred-local-lights)
add_test(NAME PlutoGEVulkanPipelineStandInTests COMMAND PlutoGEVulkanRhiTests --pipeline-stand-ins)
add_test(NAME PlutoGEVulkanDeferredCaptureTests COMMAND PlutoGEVulkanRhiTests --deferred-captures)
add_test(NAME PlutoGEVulkanPrepassedCoverageTests COMMAND PlutoGEVulkanRhiTests --prepassed-coverage)
add_test(NAME PlutoGEVulkanTransparencyTests COMMAND PlutoGEVulkanRhiTests --transparency-only)
add_test(NAME PlutoGEVulkanTerrainLayerTests COMMAND PlutoGEVulkanRhiTests --terrain-layers)
add_test(NAME PlutoGEVulkanIblTests COMMAND PlutoGEVulkanRhiTests --ibl-only)
add_test(NAME PlutoGEVulkanLensFlareTests COMMAND PlutoGEVulkanRhiTests --lens-flare)
add_test(NAME PlutoGEVulkanOcclusionTests COMMAND PlutoGEVulkanRhiTests --occlusion)
# Screen-space outlines (OutlineComponent, editor selection): the pass itself, then the scene renderer path.
add_test(NAME PlutoGEVulkanScreenOutlineTests COMMAND PlutoGEVulkanRhiTests --screen-outline)
add_test(NAME PlutoGEVulkanSceneOutlineRenderingTests COMMAND PlutoGEVulkanRhiTests --scene-outline)
add_test(NAME PlutoGEVulkanGeometryDiagnosticTests COMMAND PlutoGEVulkanRhiTests --geometry-diagnostics)
add_test(NAME PlutoGEVulkanFogTests COMMAND PlutoGEVulkanRhiTests --fog-only)
add_test(NAME PlutoGEVulkanFogMediaRenderTests COMMAND PlutoGEVulkanRhiTests --fog-media)
add_test(NAME PlutoGEVulkanDistantShadowRenderTests COMMAND PlutoGEVulkanRhiTests --distant-shadows)
add_test(NAME PlutoGEVulkanFogAmbientVolumeTests COMMAND PlutoGEVulkanRhiTests --fog-ambient-volumes)
add_test(NAME PlutoGEVulkanFogSkyOcclusionTests COMMAND PlutoGEVulkanRhiTests --fog-sky-occlusion)
add_test(NAME PlutoGEVulkanSkyQuadratureTests COMMAND PlutoGEVulkanRhiTests --sky-quadrature)
add_test(NAME PlutoGEVulkanCloudShadowTests COMMAND PlutoGEVulkanRhiTests --cloud-shadows)
add_test(NAME PlutoGEVulkanCloudTemporalTests COMMAND PlutoGEVulkanRhiTests --cloud-temporal)
add_test(NAME PlutoGEVulkanInstanceLodTests COMMAND PlutoGEVulkanRhiTests --instance-lods)
add_test(NAME PlutoGEVulkanSurfaceWetnessTests COMMAND PlutoGEVulkanRhiTests --surface-wetness)
add_test(NAME PlutoGEVulkanFoliageWindTests COMMAND PlutoGEVulkanRhiTests --foliage-wind)
add_test(NAME PlutoGEVulkanDetailGrassTests COMMAND PlutoGEVulkanRhiTests --detail-grass)
add_test(NAME PlutoGEVulkanImpostorTests COMMAND PlutoGEVulkanRhiTests --impostors)
add_test(NAME PlutoGEVulkanGpuInstanceCullingTests COMMAND PlutoGEVulkanRhiTests --gpu-instance-culling)
add_test(NAME PlutoGEVulkanGpuInstanceBatchingTests COMMAND PlutoGEVulkanRhiTests --gpu-instance-batching)
add_test(NAME PlutoGEVulkanNightSkyTests COMMAND PlutoGEVulkanRhiTests --night-sky)
add_test(NAME PlutoGEVulkanRenderOptimizationTests COMMAND PlutoGEVulkanRhiTests --render-optimizations)
add_test(NAME PlutoGEVulkanSkinningTests COMMAND PlutoGEVulkanRhiTests --skinning)
if (PLUTO_ENABLE_FSR2)
    add_test(NAME PlutoGEOrthographicUpscalerTests COMMAND PlutoGEVulkanRhiTests --orthographic-upscalers)
    add_test(NAME PlutoGEVulkanFsr2Tests COMMAND PlutoGEVulkanRhiTests --fsr2-only)
endif()
if (PLUTO_ENABLE_FSR3)
    add_test(NAME PlutoGEVulkanFsr3Tests COMMAND PlutoGEVulkanRhiTests --fsr3-only)
endif()
add_test(NAME PlutoGEVulkanSsrTests COMMAND PlutoGEVulkanRhiTests --ssr-only)
add_test(NAME PlutoGEVulkanVsmOnlyTests COMMAND PlutoGEVulkanRhiTests --vsm-only)
add_test(NAME PlutoGEVulkanContactHardeningShadowTests COMMAND PlutoGEVulkanRhiTests --contact-hardening)
add_test(NAME PlutoGEVulkanLightProfileTests COMMAND PlutoGEVulkanRhiTests --light-profiles)
add_test(NAME PlutoGEVulkanSurfaceCacheTests COMMAND PlutoGEVulkanRhiTests --surface-cache)
add_test(NAME PlutoGEVulkanVsmMembershipTests COMMAND PlutoGEVulkanRhiTests --vsm-membership)
add_test(NAME PlutoGEVulkanVsmReceiverReuseTests COMMAND PlutoGEVulkanRhiTests --vsm-reuse)
add_test(NAME PlutoGEVulkanVsmStaticLayerTests COMMAND PlutoGEVulkanRhiTests --vsm-static-layer)
add_test(NAME PlutoGEVulkanDisabledEffectTests COMMAND PlutoGEVulkanRhiTests --disabled-effects)
add_test(NAME PlutoGEVulkanVctPublicationTests COMMAND PlutoGEVulkanRhiTests --vct-publication)
add_test(NAME PlutoGEVulkanVsmPerformanceTests COMMAND PlutoGEVulkanRhiTests --vsm-performance)
add_test(NAME PlutoGEVctRemovedCharacterTests COMMAND PlutoGEVulkanRhiTests --vct-removed-character)
add_test(NAME PlutoGEVulkanDdgiReflectionTraceTests COMMAND PlutoGEVulkanRhiTests --ddgi-reflection-trace)
add_test(NAME PlutoGEVulkanDdgiViewIndependenceTests COMMAND PlutoGEVulkanRhiTests --ddgi-view-independence)
add_test(NAME PlutoGEVulkanDdgiSurfaceCacheLeakTests COMMAND PlutoGEVulkanRhiTests --ddgi-surface-cache-leak)

add_executable(PlutoGEVulkanPresentationTests VulkanPresentationTests.cpp)
pluto_link_engine(PlutoGEVulkanPresentationTests)
target_link_libraries(PlutoGEVulkanPresentationTests PRIVATE PlutoGE::Platform)
target_compile_definitions(PlutoGEVulkanPresentationTests PRIVATE
    PLUTO_RHI_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
add_test(NAME PlutoGEVulkanPresentationTests COMMAND PlutoGEVulkanPresentationTests)

add_executable(PlutoGELargeMeshOptimizationTests
    LargeMeshOptimizationTests.cpp
)

pluto_link_engine(PlutoGELargeMeshOptimizationTests)

add_test(NAME PlutoGELargeMeshOptimizationTests COMMAND PlutoGELargeMeshOptimizationTests)
add_test(NAME PlutoGEMeshLodGenerationTests COMMAND PlutoGELargeMeshOptimizationTests --lod-only)
# Both invocations exercise the same on-disk importer/cache fixture.
set_tests_properties(PlutoGELargeMeshOptimizationTests PlutoGEMeshLodGenerationTests
    PROPERTIES RESOURCE_LOCK PlutoGELargeMeshFixtures)

# Copy at configure time so nested LINK_GROUP expressions are evaluated normally.
get_target_property(pluto_import_test_libraries PlutoGELargeMeshOptimizationTests LINK_LIBRARIES)

add_executable(PlutoGEInspectMeshImport EXCLUDE_FROM_ALL ../tools/InspectMeshImport.cpp)
add_executable(PlutoGEMaterialReloadTests MaterialReloadTests.cpp)
target_link_libraries(PlutoGEMaterialReloadTests PRIVATE ${pluto_import_test_libraries})
add_test(NAME PlutoGEMaterialReloadTests COMMAND PlutoGEMaterialReloadTests)
target_link_libraries(PlutoGEInspectMeshImport PRIVATE ${pluto_import_test_libraries})
add_executable(PlutoGERecookMesh EXCLUDE_FROM_ALL ../tools/RecookMesh.cpp)
target_link_libraries(PlutoGERecookMesh PRIVATE ${pluto_import_test_libraries})
add_executable(PlutoGEPrepareNativeMeshLods EXCLUDE_FROM_ALL ../tools/PrepareNativeMeshLods.cpp)
target_link_libraries(PlutoGEPrepareNativeMeshLods PRIVATE ${pluto_import_test_libraries})
target_include_directories(PlutoGEPrepareNativeMeshLods PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_executable(PlutoGEMergeMeshSubmeshes EXCLUDE_FROM_ALL ../tools/MergeMeshSubmeshes.cpp)
target_link_libraries(PlutoGEMergeMeshSubmeshes PRIVATE ${pluto_import_test_libraries})
add_executable(PlutoGEDdsImageTests DdsImageTests.cpp)
target_include_directories(PlutoGEDdsImageTests PRIVATE ../engine/render/include)
target_compile_features(PlutoGEDdsImageTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEDdsImageTests COMMAND PlutoGEDdsImageTests)
add_executable(PlutoGEFbxImportTests FbxImportTests.cpp)
target_link_libraries(PlutoGEFbxImportTests PRIVATE ${pluto_import_test_libraries})
add_test(NAME PlutoGEFbxImportTests COMMAND PlutoGEFbxImportTests)
set_tests_properties(PlutoGEFbxImportTests PROPERTIES ENVIRONMENT "PLUTOGE_DISABLE_MESH_DISK_CACHE=1")

add_executable(PlutoGEModelAssetTests
    ModelAssetTests.cpp
)

target_link_libraries(PlutoGEModelAssetTests PRIVATE
    PlutoGE::Assets
)

add_test(NAME PlutoGEModelAssetTests COMMAND PlutoGEModelAssetTests)

add_executable(PlutoGERuntimeUITests
    RuntimeUITests.cpp
)

pluto_link_engine(PlutoGERuntimeUITests)

add_test(NAME PlutoGERuntimeUITests COMMAND PlutoGERuntimeUITests)

add_executable(PlutoGEComponentRegistryTests ComponentRegistryTests.cpp)
pluto_link_engine(PlutoGEComponentRegistryTests)
add_test(NAME PlutoGEComponentRegistryTests COMMAND PlutoGEComponentRegistryTests)

add_executable(PlutoGENativeUICoreTests NativeUICoreTests.cpp)
target_link_libraries(PlutoGENativeUICoreTests PRIVATE PlutoGE::UI)
target_compile_definitions(PlutoGENativeUICoreTests PRIVATE
    PLUTO_UI_TEST_FONT="${CMAKE_SOURCE_DIR}/editor/resources/fonts/Roboto.ttf")
add_test(NAME PlutoGENativeUICoreTests COMMAND PlutoGENativeUICoreTests)

add_executable(PlutoGENativeUILayoutTests NativeUILayoutTests.cpp)
target_link_libraries(PlutoGENativeUILayoutTests PRIVATE PlutoGE::UI)
add_test(NAME PlutoGENativeUILayoutTests COMMAND PlutoGENativeUILayoutTests)

add_executable(PlutoGENativeUIRenderTests NativeUIRenderTests.cpp)
pluto_link_engine(PlutoGENativeUIRenderTests)
target_link_libraries(PlutoGENativeUIRenderTests PRIVATE PlutoGE::Platform)
target_compile_definitions(PlutoGENativeUIRenderTests PRIVATE
    PLUTO_RHI_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders"
    PLUTO_UI_TEST_FONT="${CMAKE_SOURCE_DIR}/editor/resources/fonts/Roboto.ttf")
add_test(NAME PlutoGEVulkanNativeUIRender COMMAND PlutoGENativeUIRenderTests)

add_executable(PlutoGENativeUISceneTests NativeUISceneTests.cpp)
pluto_link_engine(PlutoGENativeUISceneTests)
add_test(NAME PlutoGENativeUISceneTests COMMAND PlutoGENativeUISceneTests)

add_executable(PlutoGENativeUIThemeTests NativeUIThemeTests.cpp)
pluto_link_engine(PlutoGENativeUIThemeTests)
add_test(NAME PlutoGENativeUIThemeTests COMMAND PlutoGENativeUIThemeTests)

add_executable(PlutoGENativeUIControlsTests NativeUIControlsTests.cpp)
pluto_link_engine(PlutoGENativeUIControlsTests)
add_test(NAME PlutoGENativeUIControlsTests COMMAND PlutoGENativeUIControlsTests)

add_executable(PlutoGESkeletonAttachmentTests
    SkeletonAttachmentTests.cpp
)

pluto_link_engine(PlutoGESkeletonAttachmentTests)

add_test(NAME PlutoGESkeletonAttachmentTests COMMAND PlutoGESkeletonAttachmentTests)

add_executable(PlutoGEMeshRuntimeGeometryTests
    MeshRuntimeGeometryTests.cpp
)

pluto_link_engine(PlutoGEMeshRuntimeGeometryTests)

add_test(NAME PlutoGEMeshRuntimeGeometryTests COMMAND PlutoGEMeshRuntimeGeometryTests)

add_executable(PlutoGEFoliageCollisionTests
    FoliageCollisionTests.cpp
)

pluto_link_engine(PlutoGEFoliageCollisionTests)

add_test(NAME PlutoGEFoliageCollisionTests COMMAND PlutoGEFoliageCollisionTests)

add_executable(PlutoGEFoliageProxyTests
    FoliageProxyTests.cpp
)

pluto_link_engine(PlutoGEFoliageProxyTests)

add_test(NAME PlutoGEFoliageProxyTests COMMAND PlutoGEFoliageProxyTests)

add_executable(PlutoGEFoliageEditingTests
    FoliageEditingTests.cpp
    ../editor/ui/src/foliage/FoliageDiagnostics.cpp
    ../editor/ui/src/foliage/FoliageEditTool.cpp)
target_include_directories(PlutoGEFoliageEditingTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEFoliageEditingTests)
add_test(NAME PlutoGEFoliageEditingTests COMMAND PlutoGEFoliageEditingTests)

add_executable(PlutoGEWeatherComponentTests WeatherComponentTests.cpp)
pluto_link_engine(PlutoGEWeatherComponentTests)
add_test(NAME PlutoGEWeatherComponentTests COMMAND PlutoGEWeatherComponentTests)
add_executable(PlutoGEFogComponentTests FogComponentTests.cpp)
pluto_link_engine(PlutoGEFogComponentTests)
add_test(NAME PlutoGEFogComponentTests COMMAND PlutoGEFogComponentTests)

add_executable(PlutoGEFoliageWindTests FoliageWindTests.cpp)
pluto_link_engine(PlutoGEFoliageWindTests)
add_test(NAME PlutoGEFoliageWindTests COMMAND PlutoGEFoliageWindTests)

add_executable(PlutoGEDetailGrassTests DetailGrassTests.cpp)
pluto_link_engine(PlutoGEDetailGrassTests)
add_test(NAME PlutoGEDetailGrassTests COMMAND PlutoGEDetailGrassTests)

add_executable(PlutoGESceneOutlineTests SceneOutlineTests.cpp)
pluto_link_engine(PlutoGESceneOutlineTests)
add_test(NAME PlutoGESceneOutlineTests COMMAND PlutoGESceneOutlineTests)

add_executable(PlutoGELodDistanceScaleTests LodDistanceScaleTests.cpp)
pluto_link_engine(PlutoGELodDistanceScaleTests)
add_test(NAME PlutoGELodDistanceScaleTests COMMAND PlutoGELodDistanceScaleTests)

add_executable(PlutoGEPrefabMeshExporterTests
    PrefabMeshExporterTests.cpp
)

pluto_link_engine(PlutoGEPrefabMeshExporterTests)

add_test(NAME PlutoGEPrefabMeshExporterTests COMMAND PlutoGEPrefabMeshExporterTests)

get_target_property(pluto_scene_test_libraries PlutoGEPrefabMeshExporterTests LINK_LIBRARIES)

add_executable(PlutoGEImportedAssetLifetimeTests ImportedAssetLifetimeTests.cpp)
target_link_libraries(PlutoGEImportedAssetLifetimeTests PRIVATE ${pluto_scene_test_libraries})
add_test(NAME PlutoGEImportedAssetLifetimeTests COMMAND PlutoGEImportedAssetLifetimeTests)

add_executable(PlutoGEScenePortraitPoseTests ScenePortraitPoseTests.cpp)
target_link_libraries(PlutoGEScenePortraitPoseTests PRIVATE ${pluto_scene_test_libraries})
add_test(NAME PlutoGEScenePortraitPoseTests COMMAND PlutoGEScenePortraitPoseTests)

add_executable(PlutoGECameraStackTests CameraStackTests.cpp)
target_link_libraries(PlutoGECameraStackTests PRIVATE ${pluto_scene_test_libraries})
add_test(NAME PlutoGECameraStackTests COMMAND PlutoGECameraStackTests)

# Editor data tests run without initializing a window or graphics device.
add_executable(PlutoGEDebugDrawTests DebugDrawTests.cpp ../engine/render/src/DebugDraw.cpp)
target_include_directories(PlutoGEDebugDrawTests PRIVATE ../engine/render/include)
target_link_libraries(PlutoGEDebugDrawTests PRIVATE glm::glm)
add_test(NAME PlutoGEDebugDrawTests COMMAND PlutoGEDebugDrawTests)
find_program(PLUTOGE_TEST_DOTNET dotnet)
if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGEAuthoringManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.AuthoringTests/PlutoGE.AuthoringTests.csproj --configuration Release)
endif()
if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGEGraphicsQualitySmokeTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.GraphicsQualitySmokeTests/PlutoGE.GraphicsQualitySmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGEUpscalerSmokeTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.UpscalerSmokeTests/PlutoGE.UpscalerSmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGELoadingScreenManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.LoadingScreenSmokeTests/PlutoGE.LoadingScreenSmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGEInputActionMapSmokeTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.InputActionMapSmokeTests/PlutoGE.InputActionMapSmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGEGameplayMapTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.GameplayMapTests/PlutoGE.GameplayMapTests.csproj --configuration Release)
endif()
if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGEDebugDrawManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.DebugDrawSmokeTests/PlutoGE.DebugDrawSmokeTests.csproj
        --configuration Release)
endif()
add_executable(PlutoGEProjectValidationTests ProjectValidationTests.cpp
    ../engine/assets/src/AssetType.cpp
    ../engine/assets/src/AssetPathPolicy.cpp
    ../engine/assets/src/AssetCatalog.cpp
    ../engine/assets/src/ProjectValidation.cpp ../engine/assets/src/AssetReferences.cpp
    ../engine/assets/src/AssetReference.cpp)
target_include_directories(PlutoGEProjectValidationTests PRIVATE ../engine/assets/include)
add_test(NAME PlutoGEProjectValidationTests COMMAND PlutoGEProjectValidationTests)
add_executable(PlutoGESceneRecoveryTests SceneRecoveryTests.cpp ../editor/ui/src/SceneRecovery.cpp)
target_include_directories(PlutoGESceneRecoveryTests PRIVATE ../editor/ui/include)
add_test(NAME PlutoGESceneRecoveryTests COMMAND PlutoGESceneRecoveryTests)
add_executable(PlutoGESceneHistoryTests SceneHistoryTests.cpp)
target_include_directories(PlutoGESceneHistoryTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESceneHistoryTests)
add_test(NAME PlutoGESceneHistoryTests COMMAND PlutoGESceneHistoryTests)
add_executable(PlutoGESceneEditHistoryTests
    SceneEditHistoryTests.cpp
    ../editor/ui/src/EntityStateCapture.cpp
    ../editor/ui/src/MultiEntityEdit.cpp
    ../editor/ui/src/EntityTransformEditing.cpp
    ../editor/ui/src/SceneEditHistory.cpp
    ../editor/ui/src/hierarchy/HierarchyExpansion.cpp
    ../editor/ui/src/hierarchy/HierarchyFilter.cpp
    ../editor/ui/src/hierarchy/HierarchyRows.cpp)
target_include_directories(PlutoGESceneEditHistoryTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESceneEditHistoryTests)
add_test(NAME PlutoGESceneEditHistoryTests COMMAND PlutoGESceneEditHistoryTests)
add_executable(PlutoGESceneEditScalingTests
    SceneEditScalingTests.cpp
    ../editor/ui/src/EntityStateCapture.cpp
    ../editor/ui/src/SceneEditHistory.cpp)
target_include_directories(PlutoGESceneEditScalingTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESceneEditScalingTests)
add_test(NAME PlutoGESceneEditScalingTests COMMAND PlutoGESceneEditScalingTests)

add_executable(PlutoGEAssetReferenceCookingTests AssetReferenceCookingTests.cpp)
pluto_link_engine(PlutoGEAssetReferenceCookingTests)
add_test(NAME PlutoGEAssetReferenceCookingTests COMMAND PlutoGEAssetReferenceCookingTests)

add_executable(PlutoGEAssetReferencesTests
    AssetReferencesTests.cpp
    ../engine/assets/src/AssetReference.cpp
    ../engine/assets/src/AssetReferences.cpp)
target_include_directories(PlutoGEAssetReferencesTests PRIVATE ../engine/assets/include)
add_test(NAME PlutoGEAssetReferencesTests COMMAND PlutoGEAssetReferencesTests)

add_executable(PlutoGEViewportBookmarksTests
    ViewportBookmarksTests.cpp
    ../editor/ui/src/ViewportBookmarks.cpp)
target_include_directories(PlutoGEViewportBookmarksTests PRIVATE ../editor/ui/include)
target_link_libraries(PlutoGEViewportBookmarksTests PRIVATE glm::glm)
add_test(NAME PlutoGEViewportBookmarksTests COMMAND PlutoGEViewportBookmarksTests)

add_executable(PlutoGEViewportPickingTests ViewportPickingTests.cpp)
target_include_directories(PlutoGEViewportPickingTests PRIVATE ../editor/ui/include)
target_link_libraries(PlutoGEViewportPickingTests PRIVATE glm::glm)
add_test(NAME PlutoGEViewportPickingTests COMMAND PlutoGEViewportPickingTests)
add_executable(PlutoGEPointShadowLayersTests PointShadowLayersTests.cpp)
target_include_directories(PlutoGEPointShadowLayersTests PRIVATE ../engine/render/src ../engine/render/include)
add_test(NAME PlutoGEPointShadowLayersTests COMMAND PlutoGEPointShadowLayersTests)
add_executable(PlutoGEViewportEntityIconsTests ViewportEntityIconsTests.cpp)
target_include_directories(PlutoGEViewportEntityIconsTests PRIVATE ../editor/ui/include)
target_link_libraries(PlutoGEViewportEntityIconsTests PRIVATE glm::glm)
add_test(NAME PlutoGEViewportEntityIconsTests COMMAND PlutoGEViewportEntityIconsTests)

add_executable(PlutoGEPlayModeChangesTests
    PlayModeChangesTests.cpp
    ../editor/ui/src/PlayModeChanges.cpp)
target_include_directories(PlutoGEPlayModeChangesTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEPlayModeChangesTests)
add_test(NAME PlutoGEPlayModeChangesTests COMMAND PlutoGEPlayModeChangesTests)
add_executable(PlutoGEGroundPlacementTests
    GroundPlacementTests.cpp
    ../editor/ui/src/GroundPlacement.cpp)
target_include_directories(PlutoGEGroundPlacementTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEGroundPlacementTests)
add_test(NAME PlutoGEGroundPlacementTests COMMAND PlutoGEGroundPlacementTests)

# Collider sizing is independent of the renderer/engine initialization.
add_executable(PlutoGEColliderCcdTests
    ColliderCcdTests.cpp
    ../engine/scene/src/components/ColliderComponent.cpp)
target_include_directories(PlutoGEColliderCcdTests PRIVATE ../engine/scene/include)
target_link_libraries(PlutoGEColliderCcdTests PRIVATE glm::glm)
add_test(NAME PlutoGEColliderCcdTests COMMAND PlutoGEColliderCcdTests)

add_executable(PlutoGEMultiEntityEditTests
    MultiEntityEditTests.cpp
    ../editor/ui/src/MultiEntityEdit.cpp
    ../editor/ui/src/EntityTransformEditing.cpp)
target_include_directories(PlutoGEMultiEntityEditTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEMultiEntityEditTests)
add_test(NAME PlutoGEMultiEntityEditTests COMMAND PlutoGEMultiEntityEditTests)

add_executable(PlutoGECameraRigTests
    CameraRigTests.cpp
)
target_include_directories(PlutoGECameraRigTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGECameraRigTests)
add_test(NAME PlutoGECameraRigTests COMMAND PlutoGECameraRigTests)

if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGECameraRigManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.CameraRigSmokeTests/PlutoGE.CameraRigSmokeTests.csproj --configuration Release)
endif()

if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGETwoBoneIKManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.TwoBoneIKSmokeTests/PlutoGE.TwoBoneIKSmokeTests.csproj --configuration Release)
endif()

add_executable(PlutoGESurfaceResponseTests
    SurfaceResponseTests.cpp
)
target_include_directories(PlutoGESurfaceResponseTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESurfaceResponseTests)
add_test(NAME PlutoGESurfaceResponseTests COMMAND PlutoGESurfaceResponseTests)

add_executable(PlutoGEAudioOcclusionTests AudioOcclusionTests.cpp)
pluto_link_engine(PlutoGEAudioOcclusionTests)
add_test(NAME PlutoGEAudioOcclusionTests COMMAND PlutoGEAudioOcclusionTests)

if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGESurfaceResponseManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.SurfaceResponseSmokeTests/PlutoGE.SurfaceResponseSmokeTests.csproj --configuration Release)
endif()
if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGETerrainManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.TerrainSmokeTests/PlutoGE.TerrainSmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGEFoliageManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.FoliageSmokeTests/PlutoGE.FoliageSmokeTests.csproj --configuration Release)
    add_test(NAME PlutoGETerrainVolumeManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.TerrainVolumeSmokeTests/PlutoGE.TerrainVolumeSmokeTests.csproj --configuration Release)
endif()

add_executable(PlutoGEPrefabVariantTests
    PrefabVariantTests.cpp
)
target_include_directories(PlutoGEPrefabVariantTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEPrefabVariantTests)
add_test(NAME PlutoGEPrefabVariantTests COMMAND PlutoGEPrefabVariantTests)

if (TARGET PlutoGEEditorUI)
    add_executable(PlutoGEComponentActionsTests ComponentActionsTests.cpp)
    target_link_libraries(PlutoGEComponentActionsTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEComponentActionsTests)
    add_test(NAME PlutoGEComponentActionsTests COMMAND PlutoGEComponentActionsTests)
    add_executable(PlutoGEEditorProfilerTests EditorProfilerTests.cpp)
    target_link_libraries(PlutoGEEditorProfilerTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorProfilerTests)
    add_test(NAME PlutoGEEditorProfilerTests COMMAND PlutoGEEditorProfilerTests)
endif()

add_executable(PlutoGECpuTraceTests CpuTraceTests.cpp)
target_include_directories(PlutoGECpuTraceTests PRIVATE ../engine/core/include)
target_compile_features(PlutoGECpuTraceTests PRIVATE cxx_std_20)
add_test(NAME PlutoGECpuTraceTests COMMAND PlutoGECpuTraceTests)

if (TARGET PlutoGEEditorUI)
    add_executable(PlutoGEEditorProfilerPanelTests EditorProfilerPanelTests.cpp)
    target_link_libraries(PlutoGEEditorProfilerPanelTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorProfilerPanelTests)
    add_test(NAME PlutoGEEditorProfilerPanelTests COMMAND PlutoGEEditorProfilerPanelTests)
    set_tests_properties(PlutoGEEditorProfilerPanelTests PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(PlutoGEEditorLightingPanelTests EditorLightingPanelTests.cpp)
    target_link_libraries(PlutoGEEditorLightingPanelTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorLightingPanelTests)
    add_test(NAME PlutoGEEditorLightingPanelTests COMMAND PlutoGEEditorLightingPanelTests)
    set_tests_properties(PlutoGEEditorLightingPanelTests PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(PlutoGEEditorPanelFullscreenTests EditorPanelFullscreenTests.cpp)
    target_link_libraries(PlutoGEEditorPanelFullscreenTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorPanelFullscreenTests)
    add_test(NAME PlutoGEEditorPanelFullscreenTests COMMAND PlutoGEEditorPanelFullscreenTests)
    add_executable(PlutoGEUIThemeEditorTests UIThemeEditorTests.cpp)
    target_link_libraries(PlutoGEUIThemeEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEUIThemeEditorTests)
    add_test(NAME PlutoGEUIThemeEditorTests COMMAND PlutoGEUIThemeEditorTests)
    add_executable(PlutoGEInputMappingEditorTests InputMappingEditorTests.cpp)
    target_link_libraries(PlutoGEInputMappingEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEInputMappingEditorTests)
    add_test(NAME PlutoGEInputMappingEditorTests COMMAND PlutoGEInputMappingEditorTests)
    add_executable(PlutoGEPostProcessEditorTests PostProcessEditorTests.cpp)
    target_link_libraries(PlutoGEPostProcessEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEPostProcessEditorTests)
    add_test(NAME PlutoGEPostProcessEditorTests COMMAND PlutoGEPostProcessEditorTests)
    add_executable(PlutoGEQualityTierEditorTests QualityTierEditorTests.cpp)
    target_link_libraries(PlutoGEQualityTierEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEQualityTierEditorTests)
    add_test(NAME PlutoGEQualityTierEditorTests COMMAND PlutoGEQualityTierEditorTests)
    add_executable(PlutoGEMeshEditorTests MeshEditorTests.cpp)
    target_link_libraries(PlutoGEMeshEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEMeshEditorTests)
    add_test(NAME PlutoGEMeshEditorTests COMMAND PlutoGEMeshEditorTests)
    add_executable(PlutoGETerrainEditorTests TerrainEditorTests.cpp)
target_link_libraries(PlutoGETerrainEditorTests PRIVATE PlutoGE::EditorUI)
pluto_link_engine(PlutoGETerrainEditorTests)
add_test(NAME PlutoGETerrainEditorTests COMMAND PlutoGETerrainEditorTests)

add_executable(PlutoGEFoliageEditorTests FoliageEditorTests.cpp)
    target_link_libraries(PlutoGEFoliageEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEFoliageEditorTests)
    add_test(NAME PlutoGEFoliageEditorTests COMMAND PlutoGEFoliageEditorTests)
    add_executable(PlutoGEDetailGrassInspectorTests DetailGrassInspectorTests.cpp)
    target_link_libraries(PlutoGEDetailGrassInspectorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEDetailGrassInspectorTests)
    add_test(NAME PlutoGEDetailGrassInspectorTests COMMAND PlutoGEDetailGrassInspectorTests)
    add_executable(PlutoGEOutfitInspectorTests OutfitInspectorTests.cpp)
    target_link_libraries(PlutoGEOutfitInspectorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEOutfitInspectorTests)
    add_test(NAME PlutoGEOutfitInspectorTests COMMAND PlutoGEOutfitInspectorTests)
    add_executable(PlutoGERuntimeProfilerTests RuntimeProfilerTests.cpp ../runtime/src/RuntimeProfiler.cpp)
    target_include_directories(PlutoGERuntimeProfilerTests PRIVATE ../runtime/src)
    target_link_libraries(PlutoGERuntimeProfilerTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGERuntimeProfilerTests)
    add_test(NAME PlutoGERuntimeProfilerTests COMMAND PlutoGERuntimeProfilerTests)
    set_tests_properties(PlutoGERuntimeProfilerTests PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_test(NAME PlutoGEVulkanParticlePointTests COMMAND PlutoGEVulkanRhiTests --particles-points-only)
add_test(NAME PlutoGEVulkanParticleScatteringTests COMMAND PlutoGEVulkanRhiTests --particle-scattering)
add_test(NAME PlutoGEVulkanDecalTests COMMAND PlutoGEVulkanRhiTests --decals-only)
add_test(NAME PlutoGEVulkanAutoExposureTests COMMAND PlutoGEVulkanRhiTests --auto-exposure)
add_test(NAME PlutoGEVulkanAtmosphereTests COMMAND PlutoGEVulkanRhiTests --atmosphere)
add_test(NAME PlutoGEVulkanHdrOutputTests COMMAND PlutoGEVulkanRhiTests --hdr-output)
add_test(NAME PlutoGEVulkanShadowFaceCullingTests COMMAND PlutoGEVulkanRhiTests --shadow-face-culling)
add_test(NAME PlutoGEVulkanShadowPositionStreamTests COMMAND PlutoGEVulkanRhiTests --shadow-position-stream)
add_test(NAME PlutoGEVulkanPostPassFusionTests COMMAND PlutoGEVulkanRhiTests --post-pass-fusion)
add_test(NAME PlutoGEVulkanComputeTaaTests COMMAND PlutoGEVulkanRhiTests --compute-taa)
add_test(NAME PlutoGEVulkanSeeThroughTests COMMAND PlutoGEVulkanRhiTests --see-through-only)
add_test(NAME PlutoGEVulkanPreparedNormalMipsTests COMMAND PlutoGEVulkanRhiTests --prepared-normal-mips)

add_test(NAME PlutoGEVulkanTemporalMotionTests COMMAND PlutoGEVulkanRhiTests --temporal-motion)

add_test(NAME PlutoGEVulkanPreparationCacheTests COMMAND PlutoGEVulkanRhiTests --preparation-cache)
add_test(NAME PlutoGEVulkanEditorFoliageTests COMMAND PlutoGEVulkanRhiTests --editor-foliage)
add_test(NAME PlutoGEVulkanCameraStackTests COMMAND PlutoGEVulkanRhiTests --camera-stack)
add_test(NAME PlutoGEVulkanRenderTextureTests COMMAND PlutoGEVulkanRhiTests --render-texture)
add_test(NAME PlutoGEVulkanBufferUploadTests COMMAND PlutoGEVulkanRhiTests --buffer-uploads)
add_test(NAME PlutoGEVulkanGpuSkinningTests COMMAND PlutoGEVulkanRhiTests --gpu-skinning)
add_test(NAME PlutoGEVulkanOpaqueBatchingTests COMMAND PlutoGEVulkanRhiTests --opaque-batching)

add_executable(PlutoGERmlUiAntialiasingTests RmlUiAntialiasingTests.cpp)
add_executable(PlutoGERmlUiFontRasterTests RmlUiFontRasterTests.cpp)
target_link_libraries(PlutoGERmlUiFontRasterTests PRIVATE RmlUi::Core)
target_include_directories(PlutoGERmlUiFontRasterTests PRIVATE "${CMAKE_SOURCE_DIR}/third_party/rmlui")
target_compile_definitions(PlutoGERmlUiFontRasterTests PRIVATE PLUTO_FONT_TEST_FILE="${CMAKE_SOURCE_DIR}/editor/resources/fonts/MartianMono-StdRg.ttf")
add_test(NAME PlutoGERmlUiFontRasterTests COMMAND PlutoGERmlUiFontRasterTests)

add_executable(PlutoGERmlFontRasterScaleTests RmlFontRasterScaleTests.cpp)
target_include_directories(PlutoGERmlFontRasterScaleTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/include)
target_compile_features(PlutoGERmlFontRasterScaleTests PRIVATE cxx_std_20)
add_test(NAME PlutoGERmlFontRasterScaleTests COMMAND PlutoGERmlFontRasterScaleTests)
pluto_link_engine(PlutoGERmlUiAntialiasingTests)
target_link_libraries(PlutoGERmlUiAntialiasingTests PRIVATE PlutoGE::Platform RmlUi::Core)
target_compile_definitions(PlutoGERmlUiAntialiasingTests PRIVATE PLUTO_RHI_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
add_test(NAME PlutoGEVulkanUiAntialiasing COMMAND PlutoGERmlUiAntialiasingTests)
add_test(NAME PlutoGEVulkanUiRenderTexture COMMAND PlutoGERmlUiAntialiasingTests --render-texture)

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEAuthoringIntegrationTests AuthoringIntegrationTests.cpp)
    target_link_libraries(PlutoGEAuthoringIntegrationTests PRIVATE PlutoGE::EditorUI RmlUi::Core)
    pluto_link_engine(PlutoGEAuthoringIntegrationTests)
    add_test(NAME PlutoGEAuthoringIntegrationTests COMMAND PlutoGEAuthoringIntegrationTests)
    set_tests_properties(PlutoGEAuthoringIntegrationTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_executable(PlutoGEEditorLoadingScreenTests EditorLoadingScreenTests.cpp)
    target_link_libraries(PlutoGEEditorLoadingScreenTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorLoadingScreenTests)
    add_test(NAME PlutoGEEditorLoadingScreenTests COMMAND PlutoGEEditorLoadingScreenTests)
    add_executable(PlutoGEAssetReferencePickerTests AssetReferencePickerTests.cpp)
    target_link_libraries(PlutoGEAssetReferencePickerTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEAssetReferencePickerTests)
    add_test(NAME PlutoGEAssetReferencePickerTests COMMAND PlutoGEAssetReferencePickerTests)
    add_executable(PlutoGEEditorVulkanTextureTests EditorVulkanTextureTests.cpp)
    target_link_libraries(PlutoGEEditorVulkanTextureTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEEditorVulkanTextureTests)
    add_test(NAME PlutoGEEditorVulkanTextureTests COMMAND PlutoGEEditorVulkanTextureTests)
endif()

target_compile_definitions(PlutoGERmlUiAntialiasingTests PRIVATE PLUTO_UI_TEST_FONT="${CMAKE_SOURCE_DIR}/editor/resources/fonts/MartianMono-StdRg.ttf")
add_executable(PlutoGETimelineTests TimelineTests.cpp ../engine/scene/src/Timeline.cpp)
target_include_directories(PlutoGETimelineTests PRIVATE ../engine/scene/include)
target_compile_features(PlutoGETimelineTests PRIVATE cxx_std_20)
add_test(NAME PlutoGETimelineTests COMMAND PlutoGETimelineTests)

add_executable(PlutoGESequencerTests SequencerTests.cpp)
add_executable(PlutoGESceneStreamingTests SceneStreamingTests.cpp)
add_executable(PlutoGESceneLoadingTests SceneLoadingTests.cpp)
target_link_libraries(PlutoGESceneLoadingTests PRIVATE PlutoGE::Scene)
target_include_directories(PlutoGESceneLoadingTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/scripting/src)
pluto_link_engine(PlutoGESceneLoadingTests)
add_test(NAME PlutoGESceneLoadingTests COMMAND PlutoGESceneLoadingTests)
add_executable(PlutoGESplineRoadTests SplineRoadTests.cpp)
target_link_libraries(PlutoGESplineRoadTests PRIVATE PlutoGE::Scene)
pluto_link_engine(PlutoGESplineRoadTests)
add_test(NAME PlutoGESplineRoadTests COMMAND PlutoGESplineRoadTests)
if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGEReplicationTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.ReplicationTests/PlutoGE.ReplicationTests.csproj --configuration Release)
endif()
target_link_libraries(PlutoGESceneStreamingTests PRIVATE PlutoGE::Scene)
pluto_link_engine(PlutoGESceneStreamingTests)
add_test(NAME PlutoGESceneStreamingTests COMMAND PlutoGESceneStreamingTests)
target_include_directories(PlutoGESequencerTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESequencerTests)
add_test(NAME PlutoGESequencerTests COMMAND PlutoGESequencerTests)

add_executable(PlutoGETimelineEditingTests TimelineEditingTests.cpp ../engine/scene/src/Timeline.cpp)
target_include_directories(PlutoGETimelineEditingTests PRIVATE ../engine/scene/include ../editor/ui/include)
target_compile_features(PlutoGETimelineEditingTests PRIVATE cxx_std_20)
add_test(NAME PlutoGETimelineEditingTests COMMAND PlutoGETimelineEditingTests)

add_executable(PlutoGESequencerInteractionTests SequencerInteractionTests.cpp)
target_include_directories(PlutoGESequencerInteractionTests PRIVATE ../editor/ui/include)
target_link_libraries(PlutoGESequencerInteractionTests PRIVATE PlutoGE::Scene PlutoGE::imgui PlutoGE::imguizmo)
add_test(NAME PlutoGESequencerInteractionTests COMMAND PlutoGESequencerInteractionTests)
set_tests_properties(PlutoGESequencerInteractionTests PROPERTIES TIMEOUT 30)

add_executable(PlutoGEGenerateRoadCity EXCLUDE_FROM_ALL ../tools/GenerateRoadCity.cpp)
target_link_libraries(PlutoGEGenerateRoadCity PRIVATE PlutoGE::Scene)

add_executable(PlutoGERenderRoadCity EXCLUDE_FROM_ALL ../tools/RenderRoadCity.cpp)
target_link_libraries(PlutoGERenderRoadCity PRIVATE PlutoGE::Scene PlutoGE::Render)
target_compile_definitions(PlutoGERenderRoadCity PRIVATE PLUTO_CITY_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")

add_executable(PlutoGERenderVisualLab EXCLUDE_FROM_ALL ../tools/RenderVisualLab.cpp)
pluto_link_engine(PlutoGERenderVisualLab)
target_compile_definitions(PlutoGERenderVisualLab PRIVATE PLUTO_LAB_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
add_executable(PlutoGEBakeMap ../tools/BakeMap.cpp)
pluto_link_engine(PlutoGEBakeMap)
add_executable(PlutoGERenderSceneShot EXCLUDE_FROM_ALL ../tools/RenderSceneShot.cpp)
pluto_link_engine(PlutoGERenderSceneShot)
pluto_attach_fsr3_runtime(PlutoGERenderSceneShot)
target_compile_definitions(PlutoGERenderSceneShot PRIVATE PLUTO_LAB_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")

add_executable(PlutoGERhiOceanTests RhiOceanTests.cpp)
target_link_libraries(PlutoGERhiOceanTests PRIVATE PlutoGE::Scene PlutoGE::Platform)
target_compile_definitions(PlutoGERhiOceanTests PRIVATE PLUTO_OCEAN_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
add_test(NAME PlutoGEVulkanOceanTests COMMAND PlutoGERhiOceanTests --vulkan)
set_tests_properties(PlutoGEVulkanOceanTests PROPERTIES TIMEOUT 60)

add_executable(PlutoGEOceanWaveModelTests OceanWaveModelTests.cpp)
target_link_libraries(PlutoGEOceanWaveModelTests PRIVATE PlutoGE::Scene)
add_test(NAME PlutoGEOceanWaveModelTests COMMAND PlutoGEOceanWaveModelTests)

add_test(NAME PlutoGEVulkanOutlineTests COMMAND PlutoGEVulkanRhiTests --outline)

add_test(NAME PlutoGEVulkanShaderGraphTests COMMAND PlutoGEVulkanRhiTests --shader-graphs)

# Accepts external document/font/panel arguments for project UI layout regressions.
add_executable(PlutoGERmlUiDocumentLayoutTests RmlUiDocumentLayoutTests.cpp)
target_link_libraries(PlutoGERmlUiDocumentLayoutTests PRIVATE RmlUi::Core)

target_include_directories(PlutoGERmlUiDocumentLayoutTests PRIVATE "${CMAKE_SOURCE_DIR}/engine/render/include")

if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGEPresentationPreparationManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.PresentationPreparationTests/PlutoGE.PresentationPreparationTests.csproj --configuration Release)
endif()

add_executable(PlutoGEAudioBatchLifecycleTests AudioBatchLifecycleTests.cpp)
target_link_libraries(PlutoGEAudioBatchLifecycleTests PRIVATE PlutoGE::Audio)
add_test(NAME PlutoGEAudioBatchLifecycleTests COMMAND PlutoGEAudioBatchLifecycleTests)
set_tests_properties(PlutoGEAudioBatchLifecycleTests PROPERTIES ENVIRONMENT "ALSOFT_DRIVERS=null")
add_executable(PlutoGEAudioDopplerTests AudioDopplerTests.cpp)
target_link_libraries(PlutoGEAudioDopplerTests PRIVATE PlutoGE::Audio)
add_test(NAME PlutoGEAudioDopplerTests COMMAND PlutoGEAudioDopplerTests)
set_tests_properties(PlutoGEAudioDopplerTests PROPERTIES ENVIRONMENT "ALSOFT_DRIVERS=null")
add_executable(PlutoGEMapBakeTests MapBakeTests.cpp ${CMAKE_SOURCE_DIR}/editor/ui/src/InputMappingDocument.cpp)
target_include_directories(PlutoGEMapBakeTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
pluto_link_engine(PlutoGEMapBakeTests)
add_test(NAME PlutoGEMapBakeTests COMMAND PlutoGEMapBakeTests)
add_executable(PlutoGENavigationPathTests NavigationPathTests.cpp)
target_link_libraries(PlutoGENavigationPathTests PRIVATE PlutoGE::Scene)
pluto_link_engine(PlutoGENavigationPathTests)
add_test(NAME PlutoGENavigationPathTests COMMAND PlutoGENavigationPathTests)

add_executable(PlutoGEMeshDrawnMaterialsTests MeshDrawnMaterialsTests.cpp)
target_link_libraries(PlutoGEMeshDrawnMaterialsTests PRIVATE PlutoGE::Scene)
pluto_link_engine(PlutoGEMeshDrawnMaterialsTests)
add_test(NAME PlutoGEMeshDrawnMaterialsTests COMMAND PlutoGEMeshDrawnMaterialsTests)

add_executable(PlutoGENavigationRegionTests NavigationRegionTests.cpp)
target_link_libraries(PlutoGENavigationRegionTests PRIVATE PlutoGE::Scene)
pluto_link_engine(PlutoGENavigationRegionTests)
add_test(NAME PlutoGENavigationRegionTests COMMAND PlutoGENavigationRegionTests)

add_executable(PlutoGESceneCpuCacheTests SceneCpuCacheTests.cpp)
target_link_libraries(PlutoGESceneCpuCacheTests PRIVATE PlutoGE::Scene)
target_include_directories(PlutoGESceneCpuCacheTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGESceneCpuCacheTests COMMAND PlutoGESceneCpuCacheTests)
add_executable(PlutoGERagdollMuscleTests RagdollMuscleTests.cpp)
target_link_libraries(PlutoGERagdollMuscleTests PRIVATE PlutoGE::Scene)
add_test(NAME PlutoGERagdollMuscleTests COMMAND PlutoGERagdollMuscleTests)

add_executable(PlutoGEPhysicalSkyModelTests PhysicalSkyModelTests.cpp)
pluto_link_engine(PlutoGEPhysicalSkyModelTests)
add_test(NAME PlutoGEPhysicalSkyModelTests COMMAND PlutoGEPhysicalSkyModelTests)

add_executable(PlutoGEBakedLightingTests BakedLightingTests.cpp)
pluto_link_engine(PlutoGEBakedLightingTests)
add_test(NAME PlutoGEBakedLightingTests COMMAND PlutoGEBakedLightingTests)
add_executable(PlutoGEGpuLightmapBakeTests GpuLightmapBakeTests.cpp)
pluto_link_engine(PlutoGEGpuLightmapBakeTests)
add_test(NAME PlutoGEVulkanGpuLightmapBakeTests COMMAND PlutoGEGpuLightmapBakeTests)

add_executable(PlutoGEAdaptiveProbeVolumeTests AdaptiveProbeVolumeTests.cpp)
pluto_link_engine(PlutoGEAdaptiveProbeVolumeTests)
add_test(NAME PlutoGEAdaptiveProbeVolumeTests COMMAND PlutoGEAdaptiveProbeVolumeTests)

add_executable(PlutoGELightmapLayerTests LightmapLayerTests.cpp)
target_link_libraries(PlutoGELightmapLayerTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGELightmapLayerTests COMMAND PlutoGELightmapLayerTests)

add_executable(PlutoGEShadowmaskRenderTests ShadowmaskRenderTests.cpp)
target_include_directories(PlutoGEShadowmaskRenderTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGEShadowmaskRenderTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEShadowmaskRenderTests COMMAND PlutoGEShadowmaskRenderTests)

add_executable(PlutoGEDeferredCaptureTests DeferredCaptureTests.cpp)
target_include_directories(PlutoGEDeferredCaptureTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGEDeferredCaptureTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGEDeferredCaptureTests COMMAND PlutoGEDeferredCaptureTests)

add_executable(PlutoGEBakedEnvironmentLightingTests BakedEnvironmentLightingTests.cpp)
pluto_link_engine(PlutoGEBakedEnvironmentLightingTests)
add_test(NAME PlutoGEBakedEnvironmentLightingTests COMMAND PlutoGEBakedEnvironmentLightingTests)

add_executable(PlutoGEDirectionalShadowReachTests DirectionalShadowReachTests.cpp)
target_link_libraries(PlutoGEDirectionalShadowReachTests PRIVATE PlutoGE::Scene)
target_include_directories(PlutoGEDirectionalShadowReachTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGEDirectionalShadowReachTests COMMAND PlutoGEDirectionalShadowReachTests)
add_executable(PlutoGEDirectionalShadowCascadesTests DirectionalShadowCascadesTests.cpp)
target_link_libraries(PlutoGEDirectionalShadowCascadesTests PRIVATE PlutoGE::Render)
target_include_directories(PlutoGEDirectionalShadowCascadesTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGEDirectionalShadowCascadesTests COMMAND PlutoGEDirectionalShadowCascadesTests)

add_executable(PlutoGEParticleDrawOrderTests ParticleDrawOrderTests.cpp)
target_link_libraries(PlutoGEParticleDrawOrderTests PRIVATE PlutoGE::Scene)
target_include_directories(PlutoGEParticleDrawOrderTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGEParticleDrawOrderTests COMMAND PlutoGEParticleDrawOrderTests)

add_executable(PlutoGEParticleTrailTests ParticleTrailTests.cpp)
target_link_libraries(PlutoGEParticleTrailTests PRIVATE PlutoGE::Scene)
add_test(NAME PlutoGEParticleTrailTests COMMAND PlutoGEParticleTrailTests)

add_executable(PlutoGEParticleStreakTests ParticleStreakTests.cpp)
target_link_libraries(PlutoGEParticleStreakTests PRIVATE PlutoGE::Scene)
target_include_directories(PlutoGEParticleStreakTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGEParticleStreakTests COMMAND PlutoGEParticleStreakTests)

add_executable(PlutoGEAirborneParticleTests AirborneParticleTests.cpp)
pluto_link_engine(PlutoGEAirborneParticleTests)
target_include_directories(PlutoGEAirborneParticleTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGEAirborneParticleTests COMMAND PlutoGEAirborneParticleTests)

add_executable(PlutoGESnapshotDamageTests SnapshotDamageTests.cpp)
target_include_directories(PlutoGESnapshotDamageTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/include ${CMAKE_SOURCE_DIR}/engine/render/src)
target_compile_features(PlutoGESnapshotDamageTests PRIVATE cxx_std_20)
add_test(NAME PlutoGESnapshotDamageTests COMMAND PlutoGESnapshotDamageTests)

add_executable(PlutoGERetainedRenderSceneTests RetainedRenderSceneTests.cpp)
pluto_link_engine(PlutoGERetainedRenderSceneTests)
target_include_directories(PlutoGERetainedRenderSceneTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
add_test(NAME PlutoGERetainedRenderSceneTests COMMAND PlutoGERetainedRenderSceneTests)

# Every test shares one output directory. Copy OpenAL there once instead of
# from a POST_BUILD step per test, which races when tests link in parallel.
if (TARGET OpenAL)
    add_custom_target(PlutoGETestOpenAL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:OpenAL> $<TARGET_FILE_DIR:PlutoGEContentPackTests>/$<TARGET_FILE_NAME:OpenAL>
        VERBATIM)
    get_property(pluto_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(test_target IN LISTS pluto_test_targets)
        get_target_property(test_target_type ${test_target} TYPE)
        if (test_target_type STREQUAL "EXECUTABLE")
            add_dependencies(${test_target} PlutoGETestOpenAL)
        endif()
    endforeach()
endif()

# Source-session regressions need neither an engine singleton nor a GPU.
add_executable(PlutoGERmlDocumentEditSessionTests
    RmlDocumentEditSessionTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/RmlDocumentEditSession.cpp)
target_include_directories(PlutoGERmlDocumentEditSessionTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
target_compile_features(PlutoGERmlDocumentEditSessionTests PRIVATE cxx_std_20)
add_test(NAME PlutoGERmlDocumentEditSessionTests COMMAND PlutoGERmlDocumentEditSessionTests)
if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGERmlDocumentPreviewTests RmlDocumentPreviewTests.cpp)
    target_link_libraries(PlutoGERmlDocumentPreviewTests PRIVATE PlutoGE::EditorUI RmlUi::Core)
    target_compile_definitions(PlutoGERmlDocumentPreviewTests PRIVATE
        PLUTO_RML_TEST_FONT="${CMAKE_SOURCE_DIR}/editor/resources/fonts/MartianMono-StdRg.ttf")
    pluto_link_engine(PlutoGERmlDocumentPreviewTests)
    add_test(NAME PlutoGERmlDocumentPreviewVulkanTests COMMAND PlutoGERmlDocumentPreviewTests --vulkan)
endif()

add_executable(PlutoGESourceTextEditorTests SourceTextEditorTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/SourceTextEditor.cpp)
target_include_directories(PlutoGESourceTextEditorTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
target_link_libraries(PlutoGESourceTextEditorTests PRIVATE PlutoGE::imgui)
target_compile_features(PlutoGESourceTextEditorTests PRIVATE cxx_std_20)
add_test(NAME PlutoGESourceTextEditorTests COMMAND PlutoGESourceTextEditorTests)

add_executable(PlutoGERmlUiInterfaceScaleTests RmlUiInterfaceScaleTests.cpp)
pluto_link_engine(PlutoGERmlUiInterfaceScaleTests)
target_link_libraries(PlutoGERmlUiInterfaceScaleTests PRIVATE RmlUi::Core)
add_test(NAME PlutoGEVulkanUiInterfaceScale COMMAND PlutoGERmlUiInterfaceScaleTests)

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEIblCaptureTests IblCaptureTests.cpp)
    target_link_libraries(PlutoGEIblCaptureTests PRIVATE PlutoGE::EditorUI)
    target_include_directories(PlutoGEIblCaptureTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
    add_test(NAME PlutoGEVulkanIblCaptureTests COMMAND PlutoGEIblCaptureTests)
    add_executable(PlutoGECameraUiVisibilityTests CameraUiVisibilityTests.cpp)
    target_link_libraries(PlutoGECameraUiVisibilityTests PRIVATE PlutoGE::EditorUI)
    add_test(NAME PlutoGEVulkanCameraUiVisibility COMMAND PlutoGECameraUiVisibilityTests)
endif()

if (PLUTOGE_TEST_DOTNET)
    add_test(NAME PlutoGESkeletalManagedTests COMMAND ${PLUTOGE_TEST_DOTNET} run
        --project ${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.SkeletalSmokeTests/PlutoGE.SkeletalSmokeTests.csproj --configuration Release)
endif()

add_executable(PlutoGEJointHidingTests JointHidingTests.cpp)
pluto_link_engine(PlutoGEJointHidingTests)
add_test(NAME PlutoGEJointHidingTests COMMAND PlutoGEJointHidingTests)

add_executable(PlutoGESkinPoseFollowTests SkinPoseFollowTests.cpp)
pluto_link_engine(PlutoGESkinPoseFollowTests)
add_test(NAME PlutoGESkinPoseFollowTests COMMAND PlutoGESkinPoseFollowTests)

add_executable(PlutoGEOutfitTests OutfitTests.cpp)
pluto_link_engine(PlutoGEOutfitTests)
add_test(NAME PlutoGEOutfitTests COMMAND PlutoGEOutfitTests)

add_executable(PlutoGEIKComponentTests IKComponentTests.cpp)
pluto_link_engine(PlutoGEIKComponentTests)
add_test(NAME PlutoGEIKComponentTests COMMAND PlutoGEIKComponentTests)
add_executable(PlutoGEHumanoidRetargetBasisTests HumanoidRetargetBasisTests.cpp)
pluto_link_engine(PlutoGEHumanoidRetargetBasisTests)
add_test(NAME PlutoGEHumanoidRetargetBasisTests COMMAND PlutoGEHumanoidRetargetBasisTests)
add_executable(PlutoGEAnimationBlendSpaceTests AnimationBlendSpaceTests.cpp)
pluto_link_engine(PlutoGEAnimationBlendSpaceTests)
add_test(NAME PlutoGEAnimationBlendSpaceTests COMMAND PlutoGEAnimationBlendSpaceTests)
add_executable(PlutoGEAnimationClipSharingTests AnimationClipSharingTests.cpp)
pluto_link_engine(PlutoGEAnimationClipSharingTests)
add_test(NAME PlutoGEAnimationClipSharingTests COMMAND PlutoGEAnimationClipSharingTests)
add_executable(PlutoGETaskPoolTests TaskPoolTests.cpp)
target_link_libraries(PlutoGETaskPoolTests PRIVATE PlutoGE::Core)
add_test(NAME PlutoGETaskPoolTests COMMAND PlutoGETaskPoolTests)
add_executable(PlutoGEFrameWorkerTests FrameWorkerTests.cpp)
target_link_libraries(PlutoGEFrameWorkerTests PRIVATE PlutoGE::Core)
add_test(NAME PlutoGEFrameWorkerTests COMMAND PlutoGEFrameWorkerTests)

add_executable(PlutoGEViewportOverlayLayoutTests ViewportOverlayLayoutTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/ViewportOverlayLayout.cpp)
target_include_directories(PlutoGEViewportOverlayLayoutTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
target_link_libraries(PlutoGEViewportOverlayLayoutTests PRIVATE PlutoGE::imgui)
target_compile_features(PlutoGEViewportOverlayLayoutTests PRIVATE cxx_std_20)
target_compile_definitions(PlutoGEViewportOverlayLayoutTests PRIVATE
    PLUTO_FONT_DIRECTORY="${CMAKE_SOURCE_DIR}/editor/resources/fonts")
add_test(NAME PlutoGEViewportOverlayLayoutTests COMMAND PlutoGEViewportOverlayLayoutTests)

add_executable(PlutoGEEditorThemeTests EditorThemeTests.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorTheme.cpp
    ${CMAKE_SOURCE_DIR}/editor/ui/src/EditorSettings.cpp)
target_include_directories(PlutoGEEditorThemeTests PRIVATE ${CMAKE_SOURCE_DIR}/editor/ui/include)
target_link_libraries(PlutoGEEditorThemeTests PRIVATE PlutoGE::imgui)
target_compile_features(PlutoGEEditorThemeTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEEditorThemeTests COMMAND PlutoGEEditorThemeTests)

add_executable(PlutoGEBrushStrokeSamplerTests BrushStrokeSamplerTests.cpp)
target_include_directories(PlutoGEBrushStrokeSamplerTests PRIVATE ../editor/ui/include)
target_link_libraries(PlutoGEBrushStrokeSamplerTests PRIVATE glm::glm)
target_compile_features(PlutoGEBrushStrokeSamplerTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEBrushStrokeSamplerTests COMMAND PlutoGEBrushStrokeSamplerTests)

add_executable(PlutoGETerrainLayerTests TerrainLayerTests.cpp)
pluto_link_engine(PlutoGETerrainLayerTests)
add_test(NAME PlutoGETerrainLayerTests COMMAND PlutoGETerrainLayerTests)

add_executable(PlutoGETerrainHoleTests TerrainHoleTests.cpp)
pluto_link_engine(PlutoGETerrainHoleTests)
add_test(NAME PlutoGETerrainHoleTests COMMAND PlutoGETerrainHoleTests)

add_executable(PlutoGETerrainVolumeTests TerrainVolumeTests.cpp)
pluto_link_engine(PlutoGETerrainVolumeTests)
add_test(NAME PlutoGETerrainVolumeTests COMMAND PlutoGETerrainVolumeTests)

add_executable(PlutoGETerrainVolumeComponentTests TerrainVolumeComponentTests.cpp)
pluto_link_engine(PlutoGETerrainVolumeComponentTests)
add_test(NAME PlutoGETerrainVolumeComponentTests COMMAND PlutoGETerrainVolumeComponentTests)

add_executable(PlutoGETerrainVolumeScriptApiTests TerrainVolumeScriptApiTests.cpp)
target_include_directories(PlutoGETerrainVolumeScriptApiTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/scripting/src)
pluto_link_engine(PlutoGETerrainVolumeScriptApiTests)
add_test(NAME PlutoGETerrainVolumeScriptApiTests COMMAND PlutoGETerrainVolumeScriptApiTests)

add_executable(PlutoGETerrainHeightDataTests TerrainHeightDataTests.cpp)
pluto_link_engine(PlutoGETerrainHeightDataTests)
add_test(NAME PlutoGETerrainHeightDataTests COMMAND PlutoGETerrainHeightDataTests)

add_executable(PlutoGETerrainEditingTests TerrainEditingTests.cpp)
pluto_link_engine(PlutoGETerrainEditingTests)
add_test(NAME PlutoGETerrainEditingTests COMMAND PlutoGETerrainEditingTests)

add_executable(PlutoGETerrainWorldTests TerrainWorldTests.cpp)
pluto_link_engine(PlutoGETerrainWorldTests)
add_test(NAME PlutoGETerrainWorldTests COMMAND PlutoGETerrainWorldTests)

add_executable(PlutoGEWaterBodyTests WaterBodyTests.cpp)
pluto_link_engine(PlutoGEWaterBodyTests)
add_test(NAME PlutoGEWaterBodyTests COMMAND PlutoGEWaterBodyTests)

add_executable(PlutoGEWaterEffectsTests WaterEffectsTests.cpp)
pluto_link_engine(PlutoGEWaterEffectsTests)
add_test(NAME PlutoGEWaterEffectsTests COMMAND PlutoGEWaterEffectsTests)

add_executable(PlutoGEProceduralTerrainTests ProceduralTerrainTests.cpp)
pluto_link_engine(PlutoGEProceduralTerrainTests)
add_test(NAME PlutoGEProceduralTerrainTests COMMAND PlutoGEProceduralTerrainTests)

add_executable(PlutoGEPhysicsSynchronizationTests PhysicsSynchronizationTests.cpp)
pluto_link_engine(PlutoGEPhysicsSynchronizationTests)
add_test(NAME PlutoGEPhysicsSynchronizationTests COMMAND PlutoGEPhysicsSynchronizationTests)

add_executable(PlutoGEMeshFractureTests MeshFractureTests.cpp)
pluto_link_engine(PlutoGEMeshFractureTests)
add_test(NAME PlutoGEMeshFractureTests COMMAND PlutoGEMeshFractureTests)

add_executable(PlutoGEShatterTests ShatterTests.cpp)
pluto_link_engine(PlutoGEShatterTests)
add_test(NAME PlutoGEShatterTests COMMAND PlutoGEShatterTests)

add_executable(PlutoGESurfacePlacementTests
    SurfacePlacementTests.cpp
    ../editor/ui/src/SurfacePlacement.cpp
    ../editor/ui/src/GroundPlacement.cpp)
target_include_directories(PlutoGESurfacePlacementTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGESurfacePlacementTests)
add_test(NAME PlutoGESurfacePlacementTests COMMAND PlutoGESurfacePlacementTests)

# Metadata persistence has no engine singleton, renderer, or importer dependency.
add_executable(PlutoGEAssetMetadataTests AssetMetadataTests.cpp
    ../engine/assets/src/AssetMetadata.cpp)
target_include_directories(PlutoGEAssetMetadataTests PRIVATE ../engine/assets/include)
target_compile_features(PlutoGEAssetMetadataTests PRIVATE cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(PlutoGEAssetMetadataTests PRIVATE Threads::Threads)
add_test(NAME PlutoGEAssetMetadataTests COMMAND PlutoGEAssetMetadataTests)

add_executable(PlutoGEAssetCatalogTests AssetCatalogTests.cpp
    ../engine/assets/src/AssetPathPolicy.cpp
    ../engine/assets/src/AssetReference.cpp
    ../engine/assets/src/AssetCatalogSerialization.cpp
    ../engine/assets/src/AssetCatalog.cpp)
target_include_directories(PlutoGEAssetCatalogTests PRIVATE ../engine/assets/include)
target_compile_features(PlutoGEAssetCatalogTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEAssetCatalogTests COMMAND PlutoGEAssetCatalogTests)

add_executable(PlutoGEModelImportServiceTests ModelImportServiceTests.cpp)
target_link_libraries(PlutoGEModelImportServiceTests PRIVATE PlutoGE::AssetImport)
pluto_link_engine(PlutoGEModelImportServiceTests)
add_test(NAME PlutoGEModelImportServiceTests COMMAND PlutoGEModelImportServiceTests)
add_executable(PlutoGEModelMaterialImportTests ModelMaterialImportTests.cpp)
target_link_libraries(PlutoGEModelMaterialImportTests PRIVATE PlutoGE::AssetImport)
pluto_link_engine(PlutoGEModelMaterialImportTests)
add_test(NAME PlutoGEModelMaterialImportTests COMMAND PlutoGEModelMaterialImportTests)
set_tests_properties(PlutoGEModelMaterialImportTests PROPERTIES ENVIRONMENT "PLUTOGE_DISABLE_MESH_DISK_CACHE=1")
add_executable(PlutoGEImportModel EXCLUDE_FROM_ALL ../tools/ImportModel.cpp)
target_link_libraries(PlutoGEImportModel PRIVATE PlutoGE::AssetImport)
pluto_link_engine(PlutoGEImportModel)

if(TARGET PlutoGETestOpenAL)
    add_dependencies(PlutoGEModelImportServiceTests PlutoGETestOpenAL)
    add_dependencies(PlutoGEImportModel PlutoGETestOpenAL)
endif()

add_executable(PlutoGEImportFileTransactionTests ImportFileTransactionTests.cpp
    ../engine/platform/src/FilesystemPaths.cpp
    ../engine/assets/src/ProjectAssetLock.cpp
    ../engine/asset_import/src/ImportFileTransaction.cpp
    ../engine/assets/src/AssetMetadata.cpp)
target_include_directories(PlutoGEImportFileTransactionTests PRIVATE
    ../engine/asset_import/include ../engine/assets/include ../engine/platform/include)
target_compile_features(PlutoGEImportFileTransactionTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEImportFileTransactionTests COMMAND PlutoGEImportFileTransactionTests)

add_executable(PlutoGEModelImportSettingsTests ModelImportSettingsTests.cpp
    ../engine/assets/src/ModelNodeCorrespondence.cpp
    ../engine/assets/src/ModelImportSettings.cpp
    ../engine/assets/src/AssetMetadata.cpp
    ../engine/assets/src/AssetReference.cpp)
target_include_directories(PlutoGEModelImportSettingsTests PRIVATE
    ../engine/assets/include ../engine/import/include)
target_link_libraries(PlutoGEModelImportSettingsTests PRIVATE PlutoGE::Content PlutoGE::glm)
target_compile_features(PlutoGEModelImportSettingsTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEModelImportSettingsTests COMMAND PlutoGEModelImportSettingsTests)

add_executable(PlutoGEArtifactCacheTests ArtifactCacheTests.cpp
    ../engine/assets/src/ArtifactGenerationLock.cpp
    ../engine/platform/src/FilesystemPaths.cpp
    ../engine/assets/src/ProjectAssetLock.cpp
    ../engine/asset_import/src/ArtifactCache.cpp
    ../engine/assets/src/AssetMetadata.cpp
    ../engine/platform/src/ContentDigest.cpp)
target_include_directories(PlutoGEArtifactCacheTests PRIVATE
    ../engine/asset_import/include ../engine/assets/include ../engine/platform/include)
target_compile_features(PlutoGEArtifactCacheTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEArtifactCacheTests COMMAND PlutoGEArtifactCacheTests)

add_executable(PlutoGEImportedModelHierarchyTests ImportedModelHierarchyTests.cpp
    ../engine/import/src/ImportedModelHierarchy.cpp)
target_include_directories(PlutoGEImportedModelHierarchyTests PRIVATE ../engine/import/include)
target_link_libraries(PlutoGEImportedModelHierarchyTests PRIVATE PlutoGE::glm)
target_compile_features(PlutoGEImportedModelHierarchyTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEImportedModelHierarchyTests COMMAND PlutoGEImportedModelHierarchyTests)

# Build the asset-pipeline verification graph once, sharing engine dependencies.
add_custom_target(PlutoGEAssetPipelineChecks DEPENDS
    PlutoGEFbxImportTests PlutoGESkinningCpuTests PlutoGEImportedModelHierarchyTests
    PlutoGEImportedAssetLifetimeTests PlutoGELargeMeshOptimizationTests
    PlutoGEAssetReferencesTests PlutoGEProjectValidationTests PlutoGEArtifactCacheTests
    PlutoGEModelImportSettingsTests PlutoGEModelMaterialImportTests PlutoGEImportFileTransactionTests
    PlutoGEModelImportServiceTests PlutoGEImportModel PlutoGEAssetCatalogTests
    PlutoGEAssetMetadataTests PlutoGEAssetReferenceCookingTests PlutoGEModelAssetTests
    PlutoGEMaterialReloadTests PlutoGEPrefabMeshExporterTests PlutoGEPrefabVariantTests)
if(TARGET PlutoGEEditor)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEEditor)
endif()
if(TARGET PlutoGEAssetReferencePickerTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEAssetReferencePickerTests)
endif()
if(TARGET PlutoGESurfacePlacementTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGESurfacePlacementTests)
endif()

add_executable(PlutoGEAffineTransformTests AffineTransformTests.cpp ../engine/scene/src/AffineTransform.cpp)
target_include_directories(PlutoGEAffineTransformTests PRIVATE ../engine/scene/include ../engine/assets/include)
target_link_libraries(PlutoGEAffineTransformTests PRIVATE PlutoGE::Math)
target_compile_features(PlutoGEAffineTransformTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEAffineTransformTests COMMAND PlutoGEAffineTransformTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEAffineTransformTests PlutoGESceneHistoryTests PlutoGESceneStreamingTests)

add_executable(PlutoGEModelHierarchyViewTests ModelHierarchyViewTests.cpp ../editor/ui/src/ModelHierarchyView.cpp)
target_include_directories(PlutoGEModelHierarchyViewTests PRIVATE ../editor/ui/include)
pluto_link_engine(PlutoGEModelHierarchyViewTests)
add_test(NAME PlutoGEModelHierarchyViewTests COMMAND PlutoGEModelHierarchyViewTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelHierarchyViewTests)

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEContentBrowserTests ContentBrowserTests.cpp)
    target_link_libraries(PlutoGEContentBrowserTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEContentBrowserTests)
    add_test(NAME PlutoGEContentBrowserTests COMMAND PlutoGEContentBrowserTests)
endif()

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGESceneHierarchyTests SceneHierarchyTests.cpp)
    target_link_libraries(PlutoGESceneHierarchyTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGESceneHierarchyTests)
    add_test(NAME PlutoGESceneHierarchyTests COMMAND PlutoGESceneHierarchyTests)

    add_executable(PlutoGENativeUIEditorTests NativeUIEditorTests.cpp)
    target_link_libraries(PlutoGENativeUIEditorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGENativeUIEditorTests)
    add_test(NAME PlutoGENativeUIEditorTests COMMAND PlutoGENativeUIEditorTests)
endif()

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEModelHierarchyInspectorTests ModelHierarchyInspectorTests.cpp)
    target_link_libraries(PlutoGEModelHierarchyInspectorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEModelHierarchyInspectorTests)
    add_test(NAME PlutoGEModelHierarchyInspectorTests COMMAND PlutoGEModelHierarchyInspectorTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelHierarchyInspectorTests)
endif()

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEStaticModelHierarchyPlacementTests StaticModelHierarchyPlacementTests.cpp)
    target_link_libraries(PlutoGEStaticModelHierarchyPlacementTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEStaticModelHierarchyPlacementTests)
    add_test(NAME PlutoGEStaticModelHierarchyPlacementTests COMMAND PlutoGEStaticModelHierarchyPlacementTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEStaticModelHierarchyPlacementTests)
    add_executable(PlutoGELinkedModelScenePersistenceTests LinkedModelScenePersistenceTests.cpp)
    target_include_directories(PlutoGELinkedModelScenePersistenceTests PRIVATE ../editor/ui/include)
    target_link_libraries(PlutoGELinkedModelScenePersistenceTests PRIVATE PlutoGE::AssetImport)
    pluto_link_engine(PlutoGELinkedModelScenePersistenceTests)
    add_test(NAME PlutoGELinkedModelScenePersistenceTests COMMAND PlutoGELinkedModelScenePersistenceTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGELinkedModelScenePersistenceTests)
endif()

if(TARGET PlutoGEEditorUI)
    add_executable(PlutoGEModelImportDependenciesInspectorTests ModelImportDependenciesInspectorTests.cpp)
    target_link_libraries(PlutoGEModelImportDependenciesInspectorTests PRIVATE PlutoGE::EditorUI)
    pluto_link_engine(PlutoGEModelImportDependenciesInspectorTests)
    add_test(NAME PlutoGEModelImportDependenciesInspectorTests COMMAND PlutoGEModelImportDependenciesInspectorTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelImportDependenciesInspectorTests)
endif()

# Migration preparation is CPU-only and must remain usable by headless tools.
add_executable(PlutoGEAssetMigrationSerializationTests
    AssetMigrationSerializationTests.cpp
    ../engine/assets/src/AssetMigrationSerialization.cpp
    ../engine/assets/src/AssetReference.cpp
    ../engine/assets/src/AssetReferences.cpp
    ../engine/platform/src/ContentDigest.cpp)
target_include_directories(PlutoGEAssetMigrationSerializationTests PRIVATE
    ../engine/assets/include ../engine/platform/include ../engine/render/include)
target_link_libraries(PlutoGEAssetMigrationSerializationTests PRIVATE glm::glm)
add_test(NAME PlutoGEAssetMigrationSerializationTests COMMAND PlutoGEAssetMigrationSerializationTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEAssetMigrationSerializationTests)

add_executable(PlutoGEModelInstanceReconciliationTests ModelInstanceReconciliationTests.cpp
    ../engine/assets/src/ModelInstanceReconciliation.cpp
    ../engine/assets/src/AssetReference.cpp ../engine/assets/src/AssetReferences.cpp)
target_include_directories(PlutoGEModelInstanceReconciliationTests PRIVATE
    ../engine/assets/include ../engine/import/include ../engine/platform/include ../engine/render/include)
target_link_libraries(PlutoGEModelInstanceReconciliationTests PRIVATE PlutoGE::glm)
target_compile_features(PlutoGEModelInstanceReconciliationTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEModelInstanceReconciliationTests COMMAND PlutoGEModelInstanceReconciliationTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelInstanceReconciliationTests)

add_executable(PlutoGEModelInstanceStateTests ModelInstanceStateTests.cpp
    ../engine/assets/src/SceneModelInstanceRecord.cpp
    ../engine/assets/src/ModelInstanceState.cpp ../engine/assets/src/ModelInstanceReconciliation.cpp
    ../engine/assets/src/AssetReference.cpp ../engine/assets/src/AssetReferences.cpp)
target_include_directories(PlutoGEModelInstanceStateTests PRIVATE
    ../engine/assets/include ../engine/import/include ../engine/platform/include ../engine/render/include)
target_link_libraries(PlutoGEModelInstanceStateTests PRIVATE PlutoGE::glm)
target_compile_features(PlutoGEModelInstanceStateTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEModelInstanceStateTests COMMAND PlutoGEModelInstanceStateTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelInstanceStateTests)

add_executable(PlutoGEArtifactGenerationLockTests ArtifactGenerationLockTests.cpp
    ../engine/assets/src/ArtifactGenerationLock.cpp
    ../engine/platform/src/ContentDigest.cpp ../engine/platform/src/FilesystemPaths.cpp)
target_include_directories(PlutoGEArtifactGenerationLockTests PRIVATE ../engine/assets/include ../engine/platform/include)
target_compile_features(PlutoGEArtifactGenerationLockTests PRIVATE cxx_std_20)
add_test(NAME PlutoGEArtifactGenerationLockTests COMMAND PlutoGEArtifactGenerationLockTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEArtifactGenerationLockTests)

add_executable(PlutoGEArtifactCollectionTests ArtifactCollectionTests.cpp)
target_link_libraries(PlutoGEArtifactCollectionTests PRIVATE PlutoGEAssetImport)
pluto_link_engine(PlutoGEArtifactCollectionTests)
add_test(NAME PlutoGEArtifactCollectionTests COMMAND PlutoGEArtifactCollectionTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEArtifactCollectionTests)

# Structural scene references share bounded CPU codecs with headless scans.
function(pluto_add_model_reference_codecs target)
    get_target_property(existing_sources ${target} SOURCES)
    foreach(codec ModelInstanceState ModelInstanceReconciliation SceneModelInstanceRecord)
        set(codec_source "../engine/assets/src/${codec}.cpp")
        list(FIND existing_sources "${codec_source}" codec_index)
        if(codec_index EQUAL -1)
            target_sources(${target} PRIVATE "${codec_source}")
        endif()
    endforeach()
    target_include_directories(${target} PRIVATE ../engine/import/include ../engine/platform/include ../engine/render/include)
    target_link_libraries(${target} PRIVATE PlutoGE::Math)
endfunction()
foreach(target PlutoGEAssetReferencesTests PlutoGEProjectValidationTests PlutoGEAssetMigrationSerializationTests PlutoGEModelInstanceReconciliationTests PlutoGEModelInstanceStateTests)
    pluto_add_model_reference_codecs(${target})
endforeach()

if(TARGET PlutoGEAssetImport)
    add_executable(PlutoGEModelInstanceSceneReconciliationTests ModelInstanceSceneReconciliationTests.cpp ../editor/ui/src/ModelInstanceRefresh.cpp)
    target_include_directories(PlutoGEModelInstanceSceneReconciliationTests PRIVATE ../editor/ui/include)
    target_link_libraries(PlutoGEModelInstanceSceneReconciliationTests PRIVATE PlutoGE::AssetImport)
    pluto_link_engine(PlutoGEModelInstanceSceneReconciliationTests)
    add_test(NAME PlutoGEModelInstanceSceneReconciliationTests COMMAND PlutoGEModelInstanceSceneReconciliationTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEModelInstanceSceneReconciliationTests)
endif()

if(TARGET PlutoGECore)
    add_executable(PlutoGETextureResidencyTests TextureResidencyTests.cpp)
    pluto_link_engine(PlutoGETextureResidencyTests)
    add_test(NAME PlutoGETextureResidencyTests COMMAND PlutoGETextureResidencyTests)
    add_executable(PlutoGEShaderGraphPrecompileTests ShaderGraphPrecompileTests.cpp)
    pluto_link_engine(PlutoGEShaderGraphPrecompileTests)
    target_compile_definitions(PlutoGEShaderGraphPrecompileTests PRIVATE PLUTO_RHI_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
    add_test(NAME PlutoGEShaderGraphPrecompileTests COMMAND PlutoGEShaderGraphPrecompileTests)

    add_executable(PlutoGEPackagedMeshTests PackagedMeshTests.cpp)
    pluto_link_engine(PlutoGEPackagedMeshTests)
    add_test(NAME PlutoGEPackagedMeshTests COMMAND PlutoGEPackagedMeshTests)

    add_executable(PlutoGEExportPolicyTests ExportPolicyTests.cpp)
    pluto_link_engine(PlutoGEExportPolicyTests)
    add_test(NAME PlutoGEExportPolicyTests COMMAND PlutoGEExportPolicyTests)

    add_executable(PlutoGELoadTimeTests LoadTimeTests.cpp)
    pluto_link_engine(PlutoGELoadTimeTests)
    target_include_directories(PlutoGELoadTimeTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
    add_test(NAME PlutoGELoadTimeTests COMMAND PlutoGELoadTimeTests)
    add_executable(PlutoGETextureRefreshTests TextureRefreshTests.cpp)
    pluto_link_engine(PlutoGETextureRefreshTests)
    add_test(NAME PlutoGETextureRefreshTests COMMAND PlutoGETextureRefreshTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGETextureRefreshTests)
endif()

if(TARGET PlutoGEVulkanRhiTests)
    add_test(NAME PlutoGESourceTextureRefreshVulkanTests COMMAND PlutoGEVulkanRhiTests --source-texture-refresh)
    add_test(NAME PlutoGEVulkanTextureStreamingTests COMMAND PlutoGEVulkanRhiTests --texture-streaming)
    add_test(NAME PlutoGEMeshReplacementVulkanTests COMMAND PlutoGEVulkanRhiTests --mesh-replacement)
endif()

add_executable(PlutoGEManagedAssetFieldMetadataTests ManagedAssetFieldMetadataTests.cpp)
target_include_directories(PlutoGEManagedAssetFieldMetadataTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../engine/assets/include)
add_test(NAME PlutoGEManagedAssetFieldMetadataTests COMMAND PlutoGEManagedAssetFieldMetadataTests)
add_dependencies(PlutoGEAssetPipelineChecks PlutoGEManagedAssetFieldMetadataTests)

add_executable(PlutoGEListEditorTests ListEditorTests.cpp)
target_include_directories(PlutoGEListEditorTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../editor/ui/include)
add_test(NAME PlutoGEListEditorTests COMMAND PlutoGEListEditorTests)

if (PLUTOGE_TEST_DOTNET)
    set(PLUTO_ASSET_REFERENCE_PROBE_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ManagedAssetReferenceProbe")
    add_custom_command(OUTPUT "${PLUTO_ASSET_REFERENCE_PROBE_OUTPUT}/PlutoGE.AssetReferenceProbe.dll"
        COMMAND "${PLUTOGE_TEST_DOTNET}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.AssetReferenceProbe/PlutoGE.AssetReferenceProbe.csproj"
            --configuration Release --output "${PLUTO_ASSET_REFERENCE_PROBE_OUTPUT}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.AssetReferenceProbe/PlutoGE.AssetReferenceProbe.csproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.AssetReferenceProbe/Probe.cs" PlutoGEScriptCore
        VERBATIM)
    add_custom_target(PlutoGEManagedAssetReferenceProbe DEPENDS "${PLUTO_ASSET_REFERENCE_PROBE_OUTPUT}/PlutoGE.AssetReferenceProbe.dll")
    add_executable(PlutoGEManagedAssetReferenceTests ManagedAssetReferenceTests.cpp)
    target_compile_definitions(PlutoGEManagedAssetReferenceTests PRIVATE
        PLUTOGE_ASSET_REFERENCE_PROBE_ASSEMBLY="${PLUTO_ASSET_REFERENCE_PROBE_OUTPUT}/PlutoGE.AssetReferenceProbe.dll")
    pluto_link_engine(PlutoGEManagedAssetReferenceTests)
    add_dependencies(PlutoGEManagedAssetReferenceTests PlutoGEManagedAssetReferenceProbe)
    if (TARGET PlutoGETestOpenAL)
        add_dependencies(PlutoGEManagedAssetReferenceTests PlutoGETestOpenAL)
    endif()
    add_test(NAME PlutoGEManagedAssetReferenceTests COMMAND PlutoGEManagedAssetReferenceTests)
    add_dependencies(PlutoGEAssetPipelineChecks PlutoGEManagedAssetReferenceTests)

    set(PLUTO_NATIVE_UI_PROBE_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/NativeUIProbe")
    add_custom_command(OUTPUT "${PLUTO_NATIVE_UI_PROBE_OUTPUT}/PlutoGE.NativeUIProbe.dll"
        COMMAND "${PLUTOGE_TEST_DOTNET}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.NativeUIProbe/PlutoGE.NativeUIProbe.csproj"
            --configuration Release --output "${PLUTO_NATIVE_UI_PROBE_OUTPUT}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.NativeUIProbe/PlutoGE.NativeUIProbe.csproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.NativeUIProbe/Probe.cs" PlutoGEScriptCore
        VERBATIM)
    add_custom_target(PlutoGENativeUIProbe DEPENDS "${PLUTO_NATIVE_UI_PROBE_OUTPUT}/PlutoGE.NativeUIProbe.dll")
    add_executable(PlutoGENativeUIScriptingTests NativeUIScriptingTests.cpp)
    target_compile_definitions(PlutoGENativeUIScriptingTests PRIVATE
        PLUTOGE_NATIVE_UI_PROBE_ASSEMBLY="${PLUTO_NATIVE_UI_PROBE_OUTPUT}/PlutoGE.NativeUIProbe.dll")
    pluto_link_engine(PlutoGENativeUIScriptingTests)
    add_dependencies(PlutoGENativeUIScriptingTests PlutoGENativeUIProbe)
    if (TARGET PlutoGETestOpenAL)
        add_dependencies(PlutoGENativeUIScriptingTests PlutoGETestOpenAL)
    endif()
    add_test(NAME PlutoGENativeUIScriptingTests COMMAND PlutoGENativeUIScriptingTests)

    add_executable(PlutoGEProjectFileTests ProjectFileTests.cpp)
    pluto_link_engine(PlutoGEProjectFileTests)
    add_test(NAME PlutoGEProjectFileTests COMMAND PlutoGEProjectFileTests)

    # ScriptBehaviour lifecycle (errors, start order, timing, enable state) against a real managed assembly.
    set(PLUTO_BEHAVIOUR_PROBE_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ScriptBehaviourProbe")
    add_custom_command(OUTPUT "${PLUTO_BEHAVIOUR_PROBE_OUTPUT}/PlutoGE.ScriptBehaviourProbe.dll"
        COMMAND "${PLUTOGE_TEST_DOTNET}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.ScriptBehaviourProbe/PlutoGE.ScriptBehaviourProbe.csproj"
            --configuration Release --output "${PLUTO_BEHAVIOUR_PROBE_OUTPUT}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.ScriptBehaviourProbe/PlutoGE.ScriptBehaviourProbe.csproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.ScriptBehaviourProbe/Probe.cs" PlutoGEScriptCore
        VERBATIM)
    add_custom_target(PlutoGEScriptBehaviourProbe DEPENDS "${PLUTO_BEHAVIOUR_PROBE_OUTPUT}/PlutoGE.ScriptBehaviourProbe.dll")
    add_executable(PlutoGEScriptBehaviourTests ScriptBehaviourTests.cpp)
    target_compile_definitions(PlutoGEScriptBehaviourTests PRIVATE
        PLUTOGE_SCRIPT_BEHAVIOUR_PROBE_ASSEMBLY="${PLUTO_BEHAVIOUR_PROBE_OUTPUT}/PlutoGE.ScriptBehaviourProbe.dll")
    pluto_link_engine(PlutoGEScriptBehaviourTests)
    add_dependencies(PlutoGEScriptBehaviourTests PlutoGEScriptBehaviourProbe)
    if (TARGET PlutoGETestOpenAL)
        add_dependencies(PlutoGEScriptBehaviourTests PlutoGETestOpenAL)
    endif()
    add_test(NAME PlutoGEScriptBehaviourTests COMMAND PlutoGEScriptBehaviourTests)

    set(PLUTO_WEATHER_PROBE_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/WeatherProbe")
    add_custom_command(OUTPUT "${PLUTO_WEATHER_PROBE_OUTPUT}/PlutoGE.WeatherProbe.dll"
        COMMAND "${PLUTOGE_TEST_DOTNET}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.WeatherProbe/PlutoGE.WeatherProbe.csproj"
            --configuration Release --output "${PLUTO_WEATHER_PROBE_OUTPUT}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.WeatherProbe/PlutoGE.WeatherProbe.csproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.WeatherProbe/Probe.cs" PlutoGEScriptCore
        VERBATIM)
    add_custom_target(PlutoGEWeatherProbe DEPENDS "${PLUTO_WEATHER_PROBE_OUTPUT}/PlutoGE.WeatherProbe.dll")
    add_executable(PlutoGECloudScriptingTests CloudScriptingTests.cpp)
    target_compile_definitions(PlutoGECloudScriptingTests PRIVATE
        PLUTOGE_WEATHER_PROBE_ASSEMBLY="${PLUTO_WEATHER_PROBE_OUTPUT}/PlutoGE.WeatherProbe.dll")
    pluto_link_engine(PlutoGECloudScriptingTests)
    add_dependencies(PlutoGECloudScriptingTests PlutoGEWeatherProbe)
    if (TARGET PlutoGETestOpenAL)
        add_dependencies(PlutoGECloudScriptingTests PlutoGETestOpenAL)
    endif()
    add_test(NAME PlutoGECloudScriptingTests COMMAND PlutoGECloudScriptingTests)

    # Fracture.Shatter and ColliderShape.ConvexHull across the managed bridge.
    set(PLUTO_FRACTURE_PROBE_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/FractureProbe")
    add_custom_command(OUTPUT "${PLUTO_FRACTURE_PROBE_OUTPUT}/PlutoGE.FractureProbe.dll"
        COMMAND "${PLUTOGE_TEST_DOTNET}" build
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.FractureProbe/PlutoGE.FractureProbe.csproj"
            --configuration Release --output "${PLUTO_FRACTURE_PROBE_OUTPUT}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.FractureProbe/PlutoGE.FractureProbe.csproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/managed/PlutoGE.FractureProbe/Probe.cs" PlutoGEScriptCore
        VERBATIM)
    add_custom_target(PlutoGEFractureProbe DEPENDS "${PLUTO_FRACTURE_PROBE_OUTPUT}/PlutoGE.FractureProbe.dll")
    add_executable(PlutoGEFractureScriptingTests FractureScriptingTests.cpp)
    target_compile_definitions(PlutoGEFractureScriptingTests PRIVATE
        PLUTOGE_FRACTURE_PROBE_ASSEMBLY="${PLUTO_FRACTURE_PROBE_OUTPUT}/PlutoGE.FractureProbe.dll")
    pluto_link_engine(PlutoGEFractureScriptingTests)
    add_dependencies(PlutoGEFractureScriptingTests PlutoGEFractureProbe)
    if (TARGET PlutoGETestOpenAL)
        add_dependencies(PlutoGEFractureScriptingTests PlutoGETestOpenAL)
    endif()
    add_test(NAME PlutoGEFractureScriptingTests COMMAND PlutoGEFractureScriptingTests)
endif()

add_executable(PlutoGEHeadlessServerTests HeadlessServerTests.cpp)
pluto_link_engine(PlutoGEHeadlessServerTests)
add_test(NAME PlutoGEHeadlessServerTests COMMAND PlutoGEHeadlessServerTests)

add_test(NAME PlutoGEVulkanSsaoTests COMMAND PlutoGEVulkanRhiTests --ssao-only)
add_test(NAME PlutoGEVulkanSsgiTests COMMAND PlutoGEVulkanRhiTests --ssgi-only)
add_test(NAME PlutoGEVulkanDdgiTests COMMAND PlutoGEVulkanRhiTests --ddgi-only)
add_test(NAME PlutoGEVulkanRayTracedSceneTests COMMAND PlutoGEVulkanRhiTests --ray-traced-scene)
add_test(NAME PlutoGEVulkanRayTracedReflectionTests COMMAND PlutoGEVulkanRhiTests --ray-traced-reflections)
add_test(NAME PlutoGEVulkanRealtimeCaptureTests COMMAND PlutoGEVulkanRhiTests --realtime-captures)
add_test(NAME PlutoGEVulkanDdgiCloudBounceTests COMMAND PlutoGEVulkanRhiTests --ddgi-cloud-bounce)
add_test(NAME PlutoGEVulkanDdgiMovingCameraTests COMMAND PlutoGEVulkanRhiTests --ddgi-moving-camera)
add_test(NAME PlutoGEVulkanTracedShadowTests COMMAND PlutoGEVulkanRhiTests --traced-shadows)

add_executable(PlutoGELightVisibilityTests LightVisibilityTests.cpp)
target_include_directories(PlutoGELightVisibilityTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGELightVisibilityTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGELightVisibilityTests COMMAND PlutoGELightVisibilityTests)

add_executable(PlutoGELightProfileTests LightProfileTests.cpp)
target_include_directories(PlutoGELightProfileTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGELightProfileTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGELightProfileTests COMMAND PlutoGELightProfileTests)

add_executable(PlutoGERayTracedSurfaceTests RayTracedSurfaceTests.cpp)
target_include_directories(PlutoGERayTracedSurfaceTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGERayTracedSurfaceTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGERayTracedSurfaceTests COMMAND PlutoGERayTracedSurfaceTests)

add_executable(PlutoGESurfaceCacheTests SurfaceCacheTests.cpp)
target_include_directories(PlutoGESurfaceCacheTests PRIVATE ${CMAKE_SOURCE_DIR}/engine/render/src)
target_link_libraries(PlutoGESurfaceCacheTests PRIVATE PlutoGE::Render)
add_test(NAME PlutoGESurfaceCacheTests COMMAND PlutoGESurfaceCacheTests)

add_executable(PlutoGEGraphicsQualityProjectTests GraphicsQualityProjectTests.cpp)
pluto_link_engine(PlutoGEGraphicsQualityProjectTests)
add_test(NAME PlutoGEGraphicsQualityProjectTests COMMAND PlutoGEGraphicsQualityProjectTests)

# Surface shader SPIR-V stays within its budget: each byte is driver compile time on a cold start (ShaderSizeBudgets.cmake).
if (PLUTO_SLANGC_EXECUTABLE)
    add_test(NAME PlutoGEShaderSizeBudgets
             COMMAND ${CMAKE_COMMAND} "-DSHADER_DIR=${CMAKE_BINARY_DIR}/engine/render/shaders"
                     "-DBUDGETS=${CMAKE_SOURCE_DIR}/engine/render/shaders/ShaderSizeBudgets.txt"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/ShaderSizeBudgets.cmake")
endif()

# CI labels (.github/workflows/ci.yml, docs/dev/ci.md).
# "gpu": needs a Vulkan device. They fail without one (measured 2026-12-07 with VK_DRIVER_FILES pointing nowhere), so
# the hosted runner skips them and the self-hosted GPU runner runs them. Tests that find no device and return 77 are
# reported as skipped and need no label. Label new device tests here.
set(PLUTO_GPU_TESTS
    PlutoGEEngineGraphicsApiTests PlutoGEVulkanBootstrapTests PlutoGEVulkanRhiTests
    PlutoGEVulkanFoliageTransmissionTests PlutoGEVulkanOpaqueShadowBatchingTests PlutoGEVulkanCloudTransformTests
    PlutoGEVulkanCompressedTextureTests PlutoGEVulkanRenderScaleTests PlutoGEVulkanDeferredLocalLightTests
    PlutoGEVulkanDeferredCaptureTests PlutoGEVulkanPrepassedCoverageTests PlutoGEVulkanTransparencyTests
    PlutoGEVulkanTerrainLayerTests PlutoGEVulkanIblTests PlutoGEVulkanOcclusionTests PlutoGEVulkanScreenOutlineTests
    PlutoGEVulkanSceneOutlineRenderingTests PlutoGEVulkanGeometryDiagnosticTests PlutoGEVulkanFogTests
    PlutoGEVulkanFogMediaRenderTests PlutoGEVulkanDistantShadowRenderTests PlutoGEVulkanFogAmbientVolumeTests
    PlutoGEVulkanFogSkyOcclusionTests
    PlutoGEVulkanSkyQuadratureTests PlutoGEVulkanCloudShadowTests PlutoGEVulkanCloudTemporalTests
    PlutoGEVulkanInstanceLodTests PlutoGEVulkanSurfaceWetnessTests PlutoGEVulkanFoliageWindTests
    PlutoGEVulkanDetailGrassTests PlutoGEVulkanImpostorTests PlutoGEVulkanGpuInstanceCullingTests
    PlutoGEVulkanGpuInstanceBatchingTests PlutoGEVulkanNightSkyTests PlutoGEVulkanRenderOptimizationTests
    PlutoGEVulkanSkinningTests PlutoGEOrthographicUpscalerTests PlutoGEVulkanFsr2Tests PlutoGEVulkanFsr3Tests PlutoGEVulkanSsrTests
    PlutoGEVulkanVsmOnlyTests PlutoGEVulkanContactHardeningShadowTests PlutoGEVulkanLightProfileTests PlutoGEVulkanVsmMembershipTests PlutoGEVulkanVsmReceiverReuseTests
    PlutoGEVulkanVsmStaticLayerTests PlutoGEVulkanDisabledEffectTests PlutoGEVulkanVctPublicationTests PlutoGEVulkanDdgiReflectionTraceTests PlutoGEVulkanDdgiViewIndependenceTests
    PlutoGEVulkanVsmPerformanceTests PlutoGEVctRemovedCharacterTests
    PlutoGEVulkanPresentationTests PlutoGEVulkanNativeUIRender PlutoGEVulkanParticlePointTests
    PlutoGEVulkanParticleScatteringTests PlutoGEVulkanDecalTests PlutoGEVulkanAutoExposureTests PlutoGEVulkanAtmosphereTests PlutoGEVulkanHdrOutputTests PlutoGEVulkanShadowFaceCullingTests PlutoGEVulkanShadowPositionStreamTests PlutoGEVulkanPostPassFusionTests PlutoGEVulkanComputeTaaTests PlutoGEVulkanSeeThroughTests
    PlutoGEVulkanPreparedNormalMipsTests PlutoGEVulkanTemporalMotionTests PlutoGEVulkanPreparationCacheTests
    PlutoGEVulkanEditorFoliageTests PlutoGEVulkanCameraStackTests PlutoGEVulkanRenderTextureTests
    PlutoGEVulkanBufferUploadTests PlutoGEVulkanGpuSkinningTests PlutoGEVulkanOpaqueBatchingTests
    PlutoGEVulkanUiAntialiasing PlutoGEVulkanUiRenderTexture PlutoGEAuthoringIntegrationTests
    PlutoGEEditorVulkanTextureTests PlutoGEVulkanOceanTests PlutoGEVulkanOutlineTests PlutoGEVulkanShaderGraphTests
    PlutoGERmlDocumentPreviewVulkanTests PlutoGEVulkanUiInterfaceScale PlutoGEVulkanIblCaptureTests
    PlutoGEVulkanCameraUiVisibility PlutoGESourceTextureRefreshVulkanTests PlutoGEVulkanTextureStreamingTests PlutoGEMeshReplacementVulkanTests
    PlutoGEVulkanSsaoTests PlutoGEVulkanSsgiTests PlutoGEVulkanRayTracedSceneTests PlutoGEVulkanTracedShadowTests
    PlutoGEVulkanDdgiCloudBounceTests
    PlutoGEVulkanDdgiMovingCameraTests
    PlutoGEVulkanDdgiSurfaceCacheLeakTests
    PlutoGEVulkanGpuLightmapBakeTests
)
# "known-failure": failing on main's development branch before CI existed (docs/dev/ci.md says why). The hosted runner
# skips them so CI reports new failures; remove a test from this list when it is fixed.
# Empty since 2026-12-07: every test passed.
set(PLUTO_KNOWN_FAILING_TESTS)
foreach(pluto_test IN LISTS PLUTO_GPU_TESTS)
    if (TEST ${pluto_test})
        set_property(TEST ${pluto_test} APPEND PROPERTY LABELS gpu)
    endif()
endforeach()
foreach(pluto_test IN LISTS PLUTO_KNOWN_FAILING_TESTS)
    if (TEST ${pluto_test})
        set_property(TEST ${pluto_test} APPEND PROPERTY LABELS known-failure)
    endif()
endforeach()
