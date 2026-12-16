// The Physical Sky component's Atmosphere section (docs/PHYSICAL_SKY_ATMOSPHERE.md): the atmosphere model, aerial
// perspective and the scattering strengths, with what each does. The sun, moon, night sky and celestial frame stay on
// the generic property editor below it.
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/ui/ComponentInspectors.h"
#include "PlutoGE/ui/EditorShell.h"
#include "PlutoGE/ui/EditorWidgets.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace PlutoGE::ui
{
    namespace
    {
        // The properties this section draws; the generic editor shows the rest.
        constexpr std::array kAtmosphereProperties{"Atmosphere Model", "Aerial Perspective", "Rayleigh Strength",
                                                   "Mie Strength", "Mie Anisotropy", "Ozone Strength", "Ground Color"};

        void InspectPhysicalSky(scene::Component &component, ComponentInspectorContext &context,
                                std::vector<scene::Property> &properties)
        {
            auto &sky = static_cast<scene::PhysicalSkyComponent &>(component);
            auto settings = sky.GetSettings();
            const auto before = sky.Serialize();
            bool changed = false;
            const auto slider = [&](const char *label, float &value, float low, float high, const char *format,
                                    const char *tip, ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp)
            {
                changed |= ImGui::SliderFloat(label, &value, low, high, format, flags);
                ImGui::SetItemTooltip("%s", tip);
            };

            ImGui::SeparatorText("Atmosphere");
            static constexpr std::array<const char *, 2> models{"Analytic", "Physically Based"};
            int model = static_cast<int>(settings.atmosphereModel);
            if (widgets::SegmentedControl("##AtmosphereModel", &model, models))
            {
                settings.atmosphereModel = static_cast<render::AtmosphereModel>(model);
                changed = true;
            }
            ImGui::SetItemTooltip(
                "Physically Based: look-up tables with multiple scattering. Correct sunsets and twilight, a sky that\n"
                "changes as the camera climbs, and aerial perspective over distant surfaces. About 0.3 ms a frame on an integrated GPU.\n"
                "Analytic: the cheaper closed-form sky, as scenes made before the model existed use.\n"
                "Either way, light probes, bakes and ray-traced reflections evaluate the analytic sky.");
            const bool physical = settings.atmosphereModel == render::AtmosphereModel::PhysicallyBased;
            if (physical)
            {
                slider("Aerial Perspective", settings.aerialPerspectiveScale, 0.0f, 50.0f, "%.2f",
                       "Haze and blue tint between the camera and distant surfaces, as real air gives them.\n"
                       "1 treats a world unit as a metre; raise it to make a small world read as larger, 0 turns it off.",
                       ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
                if (settings.aerialPerspectiveScale > 0.0f)
                    ImGui::TextDisabled("Reaches %.0f m; beyond, surfaces keep the haze of that distance.",
                                        32000.0f / settings.aerialPerspectiveScale);
            }
            slider("Rayleigh Strength", settings.rayleighStrength, 0.0f, 4.0f, "%.2f",
                   "Air molecules: the blue of the sky and the red of sunsets. 1 is Earth.");
            slider("Mie Strength", settings.mieStrength, 0.0f, 4.0f, "%.2f",
                   "Haze and dust: the white glow around the sun and a paler horizon.");
            slider("Mie Anisotropy", settings.mieAnisotropy, -0.95f, 0.95f, "%.2f",
                   "How strongly haze scatters forward: higher concentrates the glow around the sun.");
            slider("Ozone Strength", settings.ozoneStrength, 0.0f, 4.0f, "%.2f",
                   physical ? "Ozone absorption high in the atmosphere: keeps the twilight zenith blue."
                            : "Ozone absorption of sunlight: a deeper blue and redder low sun.");
            changed |= ImGui::ColorEdit3("Ground Color", &settings.groundColor.x, ImGuiColorEditFlags_Float);
            ImGui::SetItemTooltip("The sky's colour below the horizon, where no geometry covers it.");

            if (changed)
            {
                sky.SetSettings(settings);
                const auto after = sky.Serialize();
                for (const auto &property : after)
                {
                    const auto previous = std::find_if(before.begin(), before.end(),
                                                       [&](const auto &other) { return other.name == property.name; });
                    if (previous == before.end() || previous->value != property.value)
                        context.entity.AddPrefabOverride(std::string("Component:PhysicalSkyComponent:") + property.name);
                }
                context.shell.MarkSceneDirty();
            }
            std::erase_if(properties, [](const scene::Property &property)
                          { return std::ranges::find(kAtmosphereProperties, property.name) != kAtmosphereProperties.end(); });
            ImGui::SeparatorText("Sun, Moon and Night");
        }
    }

    void RegisterSkyInspectors()
    {
        RegisterComponentInspector(scene::GetComponentTypeID<scene::PhysicalSkyComponent>(), &InspectPhysicalSky);
    }
}
