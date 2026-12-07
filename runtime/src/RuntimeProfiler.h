#pragma once

#include "PlutoGE/ui/EditorProfiler.h"
#include "PlutoGE/ui/panels/ProfilerPanel.h"

#include <memory>

struct GLFWwindow;
struct ImGuiContext;
struct ImGui_ImplVulkanH_Window;

namespace PlutoGE::render::rhi
{
    class IRenderDevice;
}

namespace PlutoGE::render::rhi::vulkan
{
    class VulkanDevice;
}

namespace PlutoGE
{
    // A separate window and ImGui context keep the profiling UI independent of the game's renderer and input. It
    // presents its own swapchain through the game's Vulkan device: a second device would replace the engine's
    // global volk function pointers.
    class RuntimeProfiler
    {
    public:
        explicit RuntimeProfiler(render::RenderSceneFrontend &renderScene);
        ~RuntimeProfiler();
        // Fails when the device is not a Vulkan device created for a window.
        bool Initialize(render::rhi::IRenderDevice &device, bool visible = true);
        // Call between game frames, on the thread that presents them.
        void Draw();
        void Shutdown();
        ui::EditorProfiler profiler;
    private:
        bool RebuildSwapchain(int width, int height);

        render::rhi::vulkan::VulkanDevice *m_device = nullptr;
        GLFWwindow *m_window = nullptr;
        ImGuiContext *m_context = nullptr;
        std::unique_ptr<ImGui_ImplVulkanH_Window> m_windowData;
        ui::ProfilerPanel m_panel;
        bool m_glfwBackend = false;
        bool m_vulkanBackend = false;
        bool m_swapchainRebuild = false;
    };
}
