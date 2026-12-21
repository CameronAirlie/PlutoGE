add_library(PlutoGEScene
    src/Timeline.cpp
    src/TimelineBindings.cpp
    src/SceneStreaming.cpp
    src/RoadPlacement.cpp
    src/RoadJunction.cpp
    src/components/SequencerComponent.cpp
    src/AffineTransform.cpp
    src/ComponentRegistry.cpp
    src/BuiltinComponentTypes.cpp
    src/Entity.cpp
    src/FoliageProxies.cpp
    src/FoliageQueries.cpp
    src/FoliageTypeAsset.cpp
    src/Prefab.cpp
    src/PrefabMeshExporter.cpp
    src/StaticModelHierarchy.cpp
    src/ModelInstance.cpp
    src/ModelInstanceReconciliation.cpp
    src/ModelInstanceUnpacking.cpp
    src/AssetReconciliation.cpp
    src/Scene.cpp
    src/BulletCollisionShapes.cpp
    src/AnimationPoseBatch.cpp
    src/TerrainHeightData.cpp
    src/procedural/ProceduralNoise.cpp
    src/procedural/TerrainRules.cpp
    src/procedural/ProceduralInputs.cpp
    src/procedural/ProceduralTerrainDefinition.cpp
    src/procedural/ProceduralGeneration.cpp
    src/procedural/SettlementLayout.cpp
    src/procedural/MeshFracture.cpp
    src/volume/VolumeGrid.cpp
    src/volume/VolumeChunk.cpp
    src/volume/VolumeDensitySource.cpp
    src/volume/VolumeShape.cpp
    src/volume/TerrainVolume.cpp
    src/volume/VolumeFile.cpp
    src/volume/DualMesher.cpp
    src/volume/TerrainVolumeCoupling.cpp
    src/volume/VolumeMeshQueue.cpp
    src/volume/VolumeMeshMaterials.cpp
    src/volume/VolumeEditArchive.cpp
    src/volume/CaveDensity.cpp
    src/volume/VolumeFarProxy.cpp
    src/components/TerrainVolumeComponent.cpp
    src/components/VolumeStampComponent.cpp
    src/Shatter.cpp
    src/components/ProceduralTerrainComponent.cpp
    src/components/SettlementComponent.cpp
    src/components/TerrainWorldHeights.cpp
    src/WaterBodies.cpp
    src/water/WaterSurfaceSnapshot.cpp
    src/water/WaterHabitat.cpp
    src/water/WaterRipples.cpp
    src/water/WaterInteraction.cpp
    src/water/WaterEffectsProfile.cpp
    src/water/WaterResponders.cpp
    src/water/WaterSystem.cpp
    src/components/WaterEffectsComponent.cpp
    src/components/WaterInteractorComponent.cpp
    src/components/RiverComponent.cpp
    src/TerrainWorldGrid.cpp
    src/TerrainEditSurface.cpp
    src/TerrainTileSource.cpp
    src/TerrainVolumeEditing.cpp
    src/TerrainDebris.cpp
    src/components/TerrainWorldComponent.cpp
    src/components/TerrainWorldOverviewBake.cpp
    src/TerrainHoleMask.cpp
    src/TerrainLayerStack.cpp
    src/TerrainWeightMap.cpp
    src/RagdollJoints.cpp
    src/RagdollProfile.cpp
    src/SceneBaker.cpp
    src/bake/BakeKernel.cpp
    src/bake/GpuBakeScene.cpp
    src/lightmap/LightmapFile.cpp
    src/AdaptiveProbeVolume.cpp
    src/lightmap/LightProfileFile.cpp
    src/lightmap/LightmapBake.cpp
    src/components/BakedLightingComponent.cpp
    src/MapBake.cpp
    src/SceneSerializer.cpp
    src/UISystem.cpp
    src/NavigationSystem.cpp
    src/components/AnimationComponent.cpp
    src/components/AudioEnvironmentVolumeComponent.cpp
    src/components/ActiveRagdollComponent.cpp
    src/components/RagdollTuningComponent.cpp
    src/components/ClothComponent.cpp
    src/components/MeshComponent.cpp
    src/components/NavAgentComponent.cpp
    src/components/NavigationMeshComponent.cpp
    src/components/OceanComponent.cpp
    src/components/SkeletonAttachmentComponent.cpp
    src/components/WearableComponent.cpp
    src/components/OutfitComponent.cpp
    src/WearablePrefab.cpp
    src/components/CameraRigComponent.cpp
    src/components/IKComponent.cpp
    src/components/CameraComponent.cpp
    src/CameraStack.cpp
    src/CameraTagFilter.cpp
    src/components/ColliderComponent.cpp
    src/components/DecalComponent.cpp
    src/components/FoliageComponent.cpp
    src/components/DetailGrassComponent.cpp
    src/components/FoliageProxyComponent.cpp
    src/components/IblCaptureComponent.cpp
    src/components/AmbientLightVolumeComponent.cpp
    src/components/AdaptiveProbeVolumeComponent.cpp
    src/components/LightComponent.cpp
    src/components/PhysicalSkyComponent.cpp
    src/components/ParticleSystemComponent.cpp
    src/components/RigidbodyComponent.cpp
    src/components/ScriptComponent.cpp
    src/components/SoundEmitterComponent.cpp
    src/components/SoundListenerComponent.cpp
    src/components/SplineComponent.cpp
    src/components/TerrainComponent.cpp
    src/components/UIComponent.cpp
    src/components/UIComponentPainting.cpp
    src/components/UIComponentTypes.cpp
    src/components/UILayoutComponents.cpp
    src/components/UIShapeComponent.cpp
    src/components/UIToggleComponent.cpp
    src/components/UISliderComponent.cpp
    src/components/UIScrollViewComponent.cpp
    src/components/UIInputFieldComponent.cpp
    src/components/UIDropdownComponent.cpp
    src/components/UIDragDropComponents.cpp
    src/components/UIStyleComponents.cpp
    src/ui/UITheme.cpp
    src/ui/UIThemeFormat.cpp
    src/ui/UIThemeResolver.cpp
    src/ui/UIThemeAssets.cpp
    src/ui/UIStyleCatalog.cpp
    src/ui/UIEngineServices.cpp
    src/ui/UIInputMapper.cpp
    src/ui/UISelectable.cpp
    src/ui/UILayoutAdapter.cpp
    src/components/VolumetricCloudComponent.cpp
    src/components/WindComponent.cpp
    src/components/WeatherComponent.cpp
    src/components/HeightFogComponent.cpp
    src/components/FogVolumeComponent.cpp
    src/LegacyFogMigration.cpp
    src/components/OutlineComponent.cpp
)

# Scene baking performs millions of BVH, spatial-hash, and image-filter
# operations. Keeping this translation unit unoptimized makes editor Debug
# bakes orders of magnitude slower, particularly generated-UV seam stitching.
# Optimize only the bake sources (SceneBaker and its stages) while retaining
# Debug symbols and Debug behavior for the rest of the scene module.
set(PLUTO_SCENE_BAKE_SOURCES src/SceneBaker.cpp src/bake/BakeKernel.cpp src/bake/GpuBakeScene.cpp src/lightmap/LightmapBake.cpp)
if(MSVC)
    # These files use different optimization/runtime-check flags from the PCH.
    set_source_files_properties(${PLUTO_SCENE_BAKE_SOURCES} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    set_property(SOURCE ${PLUTO_SCENE_BAKE_SOURCES} APPEND PROPERTY
        COMPILE_FLAGS "$<$<CONFIG:Debug>:/O2 /Ob2>")
    set_property(SOURCE ${PLUTO_SCENE_BAKE_SOURCES} APPEND PROPERTY
        VS_SETTINGS "$<$<CONFIG:Debug>:BasicRuntimeChecks=Default>")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_property(SOURCE ${PLUTO_SCENE_BAKE_SOURCES} APPEND PROPERTY
        COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O3>")
endif()

add_library(PlutoGE::Scene ALIAS PlutoGEScene)
target_include_directories(PlutoGEScene PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../import/include
)

target_link_libraries(PlutoGEScene PUBLIC
    PlutoGE::Math
    PlutoGE::Core
    PlutoGE::Render
    PlutoGE::Assets
    PlutoGE::Scripting
    PlutoGE::UI
    PlutoGE::bullet
    PlutoGE::stb_image
)
