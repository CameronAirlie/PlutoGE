add_library(PlutoGEEditorUI
    src/BuiltinAuthoring.cpp
    src/AuthoringUI.cpp
    src/ScriptSourceWatch.cpp
    src/ScriptFieldEditor.cpp
    src/ConsoleLog.cpp
    src/AssetHotReload.cpp
    src/EditorHotReload.cpp
    src/ProjectScaffold.cpp
    src/EntityNaming.cpp
    src/EditorDocument.cpp
    src/UnsavedSwitchGuard.cpp
    src/EditorConsole.cpp
    src/EditorSettings.cpp
    src/EditorCommands.cpp
    src/ComponentActions.cpp
    src/EditorCameraNavigation.cpp
    src/ViewportToolPreferences.cpp
    src/EditorCommandsUI.cpp
    src/EditorShellCommands.cpp
    src/ExternalScriptEditor.cpp
    src/ExternalScriptEditorUI.cpp
    src/ScriptDiagnostics.cpp
    src/RmlSourceTools.cpp
    src/RmlVisualAuthoringUI.cpp
    src/EntityTransformEditing.cpp
    src/MultiEntityEdit.cpp
    src/EntityStateCapture.cpp
    src/SceneEditHistory.cpp
    src/hierarchy/HierarchyRows.cpp
    src/IKInspector.cpp
    src/RmlDocumentEditSession.cpp
    src/SourceTextEditor.cpp
    src/RmlDocumentPreview.cpp
    src/panels/RmlDocumentEditorPanel.cpp
    src/EditorShell.cpp
    src/EditorModelInstances.cpp
    src/ModelInstanceRefresh.cpp
    src/EditorAssetImports.cpp
    src/SceneRecovery.cpp
    src/SceneRecoveryUI.cpp
    src/ProjectValidationUI.cpp
    src/DebugDrawUI.cpp
    src/PlayModeChanges.cpp
    src/PlayModeChangesUI.cpp
    src/PlayModeToolbar.cpp
    src/PropertyEditor.cpp
    src/ViewportOverlayLayout.cpp
    src/ViewportBookmarks.cpp
    src/ViewportBookmarksUI.cpp
    src/StaticModelHierarchyPlacement.cpp
    src/StaticModelHierarchyDialog.cpp
    src/ModelHierarchyView.cpp
    src/ModelImportDependenciesInspector.cpp
    src/ModelHierarchyInspector.cpp
    src/SurfacePlacement.cpp
    src/TerrainLayerEditing.cpp
    src/TerrainHeightEditing.cpp
    src/GroundPlacement.cpp
    src/GroundPlacementUI.cpp
    src/AssetReferenceSearchPanel.cpp
    src/EditorProfiler.cpp
    src/EditorCompositor.cpp
    src/EditorWindowChrome.cpp
    src/EditorTitleBar.cpp
    src/DetachedWindowHosts.cpp
    src/WindowCaption.cpp
    src/EditorViewportOverlay.cpp
    src/EditorLoadingPresenter.cpp
    src/AssetReferencePicker.cpp
    src/ScriptAssetFieldPicker.cpp
    src/ListEditor.cpp
    src/EditorSceneRenderService.cpp
    src/panels/Panel.cpp
    src/panels/ConsolePanel.cpp
    src/panels/ContentBrowserPanel.cpp
    src/contentbrowser/ContentCommands.cpp
    src/contentbrowser/ContentFileOperations.cpp
    src/contentbrowser/ContentFormatting.cpp
    src/contentbrowser/ContentPaths.cpp
    src/contentbrowser/ContentSorting.cpp
    src/SystemShell.cpp
    src/FileDialogs.cpp
    src/panels/AnimationGraphEditorPanel.cpp
    src/animgraph/AnimationGraphDocument.cpp
    src/animgraph/AnimationGraphInspector.cpp
    src/animgraph/AnimationGraphLayers.cpp
    src/animgraph/AnimationGraphLiveSession.cpp
    src/animgraph/AnimationGraphSidebar.cpp
    src/animgraph/AnimationGraphWidgets.cpp
    src/animgraph/StateMachineCanvas.cpp
    src/animgraph/StateMachineView.cpp
    src/panels/AnimationClipEditorPanel.cpp
    src/panels/SequencerEditorPanel.cpp
    src/panels/MaterialEditorPanel.cpp
    src/panels/MeshEditorPanel.cpp
    src/panels/ParticleSystemEditorPanel.cpp
    src/InputMappingDocument.cpp
    src/input/InputMappingSession.cpp
    src/input/InputMappingAnalysis.cpp
    src/input/InputBindingCapture.cpp
    src/input/InputMappingWidgets.cpp
    src/input/InputMappingActionsView.cpp
    src/input/InputMappingOverviewView.cpp
    src/panels/InputMappingEditorPanel.cpp
    src/meshedit/MeshAssetSession.cpp
    src/meshedit/HumanoidRigDiagram.cpp
    src/meshedit/HumanoidRigEditing.cpp
    src/meshedit/HumanoidRigView.cpp
    src/meshedit/MeshEditorPages.cpp
    src/postprocess/PostProcessPresetSession.cpp
    src/postprocess/PostProcessStackAnalysis.cpp
    src/postprocess/PostProcessEffectsView.cpp
    src/postprocess/PostProcessUsageView.cpp
    src/postprocess/PostProcessPresetField.cpp
    src/panels/PostProcessEditorPanel.cpp
    src/quality/QualityTierFields.cpp
    src/quality/QualityTierSession.cpp
    src/panels/QualitySettingsPanel.cpp
    src/panels/LoadingScreenEditorPanel.cpp
    src/panels/ShaderGraphEditorPanel.cpp
    src/panels/ProfilerTimeline.cpp
    src/panels/ProfilerPanel.cpp
    src/panels/ViewportPanel.cpp
    src/panels/CanvasEditorPanel.cpp
    src/panels/FoliageEditorPanel.cpp
    src/panels/SceneHierarchyPanel.cpp
    src/hierarchy/HierarchyDropPlacement.cpp
    src/hierarchy/HierarchyEntityIcons.cpp
    src/hierarchy/HierarchyEntityPresets.cpp
    src/hierarchy/UIWidgetPresets.cpp
    src/inspectors/ComponentInspectors.cpp
    src/inspectors/DetailGrassInspector.cpp
    src/inspectors/ProceduralTerrainInspector.cpp
    src/inspectors/SettlementInspector.cpp
    src/inspectors/TerrainInspector.cpp
    src/terrain/TerrainEditTool.cpp
    src/terrain/TerrainCreation.cpp
    src/terrain/TerrainViewportTool.cpp
    src/terrain/TerrainEditorAnalysis.cpp
    src/panels/TerrainEditorPanel.cpp
    src/inspectors/TerrainWorldInspector.cpp
    src/inspectors/WaterInspectors.cpp
    src/inspectors/FogInspectors.cpp
    src/inspectors/OutfitInspectors.cpp
    src/inspectors/FoliageInspector.cpp
    src/inspectors/WindInspectors.cpp
    src/foliage/FoliageDiagnostics.cpp
    src/foliage/FoliageEditing.cpp
    src/foliage/FoliageEditTool.cpp
    src/foliage/FoliageTypeSections.cpp
    src/foliage/FoliageTypeSession.cpp
    src/foliage/FoliageTypeUsage.cpp
    src/foliage/FoliageViewportTool.cpp
    src/inspectors/UIComponentInspectors.cpp
    src/inspectors/UIStyleInspectors.cpp
    src/theme/UIThemeDocument.cpp
    src/theme/UIThemeWidgets.cpp
    src/theme/UIThemeStylesView.cpp
    src/theme/UIThemeVariablesView.cpp
    src/panels/UIThemeEditorPanel.cpp
    src/hierarchy/HierarchyExpansion.cpp
    src/hierarchy/HierarchyFilter.cpp
    src/hierarchy/HierarchyNavigation.cpp
    src/panels/InspectorPanel.cpp
    src/PanelManager.cpp
    src/EditorFonts.cpp
    src/EditorTheme.cpp
    src/EditorWidgets.cpp
    src/EditorPreferences.cpp
    src/ProjectLauncher.cpp
)
add_library(PlutoGE::EditorUI ALIAS PlutoGEEditorUI)
if (WIN32)
    target_link_libraries(PlutoGEEditorUI PRIVATE psapi)
endif()

target_include_directories(PlutoGEEditorUI PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if (NOT WIN32)
    target_compile_options(PlutoGEEditorUI PRIVATE
        -include PlutoGE/ui/CrtCompatibility.h
    )
endif()

target_link_libraries(PlutoGEEditorUI PUBLIC
    PlutoGE::AssetImport
    PlutoGE::Core
    PlutoGE::Scene
    PlutoGE::glm
    PlutoGE::imgui
    PlutoGE::imguizmo
    PlutoGE::glfw
)
# The ImGui OpenGL compositor presents the editor on OpenGL hosts.
target_link_libraries(PlutoGEEditorUI PRIVATE PlutoGE::glad)

# Link RmlUi directly where its headers are included: its usage requirements
# (RMLUI_STATIC_LIB) do not reliably reach through the engine's cyclic
# library graph.
target_link_libraries(PlutoGEEditorUI PRIVATE RmlUi::Core)

target_compile_definitions(PlutoGEEditorUI PRIVATE
    PLUTO_RHI_SHADER_DIR="${CMAKE_BINARY_DIR}/engine/render/shaders")
