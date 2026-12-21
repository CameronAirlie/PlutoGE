// The Lighting panel draws a scene's bake state in a hidden window: an out-of-date bake with an issue, and a scene
// never baked. Its setup guide ticks steps off from the scene: Lighting Mode, lightmap UVs, the sun's and other lights'
// Modes, and the bake's state. With a path argument it writes the first state as a PPM for visual checks. Exits 77
// without a window.
#include "PlutoGE/ui/panels/LightingPanel.h"
#include "PlutoGE/ui/EditorFonts.h"
#include "PlutoGE/ui/EditorTheme.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include <GLFW/glfw3.h>
#include <backends/imgui_impl_glfw.h>
#include "ImGuiSoftwareRenderer.h"

#include <iostream>
#include <stdexcept>
#include <memory>
#include <string>

using namespace PlutoGE;

namespace
{
    constexpr int kWidth = 460, kHeight = 1100;

    struct TestScene
    {
        scene::Scene scene;
        std::unique_ptr<render::Mesh> cube{render::Mesh::Cube()};
        std::unique_ptr<render::Mesh> withoutUvs;
        render::Material material;
        scene::Entity *box = nullptr;
        scene::LightComponent *sunLight = nullptr;

        explicit TestScene(bool bake)
        {
            auto floor = std::make_unique<scene::Entity>();
            floor->SetName("Floor");
            floor->SetScale({10.0f, 0.2f, 10.0f});
            floor->AddComponent(new scene::MeshComponent({cube.get(), &material}))->SetStatic(true);
            scene.AddEntity(std::move(floor));
            auto boxEntity = std::make_unique<scene::Entity>();
            boxEntity->SetName("Box");
            boxEntity->SetPosition({0.0f, 2.1f, 0.0f});
            boxEntity->AddComponent(new scene::MeshComponent({cube.get(), &material}))->SetStatic(true);
            box = scene.AddEntity(std::move(boxEntity));
            render::MeshConfig config;
            config.data = cube->GetMeshData();
            withoutUvs.reset(render::Mesh::FromConfig(config));
            auto noUvs = std::make_unique<scene::Entity>();
            noUvs->SetName("Rock");
            noUvs->SetPosition({4.0f, 1.0f, 0.0f});
            noUvs->AddComponent(new scene::MeshComponent({withoutUvs.get(), &material}))->SetStatic(true);
            scene.AddEntity(std::move(noUvs));
            auto sun = std::make_unique<scene::Entity>();
            auto *light = sun->CreateComponent<scene::LightComponent>();
            light->GetLight().type = scene::LightType::Directional;
            light->SetBakeMode(render::LightBakeMode::Mixed);
            light->SetCastsShadows(true);
            sunLight = light;
            sun->SetName("Sun");
            sun->SetRotation({-60.0f, 30.0f, 0.0f});
            scene.AddEntity(std::move(sun));
            // A Realtime lamp: the guide suggests a Mode for it, without counting it as unfinished.
            auto lamp = std::make_unique<scene::Entity>();
            lamp->SetName("Lamp");
            lamp->SetPosition({0.0f, 3.0f, 2.0f});
            lamp->CreateComponent<scene::LightComponent>();
            scene.AddEntity(std::move(lamp));
            auto sky = std::make_unique<scene::Entity>();
            sky->CreateComponent<scene::PhysicalSkyComponent>();
            scene.AddEntity(std::move(sky));
            if (!bake)
                return;
            scene::SceneBakeSettings settings;
            settings.bakeProbeVolume = false;
            auto *baked = scene.GetBakedLighting();
            if (!baked)
            {
                auto entity = std::make_unique<scene::Entity>();
                entity->SetName("Baked Lighting");
                baked = entity->CreateComponent<scene::BakedLightingComponent>();
                scene.AddEntity(std::move(entity));
            }
            auto lightmapSettings = baked->GetBakeSettings();
            scene::ApplyLightmapQuality(lightmapSettings, scene::LightmapQuality::Draft);
            baked->SetBakeSettings(lightmapSettings);
            if (!scene::SceneBaker().Bake(scene, settings).succeeded)
                throw std::runtime_error("Test bake failed");
            baked->SetBakeFingerprint(scene::ComputeLightingFingerprint(scene));
        }
    };

    bool RenderPanel(ui::LightingPanel &panel, scene::Scene &scene, int width, bool advanced = false)
    {
        ImGui_ImplSoftware_NewFrame();
        ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(kWidth), static_cast<float>(kHeight));
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(kHeight)));
        ImGui::Begin("Lighting", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        if (advanced)
            ImGui::GetStateStorage()->SetInt(ImGui::GetID("Advanced"), 1);
        panel.RenderContent(scene);
        ImGui::End();
        ImGui::Render();
        ImGui_ImplSoftware_RenderDrawData(ImGui::GetDrawData());
        return ImGui::GetDrawData()->TotalVtxCount > 0;
    }

    // The guide's step with this title, from a panel of its own (a panel keeps its summary for half a second).
    ui::LightingPanel::SetupStep Step(scene::Scene &scene, const std::string &title)
    {
        ui::LightingPanel panel({"Lighting"});
        for (auto &step : panel.DescribeSetup(scene))
            if (step.title == title)
                return step;
        throw std::runtime_error("No guide step " + title);
    }

    bool Expect(bool condition, const std::string &what)
    {
        if (!condition)
            std::cerr << "FAIL " << what << '\n';
        return condition;
    }

    bool HasAction(const ui::LightingPanel::SetupStep &step, const std::string &label)
    {
        for (const auto &action : step.actions)
            if (action.label == label)
                return true;
        return false;
    }

    bool CheckGuide(TestScene &baked, TestScene &fresh)
    {
        using State = ui::LightingPanel::StepState;
        bool valid = true;
        valid = Expect(Step(baked.scene, "Use baked lighting").state == State::Done, "baked scene uses its bake") && valid;
        const auto uvs = Step(baked.scene, "Mark level geometry Static");
        valid = Expect(uvs.state == State::ToDo && HasAction(uvs, "Select 1 Object") && uvs.text.find("no lightmap UVs") != std::string::npos,
                       "the mesh without lightmap UVs is a step to do, with a button selecting it") && valid;
        valid = Expect(Step(baked.scene, "Bake the sun's shadows").state == State::Done, "a Mixed sun casting shadows is done") && valid;
        const auto lamps = Step(baked.scene, "Choose the other lights' Mode");
        valid = Expect(lamps.state == State::Optional && HasAction(lamps, "Make Them Mixed"), "a Realtime lamp is advice, not a step to do") && valid;
        valid = Expect(Step(baked.scene, "Bounce light (GI)").state == State::Done, "sky and sun give bounce light") && valid;
        valid = Expect(Step(baked.scene, "Bake").state == State::ToDo, "a moved static object leaves the bake to do") && valid;
        valid = Expect(Step(fresh.scene, "Bake").state == State::ToDo && Step(fresh.scene, "Bake").text.find("Bake Lighting") != std::string::npos,
                       "an unbaked scene says how to bake") && valid;

        baked.sunLight->SetBakeMode(render::LightBakeMode::Realtime);
        const auto sun = Step(baked.scene, "Bake the sun's shadows");
        valid = Expect(sun.state == State::ToDo && HasAction(sun, "Make Sun Mixed") && sun.text.find("(Sun)") != std::string::npos,
                       "a Realtime sun names itself and offers Make Sun Mixed") && valid;
        baked.sunLight->SetBakeMode(render::LightBakeMode::Mixed);
        baked.sunLight->SetCastsShadows(false);
        valid = Expect(HasAction(Step(baked.scene, "Bake the sun's shadows"), "Turn On Sun Shadows"), "a shadowless Mixed sun offers its shadows") && valid;
        baked.sunLight->SetCastsShadows(true);

        // Probes need nothing placed: automatic probes are done; turned off with no volume, they are a step to do.
        const auto probes = Step(baked.scene, "Light moving objects with probes");
        valid = Expect(probes.state == State::Done && probes.actions.empty() && probes.text.find("Automatic probes") != std::string::npos,
                       "automatic probes need no volume") && valid;
        baked.scene.GetBakedLighting()->SetAutomaticProbes(false);
        const auto off = Step(baked.scene, "Light moving objects with probes");
        valid = Expect(off.state == State::ToDo && HasAction(off, "Turn On Automatic Probes"),
                       "probes turned off with no volume offer to turn them on") && valid;
        baked.scene.GetBakedLighting()->SetAutomaticProbes(true);

        baked.scene.GetBakedLighting()->SetLightingMode(scene::SceneLightingMode::Realtime);
        const auto mode = Step(baked.scene, "Use baked lighting");
        valid = Expect(mode.state == State::ToDo && HasAction(mode, "Use Baked Lighting"), "Realtime lighting is the first step to do") && valid;
        baked.scene.GetBakedLighting()->SetLightingMode(scene::SceneLightingMode::Baked);
        return valid;
    }
}

int main(int argc, char **argv) try
{
    if (!glfwInit())
        return 77;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    auto *window = glfwCreateWindow(kWidth, kHeight, "Lighting panel test", nullptr, nullptr);
    if (!window)
    {
        glfwTerminate();
        return 77;
    }
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ui::fonts::EditorFontLibrary fonts;
    fonts.Load(ImGui::GetIO());
    ui::ApplyActiveEditorTheme();
    ImGui_ImplGlfw_InitForOther(window, false);
    ImGui_ImplSoftware_Init();

    bool valid = true;
    {
        TestScene baked(true);
        TestScene fresh(false);
        baked.box->SetPosition({1.0f, 2.1f, 0.0f});
        valid = CheckGuide(baked, fresh) && valid;
    }
    {
        TestScene baked(true);
        // A static object moved after the bake: the panel says the bake is out of date.
        baked.box->SetPosition({1.0f, 2.1f, 0.0f});
        ui::LightingPanel panel({"Lighting"});
        for (int frame = 0; frame < 3; ++frame)
            valid = RenderPanel(panel, baked.scene, kWidth) && valid;
        if (argc > 1)
            valid = ImGui_ImplSoftware_WritePpm(argv[1], kWidth, kHeight) && valid;
        valid = RenderPanel(panel, baked.scene, kWidth, true) && RenderPanel(panel, baked.scene, kWidth, true) && valid;
        if (argc > 3)
            valid = ImGui_ImplSoftware_WritePpm(argv[3], kWidth, kHeight) && valid;
        // Narrow: nothing may assert or overflow when the panel is docked thin.
        valid = RenderPanel(panel, baked.scene, 260) && RenderPanel(panel, baked.scene, 260) && valid;
    }
    {
        TestScene fresh(false);
        ui::LightingPanel panel({"Lighting"});
        valid = RenderPanel(panel, fresh.scene, kWidth) && RenderPanel(panel, fresh.scene, kWidth) && valid;
        if (argc > 2)
            valid = ImGui_ImplSoftware_WritePpm(argv[2], kWidth, kHeight) && valid;
    }
    ImGui_ImplSoftware_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    std::cout << (valid ? "PASS lighting panel renders\n" : "FAIL lighting panel did not render\n");
    return valid ? 0 : 1;
}
catch (const std::exception &error)
{
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
