// Inspectors for the scene's fog (docs/FOG.md): the Height Fog component's sectioned controls, presets and its link to
// the legacy camera fog it overrides.
#include "PlutoGE/render/postprocess/VolumetricFogEffect.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/ui/ComponentInspectors.h"
#include "PlutoGE/ui/EditorShell.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace PlutoGE::ui
{
    namespace
    {
        // Controls that edit a settings copy and remember whether anything changed (as the Detail Grass inspector's).
        struct Controls
        {
            bool changed = false;

            static void Tip(const char *tip)
            {
                if (tip) ImGui::SetItemTooltip("%s", tip);
            }
            void Slider(const char *label, float &value, float low, float high, const char *format, const char *tip,
                        ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp)
            {
                changed |= ImGui::SliderFloat(label, &value, low, high, format, flags);
                Tip(tip);
            }
            void Drag(const char *label, float &value, float speed, float low, float high, const char *format, const char *tip)
            {
                changed |= ImGui::DragFloat(label, &value, speed, low, high, format, ImGuiSliderFlags_AlwaysClamp);
                Tip(tip);
            }
            void Int(const char *label, int &value, int low, int high, const char *tip)
            {
                changed |= ImGui::SliderInt(label, &value, low, high, "%d", ImGuiSliderFlags_AlwaysClamp);
                Tip(tip);
            }
            void Color(const char *label, glm::vec3 &value, const char *tip)
            {
                changed |= ImGui::ColorEdit3(label, &value.x, ImGuiColorEditFlags_Float);
                Tip(tip);
            }
            void Check(const char *label, bool &value, const char *tip)
            {
                changed |= ImGui::Checkbox(label, &value);
                Tip(tip);
            }
        };

        bool Section(const char *title, bool openByDefault)
        {
            ImGui::Spacing();
            return ImGui::CollapsingHeader(title, openByDefault ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
        }

        // Records a prefab override for every property an edit changed and reports the edit (undo records it).
        void Commit(ComponentInspectorContext &context, const char *type, const std::vector<scene::Property> &before,
                    const std::vector<scene::Property> &after)
        {
            for (const auto &property : after)
            {
                const auto previous = std::find_if(before.begin(), before.end(),
                                                   [&](const auto &other) { return other.name == property.name; });
                if (previous == before.end() || previous->value != property.value)
                    context.entity.AddPrefabOverride(std::string("Component:") + type + ":" + property.name);
            }
            context.shell.MarkSceneDirty();
        }

        // ---- height fog ---------------------------------------------------------------------------------------------

        struct HeightFogPreset
        {
            const char *label;
            const char *description;
            float density, heightFalloff, scattering, anisotropy, noiseStrength, horizonHaze;
        };

        constexpr std::array kHeightFogPresets{
            HeightFogPreset{"Clear Air", "A faint haze over the distance and almost nothing near.", 0.002f, 0.05f, 0.65f, 0.2f, 0.3f, 1.0f},
            HeightFogPreset{"Valley Mist", "Low mist that pools near the base height and thins quickly above it.", 0.04f, 0.25f, 0.8f, 0.3f, 0.6f, 1.0f},
            HeightFogPreset{"Thick Fog", "Fog that swallows the scene within a few dozen metres.", 0.09f, 0.05f, 0.9f, 0.2f, 0.4f, 1.5f},
            HeightFogPreset{"Smoke", "Dark, absorbing haze for fires and ruins.", 0.03f, 0.08f, 0.15f, 0.05f, 0.7f, 0.5f},
        };

        // The camera whose post-process fog the scene's height fog overrides: the main camera's, else any camera's.
        struct CameraFog
        {
            const scene::Entity *camera = nullptr;
            const render::VolumetricFogEffect *effect = nullptr;
        };

        CameraFog FindCameraFog(const scene::Scene &scene)
        {
            CameraFog found;
            const auto visit = [&](auto &&self, const scene::Entity *entity) -> void
            {
                if (!entity) return;
                if (const auto *camera = entity->GetComponent<scene::CameraComponent>())
                    for (const auto &effect : camera->GetPostProcessEffects())
                        if (const auto *fog = dynamic_cast<const render::VolumetricFogEffect *>(effect.get());
                            fog && fog->IsEnabled() && (!found.effect || camera->IsMainCamera()))
                            found = {entity, fog};
                for (const auto *child : entity->GetChildren())
                    self(self, child);
            };
            for (const auto *root : scene.GetRootEntities())
                visit(visit, root);
            return found;
        }

        // Metres at which the fog hides 95% of a surface at the base height (optical depth 3).
        float VisibilityDistance(const render::HeightFogSettings &fog)
        {
            return fog.density > 0.0f ? 3.0f / fog.density : INFINITY;
        }

        void DrawCameraFogLink(scene::HeightFogComponent &component, ComponentInspectorContext &context,
                               render::HeightFogSettings &settings, Controls &controls)
        {
            const auto *scene = context.entity.GetScene();
            const auto cameraFog = scene ? FindCameraFog(*scene) : CameraFog{};
            if (!cameraFog.effect)
                return;
            ImGui::TextDisabled("Overrides the Volumetric Fog effect on camera '%s'.", cameraFog.camera->GetName().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy Its Settings"))
            {
                const auto &legacy = cameraFog.effect->GetSettings();
                settings = legacy;
                settings.localLightContribution = component.GetAuthoredSettings().localLightContribution;
                // The legacy Height Offset becomes this entity's height.
                auto position = context.entity.GetPosition();
                const float parentY = context.entity.GetWorldPosition().y - position.y;
                position.y = legacy.baseHeight - parentY;
                context.entity.SetPosition(position);
                context.entity.AddPrefabOverride("Transform.Position");
                controls.changed = true;
            }
            ImGui::SetItemTooltip("Take the camera fog's look and quality, and move this entity to its Height Offset.\n"
                                  "Remove the effect from the camera's preset afterwards: the scene's fog wins while both exist.");
        }

        void InspectHeightFog(scene::Component &component, ComponentInspectorContext &context,
                              std::vector<scene::Property> &properties)
        {
            auto &fog = static_cast<scene::HeightFogComponent &>(component);
            const auto before = fog.Serialize();
            auto settings = fog.GetAuthoredSettings();
            Controls controls;

            DrawCameraFogLink(fog, context, settings, controls);

            ImGui::TextUnformatted("Preset");
            for (const auto &preset : kHeightFogPresets)
            {
                if (ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(preset.label).x + 24.0f) ImGui::SameLine();
                if (ImGui::SmallButton(preset.label))
                {
                    settings.density = preset.density;
                    settings.heightFalloff = preset.heightFalloff;
                    settings.scattering = preset.scattering;
                    settings.anisotropy = preset.anisotropy;
                    settings.noiseStrength = preset.noiseStrength;
                    settings.horizonHaze = preset.horizonHaze;
                    controls.changed = true;
                }
                ImGui::SetItemTooltip("%s\nReplaces density, falloff, scattering, noise and haze; keeps colour and quality.",
                                      preset.description);
            }

            if (Section("Medium", true))
            {
                controls.Slider("Density", settings.density, 0.0f, 1.0f, "%.4f",
                                "Fog per metre at and below the base height. 0 leaves only the horizon haze.",
                                ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
                if (const float visibility = VisibilityDistance(settings); std::isfinite(visibility))
                    ImGui::TextDisabled("Hides 95%% of a surface %.0f m away at the base height.", visibility);
                controls.Slider("Height Falloff", settings.heightFalloff, 0.0f, 2.0f, "%.3f",
                                "How fast the fog thins with height: density divides by e every 1/falloff metres\n"
                                "(0.12 = every 8 m). 0 makes the fog the same at every height.",
                                ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
                ImGui::TextDisabled("Base height %.1f m: this entity's height. Move it to raise or lower the fog.",
                                    context.entity.GetWorldPosition().y);
                controls.Slider("Max Opacity", settings.maxOpacity, 0.0f, 1.0f, "%.2f",
                                "Scales how much the fog hides the scene. 1 is physical. Does not limit the horizon haze.");
            }

            if (Section("Lighting", true))
            {
                controls.Color("Color", settings.color, "Tints the light the fog scatters, and the horizon haze.");
                controls.Slider("Scattering", settings.scattering, 0.0f, 2.0f, "%.2f",
                                "The fog's albedo: 0 is dark, absorbing smoke; 1 is bright mist.");
                controls.Slider("Anisotropy", settings.anisotropy, -0.85f, 0.85f, "%.2f",
                                "Forward scattering: above 0 the fog glows brighter looking toward the sun and lights.");
                controls.Slider("Ambient Contribution", settings.ambientContribution, 0.0f, 4.0f, "%.2f",
                                "Sky light the fog scatters. Ambient light volumes darken it indoors and in caves.");
                controls.Slider("Directional Contribution", settings.directionalContribution, 0.0f, 32.0f, "%.1f",
                                "Sunlight the fog scatters, light shafts included.");
                controls.Slider("Local Light Contribution", settings.localLightContribution, 0.0f, 32.0f, "%.1f",
                                "Light from point, spot and area lights the fog scatters: halos and glows around lamps and\n"
                                "torches. Each light's Volumetric Scattering scales its own. 0 turns light glow off.");
                ImGui::TextDisabled("Fog volumes are lit with these contributions too.");
            }

            if (Section("Horizon Haze", false))
            {
                controls.Slider("Strength", settings.horizonHaze, 0.0f, 4.0f, "%.2f",
                                "Distant aerial haze, lit by the sky and tinted by Color. Independent of Density; 0 turns it off.");
                controls.Slider("Width", settings.hazeWidth, 0.1f, 45.0f, "%.1f deg",
                                "Angular height of the haze band above the horizon.");
                controls.Drag("Distance", settings.hazeDistance, 10.0f, 1.0f, 1000000.0f, "%.0f m",
                              "Distance over which the haze builds up.");
            }

            if (Section("Density Noise", false))
            {
                controls.Slider("Strength", settings.noiseStrength, 0.0f, 1.0f, "%.2f",
                                "Patchiness of the fog. The average density stays the same.");
                controls.Drag("Scale", settings.noiseScale, 0.5f, 1.0f, 10000.0f, "%.0f m", "Size of the patches.");
                controls.changed |= ImGui::DragFloat2("Wind", &settings.noiseWind.x, 0.05f, -100.0f, 100.0f, "%.2f m/s",
                                                      ImGuiSliderFlags_AlwaysClamp);
                Controls::Tip("Drift of the patches along X and Z.");
            }

            if (Section("Quality", false))
            {
                controls.Drag("Volumetric Distance", settings.volumetricDistance, 1.0f,
                              render::HeightFogSettings::kMinVolumetricDistance,
                              render::HeightFogSettings::kMaxVolumetricDistance, "%.0f m",
                              "Within this distance shadows, noise, fog volumes and light glow shape the fog; beyond it the\n"
                              "height fog is smooth. Longer distances spread the same detail thinner.");
                controls.Int("Step Count", settings.stepCount, render::HeightFogSettings::kMinStepCount,
                             render::HeightFogSettings::kMaxStepCount,
                             "Samples along each ray within the volumetric distance. More is smoother and costlier.");
                controls.Int("Shadow Step Stride", settings.shadowStepStride, render::HeightFogSettings::kMinShadowStepStride,
                             render::HeightFogSettings::kMaxShadowStepStride,
                             "Without froxels, evaluate shadows every Nth step. Higher is cheaper with coarser shafts.");
                controls.Check("Half Resolution", settings.halfResolution,
                               "Trace the fog at half resolution and upscale. Much cheaper.");
            }

            if (controls.changed)
            {
                fog.SetAuthoredSettings(settings);
                Commit(context, "HeightFogComponent", before, fog.Serialize());
            }
            // Every property is drawn above.
            properties.clear();
        }
    }

    void RegisterFogInspectors()
    {
        RegisterComponentInspector(scene::GetComponentTypeID<scene::HeightFogComponent>(), &InspectHeightFog);
    }
}
