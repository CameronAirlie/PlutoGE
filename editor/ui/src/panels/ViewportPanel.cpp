#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/ui/TerrainLayerEditing.h"
#include "PlutoGE/ui/TerrainHeightEditing.h"
#include "PlutoGE/ui/TerrainViewportTool.h"
#include "PlutoGE/ui/EditorSettings.h"
#include "PlutoGE/ui/MultiEntityEdit.h"
#include "PlutoGE/ui/BrushStrokeSampler.h"
#include "PlutoGE/ui/SurfacePlacement.h"
#include "PlutoGE/ui/ViewportPicking.h"
#include "PlutoGE/ui/hierarchy/HierarchyEntityIcons.h"
#include "PlutoGE/ui/EditorIcons.h"
#include "PlutoGE/ui/ViewportOverlayLayout.h"
#include "PlutoGE/ui/panels/ViewportPanel.h"
#include "PlutoGE/ui/EntityTransformEditing.h"

// Editor selection access is validated by EditorShell before panel use.
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/render/DebugDraw.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/render/LightClusterConfig.h"
#include "PlutoGE/render/LightCookieConfig.h"
#include "PlutoGE/render/VctSceneSelection.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/EditorSceneRenderService.h"
#include "PlutoGE/scene/CameraStack.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Prefab.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/UISystem.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/IKComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/NavAgentComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/NavigationSystem.h"
#include "PlutoGE/scene/components/OceanComponent.h"
#include "PlutoGE/scene/components/SplineComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/ui/panels/ContentBrowserPanel.h"
#include <unordered_set>
#include <ImGuizmo.h>
#include <iostream>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <sstream>
#include <string_view>
#include <limits>
#include <optional>
#include <memory>
#include <filesystem>

#include <imgui.h>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace PlutoGE::ui
{
    struct ViewportPanel::CameraStackState
    {
        scene::CameraCommandFilter commandFilter;
        scene::CameraCommandFilter shadowCommandFilter;
        scene::CameraOverlayLayerBuilder overlayLayers;
    };

    struct ViewportPanel::PlacementState
    {
        SurfacePlacementSession session;
        SurfacePlacementOptions options;
        std::optional<PlacementSurfaceHit> lastSurfaceHit;
        std::uint64_t sceneRevision = 0;
        const assets::Project *project = nullptr;
        scene::EntityID parentId = 0;
        std::string error;
        std::string attemptedReference;
        bool waitForRelease = false;
        // The drag was released over the viewport: place once at the ghost. Holding Shift on release keeps the
        // tool armed for further clicks instead.
        bool placeOnDrop = false;
        bool repeat = true;
        bool snap = false;
        float gridSize = 1.0f;
        std::vector<const render::RenderCommand *> combinedCommands;
    };

    namespace
    {
        PanelConfig WithoutWindowPadding(PanelConfig config)
        {
            config.noWindowPadding = true;
            return config;
        }
    }

    ViewportPanel::ViewportPanel(const ViewportPanelConfig &config, EditorSceneRenderService *renderService)
        : Panel(WithoutWindowPadding(config)), m_config(config), m_placement(std::make_unique<PlacementState>()), m_rhiRenderService(renderService)
    {
    }

    namespace
    {
        constexpr int kDefaultViewportWidth = 1280;
        constexpr int kDefaultViewportHeight = 720;

        ViewportExtent ScaleExtent(ViewportExtent extent, float scale)
        {
            return {std::max(1, static_cast<int>(std::lround(static_cast<float>(extent.width) * scale))),
                    std::max(1, static_cast<int>(std::lround(static_cast<float>(extent.height) * scale)))};
        }
        constexpr int kResizeDebounceFrames = 2;
        constexpr float kMinRenderScale = 0.5f;
        constexpr float kMaxRenderScale = 2.0f;
        constexpr float kRayEpsilon = 0.0001f;
        constexpr float kHomogeneousWEpsilon = 0.00000001f;
        constexpr float kTriangleDeterminantEpsilon = 0.00000001f;
        constexpr float kTriangleDistanceEpsilon = 0.000001f;
        constexpr const char *kDebugViewLabels[] = {
            "Post Process",
            "Quadrants",
            "Position",
            "Normal",
            "Albedo",
            "Depth",
            "Shadow Cascades (0 Red, 1 Green, 2 Blue, 3 Yellow)",
            "Shadow Mask Raw",
            "Shadow Mask Filtered",
            "LOD",
            "Lightmap",
            "Lightmap Coverage (Green Baked, Yellow Off, Red Missing, Grey Unbaked)",
        };
        static_assert(std::size(kDebugViewLabels) == static_cast<std::size_t>(render::PostProcessDebugView::LightmapCoverage) + 1,
                      "Every PostProcessDebugView needs a viewport label");

        const char *TemporalUpscalerLabel(render::rhi::TemporalUpscaler technology)
        {
            switch (technology)
            {
            case render::rhi::TemporalUpscaler::Fsr2: return "FSR 2";
            case render::rhi::TemporalUpscaler::Fsr3: return "FSR 3.1";
            case render::rhi::TemporalUpscaler::Dlss: return "DLSS";
            case render::rhi::TemporalUpscaler::None: return "None";
            }
            return "Unknown";
        }

        using PickRay = ViewportPickRay;

        struct ProjectedPoint
        {
            ImVec2 screen;
            bool visible = false;
        };

        struct PickDebugInfo
        {
            bool sceneMissing = false;
            bool rayBuilt = false;
            std::size_t totalEntities = 0;
            std::size_t inactiveEntities = 0;
            std::size_t lockedEntities = 0;
            std::size_t pickableMeshEntities = 0;
            std::size_t pickableTerrainEntities = 0;
            std::size_t emptyMeshEntities = 0;
            std::size_t submeshesTested = 0;
            std::size_t submeshesRejectedByBounds = 0;
            std::size_t boundsHits = 0;
            std::size_t terrainHits = 0;
            std::size_t triangleTests = 0;
            std::size_t triangleHits = 0;
            std::size_t approximateHits = 0;
            scene::Entity *selectedEntity = nullptr;
            float selectedDistance = std::numeric_limits<float>::max();
            std::string selectedSource;
            std::string rayFailureReason;
        };

        void CollectEntitiesRecursive(scene::Entity *entity, std::vector<scene::Entity *> &entities)
        {
            if (!entity)
            {
                return;
            }

            entities.push_back(entity);
            for (auto *child : entity->GetChildren())
            {
                CollectEntitiesRecursive(child, entities);
            }
        }

        std::optional<float> IntersectBoundsDistance(const render::MeshBounds &bounds, const glm::vec3 &origin, const glm::vec3 &direction)
        {
            const glm::vec3 offset = origin - bounds.center;
            const float b = glm::dot(offset, direction);
            const float c = glm::dot(offset, offset) - bounds.radius * bounds.radius;
            if (c <= 0.0f)
            {
                return 0.0f;
            }

            if (b > 0.0f)
            {
                return std::nullopt;
            }

            const float discriminant = b * b - c;
            if (discriminant < 0.0f)
            {
                return std::nullopt;
            }

            return std::max(0.0f, -b - std::sqrt(discriminant));
        }

        ProjectedPoint ProjectWorldPoint(const glm::vec3 &point,
                                         const render::CameraData &cameraData,
                                         const ImVec2 &viewportMin,
                                         const ImVec2 &viewportSize)
        {
            const glm::vec4 clip = cameraData.projection * cameraData.view * glm::vec4(point, 1.0f);
            if (clip.w <= kRayEpsilon)
            {
                return {};
            }

            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (ndc.z < -1.0f || ndc.z > 1.0f)
            {
                return {};
            }

            return ProjectedPoint{
                .screen = ImVec2(
                    viewportMin.x + (ndc.x * 0.5f + 0.5f) * viewportSize.x,
                    viewportMin.y + (1.0f - (ndc.y * 0.5f + 0.5f)) * viewportSize.y),
                .visible = true,
            };
        }

        // The entities that get a viewport icon. Finding them walks the scene and checks each one's components, so it
        // is kept until the hierarchy or a component list changes.
        const std::vector<scene::EntityID> &ViewportIconEntities(const scene::Scene &scene)
        {
            static const scene::Scene *cachedScene = nullptr;
            static std::uint64_t cachedRevision = 0;
            static std::vector<scene::EntityID> cached;
            if (cachedScene == &scene && cachedRevision == scene.GetStructureRevision()) return cached;
            cachedScene = &scene;
            cachedRevision = scene.GetStructureRevision();
            cached.clear();
            const auto visit = [&](const scene::Entity *entity, const auto &self) -> void
            {
                if (HasViewportEntityIcon(*entity)) cached.push_back(entity->GetID());
                for (const auto *child : entity->GetChildren()) self(child, self);
            };
            for (const auto *root : scene.GetRootEntities()) visit(root, visit);
            return cached;
        }

        // Marks entities with nothing else to see or click (cameras, lights,
        // volumes, audio) with their hierarchy glyph. Drawn far to near so the
        // nearest sits on top; `hits` keeps what was drawn for click selection.
        void DrawViewportEntityIcons(scene::Scene &scene, std::span<scene::Entity *const> selection,
                                     const render::CameraData &cameraData, const ImVec2 &viewportMin,
                                     const ImVec2 &viewportSize, std::vector<ViewportEntityIconHit> &hits)
        {
            constexpr float kFadeStart = 60.0f;
            constexpr float kFadeEnd = 150.0f;
            struct Icon
            {
                ViewportEntityIconHit hit;
                const char *glyph;
                ImU32 tint;
                float alpha;
                bool selected;
            };
            const float unit = ImGui::GetFontSize() / 13.0f;
            const float radius = 11.0f * unit;
            std::vector<Icon> icons;
            const std::unordered_set<const scene::Entity *> selected(selection.begin(), selection.end());
            for (const auto id : ViewportIconEntities(scene))
            {
                auto *entity = scene.FindEntityByID(id);
                if (!entity || !entity->IsActiveInHierarchy())
                    continue;
                {
                    const glm::vec3 position = entity->GetWorldPosition();
                    const float depth = -(cameraData.view * glm::vec4(position, 1.0f)).z;
                    const bool isSelected = selected.contains(entity);
                    // Selected entities stay marked however far away they are.
                    const float alpha = isSelected ? 1.0f : ViewportEntityIconAlpha(depth, kFadeStart, kFadeEnd);
                    const auto projected = ProjectWorldPoint(position, cameraData, viewportMin, viewportSize);
                    if (projected.visible && alpha > 0.0f)
                    {
                        ImU32 tint = IM_COL32(225, 230, 238, 255);
                        if (const auto *light = entity->GetComponent<scene::LightComponent>())
                        {
                            const glm::vec3 color = light->GetLight().color;
                            const float peak = std::max({color.r, color.g, color.b});
                            if (peak > 0.0f)
                                tint = ImGui::ColorConvertFloat4ToU32(ImVec4(color.r / peak, color.g / peak, color.b / peak, 1.0f));
                        }
                        icons.push_back({{entity->GetID(), {projected.screen.x, projected.screen.y}, radius, depth},
                                         GetHierarchyEntityIcon(*entity), tint, alpha, isSelected});
                    }
                }
            }
            std::sort(icons.begin(), icons.end(), [](const Icon &a, const Icon &b) { return a.hit.depth > b.hit.depth; });

            auto *drawList = ImGui::GetWindowDrawList();
            drawList->PushClipRect(viewportMin, ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);
            auto *font = ImGui::GetFont();
            const float glyphSize = 14.0f * unit;
            const auto withAlpha = [](ImU32 color, float alpha)
            {
                const auto a = static_cast<ImU32>(((color >> IM_COL32_A_SHIFT) & 0xFF) * alpha);
                return (color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
            };
            for (const auto &icon : icons)
            {
                const ImVec2 center(icon.hit.center.x, icon.hit.center.y);
                drawList->AddCircleFilled(center, radius,
                    withAlpha(icon.selected ? IM_COL32(59, 96, 133, 235) : IM_COL32(24, 26, 30, 190), icon.alpha));
                drawList->AddCircle(center, radius,
                    withAlpha(icon.selected ? IM_COL32(120, 180, 255, 255) : IM_COL32(0, 0, 0, 120), icon.alpha),
                    0, icon.selected ? 2.0f * unit : 1.0f);
                const ImVec2 glyph = font->CalcTextSizeA(glyphSize, FLT_MAX, 0.0f, icon.glyph);
                drawList->AddText(font, glyphSize, ImVec2(center.x - glyph.x * 0.5f, center.y - glyph.y * 0.5f),
                                  withAlpha(icon.tint, icon.alpha), icon.glyph);
                // Faint icons are visual hints only; clicks go to what is behind them.
                if (icon.alpha > 0.35f)
                    hits.push_back(icon.hit);
            }
            drawList->PopClipRect();
        }

        bool ClipScreenLineToRect(ImVec2 &a, ImVec2 &b, const ImVec2 &min, const ImVec2 &max)
        {
            enum OutCode
            {
                Inside = 0,
                Left = 1,
                Right = 2,
                Bottom = 4,
                Top = 8,
            };

            const auto computeOutCode = [&](const ImVec2 &point)
            {
                int code = Inside;
                if (point.x < min.x)
                {
                    code |= Left;
                }
                else if (point.x > max.x)
                {
                    code |= Right;
                }

                if (point.y < min.y)
                {
                    code |= Top;
                }
                else if (point.y > max.y)
                {
                    code |= Bottom;
                }

                return code;
            };

            int codeA = computeOutCode(a);
            int codeB = computeOutCode(b);
            while (true)
            {
                if ((codeA | codeB) == 0)
                {
                    return true;
                }

                if ((codeA & codeB) != 0)
                {
                    return false;
                }

                const int outsideCode = codeA != 0 ? codeA : codeB;
                ImVec2 clippedPoint = outsideCode == codeA ? a : b;
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;

                if ((outsideCode & Top) != 0)
                {
                    if (std::abs(dy) <= kRayEpsilon)
                    {
                        return false;
                    }
                    clippedPoint.x = a.x + dx * (min.y - a.y) / dy;
                    clippedPoint.y = min.y;
                }
                else if ((outsideCode & Bottom) != 0)
                {
                    if (std::abs(dy) <= kRayEpsilon)
                    {
                        return false;
                    }
                    clippedPoint.x = a.x + dx * (max.y - a.y) / dy;
                    clippedPoint.y = max.y;
                }
                else if ((outsideCode & Right) != 0)
                {
                    if (std::abs(dx) <= kRayEpsilon)
                    {
                        return false;
                    }
                    clippedPoint.y = a.y + dy * (max.x - a.x) / dx;
                    clippedPoint.x = max.x;
                }
                else if ((outsideCode & Left) != 0)
                {
                    if (std::abs(dx) <= kRayEpsilon)
                    {
                        return false;
                    }
                    clippedPoint.y = a.y + dy * (min.x - a.x) / dx;
                    clippedPoint.x = min.x;
                }

                if (outsideCode == codeA)
                {
                    a = clippedPoint;
                    codeA = computeOutCode(a);
                }
                else
                {
                    b = clippedPoint;
                    codeB = computeOutCode(b);
                }
            }
        }

        void DrawWorldLine(ImDrawList *drawList,
                           const glm::vec3 &a,
                           const glm::vec3 &b,
                           const render::CameraData &cameraData,
                           const ImVec2 &viewportMin,
                           const ImVec2 &viewportSize,
                           ImU32 color,
                           float thickness = 1.5f)
        {
            glm::vec3 clippedA = a;
            glm::vec3 clippedB = b;
            const auto clipToDepthRange = [&](float minDepth, float maxDepth)
            {
                const glm::vec3 viewA = glm::vec3(cameraData.view * glm::vec4(clippedA, 1.0f));
                const glm::vec3 viewB = glm::vec3(cameraData.view * glm::vec4(clippedB, 1.0f));
                float depthA = -viewA.z;
                float depthB = -viewB.z;

                if ((depthA < minDepth && depthB < minDepth) || (depthA > maxDepth && depthB > maxDepth))
                {
                    return false;
                }

                const auto clipAgainstPlane = [&](float planeDepth, bool keepGreater)
                {
                    const bool aInside = keepGreater ? depthA >= planeDepth : depthA <= planeDepth;
                    const bool bInside = keepGreater ? depthB >= planeDepth : depthB <= planeDepth;
                    if (aInside && bInside)
                    {
                        return true;
                    }

                    const float denominator = depthB - depthA;
                    if (std::abs(denominator) <= kRayEpsilon)
                    {
                        return false;
                    }

                    const float t = glm::clamp((planeDepth - depthA) / denominator, 0.0f, 1.0f);
                    const glm::vec3 clippedPoint = glm::mix(clippedA, clippedB, t);
                    if (!aInside)
                    {
                        clippedA = clippedPoint;
                        depthA = planeDepth;
                    }
                    else
                    {
                        clippedB = clippedPoint;
                        depthB = planeDepth;
                    }
                    return true;
                };

                return clipAgainstPlane(minDepth, true) && clipAgainstPlane(maxDepth, false);
            };

            if (!clipToDepthRange(std::max(cameraData.nearPlane, 0.001f), std::max(cameraData.farPlane, cameraData.nearPlane + 0.001f)))
            {
                return;
            }

            const auto projectedA = ProjectWorldPoint(clippedA, cameraData, viewportMin, viewportSize);
            const auto projectedB = ProjectWorldPoint(clippedB, cameraData, viewportMin, viewportSize);
            if (!projectedA.visible || !projectedB.visible)
            {
                return;
            }

            ImVec2 screenA = projectedA.screen;
            ImVec2 screenB = projectedB.screen;
            const ImVec2 viewportMax(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y);
            if (!ClipScreenLineToRect(screenA, screenB, viewportMin, viewportMax))
            {
                return;
            }

            drawList->AddLine(screenA, screenB, color, thickness);
        }

        void DrawWorldCircle(ImDrawList *drawList,
                             const glm::vec3 &center,
                             const glm::vec3 &axisA,
                             const glm::vec3 &axisB,
                             const render::CameraData &cameraData,
                             const ImVec2 &viewportMin,
                             const ImVec2 &viewportSize,
                             ImU32 color)
        {
            constexpr int kSegmentCount = 48;
            glm::vec3 previousPoint = center + axisA;
            for (int segmentIndex = 1; segmentIndex <= kSegmentCount; ++segmentIndex)
            {
                const float angle = (static_cast<float>(segmentIndex) / static_cast<float>(kSegmentCount)) * glm::two_pi<float>();
                const glm::vec3 point = center + std::cos(angle) * axisA + std::sin(angle) * axisB;
                DrawWorldLine(drawList, previousPoint, point, cameraData, viewportMin, viewportSize, color, 1.0f);
                previousPoint = point;
            }
        }

        void DrawGameplayDebug(const render::CameraData &camera, const ImVec2 &minimum, const ImVec2 &size)
        {
            auto *list = ImGui::GetWindowDrawList();
            list->PushClipRect(minimum, ImVec2(minimum.x + size.x, minimum.y + size.y), true);
            for (const auto &command : render::DebugDraw::Get().Snapshot())
            {
                const auto color = ImGui::ColorConvertFloat4ToU32(ImVec4(command.color.x, command.color.y, command.color.z, command.color.w));
                if (command.primitive == render::DebugPrimitive::Line)
                    DrawWorldLine(list, command.start, command.end, camera, minimum, size, color);
                else if (command.primitive == render::DebugPrimitive::Sphere)
                {
                    const glm::vec3 x(command.radius, 0, 0), y(0, command.radius, 0), z(0, 0, command.radius);
                    DrawWorldCircle(list, command.start, x, y, camera, minimum, size, color);
                    DrawWorldCircle(list, command.start, x, z, camera, minimum, size, color);
                    DrawWorldCircle(list, command.start, y, z, camera, minimum, size, color);
                }
                else
                {
                    const float depth = -(camera.view * glm::vec4(command.start, 1)).z;
                    if (depth < camera.nearPlane || depth > camera.farPlane) continue;
                    const auto point = ProjectWorldPoint(command.start, camera, minimum, size);
                    if (point.visible) list->AddText(point.screen, color, command.text.c_str());
                }
            }
            list->PopClipRect();
        }

        void DrawWorldArc(ImDrawList *drawList,
                          const glm::vec3 &center,
                          const glm::vec3 &axisA,
                          const glm::vec3 &axisB,
                          float startAngle,
                          float endAngle,
                          const render::CameraData &cameraData,
                          const ImVec2 &viewportMin,
                          const ImVec2 &viewportSize,
                          ImU32 color)
        {
            constexpr int kSegmentCount = 24;
            glm::vec3 previousPoint = center + std::cos(startAngle) * axisA + std::sin(startAngle) * axisB;
            for (int segmentIndex = 1; segmentIndex <= kSegmentCount; ++segmentIndex)
            {
                const float t = static_cast<float>(segmentIndex) / static_cast<float>(kSegmentCount);
                const float angle = glm::mix(startAngle, endAngle, t);
                const glm::vec3 point = center + std::cos(angle) * axisA + std::sin(angle) * axisB;
                DrawWorldLine(drawList, previousPoint, point, cameraData, viewportMin, viewportSize, color, 1.0f);
                previousPoint = point;
            }
        }

        void DrawWireBox(ImDrawList *drawList,
                         const glm::mat4 &transform,
                         const render::CameraData &cameraData,
                         const ImVec2 &viewportMin,
                         const ImVec2 &viewportSize,
                         ImU32 color,
                         float thickness = 1.5f)
        {
            glm::vec3 corners[8];
            for (int cornerIndex = 0; cornerIndex < 8; ++cornerIndex)
            {
                const glm::vec3 localCorner(
                    (cornerIndex & 1) ? 0.5f : -0.5f,
                    (cornerIndex & 2) ? 0.5f : -0.5f,
                    (cornerIndex & 4) ? 0.5f : -0.5f);
                corners[cornerIndex] = glm::vec3(transform * glm::vec4(localCorner, 1.0f));
            }

            constexpr int kEdges[12][2] = {
                {0, 1},
                {1, 3},
                {3, 2},
                {2, 0},
                {4, 5},
                {5, 7},
                {7, 6},
                {6, 4},
                {0, 4},
                {1, 5},
                {2, 6},
                {3, 7},
            };
            for (const auto &edge : kEdges)
            {
                DrawWorldLine(drawList, corners[edge[0]], corners[edge[1]], cameraData, viewportMin, viewportSize, color, thickness);
            }
        }

        void DrawCameraShape(ImDrawList *drawList,
                             const scene::Entity &entity,
                             const scene::CameraComponent &cameraComponent,
                             const render::CameraData &cameraData,
                             const ImVec2 &viewportMin,
                             const ImVec2 &viewportSize)
        {
            const auto *camera = cameraComponent.GetCamera();
            if (!camera)
            {
                return;
            }

            const glm::mat4 transform = entity.GetWorldTransform();
            const glm::vec3 origin = entity.GetWorldPosition();
            const glm::vec3 right = glm::normalize(glm::vec3(transform[0]));
            const glm::vec3 up = glm::normalize(glm::vec3(transform[1]));
            const glm::vec3 forward = -glm::normalize(glm::vec3(transform[2]));
            const float nearPlane = std::max(camera->GetNearPlane(), 0.001f);
            const float farPlane = std::max(camera->GetFarPlane(), nearPlane + 0.001f);
            const float tanHalfFov = std::tan(glm::radians(camera->GetFOV()) * 0.5f);
            constexpr float kPreviewAspect = 16.0f / 9.0f;

            const auto buildFrustumCorners = [&](float distance)
            {
                const float halfHeight = camera->IsOrthographic() ? camera->GetOrthographicHeight() * 0.5f : tanHalfFov * distance;
                const float halfWidth = halfHeight * kPreviewAspect;
                const glm::vec3 center = origin + forward * distance;
                return std::array<glm::vec3, 4>{
                    center - right * halfWidth - up * halfHeight,
                    center + right * halfWidth - up * halfHeight,
                    center + right * halfWidth + up * halfHeight,
                    center - right * halfWidth + up * halfHeight,
                };
            };

            const auto nearCorners = buildFrustumCorners(nearPlane);
            const auto farCorners = buildFrustumCorners(farPlane);
            const ImU32 color = IM_COL32(80, 180, 255, 230);

            for (int cornerIndex = 0; cornerIndex < 4; ++cornerIndex)
            {
                DrawWorldLine(drawList, nearCorners[cornerIndex], farCorners[cornerIndex], cameraData, viewportMin, viewportSize, color);
            }

            DrawWorldLine(drawList, nearCorners[0], nearCorners[1], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, nearCorners[1], nearCorners[2], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, nearCorners[2], nearCorners[3], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, nearCorners[3], nearCorners[0], cameraData, viewportMin, viewportSize, color);

            DrawWorldLine(drawList, farCorners[0], farCorners[1], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, farCorners[1], farCorners[2], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, farCorners[2], farCorners[3], cameraData, viewportMin, viewportSize, color);
            DrawWorldLine(drawList, farCorners[3], farCorners[0], cameraData, viewportMin, viewportSize, color);
        }

        void DrawLightShape(ImDrawList *drawList,
                            const scene::Entity &entity,
                            const scene::LightComponent &lightComponent,
                            const render::CameraData &cameraData,
                            const ImVec2 &viewportMin,
                            const ImVec2 &viewportSize)
        {
            const auto &light = lightComponent.GetLight();
            const glm::vec3 center = entity.GetWorldPosition();
            const ImU32 color = IM_COL32(255, 216, 92, 230);
            // Local lights have no range setting: the bright shape is the lit
            // area (down to 1 lux), the faint one the renderer's cutoff (0.01 lux),
            // past which the light is culled.
            const ImU32 cutoffColor = IM_COL32(255, 216, 92, 70);
            const float visible = std::max(render::LocalLightRadiusAtIlluminance(light.intensity, light.color, 1.0f), 0.05f);
            const float cutoff = std::max(light.GetRange(), 0.1f);
            if (light.type == scene::LightType::Point)
            {
                for (const auto &[radius, ringColor] : {std::pair{visible, color}, std::pair{cutoff, cutoffColor}})
                {
                    DrawWorldCircle(drawList, center, glm::vec3(radius, 0.0f, 0.0f), glm::vec3(0.0f, radius, 0.0f), cameraData, viewportMin, viewportSize, ringColor);
                    DrawWorldCircle(drawList, center, glm::vec3(radius, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, radius), cameraData, viewportMin, viewportSize, ringColor);
                    DrawWorldCircle(drawList, center, glm::vec3(0.0f, radius, 0.0f), glm::vec3(0.0f, 0.0f, radius), cameraData, viewportMin, viewportSize, ringColor);
                }
                return;
            }

            const glm::vec3 direction = glm::dot(light.direction, light.direction) > 0.0001f ? glm::normalize(light.direction) : glm::vec3(0.0f, -1.0f, 0.0f);
            if (light.type == scene::LightType::Directional)
            {
                DrawWorldLine(drawList, center - direction * 0.75f, center + direction * 1.5f, cameraData, viewportMin, viewportSize, color, 2.0f);
                return;
            }
            if (light.type == scene::LightType::Rect)
            {
                // The emitter's outline, and its normal out of the emitting side.
                glm::vec3 right = light.right - direction * glm::dot(light.right, direction);
                right = glm::dot(right, right) > 0.000001f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 halfRight = right * (0.5f * light.sourceWidth);
                const glm::vec3 halfUp = glm::normalize(glm::cross(right, direction)) * (0.5f * light.sourceHeight);
                const std::array corners{center - halfRight - halfUp, center + halfRight - halfUp,
                                         center + halfRight + halfUp, center - halfRight + halfUp};
                for (std::size_t corner = 0; corner < corners.size(); ++corner)
                    DrawWorldLine(drawList, corners[corner], corners[(corner + 1) % corners.size()], cameraData,
                                  viewportMin, viewportSize, color, 2.0f);
                DrawWorldLine(drawList, center, center + direction * std::min(visible, 2.0f), cameraData, viewportMin,
                              viewportSize, color);
                return;
            }

            const glm::vec3 referenceUp = std::abs(direction.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 tangent = glm::normalize(glm::cross(referenceUp, direction));
            const glm::vec3 bitangent = glm::normalize(glm::cross(direction, tangent));
            auto cone = light.spotCone;
            cone.Sanitize();
            // Falloff is spherical, so each cone edge is `length` long: its rim
            // sits at length * cos(half angle) along the axis.
            const auto drawCone = [&](float length, float fullAngle, ImU32 coneColor, bool edges)
            {
                const float half = glm::radians(fullAngle * 0.5f);
                const glm::vec3 rimCenter = center + direction * (length * std::cos(half));
                const float radius = length * std::sin(half);
                DrawWorldCircle(drawList, rimCenter, tangent * radius, bitangent * radius, cameraData, viewportMin, viewportSize, coneColor);
                if (!edges)
                    return;
                for (const glm::vec3 &side : {tangent, -tangent, bitangent, -bitangent})
                    DrawWorldLine(drawList, center, rimCenter + side * radius, cameraData, viewportMin, viewportSize, coneColor);
            };
            drawCone(cutoff, cone.outerAngle, cutoffColor, true);
            drawCone(visible, cone.outerAngle, color, true);
            if (cone.innerAngle > 0.0f && cone.innerAngle < cone.outerAngle)
                drawCone(visible, cone.innerAngle, IM_COL32(255, 216, 92, 140), false);
        }

        glm::vec3 SafeNormalizedAxis(const glm::vec3 &axis, const glm::vec3 &fallback)
        {
            return glm::dot(axis, axis) > 0.000001f ? glm::normalize(axis) : fallback;
        }

        void DrawColliderShape(ImDrawList *drawList,
                               const scene::Entity &entity,
                               const scene::ColliderComponent &colliderComponent,
                               const render::CameraData &cameraData,
                               const ImVec2 &viewportMin,
                               const ImVec2 &viewportSize)
        {
            const ImU32 color = colliderComponent.IsTrigger()
                                    ? IM_COL32(255, 185, 80, 230)
                                    : IM_COL32(116, 232, 255, 230);
            // A hull follows the mesh it is built from, which is drawn already; its radius and height mean nothing.
            if (colliderComponent.GetShape() == scene::ColliderShape::ConvexHull)
                return;
            const glm::mat4 worldTransform = entity.GetWorldTransform();
            const glm::vec3 worldScale = entity.GetWorldScale();
            if (colliderComponent.GetShape() == scene::ColliderShape::Box)
            {
                const glm::mat4 colliderTransform =
                    worldTransform *
                    glm::translate(glm::mat4(1.0f), colliderComponent.GetCenter()) *
                    glm::scale(glm::mat4(1.0f), colliderComponent.GetSize());
                DrawWireBox(drawList, colliderTransform, cameraData, viewportMin, viewportSize, color, 1.75f);
                return;
            }

            const glm::vec3 center = glm::vec3(worldTransform * glm::vec4(colliderComponent.GetCenter(), 1.0f));
            const glm::vec3 right = SafeNormalizedAxis(glm::vec3(worldTransform[0]), glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 up = SafeNormalizedAxis(glm::vec3(worldTransform[1]), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 forward = SafeNormalizedAxis(glm::vec3(worldTransform[2]), glm::vec3(0.0f, 0.0f, 1.0f));
            const float radius = std::max(colliderComponent.GetScaledRadius(worldScale), 0.0001f);

            if (colliderComponent.GetShape() == scene::ColliderShape::Sphere)
            {
                DrawWorldCircle(drawList, center, right * radius, up * radius, cameraData, viewportMin, viewportSize, color);
                DrawWorldCircle(drawList, center, right * radius, forward * radius, cameraData, viewportMin, viewportSize, color);
                DrawWorldCircle(drawList, center, up * radius, forward * radius, cameraData, viewportMin, viewportSize, color);
                return;
            }

            const float height = std::max(colliderComponent.GetScaledHeight(worldScale), radius * 2.0f);
            const float cylinderHalfHeight = std::max((height * 0.5f) - radius, 0.0f);
            const glm::vec3 topCenter = center + up * cylinderHalfHeight;
            const glm::vec3 bottomCenter = center - up * cylinderHalfHeight;

            DrawWorldCircle(drawList, topCenter, right * radius, forward * radius, cameraData, viewportMin, viewportSize, color);
            DrawWorldCircle(drawList, bottomCenter, right * radius, forward * radius, cameraData, viewportMin, viewportSize, color);
            DrawWorldArc(drawList, topCenter, right * radius, up * radius, 0.0f, glm::pi<float>(), cameraData, viewportMin, viewportSize, color);
            DrawWorldArc(drawList, bottomCenter, right * radius, up * radius, glm::pi<float>(), glm::two_pi<float>(), cameraData, viewportMin, viewportSize, color);
            DrawWorldArc(drawList, topCenter, forward * radius, up * radius, 0.0f, glm::pi<float>(), cameraData, viewportMin, viewportSize, color);
            DrawWorldArc(drawList, bottomCenter, forward * radius, up * radius, glm::pi<float>(), glm::two_pi<float>(), cameraData, viewportMin, viewportSize, color);

            DrawWorldLine(drawList, topCenter + right * radius, bottomCenter + right * radius, cameraData, viewportMin, viewportSize, color, 1.75f);
            DrawWorldLine(drawList, topCenter - right * radius, bottomCenter - right * radius, cameraData, viewportMin, viewportSize, color, 1.75f);
            DrawWorldLine(drawList, topCenter + forward * radius, bottomCenter + forward * radius, cameraData, viewportMin, viewportSize, color, 1.75f);
            DrawWorldLine(drawList, topCenter - forward * radius, bottomCenter - forward * radius, cameraData, viewportMin, viewportSize, color, 1.75f);
        }

        void DrawEditorDebugShapes(scene::Scene *scene,
                                   scene::Entity *selectedEntity,
                                   const render::CameraData &cameraData,
                                   const ImVec2 &viewportMin,
                                   const ImVec2 &viewportSize)
        {
            if (!scene || !selectedEntity)
            {
                return;
            }

            const std::array<scene::Entity *, 1> entities{selectedEntity};
            auto *drawList = ImGui::GetWindowDrawList();
            drawList->PushClipRect(viewportMin,
                                   ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y),
                                   true);
            for (auto *entity : entities)
            {
                if (!entity || entity != selectedEntity || !entity->IsActive())
                {
                    continue;
                }

                scene::IKComponent *ik=nullptr;
                for (auto *ancestor=entity; ancestor && !ik; ancestor=ancestor->GetParent()) ik=ancestor->GetComponent<scene::IKComponent>();
                if (ik && ik->IsEnabled())
                {
                    auto *mesh=ik->ResolveMesh();
                    auto *animator=ik->GetOwner()->GetComponent<scene::AnimationComponent>();
                    if (mesh && mesh->GetMesh() && animator)
                    {
                        const auto &skeleton=mesh->GetMesh()->GetSkeleton();
                        const auto &palette=animator->GetJointMatrices(skeleton,mesh->GetMesh()->GetAnimationNodes());
                        const auto world=mesh->GetOwner()->GetWorldTransform()*mesh->GetMeshOffsetTransform();
                        const auto point=[&](const std::string &name, glm::vec3 &result) {
                            for (size_t i=0; i<skeleton.joints.size(); ++i)
                                if (skeleton.joints[i].name==name) { result=glm::vec3((world*palette[i]*glm::inverse(skeleton.joints[i].inverseBindMatrix))[3]); return true; }
                            return false;
                        };
                        const auto line=[&](glm::vec3 a,glm::vec3 b,ImU32 color) { DrawWorldLine(drawList,a,b,cameraData,viewportMin,viewportSize,color,2); };
                        const auto marker=[&](glm::vec3 p,ImU32 color) {
                            for (int axis=0; axis<3; ++axis) { glm::vec3 offset(0); offset[axis]=.06f; line(p-offset,p+offset,color); }
                        };
                        for (const auto &constraint : ik->GetConstraints())
                        {
                            if (!constraint.enabled) continue;
                            glm::vec3 root,middle,tip;
                            if (!point(constraint.root,root) || !point(constraint.middle,middle) || !point(constraint.tip,tip)) continue;
                            line(root,middle,IM_COL32(70,210,255,240)); line(middle,tip,IM_COL32(70,210,255,240));
                            if (auto *target=scene->FindEntityByID(constraint.target))
                            { marker(target->GetWorldPosition(),IM_COL32(255,205,60,255)); line(tip,target->GetWorldPosition(),IM_COL32(255,205,60,200)); }
                            if (auto *hint=scene->FindEntityByID(constraint.hint))
                            { marker(hint->GetWorldPosition(),IM_COL32(210,100,255,255)); line(middle,hint->GetWorldPosition(),IM_COL32(210,100,255,190)); }
                        }
                    }
                }

                if (auto *volume=entity->GetComponent<scene::AmbientLightVolumeComponent>(); volume && volume->IsEnabled()) {
                    DrawWireBox(drawList,volume->GetVolumeTransform(),cameraData,viewportMin,viewportSize,
                        volume->HasUsableBake() ? IM_COL32(100,190,255,230) : IM_COL32(255,175,75,230),1.75f);
                }

                if (auto *adaptive=entity->GetComponent<scene::AdaptiveProbeVolumeComponent>(); adaptive && adaptive->IsEnabled()) {
                    // Axis-aligned, centred on the owner (AdaptiveProbeVolumeComponent::GetWorldBounds).
                    glm::vec3 origin, size;
                    adaptive->GetWorldBounds(origin,size);
                    DrawWireBox(drawList,glm::scale(glm::translate(glm::mat4(1.0f),origin+size*.5f),size),cameraData,viewportMin,
                        viewportSize,adaptive->HasUsableBake() ? IM_COL32(100,190,255,230) : IM_COL32(255,175,75,230),1.75f);
                }

                if (auto *iblCaptureComponent = entity->GetComponent<scene::IblCaptureComponent>())
                {
                    if (iblCaptureComponent->IsEnabled())
                    {
                        const ImU32 color = iblCaptureComponent->GetCaptureTexture()
                                                ? IM_COL32(118, 236, 170, 230)
                                                : IM_COL32(118, 236, 170, 120);
                        DrawWireBox(drawList, iblCaptureComponent->GetVolumeTransform(), cameraData, viewportMin, viewportSize, color, 1.75f);
                    }
                }

                if (auto *audioVolume = entity->GetComponent<scene::AudioEnvironmentVolumeComponent>();
                    audioVolume && audioVolume->IsEnabled())
                {
                    const ImU32 color = IM_COL32(190, 110, 255, 235);
                    const glm::mat4 world = entity->GetWorldTransform();
                    if (audioVolume->GetShape() == scene::AudioEnvironmentShape::Box)
                        DrawWireBox(drawList, world * glm::scale(glm::mat4(1.0f), audioVolume->GetSize()), cameraData, viewportMin, viewportSize, color, 1.75f);
                    else
                    {
                        const glm::vec3 center = entity->GetWorldPosition();
                        const float radius = audioVolume->GetRadius();
                        const glm::vec3 right = glm::vec3(world[0]) * radius, up = glm::vec3(world[1]) * radius, forward = glm::vec3(world[2]) * radius;
                        DrawWorldCircle(drawList, center, right, up, cameraData, viewportMin, viewportSize, color);
                        DrawWorldCircle(drawList, center, right, forward, cameraData, viewportMin, viewportSize, color);
                        DrawWorldCircle(drawList, center, up, forward, cameraData, viewportMin, viewportSize, color);
                    }
                }

                if (auto *fogVolume = entity->GetComponent<scene::FogVolumeComponent>(); fogVolume && fogVolume->IsEnabled())
                {
                    // Add volumes in mist blue, Multiply (clearing) volumes in amber.
                    const ImU32 color = fogVolume->GetSettings().blend == render::FogVolumeBlend::Multiply
                                            ? IM_COL32(255, 200, 110, 230) : IM_COL32(190, 215, 240, 230);
                    const glm::mat4 volumeTransform = fogVolume->GetVolumeTransform();
                    if (fogVolume->GetSettings().shape == render::FogVolumeShape::Box)
                        DrawWireBox(drawList, volumeTransform, cameraData, viewportMin, viewportSize, color, 1.75f);
                    else
                    {
                        const glm::vec3 center(volumeTransform[3]);
                        const glm::vec3 right = glm::vec3(volumeTransform[0]) * 0.5f, up = glm::vec3(volumeTransform[1]) * 0.5f,
                                        forward = glm::vec3(volumeTransform[2]) * 0.5f;
                        DrawWorldCircle(drawList, center, right, up, cameraData, viewportMin, viewportSize, color);
                        DrawWorldCircle(drawList, center, right, forward, cameraData, viewportMin, viewportSize, color);
                        DrawWorldCircle(drawList, center, up, forward, cameraData, viewportMin, viewportSize, color);
                    }
                }

                if (auto *heightFog = entity->GetComponent<scene::HeightFogComponent>(); heightFog && heightFog->IsEnabled())
                {
                    // The fog's base height: a level ring around the entity.
                    const glm::vec3 center = entity->GetWorldPosition();
                    DrawWorldCircle(drawList, center, glm::vec3(12.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 12.0f), cameraData,
                                    viewportMin, viewportSize, IM_COL32(190, 215, 240, 200));
                }

                if (auto *cloudComponent = entity->GetComponent<scene::VolumetricCloudComponent>())
                {
                    if (cloudComponent->IsEnabled())
                    {
                        const glm::mat4 volumeTransform = entity->GetWorldTransform() *
                                                          glm::scale(glm::mat4(1.0f), cloudComponent->GetSize());
                        DrawWireBox(drawList, volumeTransform, cameraData, viewportMin, viewportSize,
                                    IM_COL32(175, 150, 255, 220), 1.75f);
                    }
                }

                if (auto *cameraComponent = entity->GetComponent<scene::CameraComponent>())
                {
                    if (cameraComponent->IsEnabled())
                    {
                        DrawCameraShape(drawList, *entity, *cameraComponent, cameraData, viewportMin, viewportSize);
                    }
                }

                if (auto *lightComponent = entity->GetComponent<scene::LightComponent>())
                {
                    if (lightComponent->IsEnabled())
                    {
                        DrawLightShape(drawList, *entity, *lightComponent, cameraData, viewportMin, viewportSize);
                    }
                }

                if (auto *colliderComponent = entity->GetComponent<scene::ColliderComponent>())
                {
                    if (colliderComponent->IsEnabled())
                    {
                        DrawColliderShape(drawList, *entity, *colliderComponent, cameraData, viewportMin, viewportSize);
                    }
                }
            }
            drawList->PopClipRect();
        }

        bool IntersectTriangle(const glm::vec3 &origin,
                               const glm::vec3 &direction,
                               const glm::vec3 &v0,
                               const glm::vec3 &v1,
                               const glm::vec3 &v2,
                               float &distance)
        {
            const glm::vec3 edge1 = v1 - v0;
            const glm::vec3 edge2 = v2 - v0;
            const glm::vec3 p = glm::cross(direction, edge2);
            const float determinant = glm::dot(edge1, p);
            if (std::abs(determinant) <= kTriangleDeterminantEpsilon)
            {
                return false;
            }

            const float inverseDeterminant = 1.0f / determinant;
            const glm::vec3 t = origin - v0;
            const float u = glm::dot(t, p) * inverseDeterminant;
            if (u < 0.0f || u > 1.0f)
            {
                return false;
            }

            const glm::vec3 q = glm::cross(t, edge1);
            const float v = glm::dot(direction, q) * inverseDeterminant;
            if (v < 0.0f || u + v > 1.0f)
            {
                return false;
            }

            const float hitDistance = glm::dot(edge2, q) * inverseDeterminant;
            if (hitDistance <= kTriangleDistanceEpsilon)
            {
                return false;
            }

            distance = hitDistance;
            return true;
        }

        scene::AnimationComponent *FindAnimationComponent(scene::Entity *entity)
        {
            for (auto *current = entity; current != nullptr; current = current->GetParent())
            {
                if (auto *animationComponent = current->GetComponent<scene::AnimationComponent>())
                {
                    return animationComponent;
                }
            }

            return nullptr;
        }

        glm::mat4 ComputeAnimationNodeBindMatrix(const std::vector<render::AnimationNode> &nodes, int nodeIndex)
        {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
            {
                return glm::mat4(1.0f);
            }

            std::vector<int> chain;
            for (int currentNodeIndex = nodeIndex;
                 currentNodeIndex >= 0 && currentNodeIndex < static_cast<int>(nodes.size());
                 currentNodeIndex = nodes[static_cast<size_t>(currentNodeIndex)].parentNodeIndex)
            {
                chain.push_back(currentNodeIndex);
            }

            glm::mat4 transform(1.0f);
            for (auto iterator = chain.rbegin(); iterator != chain.rend(); ++iterator)
            {
                transform *= nodes[static_cast<size_t>(*iterator)].localBindTransform;
            }
            return transform;
        }

        glm::mat4 ComputePickSubmeshTransform(scene::Entity &entity,
                                              scene::MeshComponent &meshComponent,
                                              size_t submeshIndex,
                                              const render::Submesh &submesh,
                                              scene::AnimationComponent *animationComponent)
        {
            glm::mat4 transform = entity.GetWorldTransform() *
                                  meshComponent.GetMeshOffsetTransform() *
                                  meshComponent.GetSubmeshOffsetTransform(submeshIndex);
            if (submesh.animatedNodeIndex >= 0)
            {
                render::Mesh *mesh = meshComponent.GetMesh();
                if (mesh)
                {
                    transform *= animationComponent && animationComponent->GetClipCount() > 0
                                     ? animationComponent->GetNodeMatrix(mesh->GetAnimationNodes(), submesh.animatedNodeIndex)
                                     : ComputeAnimationNodeBindMatrix(mesh->GetAnimationNodes(), submesh.animatedNodeIndex);
                }
            }

            return transform;
        }

        std::optional<PickRay> BuildPickRay(const render::CameraData &cameraData,
                                            const ImVec2 &viewportMin,
                                            const ImVec2 &viewportSize,
                                            std::string *failureReason = nullptr)
        {
            if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f)
            {
                if (failureReason)
                {
                    *failureReason = "viewport-size";
                }
                return std::nullopt;
            }

            const ImVec2 mousePosition = ImGui::GetIO().MousePos;
            const float normalizedX = (mousePosition.x - viewportMin.x) / viewportSize.x;
            const float normalizedY = (mousePosition.y - viewportMin.y) / viewportSize.y;
            if (normalizedX < 0.0f || normalizedX > 1.0f || normalizedY < 0.0f || normalizedY > 1.0f)
            {
                if (failureReason)
                {
                    std::ostringstream message;
                    message << "mouse-outside normalized=(" << normalizedX << "," << normalizedY << ")";
                    *failureReason = message.str();
                }
                return std::nullopt;
            }

            const float clipX = normalizedX * 2.0f - 1.0f;
            const float clipY = 1.0f - normalizedY * 2.0f;
            const glm::mat4 inverseView = glm::inverse(cameraData.view);
            const glm::mat4 inverseViewProjection = inverseView * glm::inverse(cameraData.projection);
            glm::vec4 cameraWorldPosition = inverseView * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            if (std::abs(cameraWorldPosition.w) <= kHomogeneousWEpsilon)
            {
                if (failureReason)
                {
                    std::ostringstream message;
                    message << "camera-w w=" << cameraWorldPosition.w;
                    *failureReason = message.str();
                }
                return std::nullopt;
            }

            cameraWorldPosition /= cameraWorldPosition.w;

            glm::vec4 endpointA = inverseViewProjection * glm::vec4(clipX, clipY, -1.0f, 1.0f);
            glm::vec4 endpointB = inverseViewProjection * glm::vec4(clipX, clipY, 1.0f, 1.0f);
            if (std::abs(endpointA.w) <= kHomogeneousWEpsilon || std::abs(endpointB.w) <= kHomogeneousWEpsilon)
            {
                if (failureReason)
                {
                    *failureReason = "unproject-w";
                }
                return std::nullopt;
            }
            endpointA /= endpointA.w;
            endpointB /= endpointB.w;

            const glm::vec3 cameraPosition(cameraWorldPosition);
            const glm::vec3 cameraForward = -glm::normalize(glm::vec3(inverseView[2]));
            const bool orthographic = std::abs(cameraData.projection[3][3] - 1.0f) < 0.0001f;
            glm::vec3 origin = cameraPosition;
            glm::vec3 direction = cameraForward;
            if (orthographic)
            {
                const glm::vec3 worldA(endpointA);
                const glm::vec3 worldB(endpointB);
                const glm::vec3 offsetA = worldA - cameraPosition;
                const glm::vec3 offsetB = worldB - cameraPosition;
                origin = glm::dot(offsetA, offsetA) < glm::dot(offsetB, offsetB) ? worldA : worldB;
            }
            else
            {
                direction = glm::normalize(glm::vec3(endpointA) - cameraPosition);
                if (glm::dot(direction, cameraForward) < 0.0f)
                {
                    direction = -direction;
                }
            }
            if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z))
            {
                if (failureReason)
                {
                    std::ostringstream message;
                    message << "nonfinite-direction dir=(" << direction.x << "," << direction.y << "," << direction.z << ")";
                    *failureReason = message.str();
                }
                return std::nullopt;
            }

            return PickRay{.origin = origin, .direction = direction};
        }

        scene::Entity *PickEntity(scene::Scene *scene,
                                  const render::CameraData &cameraData,
                                  const ImVec2 &viewportMin,
                                  const ImVec2 &viewportSize,
                                  PickDebugInfo *debugInfo = nullptr,
                                  std::size_t *selectedSubmeshIndex = nullptr)
        {
            constexpr std::size_t kMaxExactPickTrianglesPerSubmesh = 250000;
            constexpr std::size_t kNoSubmesh = std::numeric_limits<std::size_t>::max();

            if (selectedSubmeshIndex)
            {
                *selectedSubmeshIndex = kNoSubmesh;
            }

            if (!scene)
            {
                if (debugInfo)
                {
                    debugInfo->sceneMissing = true;
                }
                return nullptr;
            }

            std::string rayFailureReason;
            const auto ray = BuildPickRay(cameraData, viewportMin, viewportSize, &rayFailureReason);
            if (!ray.has_value())
            {
                if (debugInfo)
                {
                    debugInfo->rayFailureReason = std::move(rayFailureReason);
                }
                return nullptr;
            }
            if (debugInfo)
            {
                debugInfo->rayBuilt = true;
            }

            std::vector<scene::Entity *> entities;
            for (auto *rootEntity : scene->GetRootEntities())
            {
                CollectEntitiesRecursive(rootEntity, entities);
            }

            scene::Entity *selectedEntity = nullptr;
            float selectedDistance = std::numeric_limits<float>::max();
            const auto &locks = EditorShell::GetInstance().GetEntityLocks();
            for (auto *entity : entities)
            {
                if (debugInfo)
                {
                    ++debugInfo->totalEntities;
                }
                if (!entity || !entity->IsActive())
                {
                    if (debugInfo)
                    {
                        ++debugInfo->inactiveEntities;
                    }
                    continue;
                }
                if (locks.IsLockedInHierarchy(entity))
                {
                    if (debugInfo)
                    {
                        ++debugInfo->lockedEntities;
                    }
                    continue;
                }

                auto *meshComponent = entity->GetComponent<scene::MeshComponent>();
                auto *terrainComponent = entity->GetComponent<scene::TerrainComponent>();
                const bool hasPickableMesh = meshComponent && meshComponent->IsEnabled() && meshComponent->IsVisible() && meshComponent->GetMesh();
                const bool hasPickableTerrain = terrainComponent && terrainComponent->IsEnabled();
                if (debugInfo)
                {
                    if (hasPickableMesh)
                    {
                        ++debugInfo->pickableMeshEntities;
                    }
                    if (hasPickableTerrain)
                    {
                        ++debugInfo->pickableTerrainEntities;
                    }
                }
                if (!hasPickableMesh && !hasPickableTerrain)
                {
                    continue;
                }

                if (hasPickableTerrain)
                {
                    glm::vec3 hitPoint{0.0f};
                    if (terrainComponent->Raycast(ray->origin, ray->direction, hitPoint))
                    {
                        if (debugInfo)
                        {
                            ++debugInfo->terrainHits;
                        }
                        const float worldDistance = glm::length(hitPoint - ray->origin);
                        if (worldDistance < selectedDistance)
                        {
                            selectedDistance = worldDistance;
                            selectedEntity = entity;
                            if (selectedSubmeshIndex)
                            {
                                *selectedSubmeshIndex = kNoSubmesh;
                            }
                            if (debugInfo)
                            {
                                debugInfo->selectedSource = "terrain";
                            }
                        }
                    }
                }

                if (!hasPickableMesh)
                {
                    continue;
                }

                render::Mesh *mesh = meshComponent->GetMesh();
                const auto &meshData = mesh->GetMeshData();
                if (meshData.vertices.empty() || meshData.indices.size() < 3)
                {
                    if (debugInfo)
                    {
                        ++debugInfo->emptyMeshEntities;
                    }
                    continue;
                }

                scene::AnimationComponent *animationComponent = FindAnimationComponent(entity);
                const bool useApproximateSubmeshPick = mesh->HasSkeleton() && animationComponent && animationComponent->GetClipCount() > 0;

                const size_t meshSubmeshCount = std::max<size_t>(mesh->GetSubmeshCount(), 1);
                const size_t submeshBegin = meshComponent->GetSubmeshIndex() >= 0 ? static_cast<size_t>(meshComponent->GetSubmeshIndex()) : 0;
                const size_t submeshEnd = meshComponent->GetSubmeshIndex() >= 0 ? std::min(submeshBegin + static_cast<size_t>(std::max(1, meshComponent->GetSubmeshRangeCount())), meshSubmeshCount) : meshSubmeshCount;

                for (size_t submeshIndex = submeshBegin; submeshIndex < submeshEnd; ++submeshIndex)
                {
                    if (debugInfo)
                    {
                        ++debugInfo->submeshesTested;
                    }
                    const auto &submesh = submeshIndex < mesh->GetSubmeshCount() ? mesh->GetSubmesh(submeshIndex) : render::Submesh{};
                    if (submesh.indexCount < 3 ||
                        submesh.indexOffset + submesh.indexCount > meshData.indices.size())
                    {
                        continue;
                    }

                    const glm::mat4 submeshWorldTransform = ComputePickSubmeshTransform(*entity, *meshComponent, submeshIndex, submesh, animationComponent);
                    const auto localRay = TransformViewportPickRay(*ray, submeshWorldTransform);
                    if (!localRay)
                    {
                        continue;
                    }
                    const auto &localOrigin = localRay->origin;
                    const auto &localDirection = localRay->direction;

                    const auto boundsDistance = IntersectBoundsDistance(submesh.bounds, localOrigin, localDirection);
                    if (!boundsDistance.has_value())
                    {
                        if (debugInfo)
                        {
                            ++debugInfo->submeshesRejectedByBounds;
                        }
                        continue;
                    }
                    if (debugInfo)
                    {
                        ++debugInfo->boundsHits;
                    }
                    const glm::vec3 localBoundsHitPoint = localOrigin + localDirection * *boundsDistance;
                    const glm::vec3 worldBoundsHitPoint = glm::vec3(submeshWorldTransform * glm::vec4(localBoundsHitPoint, 1.0f));
                    const float worldBoundsDistance = glm::length(worldBoundsHitPoint - ray->origin);
                    const std::size_t triangleCount = submesh.indexCount / 3;
                    if (useApproximateSubmeshPick || triangleCount > kMaxExactPickTrianglesPerSubmesh)
                    {
                        // Bounds are only a broad-phase test for exact meshes. They
                        // become the final hit solely when exact triangle picking is
                        // intentionally disabled for animated or enormous submeshes.
                        if (worldBoundsDistance < selectedDistance)
                        {
                            selectedDistance = worldBoundsDistance;
                            selectedEntity = entity;
                            if (selectedSubmeshIndex)
                            {
                                *selectedSubmeshIndex = submeshIndex;
                            }
                            if (debugInfo)
                            {
                                ++debugInfo->approximateHits;
                                debugInfo->selectedSource = "approx";
                            }
                        }
                        continue;
                    }

                    const std::size_t indexEnd = submesh.indexOffset + submesh.indexCount;
                    for (std::size_t index = submesh.indexOffset; index + 2 < indexEnd; index += 3)
                    {
                        const auto firstIndex = meshData.indices[index];
                        const auto secondIndex = meshData.indices[index + 1];
                        const auto thirdIndex = meshData.indices[index + 2];
                        if (firstIndex >= meshData.vertices.size() ||
                            secondIndex >= meshData.vertices.size() ||
                            thirdIndex >= meshData.vertices.size())
                        {
                            continue;
                        }

                        const auto &firstVertex = meshData.vertices[firstIndex];
                        const auto &secondVertex = meshData.vertices[secondIndex];
                        const auto &thirdVertex = meshData.vertices[thirdIndex];

                        const glm::vec3 v0(firstVertex.position[0], firstVertex.position[1], firstVertex.position[2]);
                        const glm::vec3 v1(secondVertex.position[0], secondVertex.position[1], secondVertex.position[2]);
                        const glm::vec3 v2(thirdVertex.position[0], thirdVertex.position[1], thirdVertex.position[2]);

                        float localDistance = 0.0f;
                        if (debugInfo)
                        {
                            ++debugInfo->triangleTests;
                        }
                        if (!IntersectTriangle(localOrigin, localDirection, v0, v1, v2, localDistance))
                        {
                            continue;
                        }
                        if (debugInfo)
                        {
                            ++debugInfo->triangleHits;
                        }

                        const glm::vec3 localHitPoint = localOrigin + localDirection * localDistance;
                        const glm::vec3 worldHitPoint = glm::vec3(submeshWorldTransform * glm::vec4(localHitPoint, 1.0f));
                        const float worldDistance = glm::length(worldHitPoint - ray->origin);
                        if (worldDistance < selectedDistance)
                        {
                            selectedDistance = worldDistance;
                            selectedEntity = entity;
                            if (selectedSubmeshIndex)
                            {
                                *selectedSubmeshIndex = submeshIndex;
                            }
                            if (debugInfo)
                            {
                                debugInfo->selectedSource = "triangle";
                            }
                        }
                    }
                }
            }

            if (debugInfo)
            {
                debugInfo->selectedEntity = selectedEntity;
                debugInfo->selectedDistance = selectedDistance;
            }
            return selectedEntity;
        }

        std::string FormatPickDebugMessage(const PickDebugInfo &debugInfo, const ImVec2 &mousePosition, const ImVec2 &viewportMin, const ImVec2 &viewportSize)
        {
            std::ostringstream message;
            message << "[Pick] mouse=(" << mousePosition.x << "," << mousePosition.y << ")"
                    << " viewportMin=(" << viewportMin.x << "," << viewportMin.y << ")"
                    << " viewportSize=(" << viewportSize.x << "," << viewportSize.y << ")";

            if (debugInfo.sceneMissing)
            {
                message << " blocked=no-scene";
                return message.str();
            }

            if (!debugInfo.rayBuilt)
            {
                message << " blocked=ray-not-built";
                if (!debugInfo.rayFailureReason.empty())
                {
                    message << " reason=" << debugInfo.rayFailureReason;
                }
                return message.str();
            }

            message << " entities=" << debugInfo.totalEntities
                    << " inactive=" << debugInfo.inactiveEntities
                    << " locked=" << debugInfo.lockedEntities
                    << " pickableMesh=" << debugInfo.pickableMeshEntities
                    << " pickableTerrain=" << debugInfo.pickableTerrainEntities
                    << " emptyMesh=" << debugInfo.emptyMeshEntities
                    << " submeshes=" << debugInfo.submeshesTested
                    << " boundsHits=" << debugInfo.boundsHits
                    << " boundsRejects=" << debugInfo.submeshesRejectedByBounds
                    << " terrainHits=" << debugInfo.terrainHits
                    << " approxHits=" << debugInfo.approximateHits
                    << " triangleTests=" << debugInfo.triangleTests
                    << " triangleHits=" << debugInfo.triangleHits;
            if (!debugInfo.rayFailureReason.empty())
            {
                message << " note=\"" << debugInfo.rayFailureReason << "\"";
            }

            if (debugInfo.selectedEntity)
            {
                message << " selected=\"" << debugInfo.selectedEntity->GetName() << "\""
                        << " id=" << debugInfo.selectedEntity->GetID()
                        << " source=" << (debugInfo.selectedSource.empty() ? "unknown" : debugInfo.selectedSource)
                        << " distance=" << debugInfo.selectedDistance;
            }
            else
            {
                message << " selected=<none>";
            }

            return message.str();
        }

        void ApplyWorldTransformToEntity(scene::Entity &entity, const glm::mat4 &worldTransform, bool translationOnly)
        {
            PreparedEntityTransformEdit prepared;
            std::string error;
            if (PrepareWorldTransformEdit(entity, worldTransform, translationOnly, prepared, error))
                ApplyPreparedTransformEdit(prepared);
        }

        glm::vec3 ExtractRotationDegrees(const glm::mat4 &transform)
        {
            glm::vec3 basisX = glm::normalize(glm::vec3(transform[0]));
            glm::vec3 basisY = glm::normalize(glm::vec3(transform[1]));
            glm::vec3 basisZ = glm::normalize(glm::vec3(transform[2]));
            if (glm::dot(glm::cross(basisX, basisY), basisZ) < 0.0f)
            {
                basisX = -basisX;
            }

            glm::mat4 rotationMatrix(1.0f);
            rotationMatrix[0] = glm::vec4(basisX, 0.0f);
            rotationMatrix[1] = glm::vec4(basisY, 0.0f);
            rotationMatrix[2] = glm::vec4(basisZ, 0.0f);
            float rotationX = 0.0f;
            float rotationY = 0.0f;
            float rotationZ = 0.0f;
            glm::extractEulerAngleXYZ(rotationMatrix, rotationX, rotationY, rotationZ);
            return glm::degrees(glm::vec3(rotationX, rotationY, rotationZ));
        }

        glm::mat4 BuildSplinePointFrame(const scene::SplineComponent &spline, std::size_t pointIndex)
        {
            const auto &points = spline.GetPoints();
            const std::size_t lastIndex = points.size() - 1;
            const std::size_t previousIndex = pointIndex > 0 ? pointIndex - 1 : (spline.IsClosed() ? lastIndex : pointIndex);
            const std::size_t nextIndex = pointIndex < lastIndex ? pointIndex + 1 : (spline.IsClosed() ? 0 : pointIndex);

            glm::vec3 tangent = points[nextIndex].position - points[previousIndex].position;
            if (glm::dot(tangent, tangent) <= 0.000001f)
            {
                tangent = glm::vec3(0.0f, 0.0f, 1.0f);
            }
            tangent = glm::normalize(tangent);

            glm::vec3 defaultRight = glm::cross(tangent, glm::vec3(0.0f, 1.0f, 0.0f));
            if (glm::dot(defaultRight, defaultRight) <= 0.000001f)
            {
                defaultRight = glm::cross(tangent, glm::vec3(0.0f, 0.0f, 1.0f));
            }
            defaultRight = glm::normalize(defaultRight);

            glm::mat4 frame(1.0f);
            frame[0] = glm::vec4(-defaultRight, 0.0f);
            frame[1] = glm::vec4(glm::normalize(glm::cross(tangent, -defaultRight)), 0.0f);
            frame[2] = glm::vec4(tangent, 0.0f);
            return frame;
        }

        void FrameSceneOrthographic(EditorShell &editorShell, const ImVec2 &viewportSize)
        {
            auto *scene = editorShell.GetEngine().GetScene();
            auto &camera = editorShell.GetEditorCamera();
            if (!scene)
            {
                camera.orthographic = true;
                return;
            }

            if (!camera.orthographic)
            {
                camera.perspectivePosition = camera.position;
                camera.hasPerspectivePosition = true;
            }

            glm::vec3 boundsMin(std::numeric_limits<float>::max());
            glm::vec3 boundsMax(-std::numeric_limits<float>::max());
            bool hasBounds = false;
            const auto includePoint = [&](const glm::vec3 &point)
            {
                boundsMin = glm::min(boundsMin, point);
                boundsMax = glm::max(boundsMax, point);
                hasBounds = true;
            };
            const auto visitEntity = [&](scene::Entity *entity, const auto &self) -> void
            {
                if (!entity || !entity->IsActive())
                {
                    return;
                }

                includePoint(entity->GetWorldPosition());
                if (auto *meshComponent = entity->GetComponent<scene::MeshComponent>())
                {
                    if (auto *mesh = meshComponent->GetMesh())
                    {
                        const auto &bounds = mesh->GetBounds();
                        const glm::mat4 worldTransform = entity->GetWorldTransform();
                        const glm::vec3 center(worldTransform * glm::vec4(bounds.center, 1.0f));
                        const glm::vec3 scale = entity->GetWorldScale();
                        const float radius = bounds.radius * std::max(std::abs(scale.x), std::max(std::abs(scale.y), std::abs(scale.z)));
                        includePoint(center - glm::vec3(radius));
                        includePoint(center + glm::vec3(radius));
                    }
                }
                for (auto *child : entity->GetChildren())
                {
                    self(child, self);
                }
            };
            for (auto *root : scene->GetRootEntities())
            {
                visitEntity(root, visitEntity);
            }

            if (!hasBounds)
            {
                boundsMin = glm::vec3(-10.0f);
                boundsMax = glm::vec3(10.0f);
            }

            const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
            const glm::vec3 halfExtents = glm::max((boundsMax - boundsMin) * 0.5f, glm::vec3(1.0f));
            glm::mat4 cameraTransform = glm::rotate(glm::mat4(1.0f), glm::radians(camera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
            cameraTransform = glm::rotate(cameraTransform, glm::radians(camera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 right = glm::normalize(glm::vec3(cameraTransform[0]));
            const glm::vec3 up = glm::normalize(glm::vec3(cameraTransform[1]));
            const glm::vec3 forward = glm::normalize(-glm::vec3(cameraTransform[2]));
            const float horizontalExtent = glm::dot(glm::abs(right), halfExtents);
            const float verticalExtent = glm::dot(glm::abs(up), halfExtents);
            const float depthExtent = glm::dot(glm::abs(forward), halfExtents);
            const float aspect = viewportSize.y > 1.0f ? viewportSize.x / viewportSize.y : 1.0f;
            camera.orthographicSize = std::max(verticalExtent, horizontalExtent / std::max(aspect, 0.01f)) * 1.15f;

            const float cameraDistance = depthExtent + std::max(camera.orthographicSize * 2.0f, 100.0f);
            camera.position = center - forward * cameraDistance;
            camera.camera.SetFarPlane(std::max(camera.camera.GetFarPlane(), cameraDistance + depthExtent + 100.0f));
            camera.orthographic = true;
        }

    }

    const char *ViewportPanel::GetDebugViewLabel(render::PostProcessDebugView debugView)
    {
        return kDebugViewLabels[static_cast<int>(debugView)];
    }

    void ViewportPanel::SetEditorCameraData(const render::CameraData &cameraData)
    {
        m_editorCameraData = cameraData;
        m_hasEditorCameraData = true;
    }

    void ViewportPanel::ClearEditorCameraData()
    {
        m_hasEditorCameraData = false;
    }

    void ViewportPanel::InitializeRhiPreview()
    {
        if (!m_rhiRenderService)
            return;
        const bool initialized = m_rhiRenderService->Initialize(m_config.graphicsApi, m_config.sharedRenderDevice);
        m_rhiRenderService->SetTemporalUpscalerOptions(m_temporalUpscalerOptions);
        m_vulkanAvailable = m_rhiRenderService->IsVulkanAvailable();
        m_vulkanStatus = m_rhiRenderService->GetVulkanStatus();
        m_activeRhiVulkan = m_rhiRenderService->IsVulkan();
        if (!initialized)
            m_rhiViewportTexture = {};
    }

    void ViewportPanel::ShutdownRhiPreview()
    {
        ReleaseRegisteredTexture();
        if (m_rhiRenderService)
            m_rhiRenderService->Shutdown();
        m_rhiViewportTexture = {};
        m_activeRhiVulkan = false;
        m_rhiSceneCommandCount = 0;
        m_rhiDrawCount = 0;
    }

    void ViewportPanel::SetTemporalUpscalerOptions(render::rhi::TemporalUpscalerOptions options)
    {
        if (m_temporalUpscalerOptions == options)
            return;
        m_temporalUpscalerOptions = options;
        if (m_rhiRenderService)
            m_rhiRenderService->SetTemporalUpscalerOptions(options);
    }

    void ViewportPanel::ReleaseRegisteredTexture()
    {
        if (m_registeredTexture.IsValid())
            EditorShell::GetInstance().GetPanelManager().UnregisterTexture(m_registeredTexture);
        m_registeredTexture = {};
        m_registeredRhiTexture = {};
    }

    void ViewportPanel::Initialize()
    {
        m_renderScale = glm::clamp(m_config.initialRenderScale, kMinRenderScale, kMaxRenderScale);
        m_outputExtent = {kDefaultViewportWidth, kDefaultViewportHeight};
        m_scaledExtent = ScaleExtent(m_outputExtent, m_renderScale);

        // Renderer creation is deferred until this viewport is actually rendered: docked/hidden viewports
        // otherwise compile a full duplicate Vulkan pipeline set during editor startup.
    }

    bool ViewportPanel::IsSnapActiveNow() const
    {
        return IsSnapActive(m_enableSnap, ImGui::GetIO().KeyCtrl);
    }

    void ViewportPanel::SyncToolPreferences()
    {
        if (!m_config.editorViewport)
            return;
        auto &settings = EditorSettings::Get();
        if (!m_savedToolPreferences)
        {
            const auto loaded = LoadViewportToolPreferences(settings);
            m_gizmoOperation = loaded.tool == ViewportToolPreferences::Tool::Rotate  ? ImGuizmo::ROTATE
                               : loaded.tool == ViewportToolPreferences::Tool::Scale ? ImGuizmo::SCALE
                                                                                     : ImGuizmo::TRANSLATE;
            m_gizmoMode = loaded.localSpace ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
            m_enableSnap = loaded.snap;
            m_translateSnap = glm::vec3(loaded.moveSnap[0], loaded.moveSnap[1], loaded.moveSnap[2]);
            m_rotateSnapDegrees = loaded.rotateSnapDegrees;
            m_scaleSnap = loaded.scaleSnap;
            m_showGrid = loaded.showGrid;
            m_savedToolPreferences = loaded;
            return;
        }
        ViewportToolPreferences current;
        current.tool = m_gizmoOperation == ImGuizmo::ROTATE  ? ViewportToolPreferences::Tool::Rotate
                       : m_gizmoOperation == ImGuizmo::SCALE ? ViewportToolPreferences::Tool::Scale
                                                             : ViewportToolPreferences::Tool::Move;
        current.localSpace = m_gizmoMode == ImGuizmo::LOCAL;
        current.snap = m_enableSnap;
        current.moveSnap = {m_translateSnap.x, m_translateSnap.y, m_translateSnap.z};
        current.rotateSnapDegrees = m_rotateSnapDegrees;
        current.scaleSnap = m_scaleSnap;
        current.showGrid = m_showGrid;
        if (current != *m_savedToolPreferences)
        {
            SaveViewportToolPreferences(settings, current);
            m_savedToolPreferences = current;
        }
    }

    void ViewportPanel::DrawCameraSpeedToast(const ImVec2 &viewportMin, const ImVec2 &viewportMax) const
    {
        const auto &camera = EditorShell::GetInstance().GetEditorCamera();
        if (camera.speedToastSeconds <= 0.0f)
            return;
        char text[64];
        std::snprintf(text, sizeof(text), "Fly speed %.2gx  (%.3g m/s)", camera.speedAdjustment, camera.moveSpeed * camera.speedAdjustment);
        const float alpha = (std::min)(camera.speedToastSeconds / 0.3f, 1.0f); // Fades over the last 0.3 s.
        const ImVec2 size = ImGui::CalcTextSize(text);
        const ImVec2 min((viewportMin.x + viewportMax.x - size.x) * 0.5f, viewportMax.y - size.y - 48.0f);
        auto *draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(viewportMin, viewportMax, true);
        draw->AddRectFilled(ImVec2(min.x - 10.0f, min.y - 6.0f), ImVec2(min.x + size.x + 10.0f, min.y + size.y + 6.0f),
                            IM_COL32(32, 33, 36, static_cast<int>(220 * alpha)), 6.0f);
        draw->AddText(min, IM_COL32(230, 232, 236, static_cast<int>(255 * alpha)), text);
        draw->PopClipRect();
    }

    void ViewportPanel::Render()
    {
        SyncToolPreferences();
        m_isViewportHovered = false;
        m_isViewportFocused = false;
        m_viewportSize = glm::vec2(0.0f);

        if (m_outputExtent.IsEmpty())
            return;

        const ImVec2 panelSize = ImGui::GetContentRegionAvail();
        const int newWidth = static_cast<int>(panelSize.x);
        const int newHeight = static_cast<int>(panelSize.y);

        if (newWidth <= 0 || newHeight <= 0)
        {
            return;
        }

        if (newWidth != m_pendingWidth || newHeight != m_pendingHeight)
        {
            m_pendingWidth = newWidth;
            m_pendingHeight = newHeight;
            m_resizeStableFrames = 0;
        }
        const ViewportExtent panelExtent{newWidth, newHeight};
        if (panelExtent != m_outputExtent && ++m_resizeStableFrames >= kResizeDebounceFrames)
            m_outputExtent = panelExtent;
        if (const auto scaled = ScaleExtent(panelExtent, m_renderScale);
            scaled != m_scaledExtent && m_resizeStableFrames >= kResizeDebounceFrames)
            m_scaledExtent = scaled;

        const auto renderExtent = GetRenderExtent();
        const EditorTextureDescriptor viewportTexture{
            .device = m_rhiRenderService ? m_rhiRenderService->GetRenderDevice() : nullptr,
            .texture = m_rhiViewportTexture,
            .width = static_cast<std::uint32_t>(renderExtent.width),
            .height = static_cast<std::uint32_t>(renderExtent.height)};
        if (m_rhiViewportTexture != m_registeredRhiTexture || !m_registeredTexture.IsValid())
        {
            ReleaseRegisteredTexture();
            m_registeredTexture = EditorShell::GetInstance().GetPanelManager().RegisterTexture(viewportTexture);
            m_registeredRhiTexture = m_rhiViewportTexture;
        }
        if (m_registeredTexture.IsValid())
            EditorShell::GetInstance().GetPanelManager().UpdateTexture(m_registeredTexture, viewportTexture);
        const auto imguiTexture = EditorShell::GetInstance().GetPanelManager().GetImGuiTextureId(m_registeredTexture);
        ImTextureID texId = static_cast<ImTextureID>(imguiTexture);
        ImVec2 imageSize = ImVec2(panelSize.x, panelSize.y);
        // A missing/stale registration must not emit an invalid Vulkan binding.
        if (imguiTexture != 0)
            ImGui::Image(texId, imageSize, ImVec2(0, 1), ImVec2(1, 0));
        else
            ImGui::Dummy(imageSize);
        const ImVec2 viewportMin = ImGui::GetItemRectMin();
        const ImVec2 viewportMax = ImGui::GetItemRectMax();
        if (m_config.editorViewport && m_hasEditorCameraData)
            DrawGameplayDebug(m_editorCameraData, viewportMin, imageSize);
        else if (!m_config.editorViewport && m_hasGameDebugCamera)
            DrawGameplayDebug(m_gameDebugCamera, viewportMin, imageSize);
        if (m_rhiRenderService && m_rhiRenderService->IsInitialized())
        {
            // Keep operational diagnostics in View; reserve the canvas for authoring.
            const char *backend = m_activeRhiVulkan ? "Vulkan" : "inactive";
            const std::string status = std::string(backend) + "  /  " + std::to_string(m_rhiDrawCount) + " draws";
            const ImVec2 textSize = ImGui::CalcTextSize(status.c_str());
            const ImVec2 statusMin(viewportMin.x + 8.0f, viewportMax.y - textSize.y - 14.0f);
            auto *draw = ImGui::GetWindowDrawList();
            draw->PushClipRect(viewportMin, viewportMax, true);
            draw->AddRectFilled(ImVec2(statusMin.x - 5, statusMin.y - 3),
                                ImVec2(statusMin.x + textSize.x + 5, statusMin.y + textSize.y + 3),
                                IM_COL32(32, 33, 36, 210), 3.0f);
            draw->AddText(statusMin, IM_COL32(166, 170, 178, 255), status.c_str());
            // Lights past the shading budget go dark without this: name the cost so it is never silent.
            const auto dropped = m_rhiRenderService->GetTimingStats().droppedLocalLights;
            float warningX = statusMin.x + textSize.x + 16.0f;
            if (dropped > 0)
            {
                const std::string warning = std::to_string(dropped) + (dropped == 1 ? " light" : " lights") + " over budget";
                const ImVec2 warningSize = ImGui::CalcTextSize(warning.c_str());
                const ImVec2 warningMin(warningX, statusMin.y);
                warningX += warningSize.x + 16.0f;
                const ImVec2 warningMax(warningMin.x + warningSize.x + 5, warningMin.y + warningSize.y + 3);
                draw->AddRectFilled(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax, IM_COL32(74, 52, 20, 225), 3.0f);
                draw->AddText(warningMin, IM_COL32(255, 196, 92, 255), warning.c_str());
                if (ImGui::IsMouseHoveringRect(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax))
                    ImGui::SetTooltip("This view shades the %d most important local lights (brightest at the camera,\n"
                                      "those in view first). %zu more light the view but are left unlit.\n"
                                      "Lower their Range (0 = Auto), turn off distant ones, or bake them (Light Mode: Baked).",
                                      PLUTO_MAX_LOCAL_LIGHTS, dropped);
            }
            // Shadow casters past the local shadow budget shine through walls: name them.
            if (const auto shadows = m_rhiRenderService->GetTimingStats().droppedLocalShadows; shadows > 0)
            {
                const std::string warning = std::to_string(shadows) + (shadows == 1 ? " shadow" : " shadows") + " over budget";
                const ImVec2 warningSize = ImGui::CalcTextSize(warning.c_str());
                const ImVec2 warningMin(warningX, statusMin.y);
                warningX += warningSize.x + 16.0f;
                const ImVec2 warningMax(warningMin.x + warningSize.x + 5, warningMin.y + warningSize.y + 3);
                draw->AddRectFilled(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax, IM_COL32(74, 52, 20, 225), 3.0f);
                draw->AddText(warningMin, IM_COL32(255, 196, 92, 255), warning.c_str());
                if (ImGui::IsMouseHoveringRect(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax))
                    ImGui::SetTooltip("%zu shadow-casting point or spot lights have no shadow map this frame: the\n"
                                      "most important %zu share the local shadow atlas (Graphics Quality: Shadowed\n"
                                      "local lights caps it). Turn off Casts Shadows on lights that do not need it,\n"
                                      "or lower their Range (0 = Auto) so less important ones stop competing.",
                                      shadows, m_rhiRenderService->GetTimingStats().localShadowMaps);
            }
            // Spots whose cookie found no atlas layer shine uncookied: say so rather than drop it quietly.
            if (const auto cookies = m_rhiRenderService->GetTimingStats().overflowedLightCookies; cookies > 0)
            {
                const std::string warning = std::to_string(cookies) + (cookies == 1 ? " cookie" : " cookies") + " over budget";
                const ImVec2 warningSize = ImGui::CalcTextSize(warning.c_str());
                const ImVec2 warningMin(warningX, statusMin.y);
                warningX += warningSize.x + 16.0f;
                const ImVec2 warningMax(warningMin.x + warningSize.x + 5, warningMin.y + warningSize.y + 3);
                draw->AddRectFilled(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax, IM_COL32(74, 52, 20, 225), 3.0f);
                draw->AddText(warningMin, IM_COL32(255, 196, 92, 255), warning.c_str());
                if (ImGui::IsMouseHoveringRect(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax))
                    ImGui::SetTooltip("A frame lights with up to %d different cookie textures. %u more spot lights\n"
                                      "use other cookies and shine without them. Share cookie textures between\n"
                                      "lights, or clear the Cookie of lights that do not need one.",
                                      PLUTO_LIGHT_COOKIE_CAPACITY, unsigned(cookies));
            }
            // Level-sized meshes that are not Static are missing from DDGI's scene, so the sky lights the rooms they
            // enclose: name them. Smaller moving props left out are the policy working and stay unmentioned here.
            if (const auto &stats = m_rhiRenderService->GetTimingStats(); stats.giExcludedLargeMeshes > 0)
            {
                const auto large = stats.giExcludedLargeMeshes;
                const std::string warning = std::to_string(large) + (large == 1 ? " large mesh" : " large meshes") + " not in GI";
                const ImVec2 warningSize = ImGui::CalcTextSize(warning.c_str());
                const ImVec2 warningMin(warningX, statusMin.y);
                warningX += warningSize.x + 16.0f;
                const ImVec2 warningMax(warningMin.x + warningSize.x + 5, warningMin.y + warningSize.y + 3);
                draw->AddRectFilled(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax, IM_COL32(74, 52, 20, 225), 3.0f);
                draw->AddText(warningMin, IM_COL32(255, 196, 92, 255), warning.c_str());
                if (ImGui::IsMouseHoveringRect(ImVec2(warningMin.x - 5, warningMin.y - 3), warningMax))
                    ImGui::SetTooltip("DDGI builds its scene from Static meshes once a scene has any. %zu meshes that\n"
                                      "are not Static are left out (%zu of them %.0f m or more across), so its rays pass\n"
                                      "through them: walls and roofs left out let the sky light the rooms inside.\n"
                                      "Tick Static on level geometry (walls, floors, roofs). Moving objects stay\n"
                                      "non-static and are meant to be left out.",
                                      stats.giExcludedMeshes, large, 2.0f * render::VctLargeExcludedMeshRadius);
            }
            draw->PopClipRect();
        }
        if (m_config.editorViewport)
            DrawCameraSpeedToast(viewportMin, viewportMax);
        PlayModeToolbar::DrawViewportFrame(*ImGui::GetWindowDrawList(), viewportMin, viewportMax, m_playState);
        if (m_rhiRenderService && !m_rhiRenderService->GetLastRenderError().empty())
        {
            const auto &error = m_rhiRenderService->GetLastRenderError();
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                ImVec2(viewportMin.x + 56, viewportMin.y + 90), IM_COL32(255, 130, 110, 255),
                error.c_str(), nullptr, std::max(80.0f, imageSize.x - 24));
        }
        m_platformViewport = ImGui::GetWindowViewport()->ID;
        m_viewportMin = glm::vec2(viewportMin.x, viewportMin.y);
        m_viewportSize = glm::vec2(imageSize.x, imageSize.y);
        const ImVec2 mousePosition = ImGui::GetIO().MousePos;
        const bool mouseInsideViewport =
            mousePosition.x >= viewportMin.x && mousePosition.x <= viewportMax.x &&
            mousePosition.y >= viewportMin.y && mousePosition.y <= viewportMax.y;
        m_isViewportHovered = mouseInsideViewport &&
                              ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                                     ImGuiHoveredFlags_RootAndChildWindows);
        // Alt + left-drag is reserved for camera navigation (orbit, or trackpad look). Do not
        // turn the start of that gesture into a scene selection/edit click.
        const bool viewportClicked = mouseInsideViewport && !ImGui::GetIO().KeyAlt &&
                                     ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        m_isViewportFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

        if (m_config.editorViewport && ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(kContentBrowserAssetDragDropPayload, ImGuiDragDropFlags_AcceptBeforeDelivery))
            {
                const std::string reference = payload->Data && payload->DataSize > 0
                    ? std::string(static_cast<const char *>(payload->Data), payload->DataSize - 1) : std::string{};
                const auto assetType = assets::Project::GetAssetTypeForReference(reference);
                if (assetType == assets::ProjectAssetType::Material && payload->IsDelivery())
                {
                    auto &editorShell = EditorShell::GetInstance();
                    auto &engine = editorShell.GetEngine();
                    auto *material = engine.GetAssetManager().LoadMaterialAsset(reference);
                    auto &editorCamera = editorShell.GetEditorCamera();
                    const glm::mat4 cameraTransform =
                        glm::translate(glm::mat4(1.0f), editorCamera.position) *
                        glm::rotate(glm::mat4(1.0f), glm::radians(editorCamera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
                        glm::rotate(glm::mat4(1.0f), glm::radians(editorCamera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
                    const render::CameraData cameraData = editorCamera.camera.GetCameraDataForTransform(
                        cameraTransform, m_outputExtent.width, m_outputExtent.height);

                    std::size_t submeshIndex = std::numeric_limits<std::size_t>::max();
                    auto *entity = PickEntity(engine.GetScene(), cameraData, viewportMin, imageSize, nullptr, &submeshIndex);
                    auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
                    if (material && meshComponent &&
                        meshComponent->GetMesh() &&
                        submeshIndex < meshComponent->GetMesh()->GetSubmeshCount())
                    {
                        editorShell.ExecuteSceneEdit(
                            "Assign Material",
                            [entity, meshComponent, submeshIndex, material, reference]()
                            {
                                meshComponent->SetMaterialForSubmesh(submeshIndex, material);
                                meshComponent->SetMaterialAssetForSubmesh(submeshIndex, reference);
                                entity->AddPrefabOverride(
                                    "Component:MeshComponent:SubmeshOverrides." +
                                    std::to_string(submeshIndex) + ".MaterialAsset");
                            });
                        editorShell.SetSelectedEntity(entity);
                    }
                    else if (!material)
                    {
                        editorShell.Log(EditorShell::ConsoleSeverity::Error, "Failed to load material: " + reference);
                    }
                }
                else if (assetType == assets::ProjectAssetType::Prefab || assetType == assets::ProjectAssetType::Mesh ||
                         assetType == assets::ProjectAssetType::Model)
                {
                    auto &shell = EditorShell::GetInstance();
                    if (!shell.GetEngine().IsRuntimeRunning() &&
                        (m_placement->attemptedReference != reference ||
                         m_placement->sceneRevision != shell.GetSceneRevision() || m_placement->project != shell.GetProject()))
                    {
                        m_placement->attemptedReference = reference;
                        m_placement->options = SurfacePlacementOptions{};
                        m_placement->lastSurfaceHit.reset();
                        m_placement->session.Begin(reference, shell.GetEngine().GetAssetManager(), m_placement->error, shell.GetProject());
                        m_placement->sceneRevision = shell.GetSceneRevision();
                        m_placement->project = shell.GetProject();
                        m_placement->parentId = 0;
                        m_placement->waitForRelease = true;
                    }
                    if (payload->IsDelivery() && m_placement->session.IsActive())
                        m_placement->placeOnDrop = true;
                }

            }
            ImGui::EndDragDropTarget();
        }

        bool controlsHovered = false;
        if (m_panelControlsEnabled)
        {
            controlsHovered = RenderViewportSettingsOverlay(viewportMin, imageSize);
            if (m_config.editorViewport)
            {
                controlsHovered = RenderViewSelectionGizmo(viewportMin, imageSize) || controlsHovered;
                controlsHovered = m_foliageTool.RenderToolBar(EditorShell::GetInstance(), viewportMin, imageSize, m_platformViewport) || controlsHovered;
                controlsHovered = m_terrainTool.RenderToolBar(EditorShell::GetInstance(), viewportMin, imageSize, m_platformViewport) || controlsHovered;
            }
            m_isViewportHovered = m_isViewportHovered && !controlsHovered;
        }

        if (m_config.editorViewport)
        {
            RenderEditorOverlays(viewportMin, imageSize, viewportClicked, controlsHovered);
        }
    }

    bool ViewportPanel::RenderViewportSettingsOverlay(const ImVec2 &viewportMin, const ImVec2 &viewportSize)
    {
        // Hovering the viewport is enough (no click needed first), but tool keys never act while another
        // panel is being used, such as typing W into a hierarchy search after leaving its text field.
        const bool allowEditorViewportHotkeys =
            m_config.editorViewport && (m_isViewportHovered || m_isViewportFocused) &&
            !ImGui::GetIO().WantTextInput && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeySuper;

        if (allowEditorViewportHotkeys && !m_editorMovementEnabled)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_W))
            {
                m_gizmoOperation = ImGuizmo::TRANSLATE;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_E))
            {
                m_gizmoOperation = ImGuizmo::ROTATE;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_R))
            {
                m_gizmoOperation = ImGuizmo::SCALE;
            }
        }
        if (allowEditorViewportHotkeys && ImGui::IsKeyPressed(ImGuiKey_F))
        {
            EditorShell::GetInstance().FrameSelectedEntity();
        }

        auto &renderScene = EditorShell::GetInstance().GetEngine().GetRenderScene();
        int debugView = static_cast<int>(renderScene.GetPostProcessDebugView());

        // Normalized anchors and a matching pivot allow independent control islands
        // anywhere in the image, including detached editor platform windows.
        bool hovered = false;
        bool overlayPopupOpen = false;
        const float unit = ImGui::GetFontSize() / 13.0f;
        const float buttonSize = 28.0f * unit;
        ViewportOverlayLayout *currentLayout = nullptr;
        const auto beginControls = [&](const char *id, ImVec2 anchor, ImVec2 offset)
        {
            const std::string name = std::string("##ViewportControls") + id + m_config.name;
            currentLayout = &GetViewportOverlayLayout(name);
            const auto &layout = *currentLayout;
            const ImVec2 freeSpace(std::max(0.0f, viewportSize.x - layout.lastSize.x),
                                   std::max(0.0f, viewportSize.y - layout.lastSize.y));
            ImGui::SetNextWindowViewport(m_platformViewport);
            if (layout.customized)
                ImGui::SetNextWindowPos(ImVec2(viewportMin.x + freeSpace.x * layout.fraction.x,
                                              viewportMin.y + freeSpace.y * layout.fraction.y), ImGuiCond_Always);
            else
                ImGui::SetNextWindowPos(ImVec2(viewportMin.x + viewportSize.x * anchor.x + offset.x * unit,
                                              viewportMin.y + viewportSize.y * anchor.y + offset.y * unit),
                                        ImGuiCond_Always, anchor);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2 * unit, 2 * unit));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1 * unit, 1 * unit));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.0f * unit);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f * unit);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6 * unit, 4 * unit));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(38, 39, 42, 245));
            ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(75, 77, 82, 220));
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(58, 60, 64, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(78, 82, 89, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(59, 96, 133, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(218, 222, 228, 255));
            ImGui::Begin(name.c_str(), nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                ImGuiWindowFlags_NoFocusOnAppearing);
            const bool vertical = std::string_view(id) == "Transform";
            const ImVec2 gripSize = vertical ? ImVec2(buttonSize, 12 * unit) : ImVec2(12 * unit, buttonSize);
            ImGui::InvisibleButton("##DragHandle", gripSize);
            const ImVec2 gripMin = ImGui::GetItemRectMin();
            const ImVec2 glyphSize = ImGui::CalcTextSize(icons::Grip);
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(gripMin.x + (gripSize.x - glyphSize.x) * 0.5f,
                       gripMin.y + (gripSize.y - glyphSize.y) * 0.5f),
                ImGui::IsItemHovered() ? IM_COL32(216, 225, 237, 255) : IM_COL32(132, 139, 150, 255), icons::Grip);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                ImGui::SetTooltip("Drag to reposition. Double-click to reset.");
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    currentLayout->customized = false;
                    SaveViewportOverlayLayout();
                }
            }
            if (ImGui::IsItemActivated())
            {
                const ImVec2 pos = ImGui::GetWindowPos();
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                currentLayout->grabOffset = ImVec2(mouse.x - pos.x, mouse.y - pos.y);
            }
            if (ImGui::IsItemActive())
            {
                hovered = true;
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    const ImVec2 size = ImGui::GetWindowSize();
                    const ImVec2 available(std::max(0.0f, viewportSize.x - size.x),
                                           std::max(0.0f, viewportSize.y - size.y));
                    const ImVec2 mouse = ImGui::GetIO().MousePos;
                    const ImVec2 offset(std::clamp(mouse.x - currentLayout->grabOffset.x - viewportMin.x, 0.0f, available.x),
                                        std::clamp(mouse.y - currentLayout->grabOffset.y - viewportMin.y, 0.0f, available.y));
                    // Preserve a coordinate when the viewport is temporarily too small.
                    if (available.x > 0) currentLayout->fraction.x = offset.x / available.x;
                    if (available.y > 0) currentLayout->fraction.y = offset.y / available.y;
                    currentLayout->customized = true;
                    ImGui::SetWindowPos(ImVec2(viewportMin.x + offset.x, viewportMin.y + offset.y));
                }
            }
            if (ImGui::IsItemDeactivated() && currentLayout->customized) SaveViewportOverlayLayout();
            if (!vertical) ImGui::SameLine();
        };
        const auto endControls = [&]()
        {
            hovered |= ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup |
                                              ImGuiHoveredFlags_ChildWindows);
            currentLayout->lastSize = ImGui::GetWindowSize();
            const ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 maxPos(viewportMin.x + std::max(0.0f, viewportSize.x - currentLayout->lastSize.x),
                                viewportMin.y + std::max(0.0f, viewportSize.y - currentLayout->lastSize.y));
            ImGui::SetWindowPos(ImVec2(std::clamp(pos.x, viewportMin.x, maxPos.x),
                                      std::clamp(pos.y, viewportMin.y, maxPos.y)));
            ImGui::End();
            ImGui::PopStyleColor(6);
            ImGui::PopStyleVar(6);
        };
        const auto toolButton = [&](const char *id, const char *icon, const char *tooltip, bool active,
                                    const char *label = nullptr, bool dropdown = false)
        {
            const float labelWidth = label ? ImGui::CalcTextSize(label).x + 7 * unit : 0;
            const float width = buttonSize + labelWidth + (dropdown ? 12 * unit : 0);
            ImGui::PushStyleColor(ImGuiCol_Button, active ? IM_COL32(59, 96, 133, 255) : IM_COL32(58, 60, 64, 255));
            const bool pressed = ImGui::Button(id, ImVec2(width, buttonSize));
            ImGui::PopStyleColor();
            auto *draw = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 c(min.x + buttonSize * 0.5f, min.y + buttonSize * 0.5f);
            const ImU32 color = IM_COL32(222, 227, 234, 255);
            const ImVec2 iconSize = ImGui::CalcTextSize(icon);
            draw->AddText(ImVec2(c.x - iconSize.x * 0.5f, c.y - iconSize.y * 0.5f), color, icon);
            if (label) draw->AddText(ImVec2(min.x + buttonSize, c.y - ImGui::GetFontSize() * 0.5f), color, label);
            if (dropdown)
            {
                const ImVec2 chevronSize = ImGui::CalcTextSize(icons::Chevron);
                draw->AddText(ImVec2(min.x + width - 8 * unit - chevronSize.x * 0.5f,
                                    c.y - chevronSize.y * 0.5f), IM_COL32(170, 176, 185, 255), icons::Chevron);
            }
            if (active)
                draw->AddRectFilled(ImVec2(min.x + 1, min.y + 4 * unit),
                                    ImVec2(min.x + 3 * unit, min.y + buttonSize - 4 * unit), IM_COL32(124, 184, 241, 255), unit);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
            return pressed;
        };
        if (m_config.editorViewport)
        {
            beginControls("Transform", ImVec2(0, 0), ImVec2(8, 48));
            if (toolButton("##Move", icons::Move, "Move (W)", m_gizmoOperation == ImGuizmo::TRANSLATE))
                m_gizmoOperation = ImGuizmo::TRANSLATE;
            if (toolButton("##Rotate", icons::Rotate, "Rotate (E)", m_gizmoOperation == ImGuizmo::ROTATE))
                m_gizmoOperation = ImGuizmo::ROTATE;
            if (toolButton("##Scale", icons::Scale, "Scale (R)", m_gizmoOperation == ImGuizmo::SCALE))
                m_gizmoOperation = ImGuizmo::SCALE;
            ImGui::Separator();
            if (toolButton("##Space", icons::Space, m_gizmoMode == ImGuizmo::LOCAL ? "Local space / transform settings" : "World space / transform settings", m_gizmoMode == ImGuizmo::LOCAL))
            {
                ImGui::OpenPopup("TransformPopup");
            }
            if (ImGui::BeginPopup("TransformPopup"))
            {
                overlayPopupOpen = true;
                if (ImGui::MenuItem("Move", "W", m_gizmoOperation == ImGuizmo::TRANSLATE))
                {
                    m_gizmoOperation = ImGuizmo::TRANSLATE;
                }
                if (ImGui::MenuItem("Rotate", "E", m_gizmoOperation == ImGuizmo::ROTATE))
                {
                    m_gizmoOperation = ImGuizmo::ROTATE;
                }
                if (ImGui::MenuItem("Scale", "R", m_gizmoOperation == ImGuizmo::SCALE))
                {
                    m_gizmoOperation = ImGuizmo::SCALE;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Local Space", nullptr, m_gizmoMode == ImGuizmo::LOCAL))
                {
                    m_gizmoMode = ImGuizmo::LOCAL;
                }
                if (ImGui::MenuItem("World Space", nullptr, m_gizmoMode == ImGuizmo::WORLD))
                {
                    m_gizmoMode = ImGuizmo::WORLD;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Frame Selected", "F"))
                {
                    EditorShell::GetInstance().FrameSelectedEntity();
                }
                ImGui::EndPopup();
            }

            if (toolButton("##Frame", icons::Frame, "Frame selected (F)", false))
                EditorShell::GetInstance().FrameSelectedEntity();
            endControls();
        }
        beginControls("View", ImVec2(0, 0), ImVec2(8, 8));

        if (toolButton("##View", icons::View, "View options and render diagnostics", false,
                       viewportSize.x > 420 * unit ? "View" : nullptr, true))
        {
            ImGui::OpenPopup("ViewPopup");
        }
        if (ImGui::BeginPopup("ViewPopup"))
        {
            overlayPopupOpen = true;
            if (m_config.editorViewport)
            {
                ImGui::TextDisabled("Active: %s", m_activeRhiVulkan ? "Vulkan RHI (editor compositor import)" : "no renderer");
                ImGui::TextDisabled("Visible commands: %zu, draws: %zu", m_rhiSceneCommandCount, m_rhiDrawCount);
                ImGui::TextDisabled("%s", m_vulkanStatus.c_str());
                if (m_rhiRenderService)
                {
                    const auto &upscaler = m_rhiRenderService->GetTemporalUpscalerStatus();
                    if (upscaler.requested)
                    {
                        ImGui::TextDisabled("%s: %s", TemporalUpscalerLabel(upscaler.options.technology),
                                            upscaler.active ? "Active" : "Fallback");
                        ImGui::TextDisabled("Internal: %u x %u -> Output: %u x %u",
                                            upscaler.renderSize.width, upscaler.renderSize.height,
                                            upscaler.outputSize.width, upscaler.outputSize.height);
                        if (upscaler.nativeInput)
                            ImGui::TextWrapped("Native input: this viewport is too small for the requested mode to reduce raster resolution safely.");
                        if (!upscaler.active && !upscaler.reason.empty())
                            ImGui::TextWrapped("Reason: %s", upscaler.reason.c_str());
                    }
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("The project graphics backend is authoritative for scene geometry.");
                ImGui::Separator();
                ImGui::MenuItem("Grid", nullptr, &m_showGrid);
                ImGui::MenuItem("Debug Shapes", nullptr, &m_showDebugShapes);
                ImGui::MenuItem("Entity Icons", nullptr, &m_showEntityIcons);
                ImGui::MenuItem("Selection Outline", nullptr, &m_showSelectionOutline);
                ImGui::MenuItem("Navigation Mesh", nullptr, &m_showNavigation);
                ImGui::MenuItem("Selected Agent Path", nullptr, &m_showAgentPaths);
                ImGui::Separator();
            }
            ImGui::TextUnformatted("Debug View");
            ImGui::Separator();
            for (int viewIndex = 0; viewIndex < IM_ARRAYSIZE(kDebugViewLabels); ++viewIndex)
            {
                if (ImGui::MenuItem(kDebugViewLabels[viewIndex], nullptr, debugView == viewIndex))
                {
                    renderScene.SetPostProcessDebugView(static_cast<render::PostProcessDebugView>(viewIndex));
                    debugView = viewIndex;
                }
            }
            ImGui::EndPopup();
        }

        endControls();
        beginControls("Quality", ImVec2(1, 0), ImVec2(-8, 8));
        if (toolButton("##Quality", icons::Quality, "Graphics quality and render resolution", false, nullptr, true))
        {
            ImGui::OpenPopup("QualityPopup");
        }
        if (ImGui::BeginPopup("QualityPopup"))
        {
            overlayPopupOpen = true;
            if (m_rhiRenderService)
            {
                const auto &quality = m_rhiRenderService->GetGraphicsQuality();
                int preset = quality.enabled ? 5 : 0;
                if (quality.enabled)
                    for (int index = 0; index < 4; ++index)
                        if (quality == core::Engine::GetInstance().GetRhiRenderService().GetGraphicsPreset(static_cast<render::GraphicsPreset>(index)))
                            preset = index + 1;
                ImGui::BeginDisabled(!m_rhiRenderService->IsInitialized());
                ImGui::SetNextItemWidth(180.0f);
                if (ImGui::BeginCombo("Graphics preset", preset == 5 ? "Custom" :
                    std::array<const char *, 5>{"Scene settings", "Low", "Medium", "High", "Ultra"}[preset]))
                {
                    constexpr std::array<const char *, 5> names{"Scene settings", "Low", "Medium", "High", "Ultra"};
                    for (int index = 0; index < static_cast<int>(names.size()); ++index)
                        if (ImGui::Selectable(names[index], preset == index))
                        {
                            const auto selected = index == 0 ? render::GraphicsQuality{} :
                                core::Engine::GetInstance().GetRhiRenderService().GetGraphicsPreset(static_cast<render::GraphicsPreset>(index - 1));
                            auto &engine = core::Engine::GetInstance();
                            if (!m_config.editorViewport && engine.IsRuntimeRunning())
                            {
                                engine.GetRhiRenderService().SetGraphicsQuality(selected);
                                m_rhiRenderService->SetRuntimeGraphicsQuality(selected);
                            }
                            else m_rhiRenderService->SetGraphicsQuality(selected);
                        }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                ImGui::Separator();
            }
            const auto upscaler = m_rhiRenderService
                                      ? m_rhiRenderService->GetTemporalUpscalerStatus()
                                      : render::TemporalUpscalerStatus{};
            if (m_temporalUpscalerOptions.technology != render::rhi::TemporalUpscaler::None)
            {
                ImGui::Text("Upscaler: %s (%s)",
                            TemporalUpscalerLabel(m_temporalUpscalerOptions.technology),
                            upscaler.active ? "Active" : "Fallback");
                ImGui::TextDisabled("Internal: %u x %u", upscaler.renderSize.width, upscaler.renderSize.height);
                ImGui::TextDisabled("Output: %u x %u", upscaler.outputSize.width, upscaler.outputSize.height);
                if (upscaler.nativeInput)
                    ImGui::TextWrapped("Native input: temporal reconstruction is active, but this viewport is too small to provide an upscaling performance benefit.");
                ImGui::TextDisabled("Sharpness: %.2f", m_temporalUpscalerOptions.sharpness);
                if (m_temporalUpscalerOptions.quality == render::rhi::UpscalerQuality::UltraPerformance)
                    ImGui::TextWrapped("Ultra Performance renders at one third resolution per axis. Quality or Balanced is recommended for a docked editor viewport.");
                if (!upscaler.active && !upscaler.reason.empty())
                    ImGui::TextWrapped("Reason: %s", upscaler.reason.c_str());
            }
            else
            {
                if (ImGui::SmallButton("Performance"))
                {
                    m_renderScale = 0.75f;
                    m_resizeStableFrames = kResizeDebounceFrames;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Balanced"))
                {
                    m_renderScale = 0.85f;
                    m_resizeStableFrames = kResizeDebounceFrames;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Native"))
                {
                    m_renderScale = 1.0f;
                    m_resizeStableFrames = kResizeDebounceFrames;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Supersample"))
                {
                    m_renderScale = 1.5f;
                    m_resizeStableFrames = kResizeDebounceFrames;
                }
                ImGui::SetNextItemWidth(180.0f);
                if (ImGui::SliderFloat("Render Scale", &m_renderScale, kMinRenderScale, kMaxRenderScale, "%.2fx"))
                {
                    m_renderScale = glm::clamp(m_renderScale, kMinRenderScale, kMaxRenderScale);
                    m_resizeStableFrames = kResizeDebounceFrames;
                }
                const int targetWidth = std::max(1, static_cast<int>(std::lround(viewportSize.x * m_renderScale)));
                const int targetHeight = std::max(1, static_cast<int>(std::lround(viewportSize.y * m_renderScale)));
                ImGui::TextDisabled("Target: %d x %d", targetWidth, targetHeight);
                ImGui::TextDisabled("Upscaler: Bilinear (%s)", m_renderScale < 0.999f ? "Active" : "Bypassed");
            }
            ImGui::EndPopup();
        }

        endControls();
        if (auto &editorShell = EditorShell::GetInstance();
            m_config.editorViewport && editorShell.IsEditingPrefab() && !editorShell.GetPrefabReturnScenePath().empty())
        {
            beginControls("Prefab", ImVec2(0.5f, 0), ImVec2(0, 8));
            const std::string backLabel = "Back to " + editorShell.GetPrefabReturnScenePath().stem().string();
            const std::string tooltip = "Return to " + editorShell.GetPrefabReturnScenePath().filename().string() +
                                        " (prefab instances update from the saved prefab)";
            ImGui::BeginDisabled(editorShell.GetEngine().IsRuntimeRunning());
            if (toolButton("##BackToScene", icons::ArrowLeft, tooltip.c_str(), false, backLabel.c_str()))
                editorShell.ReturnFromPrefab();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s %s", icons::PrefabAsset,
                                std::filesystem::path(editorShell.GetScene()->GetFilePath()).stem().string().c_str());
            endControls();
        }
        if (m_config.editorViewport)
        {
            beginControls("Tools", ImVec2(0, 0), ImVec2(48, 48));
            if (toolButton("##Grid", icons::Grid, "Show grid", m_showGrid)) m_showGrid = !m_showGrid;
            ImGui::SameLine();
            if (toolButton("##SnapToggle", icons::Snap, "Toggle transform snapping. Hold Ctrl while dragging to switch it for that drag.", m_enableSnap)) m_enableSnap = !m_enableSnap;
            ImGui::SameLine();
            if (ImGui::Button("##SnapSettings", ImVec2(16 * unit, buttonSize)))
            {
                ImGui::OpenPopup("SnapPopup");
            }
            const ImVec2 snapMin = ImGui::GetItemRectMin();
            const ImVec2 chevronSize = ImGui::CalcTextSize(icons::Chevron);
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(snapMin.x + 8 * unit - chevronSize.x * 0.5f,
                       snapMin.y + (buttonSize - chevronSize.y) * 0.5f),
                IM_COL32(185, 191, 200, 255), icons::Chevron);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Snap increments");
            if (ImGui::BeginPopup("SnapPopup"))
            {
                overlayPopupOpen = true;
                ImGui::MenuItem("Enabled", nullptr, &m_enableSnap);
                ImGui::BeginDisabled(!m_enableSnap);
                ImGui::SetNextItemWidth(210.0f);
                ImGui::DragFloat3("Move", &m_translateSnap.x, 0.05f, 0.01f, 100.0f, "%.2f");
                ImGui::SetNextItemWidth(160.0f);
                ImGui::DragFloat("Rotate", &m_rotateSnapDegrees, 0.5f, 0.1f, 180.0f, "%.1f deg");
                ImGui::SetNextItemWidth(160.0f);
                ImGui::DragFloat("Scale", &m_scaleSnap, 0.01f, 0.01f, 10.0f, "%.2f");
                ImGui::EndDisabled();
                ImGui::EndPopup();
            }

            ImGui::SameLine();
            if (toolButton("##Paint", icons::Paint, "Paint tools for the selected object", false, nullptr, true)) ImGui::OpenPopup("PaintPopup");
            if (ImGui::BeginPopup("PaintPopup"))
            {
                overlayPopupOpen = true;
                ImGui::TextDisabled("Selected object paint tools");
                if (auto *selectedEntity = EditorShell::GetInstance().GetSelectedEntity())
                {
                    if (const auto terrainTarget = TerrainEditTarget::Resolve(selectedEntity))
                    {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Terrain");
                        ImGui::SameLine();
                        DrawTerrainToolModeButtons(EditorShell::GetInstance().GetTerrainTool(), terrainTarget);
                    }
                    if (auto *foliageComponent = selectedEntity->GetComponent<scene::FoliageComponent>())
                    {
                        if (foliageComponent->IsEnabled())
                        {
                            ImGui::Separator();
                            ImGui::TextUnformatted("Foliage");
                            ImGui::SameLine();
                            DrawFoliageToolModeButtons(EditorShell::GetInstance().GetFoliageTool(), selectedEntity->GetID());
                        }
                    }
                }
                ImGui::EndPopup();
            }
            endControls();
        }

        return hovered || overlayPopupOpen;
    }

    bool ViewportPanel::RenderViewSelectionGizmo(const ImVec2 &viewportMin, const ImVec2 &viewportSize)
    {
        auto &camera = EditorShell::GetInstance().GetEditorCamera();
        const float unit = ImGui::GetFontSize() / 13.0f;
        const float gizmoRadius = 36.0f * unit;
        const ImVec2 center(viewportMin.x + viewportSize.x - 48 * unit,
                            viewportMin.y + std::min(86 * unit, viewportSize.y - gizmoRadius));
        const float axisLength = 25.0f * unit;
        const float endpointRadius = 9.0f * unit;

        glm::mat4 rotation = glm::rotate(glm::mat4(1.0f), glm::radians(camera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
        rotation = glm::rotate(rotation, glm::radians(camera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::mat3 viewRotation = glm::transpose(glm::mat3(rotation));

        struct AxisEndpoint
        {
            glm::vec3 direction;
            ImU32 color;
            const char *label;
        };
        const AxisEndpoint axes[] = {
            {{1.0f, 0.0f, 0.0f}, IM_COL32(235, 75, 75, 255), "X"},
            {{0.0f, 1.0f, 0.0f}, IM_COL32(90, 205, 105, 255), "Y"},
            {{0.0f, 0.0f, 1.0f}, IM_COL32(75, 135, 235, 255), "Z"},
            {{-1.0f, 0.0f, 0.0f}, IM_COL32(145, 55, 55, 255), "-X"},
            {{0.0f, -1.0f, 0.0f}, IM_COL32(55, 125, 65, 255), "-Y"},
            {{0.0f, 0.0f, -1.0f}, IM_COL32(45, 80, 145, 255), "-Z"},
        };

        auto *drawList = ImGui::GetWindowDrawList();
        drawList->AddCircleFilled(center, 3 * unit, IM_COL32(195, 202, 211, 255));

        struct ProjectedAxis
        {
            const AxisEndpoint *axis;
            ImVec2 endpoint;
            float depth;
        };
        ProjectedAxis projected[IM_ARRAYSIZE(axes)];
        for (int index = 0; index < IM_ARRAYSIZE(axes); ++index)
        {
            const glm::vec3 viewDirection = viewRotation * axes[index].direction;
            projected[index] = {&axes[index],
                                ImVec2(center.x + viewDirection.x * axisLength,
                                       center.y - viewDirection.y * axisLength),
                                viewDirection.z};
        }
        std::sort(std::begin(projected), std::end(projected),
                  [](const ProjectedAxis &left, const ProjectedAxis &right)
                  { return left.depth < right.depth; });

        bool hovered = false;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        for (const auto &item : projected)
        {
            const bool positive = item.axis->label[0] != '-';
            const float radius = positive ? endpointRadius : 5 * unit;
            drawList->AddLine(center, item.endpoint, item.axis->color, (positive ? 2.0f : 1.0f) * unit);
            const float dx = mouse.x - item.endpoint.x;
            const float dy = mouse.y - item.endpoint.y;
            const bool endpointHovered = ImGui::IsWindowHovered() &&
                dx * dx + dy * dy <= radius * radius;
            hovered = hovered || endpointHovered;
            drawList->AddCircleFilled(item.endpoint, radius,
                                      endpointHovered ? IM_COL32(245, 245, 245, 255) : item.axis->color);
            if (positive)
            {
                const ImVec2 textSize = ImGui::CalcTextSize(item.axis->label);
                drawList->AddText(ImVec2(item.endpoint.x - textSize.x * 0.5f, item.endpoint.y - textSize.y * 0.5f),
                                  IM_COL32(25, 28, 33, 255), item.axis->label);
            }
            if (endpointHovered) ImGui::SetTooltip("Look along %s axis", item.axis->label);
            if (endpointHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const glm::vec3 direction = item.axis->direction;
                if (direction.x > 0.5f)
                {
                    camera.yawDegrees = 90.0f;
                    camera.pitchDegrees = 0.0f;
                }
                else if (direction.x < -0.5f)
                {
                    camera.yawDegrees = -90.0f;
                    camera.pitchDegrees = 0.0f;
                }
                else if (direction.y > 0.5f)
                {
                    camera.yawDegrees = 0.0f;
                    camera.pitchDegrees = -90.0f;
                }
                else if (direction.y < -0.5f)
                {
                    camera.yawDegrees = 0.0f;
                    camera.pitchDegrees = 90.0f;
                }
                else if (direction.z > 0.5f)
                {
                    camera.yawDegrees = 0.0f;
                    camera.pitchDegrees = 0.0f;
                }
                else
                {
                    camera.yawDegrees = 180.0f;
                    camera.pitchDegrees = 0.0f;
                }
                FrameSceneOrthographic(EditorShell::GetInstance(), viewportSize);
            }
        }
        return hovered;
    }

    bool ViewportPanel::RenderSurfacePlacement(const render::CameraData &cameraData,
                                              const ImVec2 &viewportMin, const ImVec2 &viewportSize,
                                              bool viewportClicked, bool controlsHovered)
    {
        auto &shell = EditorShell::GetInstance();
        auto &state = *m_placement;
        if (!ImGui::GetDragDropPayload()) state.attemptedReference.clear();
        if (!state.session.IsActive() && state.error.empty()) return false;
        if (state.sceneRevision != shell.GetSceneRevision() || state.project != shell.GetProject() ||
            shell.GetEngine().IsRuntimeRunning())
        {
            state.session.Cancel();
            state.error.clear();
            return false;
        }
        if (!state.session.IsActive() && state.error.empty()) return false;
        if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            state.session.Cancel();
            state.error.clear();
            return true;
        }
        // Releasing a browser drag over the viewport places once (placeOnDrop) or, with Shift held, arms the
        // placement tool for further clicks. The release itself never counts as a click.
        if (state.waitForRelease && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::GetDragDropPayload())
            state.waitForRelease = false;

        ImGui::SetNextWindowPos(ImVec2(viewportMin.x + 12, viewportMin.y + 48), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(260, 0), ImVec2(360, std::max(120.0f, viewportSize.y - 60.0f)));
        ImGui::SetNextWindowBgAlpha(0.94f);
        ImGui::SetNextWindowViewport(m_platformViewport);
        ImGui::Begin("Surface Placement##Viewport", nullptr,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse);
        bool cancel = ImGui::Button("Finish / Cancel (Esc)");
        ImGui::TextUnformatted(state.session.GetReference().c_str());
        ImGui::SetNextItemWidth(140);
        ImGui::DragFloat("Yaw", &state.options.yawDegrees, 1.0f);
        ImGui::SetNextItemWidth(140);
        ImGui::DragFloat("Scale", &state.options.scaleFactor, 0.001f, 0.0001f, 100.0f, "%.4f");
        if (ImGui::Button("1x")) state.options.scaleFactor = 1;
        ImGui::SameLine();
        if (ImGui::Button("cm to m (0.01x)")) state.options.scaleFactor = 0.01f;
        const auto size = state.session.GetPreviewSize();
        ImGui::Text("World size: %.2f x %.2f x %.2f", size.x, size.y, size.z);
        ImGui::TextUnformatted("Animated assets preview in bind pose.");
        ImGui::SetNextItemWidth(140);
        ImGui::DragFloat("Surface offset", &state.options.surfaceOffset, 0.01f);
        ImGui::Checkbox("Align to surface normal", &state.options.alignToNormal);
        ImGui::Checkbox("Place pivot on surface", &state.options.usePivot);
        ImGui::Checkbox("Repeat placement", &state.repeat);
        ImGui::Checkbox("Snap world X/Z", &state.snap);
        if (state.snap)
        {
            ImGui::SetNextItemWidth(140);
            ImGui::DragFloat("Grid size", &state.gridSize, 0.1f, 0.01f, 1000.0f);
        }
        if (ImGui::Button("Parent to selection"))
            if (auto *selected = shell.GetSelectedEntity()) state.parentId = selected->GetID();
        ImGui::SameLine();
        if (ImGui::Button("Scene root")) state.parentId = 0;
        auto *scene = shell.GetScene();
        auto *parent = scene && state.parentId ? scene->FindEntityByID(state.parentId) : nullptr;
        ImGui::Text("Parent: %s", parent ? parent->GetName().c_str() : (state.parentId ? "Missing" : "Scene root"));
        ImGui::TextUnformatted("Release the drag, adjust settings, then click to place.");
        if (!state.error.empty()) ImGui::TextWrapped("%s", state.error.c_str());
        // Window hover alone can be false while an active widget owns the mouse.
        // The viewport click is computed geometrically before this window is drawn,
        // so explicitly exclude its entire rectangle and all active UI gestures.
        const ImVec2 controlsMin = ImGui::GetWindowPos();
        const ImVec2 controlsSize = ImGui::GetWindowSize();
        const bool placementControlsHovered = ImGui::IsMouseHoveringRect(controlsMin,
            ImVec2(controlsMin.x + controlsSize.x, controlsMin.y + controlsSize.y), false);
        const bool placementControlsActive = ImGui::IsAnyItemActive();
        ImGui::End();
        if (cancel)
        {
            state.session.Cancel(); state.error.clear();
            return true;
        }
        if (!scene || !state.session.IsActive()) return true;
        const auto previewSize = state.session.GetPreviewSize();
        state.session.InvalidatePose();
        std::optional<PlacementSurfaceHit> hit;
        bool cameraFallback = false;
        const bool editingControls = controlsHovered || placementControlsHovered || placementControlsActive ||
            ImGui::GetIO().WantTextInput;
        if (!editingControls && !ImGui::GetIO().KeyAlt &&
            !ImGui::GetIO().WantTextInput && (!state.parentId || parent))
        {
            if (const auto ray = BuildPickRay(cameraData, viewportMin, viewportSize))
            {
                hit = RaycastPlacementSurface(*scene, *ray);
                if (!hit)
                {
                    hit = MakeCameraPlacementHit(*ray, previewSize);
                    cameraFallback = hit.has_value();
                }
            }
            if (hit && state.snap)
            {
                if (!std::isfinite(state.gridSize) || state.gridSize < 0.01f || hit->normal.y < 0.01f)
                { hit.reset(); state.error = "Grid snapping requires an upward-facing surface and a positive grid size."; }
                else
                {
                    if (cameraFallback)
                    {
                        hit->point.x = std::round(hit->point.x / state.gridSize) * state.gridSize;
                        hit->point.z = std::round(hit->point.z / state.gridSize) * state.gridSize;
                    }
                    else
                    {
                        const float rise = std::max(1.0f, state.gridSize * 2.0f);
                        ViewportPickRay snapped;
                        snapped.origin = {std::round(hit->point.x / state.gridSize) * state.gridSize,
                            hit->point.y + rise, std::round(hit->point.z / state.gridSize) * state.gridSize};
                        snapped.direction = {0, -1, 0};
                        hit = RaycastPlacementSurface(*scene, snapped, rise * 2.0f);
                    }
                }
            }
            state.lastSurfaceHit = hit;
            if (hit && state.session.Update(*hit, parent, state.options, state.error)) state.error.clear();
            else if (!hit && state.error.empty()) state.error = "No valid placement ray under cursor.";
        }
        // Keep a single ghost at the last valid surface while settings are edited.
        // Recompute its pose so scale/yaw changes affect the preview immediately.
        if (editingControls && state.lastSurfaceHit && (!state.parentId || parent))
            if (state.session.Update(*state.lastSurfaceHit, parent, state.options, state.error)) state.error.clear();
        if (state.parentId && !parent) state.error = "Placement parent was deleted. Choose a new parent or Scene root.";
        const bool dropped = std::exchange(state.placeOnDrop, false);
        const bool keepArmed = dropped && ImGui::GetIO().KeyShift;
        const bool stamp = (dropped && !keepArmed) ||
            (viewportClicked && !state.waitForRelease && !editingControls && !ImGui::GetIO().KeyAlt);
        if (stamp && state.session.GetPose())
        {
            scene::Entity *created = nullptr;
            shell.ExecuteSceneEdit("Place Asset", [&] { created = state.session.Stamp(*scene, parent, state.error); });
            if (created)
            {
                shell.SetSelectedEntity(created);
                // A plain drop is a single placement; clicks in an armed tool follow "Repeat placement".
                if (dropped || !state.repeat) state.session.Cancel();
            }
        }
        return true;
    }

    void ViewportPanel::RenderEditorOverlays(const ImVec2 &viewportMin, const ImVec2 &viewportSize, bool viewportClicked, bool controlsHovered)
    {
        auto &editorShell = EditorShell::GetInstance();
        const bool mouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        m_foliageTool.BeginFrame(editorShell, mouseDown, m_isViewportHovered, controlsHovered);
        m_terrainTool.BeginFrame(editorShell, mouseDown);
        m_isTransformGizmoUsing = false;
        m_entityIconHits.clear();
        if (m_outputExtent.IsEmpty() || !m_rhiRenderService || !m_rhiRenderService->IsInitialized() ||
            viewportSize.x <= 0.0f || viewportSize.y <= 0.0f)
        {
            return;
        }

        auto &editorCamera = editorShell.GetEditorCamera();
        const glm::mat4 cameraTransform = glm::translate(glm::mat4(1.0f), editorCamera.position) *
                                          glm::rotate(glm::mat4(1.0f), glm::radians(editorCamera.yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                          glm::rotate(glm::mat4(1.0f), glm::radians(editorCamera.pitchDegrees), glm::vec3(1.0f, 0.0f, 0.0f));
        const render::CameraData freshCameraData = editorCamera.camera.GetCameraDataForTransform(cameraTransform,
                                                                                                 m_outputExtent.width,
                                                                                                 m_outputExtent.height);
        const auto isFiniteMatrix = [](const glm::mat4 &matrix)
        {
            for (int column = 0; column < 4; ++column)
                if (glm::any(glm::isnan(matrix[column])) || glm::any(glm::isinf(matrix[column])))
                    return false;
            return true;
        };
        const bool cachedCameraValid = m_hasEditorCameraData &&
                                       isFiniteMatrix(m_editorCameraData.view) &&
                                       isFiniteMatrix(m_editorCameraData.projection);
        const render::CameraData cameraData = cachedCameraValid ? m_editorCameraData : freshCameraData;
        const float viewportAspect = viewportSize.x / viewportSize.y;
        const glm::mat4 gizmoProjection = editorCamera.orthographic
                                              ? glm::ortho(-editorCamera.orthographicSize * viewportAspect,
                                                           editorCamera.orthographicSize * viewportAspect,
                                                           -editorCamera.orthographicSize,
                                                           editorCamera.orthographicSize,
                                                           editorCamera.camera.GetNearPlane(),
                                                           editorCamera.camera.GetFarPlane())
                                              : glm::perspective(glm::radians(editorCamera.camera.GetFOV()),
                                                                 viewportAspect,
                                                                 editorCamera.camera.GetNearPlane(),
                                                                 editorCamera.camera.GetFarPlane());

        if (RenderSurfacePlacement(cameraData, viewportMin, viewportSize, viewportClicked, controlsHovered))
            return;

        ImGuizmo::SetOrthographic(editorCamera.orthographic);
        ImGuizmo::Enable(true);
        ImGuizmo::SetDrawlist();
        ImGuizmo::SetRect(viewportMin.x, viewportMin.y, viewportSize.x, viewportSize.y);
        // Each viewport owns its interaction; another visible viewport must not
        // apply the active gizmo's delta to the same selection a second time.
        struct GizmoIdScope
        {
            explicit GizmoIdScope(const void *id) { ImGuizmo::PushID(id); }
            ~GizmoIdScope() { ImGuizmo::PopID(); }
        } gizmoIdScope(this);
        bool gizmoBlocksSelection = false;
        bool splineHandleClicked = false;
        bool entityGizmoSubmitted = false;
        bool shapeHandleBlocksGizmo = false;

        if (m_showDebugShapes)
        {
            for (auto *selected : editorShell.GetSelectedEntities())
                DrawEditorDebugShapes(editorShell.GetEngine().GetScene(), selected, cameraData, viewportMin, viewportSize);
        }

        auto *activeScene = editorShell.GetEngine().GetScene();
        if (activeScene)
        {
            auto *selected = editorShell.GetSelectedEntity();
            if (selected && selected->GetComponent<scene::RectTransformComponent>())
            {
                activeScene->GetUISystem().RebuildLayout(*activeScene, glm::vec2(viewportSize.x, viewportSize.y));
                if (const auto *uiElement = activeScene->GetUISystem().FindElement(selected->GetID()))
                {
                    auto *drawList = ImGui::GetWindowDrawList();
                    const ImVec2 rectMin(viewportMin.x + uiElement->rect.min.x,
                                         viewportMin.y + viewportSize.y - uiElement->rect.max.y);
                    const ImVec2 rectMax(viewportMin.x + uiElement->rect.max.x,
                                         viewportMin.y + viewportSize.y - uiElement->rect.min.y);
                    drawList->PushClipRect(viewportMin,
                                           ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y),
                                           true);
                    drawList->AddRectFilled(rectMin, rectMax, IM_COL32(50, 145, 255, 22));
                    drawList->AddRect(rectMin, rectMax, IM_COL32(70, 175, 255, 245), 0.0f, 0, 1.5f);
                    constexpr float handleRadius = 4.0f;
                    drawList->AddCircleFilled(rectMin, handleRadius, IM_COL32(230, 245, 255, 255));
                    drawList->AddCircleFilled(rectMax, handleRadius, IM_COL32(230, 245, 255, 255));
                    drawList->AddCircleFilled(ImVec2(rectMax.x, rectMin.y), handleRadius, IM_COL32(230, 245, 255, 255));
                    drawList->AddCircleFilled(ImVec2(rectMin.x, rectMax.y), handleRadius, IM_COL32(230, 245, 255, 255));

                    const auto *rectTransform = selected->GetComponent<scene::RectTransformComponent>();
                    const ImVec2 pivot(rectMin.x + (rectMax.x - rectMin.x) * rectTransform->GetPivot().x,
                                       rectMax.y - (rectMax.y - rectMin.y) * rectTransform->GetPivot().y);
                    drawList->AddCircle(pivot, 6.0f, IM_COL32(255, 210, 70, 255), 0, 1.5f);
                    drawList->AddLine(ImVec2(pivot.x - 8.0f, pivot.y), ImVec2(pivot.x + 8.0f, pivot.y),
                                      IM_COL32(255, 210, 70, 255), 1.0f);
                    drawList->AddLine(ImVec2(pivot.x, pivot.y - 8.0f), ImVec2(pivot.x, pivot.y + 8.0f),
                                      IM_COL32(255, 210, 70, 255), 1.0f);
                    drawList->PopClipRect();
                }
            }
        }
        if (activeScene && (m_showNavigation || m_showAgentPaths))
        {
            auto *drawList = ImGui::GetWindowDrawList();
            drawList->PushClipRect(viewportMin,
                                   ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y),
                                   true);

            if (m_showNavigation)
            {
                const auto drawNavigation = [&](const scene::NavigationSystem &navigation)
                {
                    const auto &points = navigation.GetDebugWalkablePoints();
                    const float halfCell = navigation.GetSettings().cellSize * 0.5f;
                    // Draw every baked cell. Subsampling this row-major list
                    // creates checkerboard gaps that look like disconnected
                    // navigation, even on an entirely walkable surface.
                    for (std::size_t index = 0; index < points.size(); ++index)
                    {
                        const glm::vec3 center = points[index] + glm::vec3(0.0f, 0.035f, 0.0f);
                        const auto c0 = ProjectWorldPoint(center + glm::vec3(-halfCell, 0, -halfCell), cameraData, viewportMin, viewportSize);
                        const auto c1 = ProjectWorldPoint(center + glm::vec3(halfCell, 0, -halfCell), cameraData, viewportMin, viewportSize);
                        const auto c2 = ProjectWorldPoint(center + glm::vec3(halfCell, 0, halfCell), cameraData, viewportMin, viewportSize);
                        const auto c3 = ProjectWorldPoint(center + glm::vec3(-halfCell, 0, halfCell), cameraData, viewportMin, viewportSize);
                        if (!c0.visible || !c1.visible || !c2.visible || !c3.visible)
                            continue;
                        drawList->AddQuadFilled(c0.screen, c1.screen, c2.screen, c3.screen, IM_COL32(35, 205, 125, 72));
                        drawList->AddQuad(c0.screen, c1.screen, c2.screen, c3.screen, IM_COL32(70, 245, 165, 135), 0.75f);
                    }
                };
                const auto visit = [&](scene::Entity *entity, const auto &self) -> void
                {
                    if (auto *mesh = entity->GetComponent<scene::NavigationMeshComponent>())
                        drawNavigation(mesh->GetNavigation());
                    for (auto *child : entity->GetChildren())
                        self(child, self);
                };
                for (auto *root : activeScene->GetRootEntities())
                    visit(root, visit);
            }

            if (m_showAgentPaths)
            {
                if (auto *entity = editorShell.GetSelectedEntity())
                {
                    if (const auto *agent = entity->GetComponent<scene::NavAgentComponent>())
                    {
                        const auto &path = agent->GetPath();
                        const std::size_t nextPoint = agent->GetNextPathPointIndex();
                        if (agent->HasPath() && nextPoint < path.size())
                        {
                            DrawWorldLine(drawList, entity->GetWorldPosition() + glm::vec3(0.0f, 0.08f, 0.0f),
                                          path[nextPoint] + glm::vec3(0.0f, 0.08f, 0.0f), cameraData,
                                          viewportMin, viewportSize, IM_COL32(255, 195, 40, 245), 2.5f);
                            for (std::size_t pointIndex = nextPoint; pointIndex + 1 < path.size(); ++pointIndex)
                            {
                                DrawWorldLine(drawList, path[pointIndex] + glm::vec3(0.0f, 0.08f, 0.0f),
                                              path[pointIndex + 1] + glm::vec3(0.0f, 0.08f, 0.0f), cameraData,
                                              viewportMin, viewportSize, IM_COL32(255, 195, 40, 245), 2.5f);
                            }
                            for (std::size_t pointIndex = nextPoint; pointIndex < path.size(); ++pointIndex)
                            {
                                const auto &point = path[pointIndex];
                                const auto projected = ProjectWorldPoint(point + glm::vec3(0.0f, 0.08f, 0.0f),
                                                                         cameraData, viewportMin, viewportSize);
                                if (projected.visible)
                                    drawList->AddCircleFilled(projected.screen, 3.5f, IM_COL32(255, 225, 105, 255), 10);
                            }
                        }
                    }
                }
            }
            drawList->PopClipRect();
        }

        if (activeScene && m_showEntityIcons)
        {
            const auto selected = editorShell.GetSelectedEntities();
            DrawViewportEntityIcons(*activeScene, selected, cameraData, viewportMin, viewportSize, m_entityIconHits);
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (m_isViewportHovered && !controlsHovered && !ImGuizmo::IsUsing())
                if (const auto id = PickViewportEntityIcon(m_entityIconHits, {mouse.x, mouse.y}))
                    if (auto *entity = activeScene->FindEntityByID(*id))
                        ImGui::SetTooltip("%s", entity->GetName().c_str());
        }

        const auto selection = editorShell.GetSelectedEntities();
        if (selection.size() > 1)
        {
            auto *selectionDrawList = ImGui::GetWindowDrawList();
            selectionDrawList->PushClipRect(viewportMin,
                ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);
            for (auto *entity : selection)
            {
                const auto point = ProjectWorldPoint(glm::vec3(entity->GetWorldTransform()[3]),
                                                     cameraData, viewportMin, viewportSize);
                if (point.visible)
                    selectionDrawList->AddCircle(point.screen, 5.0f,
                        entity == selection.back() ? IM_COL32(255, 210, 70, 255) : IM_COL32(70, 175, 255, 245), 12, 2.0f);
            }
            selectionDrawList->PopClipRect();
            const auto roots = SelectionRoots(selection);
            std::vector<std::uint32_t> selectionIds;
            for (auto *entity : selection) selectionIds.push_back(entity->GetID());
            if (selectionIds != m_multiGizmoSelection)
            {
                m_multiGizmoUsing = false;
                m_multiGizmoSelection = std::move(selectionIds);
            }
            if (!m_multiGizmoUsing)
            {
                glm::vec3 center(0);
                for (auto *entity : roots) center += glm::vec3(entity->GetWorldTransform()[3]);
                center /= static_cast<float>(roots.size());
                m_multiGizmoTransform = glm::translate(glm::mat4(1), center);
            }
            const auto before = m_multiGizmoTransform;
            float snap[3] = {m_translateSnap.x, m_translateSnap.y, m_translateSnap.z};
            if (m_gizmoOperation == ImGuizmo::ROTATE) snap[0] = m_rotateSnapDegrees;
            if (m_gizmoOperation == ImGuizmo::SCALE) snap[0] = snap[1] = snap[2] = m_scaleSnap;
            ImGuizmo::Manipulate(glm::value_ptr(cameraData.view), glm::value_ptr(gizmoProjection),
                                 m_gizmoOperation, ImGuizmo::WORLD, glm::value_ptr(m_multiGizmoTransform),
                                 nullptr, IsSnapActiveNow() ? snap : nullptr);
            m_multiGizmoUsing = ImGuizmo::IsUsing();
            if (m_multiGizmoUsing)
            {
                gizmoBlocksSelection = true;
                m_isTransformGizmoUsing = true;
                std::string error;
                if (TransformSelection(selection, m_multiGizmoTransform * glm::inverse(before), error))
                    editorShell.MarkSceneDirty(SceneEditReach::Selection);
                else
                {
                    m_multiGizmoTransform = before;
                    editorShell.SetStatusMessage(error);
                }
            }
        }
        else if (auto *selectedEntity = editorShell.GetSelectedEntity())
        {
            if (m_resizeHandleAxis >= 0 &&
                (m_resizeHandleEntityId != selectedEntity->GetID() ||
                 !ImGui::IsMouseDown(ImGuiMouseButton_Left)))
            {
                editorShell.EndSceneEdit();
                m_resizeHandleAxis = -1;
                m_resizeHandleEntityId = 0;
                m_resizeHandleTarget = 0;
            }
            if (m_splinePointEntity != selectedEntity)
            {
                if (m_isSplinePointGizmoUsing)
                {
                    editorShell.EndSceneEdit();
                    m_isSplinePointGizmoUsing = false;
                }
                m_splinePointEntity = selectedEntity;
                m_selectedSplinePoint = -1;
            }
            if (m_oceanPointEntity != selectedEntity)
            {
                if (m_isOceanPointGizmoUsing)
                {
                    editorShell.EndSceneEdit();
                    m_isOceanPointGizmoUsing = false;
                }
                m_oceanPointEntity = selectedEntity;
            }

            auto *splineComponent = selectedEntity->GetComponent<scene::SplineComponent>();
            auto *oceanComponent = selectedEntity->GetComponent<scene::OceanComponent>();
            if (!splineComponent || m_selectedSplineEntityId != selectedEntity->GetID())
            {
                if (m_splinePointEditActive)
                {
                    editorShell.EndSceneEdit();
                    m_splinePointEditActive = false;
                }
                m_selectedSplineEntityId = splineComponent ? selectedEntity->GetID() : 0;
                m_selectedSplinePointIndex = -1;
            }
            if (!oceanComponent || m_selectedOceanEntityId != selectedEntity->GetID())
            {
                if (m_oceanPointEditActive)
                {
                    editorShell.EndSceneEdit();
                    m_oceanPointEditActive = false;
                }
                m_selectedOceanEntityId = oceanComponent ? selectedEntity->GetID() : 0;
                m_selectedOceanAreaIndex = -1;
                m_selectedOceanPointIndex = -1;
            }

            // Collider and volume dimensions are component properties, not entity scale.
            // Six face handles make those authored bounds directly editable in the viewport.
            if (m_showDebugShapes && !splineComponent && !oceanComponent)
            {
                auto *collider = selectedEntity->GetComponent<scene::ColliderComponent>();
                auto *iblCapture = selectedEntity->GetComponent<scene::IblCaptureComponent>();
                auto *cloud = selectedEntity->GetComponent<scene::VolumetricCloudComponent>();
                auto *audioVolume = selectedEntity->GetComponent<scene::AudioEnvironmentVolumeComponent>();
                auto *fogVolume = selectedEntity->GetComponent<scene::FogVolumeComponent>();
                int resizeTarget = 0;
                glm::vec3 localCenter(0.0f);
                glm::vec3 authoredSize(1.0f);
                if (collider && collider->IsEnabled() &&
                    collider->GetShape() != scene::ColliderShape::Terrain &&
                    collider->GetShape() != scene::ColliderShape::Mesh &&
                    collider->GetShape() != scene::ColliderShape::ConvexHull)
                {
                    resizeTarget = 1;
                    localCenter = collider->GetCenter();
                    if (collider->GetShape() == scene::ColliderShape::Box)
                        authoredSize = collider->GetSize();
                    else if (collider->GetShape() == scene::ColliderShape::Sphere)
                        authoredSize = glm::vec3(collider->GetRadius() * 2.0f);
                    else
                        authoredSize = glm::vec3(collider->GetRadius() * 2.0f,
                                                 collider->GetHeight(),
                                                 collider->GetRadius() * 2.0f);
                }
                else if (iblCapture && iblCapture->IsEnabled())
                {
                    resizeTarget = 2;
                    authoredSize = iblCapture->GetSize();
                }
                else if (cloud && cloud->IsEnabled())
                {
                    resizeTarget = 3;
                    authoredSize = cloud->GetSize();
                }
                else if (audioVolume && audioVolume->IsEnabled())
                {
                    resizeTarget = 4;
                    authoredSize = audioVolume->GetShape() == scene::AudioEnvironmentShape::Box
                                       ? audioVolume->GetSize()
                                       : glm::vec3(audioVolume->GetRadius() * 2.0f);
                }
                else if (fogVolume && fogVolume->IsEnabled())
                {
                    resizeTarget = 5;
                    authoredSize = fogVolume->GetSize();
                }

                if (resizeTarget != 0)
                {
                    const glm::mat4 boundsTransform = selectedEntity->GetWorldTransform() *
                                                      glm::translate(glm::mat4(1.0f), localCenter) *
                                                      glm::scale(glm::mat4(1.0f), authoredSize);
                    const glm::vec3 worldCenter(boundsTransform[3]);
                    const auto projectedCenter = ProjectWorldPoint(worldCenter, cameraData, viewportMin, viewportSize);
                    const ImVec2 mouse = ImGui::GetIO().MousePos;
                    int hoveredAxis = -1;
                    int hoveredSign = 1;
                    float nearestDistanceSquared = 100.0f;
                    std::array<ProjectedPoint, 6> projectedHandles{};

                    for (int axis = 0; axis < 3; ++axis)
                    {
                        for (int signIndex = 0; signIndex < 2; ++signIndex)
                        {
                            const int sign = signIndex == 0 ? -1 : 1;
                            glm::vec3 localFace(0.0f);
                            localFace[axis] = static_cast<float>(sign) * 0.5f;
                            const int handleIndex = axis * 2 + signIndex;
                            projectedHandles[handleIndex] = ProjectWorldPoint(
                                glm::vec3(boundsTransform * glm::vec4(localFace, 1.0f)),
                                cameraData, viewportMin, viewportSize);
                            if (!projectedHandles[handleIndex].visible)
                                continue;
                            const float dx = mouse.x - projectedHandles[handleIndex].screen.x;
                            const float dy = mouse.y - projectedHandles[handleIndex].screen.y;
                            const float distanceSquared = dx * dx + dy * dy;
                            if (distanceSquared < nearestDistanceSquared)
                            {
                                nearestDistanceSquared = distanceSquared;
                                hoveredAxis = axis;
                                hoveredSign = sign;
                            }
                        }
                    }

                    const bool activeForSelection = m_resizeHandleAxis >= 0 &&
                                                    m_resizeHandleEntityId == selectedEntity->GetID() &&
                                                    m_resizeHandleTarget == resizeTarget;
                    shapeHandleBlocksGizmo = hoveredAxis >= 0 || activeForSelection;
                    gizmoBlocksSelection = gizmoBlocksSelection || shapeHandleBlocksGizmo;

                    auto *drawList = ImGui::GetWindowDrawList();
                    drawList->PushClipRect(viewportMin,
                                           ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);
                    for (int handleIndex = 0; handleIndex < 6; ++handleIndex)
                    {
                        if (!projectedHandles[handleIndex].visible)
                            continue;
                        const int axis = handleIndex / 2;
                        const int sign = (handleIndex & 1) == 0 ? -1 : 1;
                        const bool active = activeForSelection && axis == m_resizeHandleAxis && sign == m_resizeHandleSign;
                        const bool hovered = axis == hoveredAxis && sign == hoveredSign;
                        const ImVec2 point = projectedHandles[handleIndex].screen;
                        const float radius = active || hovered ? 6.0f : 4.5f;
                        drawList->AddCircleFilled(point, radius,
                                                  active    ? IM_COL32(255, 215, 70, 255)
                                                  : hovered ? IM_COL32(245, 250, 255, 255)
                                                            : IM_COL32(80, 205, 245, 245),
                                                  12);
                        drawList->AddCircle(point, radius, IM_COL32(25, 55, 70, 255), 12, 1.5f);
                    }
                    drawList->PopClipRect();

                    if (!activeForSelection && hoveredAxis >= 0 && viewportClicked &&
                        m_isViewportHovered && !controlsHovered)
                    {
                        const ProjectedPoint &handle = projectedHandles[hoveredAxis * 2 + (hoveredSign > 0 ? 1 : 0)];
                        const glm::vec2 screenAxis(handle.screen.x - projectedCenter.screen.x,
                                                   handle.screen.y - projectedCenter.screen.y);
                        const float halfPixels = glm::length(screenAxis);
                        if (projectedCenter.visible && halfPixels > 0.001f)
                        {
                            m_resizeHandleEntityId = selectedEntity->GetID();
                            m_resizeHandleTarget = resizeTarget;
                            m_resizeHandleAxis = hoveredAxis;
                            m_resizeHandleSign = hoveredSign;
                            m_resizeHandleStartMouse = glm::vec2(mouse.x, mouse.y);
                            m_resizeHandleScreenDirection = screenAxis / halfPixels;
                            m_resizeHandleStartSize = authoredSize;
                            m_resizeHandleStartHalfPixels = halfPixels;
                            editorShell.BeginSceneEdit(resizeTarget == 1 ? "Resize Collider" : "Resize Volume", SceneEditReach::Selection);
                            shapeHandleBlocksGizmo = true;
                            gizmoBlocksSelection = true;
                        }
                    }

                    if (activeForSelection)
                    {
                        const glm::vec2 mouseDelta = glm::vec2(mouse.x, mouse.y) - m_resizeHandleStartMouse;
                        const float signedPixelDelta = glm::dot(mouseDelta, m_resizeHandleScreenDirection);
                        glm::vec3 newSize = m_resizeHandleStartSize;
                        newSize[m_resizeHandleAxis] = std::max(
                            m_resizeHandleStartSize[m_resizeHandleAxis] *
                                (1.0f + signedPixelDelta / m_resizeHandleStartHalfPixels),
                            0.0001f);

                        if (resizeTarget == 1)
                        {
                            if (collider->GetShape() == scene::ColliderShape::Box)
                                collider->SetSize(newSize);
                            else if (collider->GetShape() == scene::ColliderShape::Sphere)
                                collider->SetRadius(newSize[m_resizeHandleAxis] * 0.5f);
                            else if (m_resizeHandleAxis == 1)
                                collider->SetHeight(newSize.y);
                            else
                                collider->SetRadius(newSize[m_resizeHandleAxis] * 0.5f);
                            selectedEntity->AddPrefabOverride(m_resizeHandleAxis == 1 && collider->GetShape() == scene::ColliderShape::Capsule
                                                                  ? "Component:ColliderComponent:Height"
                                                              : collider->GetShape() == scene::ColliderShape::Box
                                                                  ? "Component:ColliderComponent:Size"
                                                                  : "Component:ColliderComponent:Radius");
                        }
                        else if (resizeTarget == 2)
                        {
                            iblCapture->SetSize(newSize);
                            iblCapture->MarkDirty();
                            selectedEntity->AddPrefabOverride("Component:IblCaptureComponent:Size");
                        }
                        else if (resizeTarget == 3)
                        {
                            cloud->SetSize(newSize);
                            selectedEntity->AddPrefabOverride("Component:VolumetricCloudComponent:Size");
                        }
                        else if (resizeTarget == 5)
                        {
                            fogVolume->SetSize(newSize);
                            selectedEntity->AddPrefabOverride("Component:FogVolumeComponent:Size");
                        }
                        else
                        {
                            if (audioVolume->GetShape() == scene::AudioEnvironmentShape::Box)
                            {
                                audioVolume->SetSize(newSize);
                                selectedEntity->AddPrefabOverride("Component:AudioEnvironmentVolumeComponent:Size");
                            }
                            else
                            {
                                audioVolume->SetRadius(newSize[m_resizeHandleAxis] * 0.5f);
                                selectedEntity->AddPrefabOverride("Component:AudioEnvironmentVolumeComponent:Radius");
                            }
                        }
                        editorShell.MarkSceneDirty();
                        m_isTransformGizmoUsing = true;
                    }
                }
            }

            bool splinePointClickConsumed = false;
            bool oceanPointClickConsumed = false;
            if (splineComponent)
            {
                const auto &points = splineComponent->GetPoints();
                if (m_selectedSplinePointIndex >= static_cast<int>(points.size()))
                {
                    m_selectedSplinePointIndex = -1;
                }

            }

            // While on, the foliage tool owns the mouse: no entity gizmo, terrain brush or entity picking.
            if (FoliageViewportTool::IsActiveFor(editorShell, *selectedEntity))
            {
                std::optional<glm::vec3> rayOrigin;
                std::optional<glm::vec3> rayDirection;
                if (const auto ray = BuildPickRay(cameraData, viewportMin, viewportSize))
                {
                    rayOrigin = ray->origin;
                    rayDirection = ray->direction;
                }
                float foliageSnap[3] = {m_translateSnap.x, m_translateSnap.y, m_translateSnap.z};
                if (m_gizmoOperation == ImGuizmo::ROTATE) foliageSnap[0] = foliageSnap[1] = foliageSnap[2] = m_rotateSnapDegrees;
                if (m_gizmoOperation == ImGuizmo::SCALE) foliageSnap[0] = foliageSnap[1] = foliageSnap[2] = m_scaleSnap;

                auto *drawList = ImGui::GetWindowDrawList();
                drawList->PushClipRect(viewportMin, ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);
                m_isTransformGizmoUsing = m_foliageTool.Update(editorShell, FoliageViewportContext{
                    .entity = *selectedEntity,
                    .foliage = *selectedEntity->GetComponent<scene::FoliageComponent>(),
                    .terrain = selectedEntity->GetComponent<scene::TerrainComponent>(),
                    .camera = cameraData,
                    .gizmoProjection = gizmoProjection,
                    .rayOrigin = rayOrigin,
                    .rayDirection = rayDirection,
                    .hovered = m_isViewportHovered,
                    .controlsHovered = controlsHovered,
                    .clicked = viewportClicked,
                    .gizmoOperation = m_gizmoOperation,
                    .gizmoMode = m_gizmoMode,
                    .gizmoSnap = IsSnapActiveNow() ? foliageSnap : nullptr,
                    .drawLine = [&](const glm::vec3 &from, const glm::vec3 &to, ImU32 color)
                    { DrawWorldLine(drawList, from, to, cameraData, viewportMin, viewportSize, color, 1.5f); },
                    .drawCircle = [&](const glm::vec3 &center, const glm::vec3 &axisA, const glm::vec3 &axisB, ImU32 color)
                    { DrawWorldCircle(drawList, center, axisA, axisB, cameraData, viewportMin, viewportSize, color); },
                });
                drawList->PopClipRect();
                return;
            }

            // While on, the terrain tool owns the mouse too: no entity gizmo or picking.
            if (TerrainViewportTool::IsActive(editorShell))
            {
                std::optional<glm::vec3> rayOrigin;
                std::optional<glm::vec3> rayDirection;
                if (const auto ray = BuildPickRay(cameraData, viewportMin, viewportSize))
                {
                    rayOrigin = ray->origin;
                    rayDirection = ray->direction;
                }
                auto *drawList = ImGui::GetWindowDrawList();
                drawList->PushClipRect(viewportMin, ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);
                m_terrainTool.Update(editorShell, TerrainViewportContext{
                    .camera = cameraData,
                    .rayOrigin = rayOrigin,
                    .rayDirection = rayDirection,
                    .hovered = m_isViewportHovered && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing(),
                    .controlsHovered = controlsHovered,
                    .deltaTime = ImGui::GetIO().DeltaTime,
                    .drawCircle = [&](const glm::vec3 &center, const glm::vec3 &axisA, const glm::vec3 &axisB, ImU32 color)
                    { DrawWorldCircle(drawList, center, axisA, axisB, cameraData, viewportMin, viewportSize, color); },
                });
                drawList->PopClipRect();
                return;
            }

            const glm::mat4 entityWorldTransform = selectedEntity->GetWorldTransform();
            glm::mat4 entityTransform = entityWorldTransform;
            glm::mat4 entityGizmoDelta(1.0f);
            bool entityGizmoUsesBoundsCenter = false;
            const auto constrainOrthographicTranslation = [&](glm::mat4 &transform, const glm::vec3 &originalPosition)
            {
                if (!editorCamera.orthographic || m_gizmoOperation != ImGuizmo::TRANSLATE)
                {
                    return;
                }

                const glm::vec3 cameraForward = -glm::normalize(glm::vec3(glm::inverse(cameraData.view)[2]));
                const glm::vec3 absoluteForward = glm::abs(cameraForward);
                if (absoluteForward.x >= absoluteForward.y && absoluteForward.x >= absoluteForward.z)
                    transform[3].x = originalPosition.x;
                else if (absoluteForward.y >= absoluteForward.z)
                    transform[3].y = originalPosition.y;
                else
                    transform[3].z = originalPosition.z;
            };

            const auto submitEntityGizmo = [&](float *gizmoSnap)
            {
                const glm::mat4 gizmoInputTransform = entityTransform;
                auto *drawList = ImGui::GetWindowDrawList();
                const int vertexCountBefore = drawList->VtxBuffer.Size;
                ImGuizmo::Manipulate(glm::value_ptr(cameraData.view),
                                     glm::value_ptr(gizmoProjection),
                                     m_gizmoOperation,
                                     m_gizmoMode,
                                     glm::value_ptr(entityTransform),
                                     glm::value_ptr(entityGizmoDelta),
                                     gizmoSnap);
                constrainOrthographicTranslation(entityTransform, glm::vec3(gizmoInputTransform[3]));
                entityGizmoDelta = entityTransform * glm::inverse(gizmoInputTransform);
                if (drawList->VtxBuffer.Size > vertexCountBefore)
                    return;

                auto *meshComponent = selectedEntity->GetComponent<scene::MeshComponent>();
                const auto *mesh = meshComponent ? meshComponent->GetMesh() : nullptr;
                if (!mesh)
                    return;

                glm::vec3 localCenter = mesh->GetBounds().center;
                const int submeshIndex = meshComponent->GetSubmeshIndex();
                if (submeshIndex >= 0 && static_cast<std::size_t>(submeshIndex) < mesh->GetSubmeshCount())
                    localCenter = mesh->GetSubmesh(static_cast<std::size_t>(submeshIndex)).bounds.center;

                entityTransform = entityWorldTransform;
                entityTransform[3] = entityWorldTransform * glm::vec4(localCenter, 1.0f);
                const glm::mat4 boundsInputTransform = entityTransform;
                entityGizmoDelta = glm::mat4(1.0f);
                entityGizmoUsesBoundsCenter = true;
                ImGuizmo::Manipulate(glm::value_ptr(cameraData.view),
                                     glm::value_ptr(gizmoProjection),
                                     m_gizmoOperation,
                                     m_gizmoMode,
                                     glm::value_ptr(entityTransform),
                                     glm::value_ptr(entityGizmoDelta),
                                     gizmoSnap);
                constrainOrthographicTranslation(entityTransform, glm::vec3(boundsInputTransform[3]));
                entityGizmoDelta = entityTransform * glm::inverse(boundsInputTransform);
            };

            if (oceanComponent && oceanComponent->IsEnabled())
            {
                const auto &areas = oceanComponent->GetAreas();
                if (m_selectedOceanAreaIndex >= static_cast<int>(areas.size()))
                {
                    m_selectedOceanAreaIndex = -1;
                    m_selectedOceanPointIndex = -1;
                }
                else if (m_selectedOceanAreaIndex >= 0)
                {
                    const auto &selectedArea = areas[static_cast<std::size_t>(m_selectedOceanAreaIndex)].points;
                    if (m_selectedOceanPointIndex >= static_cast<int>(selectedArea.size()))
                    {
                        m_selectedOceanPointIndex = -1;
                    }
                }
            }

            const bool editingSplinePoint = splineComponent &&
                                            m_selectedSplinePointIndex >= 0 &&
                                            m_selectedSplinePointIndex < static_cast<int>(splineComponent->GetPoints().size());
            const auto hasValidSelectedOceanPoint = [&]()
            {
                if (!oceanComponent || !oceanComponent->IsEnabled() ||
                    m_selectedOceanAreaIndex < 0 ||
                    m_selectedOceanPointIndex < 0)
                {
                    return false;
                }

                const auto &areas = oceanComponent->GetAreas();
                if (m_selectedOceanAreaIndex >= static_cast<int>(areas.size()))
                {
                    return false;
                }

                const auto &selectedArea = areas[static_cast<std::size_t>(m_selectedOceanAreaIndex)].points;
                return m_selectedOceanPointIndex < static_cast<int>(selectedArea.size());
            };
            if (editingSplinePoint)
            {
                if (m_gizmoOperation == ImGuizmo::SCALE || m_gizmoOperation == ImGuizmo::BOUNDS)
                {
                    m_gizmoOperation = ImGuizmo::TRANSLATE;
                }
                const auto &point = splineComponent->GetPoints()[static_cast<std::size_t>(m_selectedSplinePointIndex)];
                const glm::vec3 rotationRadians = glm::radians(point.rotation);
                const glm::mat4 pointTransform = glm::translate(glm::mat4(1.0f), point.position) *
                                                 BuildSplinePointFrame(*splineComponent, static_cast<std::size_t>(m_selectedSplinePointIndex)) *
                                                 glm::eulerAngleXYZ(rotationRadians.x, rotationRadians.y, rotationRadians.z);
                entityTransform *= pointTransform;
            }
            else if (hasValidSelectedOceanPoint())
            {
                if (m_gizmoOperation == ImGuizmo::SCALE || m_gizmoOperation == ImGuizmo::BOUNDS || m_gizmoOperation == ImGuizmo::ROTATE)
                {
                    m_gizmoOperation = ImGuizmo::TRANSLATE;
                }
            }
            float *snapValues = nullptr;
            if (IsSnapActiveNow())
            {
                switch (m_gizmoOperation)
                {
                case ImGuizmo::TRANSLATE:
                    snapValues = &m_translateSnap.x;
                    break;
                case ImGuizmo::ROTATE:
                    snapValues = &m_rotateSnapDegrees;
                    break;
                case ImGuizmo::SCALE:
                    snapValues = &m_scaleSnap;
                    break;
                case ImGuizmo::BOUNDS:
                default:
                    break;
                }
            }
            if (oceanComponent && oceanComponent->IsEnabled())
            {
                const auto &areas = oceanComponent->GetAreas();

                auto *drawList = ImGui::GetWindowDrawList();
                drawList->PushClipRect(viewportMin, ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);

                constexpr float kOceanPointRadius = 7.0f;
                constexpr float kOceanPointHitRadius = 11.0f;
                constexpr float kOceanInsertRadius = 6.0f;
                constexpr float kOceanInsertHitRadius = 10.0f;
                const ImVec2 mousePosition = ImGui::GetIO().MousePos;
                int hoveredAreaIndex = -1;
                int hoveredPointIndex = -1;
                float nearestPointDistanceSquared = kOceanPointHitRadius * kOceanPointHitRadius;
                int hoveredInsertAreaIndex = -1;
                int hoveredInsertSegmentIndex = -1;
                float nearestInsertDistanceSquared = kOceanInsertHitRadius * kOceanInsertHitRadius;

                for (std::size_t areaIndex = 0; areaIndex < areas.size(); ++areaIndex)
                {
                    const auto &points = areas[areaIndex].points;
                    if (points.size() < 2)
                    {
                        continue;
                    }

                    std::vector<glm::vec3> worldPoints;
                    worldPoints.reserve(points.size());
                    for (const auto &point : points)
                    {
                        worldPoints.push_back(glm::vec3(entityWorldTransform * glm::vec4(point.x, 0.0f, point.y, 1.0f)));
                    }

                    for (std::size_t pointIndex = 0; pointIndex < worldPoints.size(); ++pointIndex)
                    {
                        const std::size_t nextPointIndex = (pointIndex + 1) % worldPoints.size();
                        DrawWorldLine(drawList,
                                      worldPoints[pointIndex],
                                      worldPoints[nextPointIndex],
                                      cameraData,
                                      viewportMin,
                                      viewportSize,
                                      oceanComponent->GetInvertAreaMask() ? IM_COL32(70, 200, 255, 220) : IM_COL32(40, 140, 220, 220),
                                      2.0f);
                    }

                    for (std::size_t pointIndex = 0; pointIndex < worldPoints.size(); ++pointIndex)
                    {
                        const ProjectedPoint projected = ProjectWorldPoint(worldPoints[pointIndex], cameraData, viewportMin, viewportSize);
                        if (!projected.visible)
                        {
                            continue;
                        }

                        const float dx = projected.screen.x - mousePosition.x;
                        const float dy = projected.screen.y - mousePosition.y;
                        const float distanceSquared = dx * dx + dy * dy;
                        if (distanceSquared <= nearestPointDistanceSquared)
                        {
                            nearestPointDistanceSquared = distanceSquared;
                            hoveredAreaIndex = static_cast<int>(areaIndex);
                            hoveredPointIndex = static_cast<int>(pointIndex);
                        }

                        const bool selected = static_cast<int>(areaIndex) == m_selectedOceanAreaIndex &&
                                              static_cast<int>(pointIndex) == m_selectedOceanPointIndex;
                        const bool hovered = static_cast<int>(areaIndex) == hoveredAreaIndex &&
                                             static_cast<int>(pointIndex) == hoveredPointIndex;
                        const ImU32 fillColor = selected  ? IM_COL32(95, 215, 255, 255)
                                                : hovered ? IM_COL32(170, 235, 255, 255)
                                                          : IM_COL32(45, 155, 230, 245);
                        drawList->AddCircleFilled(projected.screen, selected ? 8.5f : kOceanPointRadius, fillColor, 16);
                        drawList->AddCircle(projected.screen, selected ? 8.5f : kOceanPointRadius, IM_COL32(10, 25, 35, 255), 16, 2.0f);

                        const std::string label = std::to_string(areaIndex) + ":" + std::to_string(pointIndex);
                        drawList->AddText(ImVec2(projected.screen.x + 10.0f, projected.screen.y - 9.0f), IM_COL32(220, 245, 255, 255), label.c_str());
                    }

                    for (std::size_t segmentIndex = 0; segmentIndex < worldPoints.size(); ++segmentIndex)
                    {
                        const std::size_t nextPointIndex = (segmentIndex + 1) % worldPoints.size();
                        const glm::vec3 midpoint = (worldPoints[segmentIndex] + worldPoints[nextPointIndex]) * 0.5f;
                        const ProjectedPoint projected = ProjectWorldPoint(midpoint, cameraData, viewportMin, viewportSize);
                        if (!projected.visible || hoveredPointIndex >= 0)
                        {
                            continue;
                        }

                        const float dx = projected.screen.x - mousePosition.x;
                        const float dy = projected.screen.y - mousePosition.y;
                        const float distanceSquared = dx * dx + dy * dy;
                        if (distanceSquared <= nearestInsertDistanceSquared)
                        {
                            nearestInsertDistanceSquared = distanceSquared;
                            hoveredInsertAreaIndex = static_cast<int>(areaIndex);
                            hoveredInsertSegmentIndex = static_cast<int>(segmentIndex);
                        }

                        const bool hoveredInsert = static_cast<int>(areaIndex) == hoveredInsertAreaIndex &&
                                                   static_cast<int>(segmentIndex) == hoveredInsertSegmentIndex;
                        const float radius = hoveredInsert ? 7.5f : kOceanInsertRadius;
                        drawList->AddCircleFilled(projected.screen, radius,
                                                  hoveredInsert ? IM_COL32(100, 220, 255, 255) : IM_COL32(35, 70, 90, 225), 16);
                        drawList->AddCircle(projected.screen, radius, IM_COL32(180, 240, 255, 245), 16, 1.5f);
                        drawList->AddLine(ImVec2(projected.screen.x - 3.0f, projected.screen.y), ImVec2(projected.screen.x + 3.0f, projected.screen.y), IM_COL32(235, 255, 255, 255), 1.5f);
                        drawList->AddLine(ImVec2(projected.screen.x, projected.screen.y - 3.0f), ImVec2(projected.screen.x, projected.screen.y + 3.0f), IM_COL32(235, 255, 255, 255), 1.5f);
                    }
                }

                drawList->PopClipRect();

                const bool insertPointClicked = !ImGuizmo::IsUsing() && viewportClicked && m_isViewportHovered && !controlsHovered && hoveredInsertAreaIndex >= 0 && hoveredInsertSegmentIndex >= 0;
                if (!ImGuizmo::IsUsing() && !insertPointClicked && viewportClicked && m_isViewportHovered && !controlsHovered && hoveredAreaIndex >= 0 && hoveredPointIndex >= 0)
                {
                    m_selectedOceanAreaIndex = hoveredAreaIndex;
                    m_selectedOceanPointIndex = hoveredPointIndex;
                    splineHandleClicked = true;
                    oceanPointClickConsumed = true;
                }

                if (insertPointClicked)
                {
                    const auto &points = areas[static_cast<std::size_t>(hoveredInsertAreaIndex)].points;
                    const std::size_t startPointIndex = static_cast<std::size_t>(hoveredInsertSegmentIndex);
                    const std::size_t nextPointIndex = (startPointIndex + 1) % points.size();
                    const std::size_t insertionIndex = startPointIndex + 1;
                    const glm::vec2 newPoint = (points[startPointIndex] + points[nextPointIndex]) * 0.5f;
                    editorShell.ExecuteSceneEdit("Insert Ocean Area Point", [oceanComponent, selectedEntity, hoveredInsertAreaIndex, insertionIndex, newPoint]()
                                                 {
                                                     oceanComponent->InsertPoint(static_cast<std::size_t>(hoveredInsertAreaIndex), insertionIndex, newPoint);
                                                     selectedEntity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(hoveredInsertAreaIndex) + ".PointCount"); });
                    m_selectedOceanAreaIndex = hoveredInsertAreaIndex;
                    m_selectedOceanPointIndex = static_cast<int>(insertionIndex);
                    splineHandleClicked = true;
                    return;
                }

                if (oceanPointClickConsumed)
                {
                    return;
                }
            }
            if (splineComponent && splineComponent->IsEnabled())
            {
                const auto &points = splineComponent->GetPoints();
                if (m_selectedSplinePoint >= static_cast<int>(points.size()))
                {
                    m_selectedSplinePoint = -1;
                }

                auto *drawList = ImGui::GetWindowDrawList();
                drawList->PushClipRect(viewportMin, ImVec2(viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y), true);

                std::vector<glm::vec3> worldPoints;
                worldPoints.reserve(points.size());
                for (const auto &point : points)
                {
                    worldPoints.push_back(glm::vec3(entityWorldTransform * glm::vec4(point.position, 1.0f)));
                }

                for (std::size_t pointIndex = 1; pointIndex < worldPoints.size(); ++pointIndex)
                {
                    DrawWorldLine(drawList, worldPoints[pointIndex - 1], worldPoints[pointIndex], cameraData, viewportMin, viewportSize,
                                  IM_COL32(255, 190, 70, 210), 2.0f);
                }
                if (splineComponent->IsClosed() && worldPoints.size() > 2)
                {
                    DrawWorldLine(drawList, worldPoints.back(), worldPoints.front(), cameraData, viewportMin, viewportSize,
                                  IM_COL32(255, 190, 70, 210), 2.0f);
                }

                constexpr float kSplinePointRadius = 7.0f;
                constexpr float kSplinePointHitRadius = 11.0f;
                constexpr float kSplineInsertRadius = 6.0f;
                constexpr float kSplineInsertHitRadius = 10.0f;
                int hoveredPoint = -1;
                float nearestPointDistanceSquared = kSplinePointHitRadius * kSplinePointHitRadius;
                const ImVec2 mousePosition = ImGui::GetIO().MousePos;
                std::vector<ProjectedPoint> projectedPoints;
                projectedPoints.reserve(worldPoints.size());
                for (std::size_t pointIndex = 0; pointIndex < worldPoints.size(); ++pointIndex)
                {
                    const ProjectedPoint projected = ProjectWorldPoint(worldPoints[pointIndex], cameraData, viewportMin, viewportSize);
                    projectedPoints.push_back(projected);
                    if (!projected.visible)
                    {
                        continue;
                    }

                    const float dx = projected.screen.x - mousePosition.x;
                    const float dy = projected.screen.y - mousePosition.y;
                    const float distanceSquared = dx * dx + dy * dy;
                    if (distanceSquared <= nearestPointDistanceSquared)
                    {
                        nearestPointDistanceSquared = distanceSquared;
                        hoveredPoint = static_cast<int>(pointIndex);
                    }
                }

                int hoveredInsertSegment = -1;
                std::vector<ProjectedPoint> projectedInsertPoints;
                const std::size_t segmentCount = splineComponent->IsClosed() && worldPoints.size() > 2
                                                     ? worldPoints.size()
                                                 : worldPoints.size() > 1 ? worldPoints.size() - 1
                                                                          : 0;
                projectedInsertPoints.reserve(segmentCount);
                float nearestInsertDistanceSquared = kSplineInsertHitRadius * kSplineInsertHitRadius;
                for (std::size_t segmentIndex = 0; segmentIndex < segmentCount; ++segmentIndex)
                {
                    const std::size_t nextPointIndex = (segmentIndex + 1) % worldPoints.size();
                    const glm::vec3 midpoint = (worldPoints[segmentIndex] + worldPoints[nextPointIndex]) * 0.5f;
                    const ProjectedPoint projected = ProjectWorldPoint(midpoint, cameraData, viewportMin, viewportSize);
                    projectedInsertPoints.push_back(projected);
                    if (!projected.visible || hoveredPoint >= 0)
                    {
                        continue;
                    }

                    const float dx = projected.screen.x - mousePosition.x;
                    const float dy = projected.screen.y - mousePosition.y;
                    const float distanceSquared = dx * dx + dy * dy;
                    if (distanceSquared <= nearestInsertDistanceSquared)
                    {
                        nearestInsertDistanceSquared = distanceSquared;
                        hoveredInsertSegment = static_cast<int>(segmentIndex);
                    }
                }

                const bool insertPointClicked = !ImGuizmo::IsUsing() && viewportClicked && m_isViewportHovered && !controlsHovered && hoveredInsertSegment >= 0;
                if (!ImGuizmo::IsUsing() && !insertPointClicked && viewportClicked && m_isViewportHovered && !controlsHovered && hoveredPoint >= 0)
                {
                    m_selectedSplinePoint = hoveredPoint;
                    m_selectedSplinePointIndex = hoveredPoint;
                    return;
                }

                for (std::size_t segmentIndex = 0; segmentIndex < projectedInsertPoints.size(); ++segmentIndex)
                {
                    if (!projectedInsertPoints[segmentIndex].visible)
                    {
                        continue;
                    }
                    const bool hoveredInsert = static_cast<int>(segmentIndex) == hoveredInsertSegment;
                    const ImVec2 center = projectedInsertPoints[segmentIndex].screen;
                    const float radius = hoveredInsert ? 7.5f : kSplineInsertRadius;
                    drawList->AddCircleFilled(center, radius,
                                              hoveredInsert ? IM_COL32(100, 220, 135, 255) : IM_COL32(40, 75, 55, 225), 16);
                    drawList->AddCircle(center, radius, IM_COL32(180, 255, 195, 245), 16, 1.5f);
                    drawList->AddLine(ImVec2(center.x - 3.0f, center.y), ImVec2(center.x + 3.0f, center.y),
                                      IM_COL32(235, 255, 240, 255), 1.5f);
                    drawList->AddLine(ImVec2(center.x, center.y - 3.0f), ImVec2(center.x, center.y + 3.0f),
                                      IM_COL32(235, 255, 240, 255), 1.5f);
                }

                for (std::size_t pointIndex = 0; pointIndex < projectedPoints.size(); ++pointIndex)
                {
                    if (!projectedPoints[pointIndex].visible)
                    {
                        continue;
                    }
                    const bool selected = static_cast<int>(pointIndex) == m_selectedSplinePoint;
                    const bool hoveredPointHandle = static_cast<int>(pointIndex) == hoveredPoint;
                    const ImU32 fillColor = selected             ? IM_COL32(255, 215, 70, 255)
                                            : hoveredPointHandle ? IM_COL32(255, 235, 150, 255)
                                                                 : IM_COL32(245, 145, 45, 245);
                    drawList->AddCircleFilled(projectedPoints[pointIndex].screen, selected ? 8.5f : kSplinePointRadius, fillColor, 16);
                    drawList->AddCircle(projectedPoints[pointIndex].screen, selected ? 8.5f : kSplinePointRadius,
                                        IM_COL32(35, 25, 15, 255), 16, 2.0f);

                    const std::string pointLabel = std::to_string(pointIndex);
                    const ImVec2 labelPosition(projectedPoints[pointIndex].screen.x + 10.0f,
                                               projectedPoints[pointIndex].screen.y - 9.0f);
                    drawList->AddText(ImVec2(labelPosition.x + 1.0f, labelPosition.y + 1.0f),
                                      IM_COL32(15, 10, 5, 240), pointLabel.c_str());
                    drawList->AddText(labelPosition, IM_COL32(255, 245, 220, 255), pointLabel.c_str());
                }
                drawList->PopClipRect();

                if (insertPointClicked)
                {
                    const std::size_t startPointIndex = static_cast<std::size_t>(hoveredInsertSegment);
                    const std::size_t nextPointIndex = (startPointIndex + 1) % points.size();
                    const std::size_t insertionIndex = startPointIndex + 1;
                    const glm::vec3 newPointPosition = (points[startPointIndex].position + points[nextPointIndex].position) * 0.5f;
                    editorShell.ExecuteSceneEdit("Insert Spline Point", [splineComponent, selectedEntity, insertionIndex, newPointPosition]()
                                                 {
                                                     splineComponent->InsertPoint(insertionIndex, newPointPosition);
                                                     selectedEntity->AddPrefabOverride("Component:SplineComponent:PointCount"); });
                    m_selectedSplinePoint = static_cast<int>(insertionIndex);
                    m_selectedSplinePointIndex = m_selectedSplinePoint;
                    splineHandleClicked = true;
                    return;
                }

                if (editingSplinePoint)
                {
                    const glm::vec3 originalPosition(entityTransform[3]);
                    ImGuizmo::Manipulate(glm::value_ptr(cameraData.view), glm::value_ptr(gizmoProjection),
                                         m_gizmoOperation, m_gizmoMode, glm::value_ptr(entityTransform), nullptr, snapValues);
                    constrainOrthographicTranslation(entityTransform, originalPosition);
                    entityGizmoSubmitted = true;
                    if (viewportClicked && !splineHandleClicked && !ImGuizmo::IsUsing() && !ImGuizmo::IsOver() && !controlsHovered)
                    {
                        m_selectedSplinePoint = -1;
                        m_selectedSplinePointIndex = -1;
                    }
                }
                else
                {
                    if (hasValidSelectedOceanPoint())
                    {
                        const glm::vec2 point = oceanComponent->GetAreas()[static_cast<std::size_t>(m_selectedOceanAreaIndex)].points[static_cast<std::size_t>(m_selectedOceanPointIndex)];
                        glm::mat4 pointTransform = entityWorldTransform;
                        pointTransform[3] = glm::vec4(glm::vec3(entityWorldTransform * glm::vec4(point.x, 0.0f, point.y, 1.0f)), 1.0f);
                        const glm::vec3 originalPointPosition(pointTransform[3]);
                        ImGuizmo::Manipulate(glm::value_ptr(cameraData.view),
                                             glm::value_ptr(gizmoProjection),
                                             ImGuizmo::TRANSLATE,
                                             m_gizmoMode,
                                             glm::value_ptr(pointTransform),
                                             nullptr,
                                             IsSnapActiveNow() ? &m_translateSnap.x : nullptr);
                        constrainOrthographicTranslation(pointTransform, originalPointPosition);

                        const bool pointGizmoUsing = ImGuizmo::IsUsing();
                        const bool pointGizmoHovered = ImGuizmo::IsOver();
                        gizmoBlocksSelection = pointGizmoUsing || pointGizmoHovered || splineHandleClicked;
                        if (pointGizmoUsing && !m_isOceanPointGizmoUsing)
                        {
                            editorShell.BeginSceneEdit("Move Ocean Area Point", SceneEditReach::Selection);
                        }
                        if (pointGizmoUsing)
                        {
                            m_isTransformGizmoUsing = true;
                            const glm::vec3 worldPosition(pointTransform[3]);
                            const glm::vec3 localPosition(glm::inverse(entityWorldTransform) * glm::vec4(worldPosition, 1.0f));
                            oceanComponent->SetAreaPoint(static_cast<std::size_t>(m_selectedOceanAreaIndex),
                                                         static_cast<std::size_t>(m_selectedOceanPointIndex),
                                                         glm::vec2(localPosition.x, localPosition.z));
                            selectedEntity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(m_selectedOceanAreaIndex) + ".Points." + std::to_string(m_selectedOceanPointIndex));
                            editorShell.MarkSceneDirty();
                        }
                        if (!pointGizmoUsing && m_isOceanPointGizmoUsing)
                        {
                            editorShell.EndSceneEdit();
                        }
                        m_isOceanPointGizmoUsing = pointGizmoUsing;

                        if (viewportClicked && !splineHandleClicked && !pointGizmoUsing && !pointGizmoHovered && !controlsHovered)
                        {
                            m_selectedOceanAreaIndex = -1;
                            m_selectedOceanPointIndex = -1;
                        }
                    }
                    else
                    {
                        if (!shapeHandleBlocksGizmo)
                        {
                            submitEntityGizmo(snapValues);
                            entityGizmoSubmitted = true;
                        }
                    }
                }
            }
            else
            {
                if (m_isSplinePointGizmoUsing)
                {
                    editorShell.EndSceneEdit();
                    m_isSplinePointGizmoUsing = false;
                }
                m_selectedSplinePoint = -1;
                if (hasValidSelectedOceanPoint())
                {
                    const glm::vec2 point = oceanComponent->GetAreas()[static_cast<std::size_t>(m_selectedOceanAreaIndex)].points[static_cast<std::size_t>(m_selectedOceanPointIndex)];
                    glm::mat4 pointTransform = entityWorldTransform;
                    pointTransform[3] = glm::vec4(glm::vec3(entityWorldTransform * glm::vec4(point.x, 0.0f, point.y, 1.0f)), 1.0f);
                    const glm::vec3 originalPointPosition(pointTransform[3]);
                    ImGuizmo::Manipulate(glm::value_ptr(cameraData.view),
                                         glm::value_ptr(gizmoProjection),
                                         ImGuizmo::TRANSLATE,
                                         m_gizmoMode,
                                         glm::value_ptr(pointTransform),
                                         nullptr,
                                         IsSnapActiveNow() ? &m_translateSnap.x : nullptr);
                    constrainOrthographicTranslation(pointTransform, originalPointPosition);

                    const bool pointGizmoUsing = ImGuizmo::IsUsing();
                    const bool pointGizmoHovered = ImGuizmo::IsOver();
                    gizmoBlocksSelection = pointGizmoUsing || pointGizmoHovered || splineHandleClicked;
                    if (pointGizmoUsing && !m_isOceanPointGizmoUsing)
                    {
                        editorShell.BeginSceneEdit("Move Ocean Area Point", SceneEditReach::Selection);
                    }
                    if (pointGizmoUsing)
                    {
                        m_isTransformGizmoUsing = true;
                        const glm::vec3 worldPosition(pointTransform[3]);
                        const glm::vec3 localPosition(glm::inverse(entityWorldTransform) * glm::vec4(worldPosition, 1.0f));
                        oceanComponent->SetAreaPoint(static_cast<std::size_t>(m_selectedOceanAreaIndex),
                                                     static_cast<std::size_t>(m_selectedOceanPointIndex),
                                                     glm::vec2(localPosition.x, localPosition.z));
                        selectedEntity->AddPrefabOverride("Component:OceanComponent:Areas." + std::to_string(m_selectedOceanAreaIndex) + ".Points." + std::to_string(m_selectedOceanPointIndex));
                        editorShell.MarkSceneDirty();
                    }
                    if (!pointGizmoUsing && m_isOceanPointGizmoUsing)
                    {
                        editorShell.EndSceneEdit();
                    }
                    m_isOceanPointGizmoUsing = pointGizmoUsing;

                    if (viewportClicked && !splineHandleClicked && !pointGizmoUsing && !pointGizmoHovered && !controlsHovered)
                    {
                        m_selectedOceanAreaIndex = -1;
                        m_selectedOceanPointIndex = -1;
                    }
                }
                else
                {
                    if (!shapeHandleBlocksGizmo)
                    {
                        submitEntityGizmo(snapValues);
                        entityGizmoSubmitted = true;
                    }
                }
            }
            // IsOver is global state inside ImGuizmo. Only trust it in a frame
            // where this viewport actually submitted a gizmo.
            // IsOver() covers the gizmo's projected hit regions and can be true
            // well away from a visible handle (especially at shallow camera
            // angles).  Only an interaction that the gizmo actually captured
            // should consume a viewport selection click.
            if (entityGizmoSubmitted)
            {
                const bool entityGizmoUsing = ImGuizmo::IsUsing();
                if (ImGuizmo::IsUsing())
                {
                    gizmoBlocksSelection = true;
                    m_isTransformGizmoUsing = true;
                    if (editingSplinePoint)
                    {
                        if (!m_splinePointEditActive)
                        {
                            editorShell.BeginSceneEdit(m_gizmoOperation == ImGuizmo::ROTATE ? "Rotate Spline Point" : "Move Spline Point", SceneEditReach::Selection);
                            m_splinePointEditActive = true;
                        }
                        const glm::mat4 localPointTransform = glm::inverse(selectedEntity->GetWorldTransform()) * entityTransform;
                        const std::size_t pointIndex = static_cast<std::size_t>(m_selectedSplinePointIndex);
                        if (m_gizmoOperation == ImGuizmo::ROTATE)
                        {
                            const glm::mat4 relativePointTransform = glm::inverse(BuildSplinePointFrame(*splineComponent, pointIndex)) * localPointTransform;
                            splineComponent->SetPointRotation(pointIndex, ExtractRotationDegrees(relativePointTransform));
                            selectedEntity->AddPrefabOverride("Component:SplineComponent:PointRotations." + std::to_string(m_selectedSplinePointIndex));
                        }
                        else
                        {
                            splineComponent->SetPointPosition(pointIndex, glm::vec3(localPointTransform[3]));
                            selectedEntity->AddPrefabOverride("Component:SplineComponent:Points." + std::to_string(m_selectedSplinePointIndex));
                        }
                    }
                    else
                    {
                        const glm::vec3 previousPosition = selectedEntity->GetPosition();
                        const glm::vec3 previousRotation = selectedEntity->GetRotation();
                        const glm::vec3 previousScale = selectedEntity->GetScale();
                        if (entityGizmoUsesBoundsCenter)
                            entityTransform = entityGizmoDelta * entityWorldTransform;
                        ApplyWorldTransformToEntity(*selectedEntity, entityTransform, m_gizmoOperation == ImGuizmo::TRANSLATE);
                        if (selectedEntity->GetPosition() != previousPosition)
                            selectedEntity->AddPrefabOverride("Transform.Position");
                        if (selectedEntity->GetRotation() != previousRotation)
                            selectedEntity->AddPrefabOverride("Transform.Rotation");
                        if (selectedEntity->GetScale() != previousScale)
                            selectedEntity->AddPrefabOverride("Transform.Scale");
                    }
                    editorShell.MarkSceneDirty(SceneEditReach::Selection);
                }
                else if (!entityGizmoUsing)
                {
                    m_isOceanPointGizmoUsing = false;
                }
            }
            if (m_splinePointEditActive && !ImGuizmo::IsUsing())
            {
                editorShell.EndSceneEdit();
                m_splinePointEditActive = false;
            }
            else if (m_oceanPointEditActive)
            {
                editorShell.EndSceneEdit();
                m_oceanPointEditActive = false;
            }

            if (splinePointClickConsumed)
            {
                return;
            }
        }
        else
        {
            if (m_resizeHandleAxis >= 0)
            {
                editorShell.EndSceneEdit();
                m_resizeHandleAxis = -1;
                m_resizeHandleEntityId = 0;
                m_resizeHandleTarget = 0;
            }
            if (m_isSplinePointGizmoUsing)
            {
                editorShell.EndSceneEdit();
                m_isSplinePointGizmoUsing = false;
            }
            if (m_isOceanPointGizmoUsing)
            {
                editorShell.EndSceneEdit();
                m_isOceanPointGizmoUsing = false;
            }
            m_splinePointEntity = nullptr;
            m_oceanPointEntity = nullptr;
            m_selectedSplinePoint = -1;
            m_selectedOceanAreaIndex = -1;
            m_selectedOceanPointIndex = -1;
        }

        if (viewportClicked)
        {
            if (controlsHovered)
            {
                editorShell.Log(EditorShell::ConsoleSeverity::Info, "[Pick] blocked=viewport-controls-hovered");
                return;
            }
            if (!m_isViewportHovered)
            {
                editorShell.Log(EditorShell::ConsoleSeverity::Info, "[Pick] blocked=viewport-not-hovered");
                return;
            }
            if (gizmoBlocksSelection)
            {
                editorShell.Log(EditorShell::ConsoleSeverity::Info,
                                splineHandleClicked ? "[Pick] blocked=spline-point" : "[Pick] blocked=gizmo-using");
                return;
            }

            m_selectedSplinePointIndex = -1;
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (const auto id = PickViewportEntityIcon(m_entityIconHits, {mouse.x, mouse.y}))
            {
                if (auto *entity = activeScene ? activeScene->FindEntityByID(*id) : nullptr)
                {
                    editorShell.ClickEntity(entity, ImGui::GetIO().KeyCtrl, ImGui::GetIO().KeyShift);
                    editorShell.Log(EditorShell::ConsoleSeverity::Info, "[Pick] icon entity=" + std::to_string(*id));
                    return;
                }
            }
            PickDebugInfo pickDebugInfo;
            auto *pickedEntity = PickEntity(editorShell.GetEngine().GetScene(), cameraData, viewportMin, viewportSize, &pickDebugInfo);
            if (!pickDebugInfo.rayBuilt && m_hasEditorCameraData)
            {
                PickDebugInfo fallbackPickDebugInfo;
                pickedEntity = PickEntity(editorShell.GetEngine().GetScene(), freshCameraData, viewportMin, viewportSize, &fallbackPickDebugInfo);
                if (fallbackPickDebugInfo.rayBuilt)
                {
                    fallbackPickDebugInfo.rayFailureReason = "cached-camera-failed: " + pickDebugInfo.rayFailureReason + "; fresh-camera-used";
                    pickDebugInfo = std::move(fallbackPickDebugInfo);
                }
            }
            editorShell.ClickEntity(pickedEntity, ImGui::GetIO().KeyCtrl, ImGui::GetIO().KeyShift);
            editorShell.Log(EditorShell::ConsoleSeverity::Info,
                            FormatPickDebugMessage(pickDebugInfo, ImGui::GetIO().MousePos, viewportMin, viewportSize));
        }
    }

    void ViewportPanel::RenderFrame(scene::CameraComponent &cameraComponent,
                                    std::span<scene::CameraComponent *const> overlayCameras)
    {
        core::CpuScope scope("Game viewport frame", core::CpuCategory::Rendering);
        if (m_outputExtent.IsEmpty() || !m_rhiRenderService)
            return;

        auto &editorShell = EditorShell::GetInstance();
        auto *activeScene = editorShell.GetEngine().GetScene();
        auto &renderScene = editorShell.GetEngine().GetRenderScene();
        const auto renderExtent = GetRenderExtent();
        std::vector<render::IPostProcessEffect *> postProcessEffects;
        postProcessEffects.reserve(cameraComponent.GetPostProcessEffects().size());
        for (const auto &effect : cameraComponent.GetPostProcessEffects())
        {
            postProcessEffects.push_back(effect.get());
        }

        const auto cameraData = cameraComponent.GetCameraData(renderExtent.width, renderExtent.height);
        m_gameDebugCamera = cameraData;
        m_hasGameDebugCamera = true;
        renderScene.PrepareVisibleRenderCommands(cameraData, renderExtent.height,
            m_rhiRenderService ? m_rhiRenderService->GetGraphicsQuality().GetViewDetail() : render::ViewDetail{});
        auto commands = renderScene.GetVisibleRenderCommandView();
        auto shadowCommands = renderScene.GetSceneRenderCommandView();
        std::span<const render::CameraView> overlays;
        if (activeScene)
        {
            if (!m_cameraStack)
                m_cameraStack = std::make_unique<CameraStackState>();
            const auto &tagFilter = cameraComponent.GetTagFilter();
            // Overlays select from the unculled scene; base visibility culling
            // uses the base camera's frustum, not the overlay's.
            overlays = m_cameraStack->overlayLayers.Build(*activeScene, overlayCameras, shadowCommands,
                                                          renderExtent.width, renderExtent.height);
            commands = m_cameraStack->commandFilter.Apply(*activeScene, tagFilter, commands);
            shadowCommands = m_cameraStack->shadowCommandFilter.Apply(*activeScene, tagFilter, shadowCommands);
        }
        const auto lights = activeScene ? scene::CollectCameraLights(*activeScene, cameraComponent)
                                        : std::vector<scene::Light *>{};
        RenderRhiFrame(cameraData, commands, shadowCommands, postProcessEffects, overlays,
                       std::span<scene::Light *const>(lights));
    }

    void ViewportPanel::RenderRhiFrame(const render::CameraData &cameraData,
                                       render::RenderCommandView commands,
                                       render::RenderCommandView shadowCommands,
                                       std::span<render::IPostProcessEffect *const> postProcessEffects,
                                       std::span<const render::CameraView> overlays,
                                       std::optional<std::span<scene::Light *const>> lights)
    {
        if (!m_rhiRenderService || m_outputExtent.IsEmpty())
            return;
        if (!m_rhiRenderService->IsInitialized())
        {
            InitializeRhiPreview();
            if (!m_rhiRenderService->IsInitialized())
                return;
        }

        const auto renderExtent = GetRenderExtent();
        if (renderExtent.IsEmpty())
            return;

        auto &shell = EditorShell::GetInstance();
        if (m_config.editorViewport && m_placement->session.IsActive() &&
            !shell.GetEngine().IsRuntimeRunning() && m_placement->sceneRevision == shell.GetSceneRevision() &&
            m_placement->project == shell.GetProject())
        {
            const auto &ghost = m_placement->session.GetRenderCommands();
            auto &combined = m_placement->combinedCommands;
            combined.clear();
            combined.reserve(commands.size() + ghost.size());
            for (const auto &command : commands) combined.push_back(&command);
            for (const auto &command : ghost) combined.push_back(&command);
            commands = render::RenderCommandView(combined);
        }

        if (m_config.editorViewport && m_showSelectionOutline)
        {
            // Selecting a parent outlines everything it renders, as in Unity.
            m_selectionOutlineIds.clear();
            const auto collect = [&](const auto &self, const scene::Entity &entity) -> void
            {
                if (!entity.IsActive())
                    return;
                m_selectionOutlineIds.push_back(entity.GetID());
                for (const auto *child : entity.GetChildren())
                    if (child)
                        self(self, *child);
            };
            for (const auto *entity : shell.GetSelectedEntities(true))
                if (entity)
                    collect(collect, *entity);
            if (!m_selectionOutlineIds.empty())
            {
                render::OutlineStyle style;
                style.width = 2.0f * std::max(1.0f, ImGui::GetIO().DisplayFramebufferScale.x);
                m_rhiRenderService->SetSelectionOutline(m_selectionOutlineIds, style);
            }
        }
        if (!m_rhiRenderService->Render(static_cast<std::uint32_t>(renderExtent.width),
                                        static_cast<std::uint32_t>(renderExtent.height),
                                        cameraData, commands, shadowCommands, postProcessEffects,
                                        EditorShell::GetInstance().GetEngine().GetScene(),
                                        EditorShell::GetInstance().GetEngine().GetRenderScene().GetPostProcessDebugView(),
                                        overlays, lights))
        {
            // Keep the RHI path active so a transient failure can recover on the next frame.
            m_rhiViewportTexture = {};
            return;
        }
        m_rhiViewportTexture = m_rhiRenderService->GetViewportTexture();
        m_activeRhiVulkan = m_rhiRenderService->IsVulkan();
        m_rhiSceneCommandCount = m_rhiRenderService->GetSceneCommandCount();
        m_rhiDrawCount = m_rhiRenderService->GetDrawCount();
        return;
    }

    ViewportExtent ViewportPanel::GetRenderExtent() const noexcept
    {
        if (m_temporalUpscalerOptions.technology != render::rhi::TemporalUpscaler::None ||
            std::abs(m_renderScale - 1.0f) < 0.001f)
            return m_outputExtent;
        return m_scaledExtent;
    }

    bool ViewportPanel::ShouldRenderFrame() const
    {
        return IsOpen() && WasVisibleLastFrame() && !m_outputExtent.IsEmpty();
    }

    void ViewportPanel::ClearFrame()
    {
        m_hasGameDebugCamera = false;
    }

    void ViewportPanel::Shutdown()
    {
        ShutdownRhiPreview();
        m_outputExtent = {};
        m_scaledExtent = {};
    }
    ViewportPanel::~ViewportPanel() = default;
}
