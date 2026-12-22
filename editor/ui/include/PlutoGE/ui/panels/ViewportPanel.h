#pragma once

#include "PlutoGE/ui/ViewportToolPreferences.h"
#include "PlutoGE/render/RenderCommandView.h"

#include "PlutoGE/render/Camera.h"
#include "PlutoGE/render/RenderDebugView.h"
#include "PlutoGE/render/rhi/Types.h"
#include "PlutoGE/ui/panels/Panel.h"
#include "PlutoGE/ui/PlayModeToolbar.h"
#include "PlutoGE/ui/EditorCompositor.h"
#include "PlutoGE/ui/EditorViewportOverlay.h"
#include "PlutoGE/ui/FoliageViewportTool.h"
#include "PlutoGE/ui/TerrainViewportTool.h"
#include "PlutoGE/ui/ViewportEntityIcons.h"


#include <ImGuizmo.h>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace PlutoGE::render
{
    class Mesh;
    class Texture;
    struct RenderCommand;
    struct CameraView;
    class IPostProcessEffect;
    namespace rhi
    {
        class IRenderDevice;
    }
}

namespace PlutoGE::scene
{
    class CameraComponent;
    class Entity;
    struct Light;
}

namespace PlutoGE::ui
{
    class EditorShell;
    class EditorSceneRenderService;
    class PanelManager;
    struct ViewportExtent
    {
        int width = 0;
        int height = 0;
        [[nodiscard]] bool IsEmpty() const noexcept { return width <= 0 || height <= 0; }
        friend bool operator==(ViewportExtent, ViewportExtent) = default;
    };

    struct ViewportPanelConfig : public PanelConfig
    {
        glm::vec4 clearColor = glm::vec4(0.1f, 0.1f, 0.1f, 1.0f);
        float initialRenderScale = 1.0f;
        bool editorViewport = false;
        render::rhi::GraphicsApi graphicsApi = render::rhi::GraphicsApi::Vulkan;
        render::rhi::IRenderDevice *sharedRenderDevice = nullptr;
    };

    class ViewportPanel : public Panel
    {
    public:
        ViewportPanel(const ViewportPanelConfig &config, EditorSceneRenderService *renderService = nullptr);
        ~ViewportPanel() override;

        void Initialize() override;
        void Render() override;
        void ClearFrame();
        // Overlay cameras are composited over the base camera on the RHI path.
        void RenderFrame(scene::CameraComponent &cameraComponent,
                         std::span<scene::CameraComponent *const> overlayCameras = {});
        void RenderRhiFrame(const render::CameraData &cameraData,
                            render::RenderCommandView commands,
                            render::RenderCommandView shadowCommands,
                            std::span<render::IPostProcessEffect *const> postProcessEffects,
                            std::span<const render::CameraView> overlays = {},
                            std::optional<std::span<scene::Light *const>> lights = std::nullopt);
        void Shutdown() override;
        bool ShouldRenderFrame() const;

        // The panel's image size, in framebuffer pixels.
        [[nodiscard]] ViewportExtent GetOutputExtent() const noexcept { return m_outputExtent; }
        // The size the scene renders at: the output scaled by the render scale,
        // unless a temporal upscaler reconstructs the output itself.
        [[nodiscard]] ViewportExtent GetRenderExtent() const noexcept;
        // Render refreshes these flags, and a panel behind another tab is not rendered: without the visibility check it
        // would stay hovered from the frame it was hidden in, and right-clicks in the game would fly the scene camera.
        bool IsViewportHovered() const { return m_isViewportHovered && IsOpen() && WasVisibleLastFrame(); }
        bool IsViewportFocused() const { return m_isViewportFocused && IsOpen() && WasVisibleLastFrame(); }
        bool IsTransformGizmoUsing() const { return m_isTransformGizmoUsing; }
        bool IsGridVisible() const { return m_showGrid; }
        glm::vec2 GetViewportMin() const { return m_viewportMin; }
        glm::vec2 GetViewportSize() const { return m_viewportSize; }
        EditorViewportRegion GetPresentationRegion() const
        {
            if (!IsOpen() || !WasVisibleLastFrame()) return {};
            return {m_platformViewport, {m_viewportMin.x, m_viewportMin.y}, {m_viewportSize.x, m_viewportSize.y}};
        }
        void SetPanelControlsEnabled(bool enabled) { m_panelControlsEnabled = enabled; }
        void SetEditorMovementEnabled(bool enabled) { m_editorMovementEnabled = enabled; }
        // Frames the viewport while the runtime is playing or paused.
        void SetPlayState(PlayState state) { m_playState = state; }
        void SetEditorCameraData(const render::CameraData &cameraData);
        void ClearEditorCameraData();
        void SetTemporalUpscalerOptions(render::rhi::TemporalUpscalerOptions options);
        void SetSharedRenderDevice(render::rhi::IRenderDevice *device) { m_config.sharedRenderDevice = device; }
        static const char *GetDebugViewLabel(render::PostProcessDebugView debugView);

    private:
        bool RenderViewportSettingsOverlay(const ImVec2 &viewportMin, const ImVec2 &viewportSize);
        bool RenderViewSelectionGizmo(const ImVec2 &viewportMin, const ImVec2 &viewportSize);
        bool RenderSurfacePlacement(const render::CameraData &cameraData, const ImVec2 &viewportMin,
                                    const ImVec2 &viewportSize, bool viewportClicked, bool controlsHovered);
        void RenderEditorOverlays(const ImVec2 &viewportMin, const ImVec2 &viewportSize, bool viewportClicked, bool controlsHovered);
        void InitializeRhiPreview();
        void ShutdownRhiPreview();
        void ReleaseRegisteredTexture();

        ViewportPanelConfig m_config;
        PlayState m_playState = PlayState::Editing;
        render::CameraData m_gameDebugCamera{};
        bool m_hasGameDebugCamera = false;
        float m_renderScale = 1.0f;
        render::rhi::TemporalUpscalerOptions m_temporalUpscalerOptions;
        bool m_showGrid = true;
        bool m_vulkanAvailable = false;
        std::string m_vulkanStatus = "Vulkan not probed";
        bool m_showDebugShapes = true;
        bool m_showSelectionOutline = true;
        std::vector<std::uint32_t> m_selectionOutlineIds;
        bool m_showNavigation = false;
        bool m_showAgentPaths = true;
        bool m_showEntityIcons = true;
        std::vector<ViewportEntityIconHit> m_entityIconHits;
        std::vector<std::uint32_t> m_multiGizmoSelection;
        glm::mat4 m_multiGizmoTransform{1.0f};
        bool m_multiGizmoUsing = false;
        struct PlacementState;
        std::unique_ptr<PlacementState> m_placement;
        FoliageViewportTool m_foliageTool;
        TerrainViewportTool m_terrainTool;
        bool m_enableSnap = false;
        ImGuizmo::OPERATION m_gizmoOperation = ImGuizmo::TRANSLATE;
        ImGuizmo::MODE m_gizmoMode = ImGuizmo::LOCAL;
        glm::vec3 m_translateSnap = glm::vec3(1.0f);
        float m_rotateSnapDegrees = 15.0f;
        float m_scaleSnap = 0.1f;
        // Gizmo, snapping and grid choices persist per user (Editor Viewport only).
        std::optional<ViewportToolPreferences> m_savedToolPreferences;
        void SyncToolPreferences();
        void DrawCameraSpeedToast(const ImVec2 &viewportMin, const ImVec2 &viewportMax) const;
        [[nodiscard]] bool IsSnapActiveNow() const;

    private:
        struct CameraStackState;
        // Per-frame filtered command storage for the game camera stack.
        std::unique_ptr<CameraStackState> m_cameraStack;
        // Empty until Initialize and after Shutdown.
        ViewportExtent m_outputExtent;
        ViewportExtent m_scaledExtent;
        EditorSceneRenderService *m_rhiRenderService = nullptr;
        render::rhi::TextureHandle m_rhiViewportTexture;
        render::rhi::TextureHandle m_registeredRhiTexture;
        EditorTextureHandle m_registeredTexture;
        bool m_activeRhiVulkan = false;
        std::size_t m_rhiSceneCommandCount = 0;
        std::size_t m_rhiDrawCount = 0;
        int m_pendingWidth = 0;
        int m_pendingHeight = 0;
        int m_resizeStableFrames = 0;
        bool m_isViewportHovered = false;
        bool m_isViewportFocused = false;
        bool m_isTransformGizmoUsing = false;
        scene::Entity *m_splinePointEntity = nullptr;
        scene::Entity *m_oceanPointEntity = nullptr;
        int m_selectedSplinePoint = -1;
        bool m_isSplinePointGizmoUsing = false;
        bool m_isOceanPointGizmoUsing = false;
        bool m_panelControlsEnabled = true;
        bool m_editorMovementEnabled = false;
        bool m_hasEditorCameraData = false;
        render::CameraData m_editorCameraData{};
        ImGuiID m_platformViewport = 0;
        glm::vec2 m_viewportMin{0.0f};
        glm::vec2 m_viewportSize{0.0f};
        uint32_t m_selectedSplineEntityId = 0;
        uint32_t m_selectedOceanEntityId = 0;
        int m_selectedSplinePointIndex = -1;
        int m_selectedOceanAreaIndex = -1;
        int m_selectedOceanPointIndex = -1;
        bool m_splinePointEditActive = false;
        bool m_oceanPointEditActive = false;
        uint32_t m_resizeHandleEntityId = 0;
        int m_resizeHandleTarget = 0;
        int m_resizeHandleAxis = -1;
        int m_resizeHandleSign = 1;
        glm::vec2 m_resizeHandleStartMouse{0.0f};
        glm::vec2 m_resizeHandleScreenDirection{1.0f, 0.0f};
        glm::vec3 m_resizeHandleStartSize{1.0f};
        float m_resizeHandleStartHalfPixels = 1.0f;
    };
}
