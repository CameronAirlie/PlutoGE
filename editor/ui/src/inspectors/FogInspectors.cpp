// Inspectors for the scene's fog (docs/FOG.md): the Height Fog component's sectioned controls, presets and its link to
// the legacy camera fog it replaces, and the Fog Volume component's.
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/ui/ComponentInspectors.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/EditorWidgets.h"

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

        // A camera whose preset still carries the old Volumetric Fog post-process effect (now a scene component): the
        // main camera's, else any camera's.
        struct CameraFog
        {
            const scene::Entity *camera = nullptr;
            const render::HeightFogSettings *settings = nullptr;
        };

        CameraFog FindCameraFog(const scene::Scene &scene)
        {
            CameraFog found;
            for (const auto *camera : scene.GetCameraComponents())
                if (const auto &legacy = camera->GetLegacyHeightFog(); legacy && (!found.settings || camera->IsMainCamera()))
                    found = {camera->GetOwner(), &*legacy};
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
            if (!cameraFog.settings || !cameraFog.camera)
                return;
            ImGui::TextDisabled("Camera '%s''s preset still has the old Volumetric Fog; this component replaces it.",
                                cameraFog.camera->GetName().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy Its Settings"))
            {
                const auto &legacy = *cameraFog.settings;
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
            ImGui::SetItemTooltip("Take the old camera fog's look and quality, and move this entity to its Height Offset.\n"
                                  "The preset's fog is ignored while the scene has this component; remove it from the preset.");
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
                                "Sky light the fog scatters. Sky Occlusion and ambient light volumes darken it indoors,\n"
                                "in caves and in shade.");
                controls.Slider("Sky Occlusion", settings.skyOcclusion, 0.0f, 1.0f, "%.2f",
                                "With DDGI: how far the probes' light replaces the open sky's. The probes see the sky\n"
                                "and the light surfaces bounce where they stand, so at 1 fog under roofs, in alleys and\n"
                                "in shadow is as dark as the place it fills. 0 lights all fog with the open sky.");
                controls.Slider("Shadow Sky Occlusion", settings.shadowSkyOcclusion, 0.0f, 1.0f, "%.2f",
                                "Where no DDGI probe covers the fog (no DDGI, or beyond its reach): the share of its sky\n"
                                "light the sun's shadow takes away. An approximation for scenes without DDGI. 0 is off.");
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
                                "Distant aerial haze: a layer of air over the whole world, lit by the sky and tinted by\n"
                                "Color. Independent of Density; 0 turns it off.");
                controls.Drag("Distance", settings.hazeDistance, 10.0f, render::HeightFogSettings::kMinHazeDistance,
                              render::HeightFogSettings::kMaxHazeDistance, "%.0f m",
                              "How far you see through the haze at the base height: at Strength 1 it hides 95% of what\n"
                              "lies this far away.");
                controls.Drag("Height", settings.hazeHeight, 5.0f, render::HeightFogSettings::kMinHazeHeight,
                              render::HeightFogSettings::kMaxHazeHeight, "%.0f m",
                              "How high the haze reaches: it thins by e every this many metres above the base height.\n"
                              "Low haze hides the distant ground and leaves the sky and clouds clear; from above it,\n"
                              "it shows as a layer over the land.");
                if (const float extinction = render::HazeExtinction(settings); extinction > 0.0f)
                {
                    ImGui::TextDisabled("Hides 95%% of a surface %.0f m away at the base height.", 3.0f / extinction);
                    // Seen from the base, the sky is half hazed (optical depth ln 2) where H e / sin(elevation) = ln 2.
                    const float sine = extinction * settings.hazeHeight / std::log(2.0f);
                    if (sine < 1.0f)
                        ImGui::TextDisabled("From the base, the sky is half hidden %.1f deg above the horizon.",
                                            glm::degrees(std::asin(sine)));
                }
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

            if (Section("Forest Haze", false))
            {
                auto &haze = settings.forestHaze;
                controls.Slider("Strength##ForestHaze", haze.strength, 0.0f, render::ForestHazeSettings::MaxStrength, "%.3f",
                                "Haze in the air under forest canopies, a share of the leaves' own density: denser woods hold\n"
                                "thicker haze. Lit like this fog, with the sky the canopy lets through and the trees' shadows.\n"
                                "0 turns it off.");
                controls.Drag("Fade##ForestHaze", haze.fade, 0.1f, render::ForestHazeSettings::MinFade,
                              render::ForestHazeSettings::MaxFade, "%.1f m",
                              "Metres below the canopy's top over which the haze thins to nothing.");
                if (haze.Active())
                {
                    // A closed canopy of 20 m trees at the default canopy density (SunOcclusion.cpp ResolveCanopyTexels).
                    constexpr float ClosedCanopyExtinction = 3.0f / 20.0f;
                    ImGui::TextDisabled("Under a closed 20 m canopy, 95%% hidden at %.0f m.",
                                        3.0f / (haze.strength * ClosedCanopyExtinction));
                }
                ImGui::TextDisabled("Needs the sun's Distant Canopy Shadows (the canopy layer). Drawn within the\n"
                                    "Volumetric Distance.");
            }

            if (Section("Quality", false))
            {
                controls.Drag("Volumetric Distance", settings.volumetricDistance, 1.0f,
                              render::HeightFogSettings::kMinVolumetricDistance,
                              render::HeightFogSettings::kMaxVolumetricDistance, "%.0f m",
                              "Within this distance shadows, noise and shadowed light glow shape the fog; beyond it the fog,\n"
                              "fog volumes and light glow continue smooth. Longer distances spread the same detail thinner.");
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

    namespace
    {
        // ---- fog volumes --------------------------------------------------------------------------------------------

        struct FogVolumePreset
        {
            const char *label;
            const char *description;
            render::FogVolumeSettings settings;
        };

        std::array<FogVolumePreset, 4> FogVolumePresets()
        {
            render::FogVolumeSettings bank;
            bank.density = 0.15f;
            bank.albedo = glm::vec3(0.9f);
            bank.anisotropy = 0.3f;
            bank.edgeFade = 0.5f;
            bank.heightFalloff = 0.3f;
            bank.noiseStrength = 0.6f;
            bank.noiseScale = 8.0f;

            render::FogVolumeSettings smoke = bank;
            smoke.density = 0.4f;
            smoke.albedo = glm::vec3(0.15f);
            smoke.anisotropy = 0.05f;
            smoke.heightFalloff = 0.0f;
            smoke.noiseScale = 3.0f;

            render::FogVolumeSettings glow = bank;
            glow.density = 0.05f;
            glow.albedo = {0.6f, 0.9f, 0.7f};
            glow.emission = {0.01f, 0.05f, 0.03f};
            glow.heightFalloff = 1.0f;

            render::FogVolumeSettings clearing;
            clearing.blend = render::FogVolumeBlend::Multiply;
            clearing.shape = render::FogVolumeShape::Ellipsoid;
            clearing.density = 0.0f;
            clearing.edgeFade = 0.6f;

            return {FogVolumePreset{"Fog Bank", "Soft, low-lying fog that thins upward, for lakes and hollows.", bank},
                    FogVolumePreset{"Smoke", "Dense, dark, absorbing smoke for fires and burnt rooms.", smoke},
                    FogVolumePreset{"Swamp Glow", "Thin fog that glows faintly green by itself.", glow},
                    FogVolumePreset{"Clearing", "Clears all fog inside it: around a light, inside a dry hut.", clearing}};
        }

        void InspectFogVolume(scene::Component &component, ComponentInspectorContext &context,
                              std::vector<scene::Property> &properties)
        {
            auto &volume = static_cast<scene::FogVolumeComponent &>(component);
            const auto before = volume.Serialize();
            auto settings = volume.GetSettings();
            auto size = volume.GetSize();
            Controls controls;

            const auto *scene = context.entity.GetScene();
            const auto heightFog = render::BuildSceneHeightFog(scene);
            if (!heightFog)
                ImGui::TextDisabled("No Height Fog in the scene: the volume is lit with its default contributions.");
            else
                ImGui::TextDisabled("Noise and light shadows within %.0f m of the camera (the Height Fog's Volumetric\n"
                                    "Distance); smooth beyond it, up to %.0f m.",
                                    heightFog->volumetricDistance, render::FogVolumeDrawDistance);

            ImGui::TextUnformatted("Preset");
            for (const auto &preset : FogVolumePresets())
            {
                if (ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(preset.label).x + 24.0f) ImGui::SameLine();
                if (ImGui::SmallButton(preset.label))
                {
                    settings = preset.settings;
                    controls.changed = true;
                }
                ImGui::SetItemTooltip("%s\nReplaces every setting except the size.", preset.description);
            }

            if (Section("Volume", true))
            {
                static constexpr std::array<const char *, 2> shapes{"Box", "Ellipsoid"};
                int shape = static_cast<int>(settings.shape);
                if (widgets::SegmentedControl("##FogVolumeShape", &shape, shapes))
                {
                    settings.shape = static_cast<render::FogVolumeShape>(shape);
                    controls.changed = true;
                }
                ImGui::SetItemTooltip("The volume's shape. An ellipsoid fills the box it is drawn in.");
                static constexpr std::array<const char *, 2> blends{"Add", "Multiply"};
                int blend = static_cast<int>(settings.blend);
                if (widgets::SegmentedControl("##FogVolumeBlend", &blend, blends))
                {
                    settings.blend = static_cast<render::FogVolumeBlend>(blend);
                    // Keep the volume meaningful in its new mode: a multiplier of 1 (or an Add volume of nothing)
                    // would draw nothing.
                    settings.density = settings.blend == render::FogVolumeBlend::Multiply ? 0.0f : 0.1f;
                    controls.changed = true;
                }
                ImGui::SetItemTooltip("Add fog, or Multiply the density of all fog inside (0 clears it).");
                controls.changed |= ImGui::DragFloat3("Size", &size.x, 0.1f, scene::FogVolumeComponent::kMinSize,
                                                      scene::FogVolumeComponent::kMaxSize, "%.1f m",
                                                      ImGuiSliderFlags_AlwaysClamp);
                Controls::Tip("Unscaled size; the entity's scale multiplies it. Drag the handles in the viewport.");
                if (settings.blend == render::FogVolumeBlend::Multiply)
                    controls.Slider("Multiplier", settings.density, 0.0f, render::FogVolumeSettings::kMaxMultiplier, "%.2f",
                                    "Factor on the density of every fog inside, height fog included: 0 clears it,\n"
                                    "above 1 thickens it.");
                else
                {
                    controls.Slider("Density", settings.density, 0.0f, render::FogVolumeSettings::kMaxDensity, "%.3f",
                                    "Fog per metre at the volume's core.",
                                    ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
                    if (settings.density > 0.0f)
                        ImGui::TextDisabled("Hides 95%% of what is %.1f m behind it.", 3.0f / settings.density);
                }
                controls.Slider("Edge Fade", settings.edgeFade, 0.0f, 1.0f, "%.2f",
                                "How softly the volume fades in from its surface: 0 is a hard edge, 1 fades all the way\n"
                                "to the centre.");
            }

            if (settings.blend == render::FogVolumeBlend::Add)
            {
                if (Section("Appearance", true))
                {
                    controls.Color("Albedo", settings.albedo, "The colour of the light the fog scatters. Dark is smoke.");
                    controls.Slider("Anisotropy", settings.anisotropy, -0.85f, 0.85f, "%.2f",
                                    "Forward scattering: above 0 the fog glows looking toward the sun and lights.");
                    controls.changed |= ImGui::ColorEdit3("Emission", &settings.emission.x,
                                                          ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                    Controls::Tip("Light the fog gives off by itself per metre, without any light on it.");
                    controls.Slider("Height Falloff", settings.heightFalloff, 0.0f, 10.0f, "%.2f",
                                    "Density divides by e every 1/falloff metres above the volume's bottom; 0 is even.",
                                    ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
                }
                if (Section("Density Noise", false))
                {
                    controls.Slider("Strength", settings.noiseStrength, 0.0f, 1.0f, "%.2f",
                                    "Patchiness of the density. The average stays the same.");
                    controls.Drag("Scale", settings.noiseScale, 0.1f, 0.1f, 10000.0f, "%.1f m",
                                  "Size of the patches. They drift with the Height Fog's noise wind.");
                }
            }

            if (controls.changed)
            {
                volume.SetSettings(settings);
                volume.SetSize(size);
                Commit(context, "FogVolumeComponent", before, volume.Serialize());
            }
            properties.clear();
        }
    }

    void RegisterFogInspectors()
    {
        RegisterComponentInspector(scene::GetComponentTypeID<scene::HeightFogComponent>(), &InspectHeightFog);
        RegisterComponentInspector(scene::GetComponentTypeID<scene::FogVolumeComponent>(), &InspectFogVolume);
    }
}
