#pragma once
// A hidden window running the editor's ImGui setup (fonts, theme) for inspector tests: draw frames with
// Frame(), and Capture() a frame to a .ppm for visual review. ImGui renders on the CPU (ImGuiSoftwareRenderer.h),
// so no GPU is needed; Create() fails only when GLFW cannot open a window.
#include "PlutoGE/ui/EditorFonts.h"
#include "PlutoGE/ui/EditorTheme.h"

#include <GLFW/glfw3.h>
#include <backends/imgui_impl_glfw.h>
#include "ImGuiSoftwareRenderer.h"

#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace PlutoGE::ui::testing
{
    constexpr int kWidth = 900;
    constexpr int kHeight = 900;

    struct Window
    {
        GLFWwindow *handle = nullptr;
        ui::fonts::EditorFontLibrary fonts;

        bool Create()
        {
            if (!glfwInit())
                return false;
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            handle = glfwCreateWindow(kWidth, kHeight, "Inspector test", nullptr, nullptr);
            if (!handle)
                return false;
            ImGui::CreateContext();
            ImGui::GetIO().IniFilename = nullptr;
            fonts.Load(ImGui::GetIO());
            ui::ApplyActiveEditorTheme();
            ImGui_ImplGlfw_InitForOther(handle, false);
            ImGui_ImplSoftware_Init();
            return true;
        }

        ~Window()
        {
            if (!handle)
                return;
            ImGui_ImplSoftware_Shutdown();
            ImGui_ImplGlfw_Shutdown();
            ImGui::DestroyContext();
            glfwDestroyWindow(handle);
            glfwTerminate();
        }

        void Frame(const std::function<void()> &draw)
        {
            ImGui_ImplSoftware_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            ImGui::GetIO().DisplaySize = ImVec2(kWidth, kHeight);
            ImGui::NewFrame();
            draw();
            ImGui::Render();
            ImGui_ImplSoftware_RenderDrawData(ImGui::GetDrawData());
        }

        void Capture(const std::string &path) const
        {
            ImGui_ImplSoftware_WritePpm(path, kWidth, kHeight);
        }
    };
}
