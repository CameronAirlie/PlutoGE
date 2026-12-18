// The Lighting panel draws a scene's bake state in a hidden window: an out-of-date bake with an issue, and a scene
// never baked. With a path argument it writes the first state as a PPM for visual checks. Exits 77 without a window.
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
            sun->SetRotation({-60.0f, 30.0f, 0.0f});
            scene.AddEntity(std::move(sun));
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
