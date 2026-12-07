#include "RuntimeProfiler.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <exception>
#include <iostream>
#include <memory>

int main()
{
    if (!glfwInit()) return 77;
    bool valid = true;
    PlutoGE::render::RenderSceneFrontend renderScene;
    // A device made without a window cannot present the profiler. It goes first: each device loads volk's global
    // function pointers for itself, so the device the profiler uses must be the last one created.
    try
    {
        PlutoGE::render::rhi::vulkan::VulkanDevice headless;
        PlutoGE::RuntimeProfiler window(renderScene);
        valid = !window.Initialize(headless, false) && valid;
    }
    catch (const std::exception &error)
    {
        std::cout << "Vulkan unavailable, skipping: " << error.what() << "\n";
        glfwTerminate();
        return 77;
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    auto *game = glfwCreateWindow(64, 64, "Test game", nullptr, nullptr);
    if (!game) { glfwTerminate(); return 77; }
    std::unique_ptr<PlutoGE::render::rhi::vulkan::VulkanDevice> device;
    try
    {
        device = std::make_unique<PlutoGE::render::rhi::vulkan::VulkanDevice>(
            PlutoGE::render::rhi::SwapchainDescriptor{game, 64, 64, false});
    }
    catch (const std::exception &error)
    {
        std::cout << "Vulkan unavailable, skipping: " << error.what() << "\n";
        glfwDestroyWindow(game);
        glfwTerminate();
        return 77;
    }
    // Without a game ImGui context, none is left current.
    {
        PlutoGE::RuntimeProfiler window(renderScene);
        valid = window.Initialize(*device, false) && valid;
        window.profiler.AddFrameSample(16.0f);
        window.Draw();
        window.Draw();
        valid = valid && !ImGui::GetCurrentContext();
        window.Shutdown();
        window.Shutdown();
        valid = valid && !ImGui::GetCurrentContext();
    }
    // A game's ImGui context stays current across profiler rendering.
    auto *context = ImGui::CreateContext();
    {
        PlutoGE::RuntimeProfiler window(renderScene);
        valid = window.Initialize(*device, false) && valid;
        valid = valid && ImGui::GetCurrentContext() == context;
        window.profiler.StartCapture(1);
        PlutoGE::ui::EditorProfileFrame frame;
        frame.durationMs = 16.0f;
        window.profiler.RecordFrame(std::move(frame));
        window.Draw();
        valid = valid && ImGui::GetCurrentContext() == context;
        window.Shutdown();
        valid = valid && ImGui::GetCurrentContext() == context;
    }
    ImGui::DestroyContext(context);
    device.reset();
    glfwDestroyWindow(game);
    glfwTerminate();
    std::cout << (valid ? "Runtime profiler context isolation passed\n" : "Runtime profiler context isolation failed\n");
    return valid ? 0 : 1;
}
