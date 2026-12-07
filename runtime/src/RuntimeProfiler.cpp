#include "RuntimeProfiler.h"

#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_vulkan.h>

#include <cstdint>
#include <iostream>

namespace PlutoGE
{
    namespace
    {
        // Two images are enough for a diagnostics window; a non-blocking present mode keeps it from pacing the game.
        constexpr std::uint32_t kMinImageCount = 2;
    }

    RuntimeProfiler::RuntimeProfiler(render::RenderSceneFrontend &renderScene)
        : m_panel(ui::PanelConfig{"Runtime Profiler"}, &profiler, nullptr, &renderScene) {}

    RuntimeProfiler::~RuntimeProfiler() { Shutdown(); }

    bool RuntimeProfiler::Initialize(render::rhi::IRenderDevice &device, bool visible)
    {
        if (m_window || device.GetApi() != render::rhi::GraphicsApi::Vulkan)
            return false;
        auto &vulkanDevice = static_cast<render::rhi::vulkan::VulkanDevice &>(device);
        const auto context = vulkanDevice.GetPresentationContext();
        if (!context)
        {
            std::cerr << "Runtime profiler needs a Vulkan device created for a window.\n";
            return false;
        }

        glfwDefaultWindowHints();
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_VISIBLE, visible ? GLFW_TRUE : GLFW_FALSE);
        m_window = glfwCreateWindow(1100, 800, "PlutoGE Runtime Profiler", nullptr, nullptr);
        glfwDefaultWindowHints();
        if (!m_window)
            return false;
        m_device = &vulkanDevice;

        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkBool32 supported = VK_FALSE;
        if (glfwCreateWindowSurface(context->instance, m_window, nullptr, &surface) != VK_SUCCESS ||
            vkGetPhysicalDeviceSurfaceSupportKHR(context->physicalDevice, context->queueFamily, surface, &supported) != VK_SUCCESS ||
            !supported)
        {
            std::cerr << "Runtime profiler window cannot present with the game's Vulkan queue.\n";
            if (surface)
                vkDestroySurfaceKHR(context->instance, surface, nullptr);
            glfwDestroyWindow(m_window);
            m_window = nullptr;
            m_device = nullptr;
            return false;
        }

        m_windowData = std::make_unique<ImGui_ImplVulkanH_Window>();
        auto &windowData = *m_windowData;
        windowData.Surface = surface;
        const VkFormat formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8_UNORM, VK_FORMAT_R8G8B8_UNORM};
        windowData.SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(
            context->physicalDevice, surface, formats, static_cast<int>(std::size(formats)), VK_COLORSPACE_SRGB_NONLINEAR_KHR);
        const VkPresentModeKHR presentModes[] = {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR};
        windowData.PresentMode = ImGui_ImplVulkanH_SelectPresentMode(
            context->physicalDevice, surface, presentModes, static_cast<int>(std::size(presentModes)));
        windowData.ClearValue.color = {{0.1f, 0.1f, 0.1f, 1.0f}};

        auto *previousContext = ImGui::GetCurrentContext();
        m_context = ImGui::CreateContext();
        ImGui::SetCurrentContext(m_context);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::StyleColorsDark();

        int width = 0, height = 0;
        glfwGetFramebufferSize(m_window, &width, &height);
        bool created = false;
        {
            // Creating the swapchain idles the device and submits on the shared queue.
            auto lock = m_device->LockQueue();
            ImGui_ImplVulkanH_CreateOrResizeWindow(context->instance, context->physicalDevice, context->device,
                                                   &windowData, context->queueFamily, nullptr,
                                                   width > 0 ? width : 1100, height > 0 ? height : 800,
                                                   kMinImageCount, 0);
            created = windowData.Swapchain != VK_NULL_HANDLE;
        }
        m_glfwBackend = created && ImGui_ImplGlfw_InitForVulkan(m_window, true);
        if (m_glfwBackend)
        {
            ImGui_ImplVulkan_InitInfo init{};
            init.ApiVersion = VK_API_VERSION_1_3;
            init.Instance = context->instance;
            init.PhysicalDevice = context->physicalDevice;
            init.Device = context->device;
            init.QueueFamily = context->queueFamily;
            init.Queue = context->queue;
            init.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
            init.MinImageCount = kMinImageCount;
            init.ImageCount = windowData.ImageCount;
            init.PipelineInfoMain.RenderPass = windowData.RenderPass;
            // The font atlas upload submits on the shared queue.
            auto lock = m_device->LockQueue();
            m_vulkanBackend = ImGui_ImplVulkan_Init(&init);
        }
        ImGui::SetCurrentContext(previousContext);
        if (!m_vulkanBackend)
        {
            Shutdown();
            return false;
        }
        return true;
    }

    bool RuntimeProfiler::RebuildSwapchain(int width, int height)
    {
        const auto context = m_device->GetPresentationContext();
        auto lock = m_device->LockQueue();
        ImGui_ImplVulkan_SetMinImageCount(kMinImageCount);
        ImGui_ImplVulkanH_CreateOrResizeWindow(context->instance, context->physicalDevice, context->device,
                                               m_windowData.get(), context->queueFamily, nullptr, width, height,
                                               kMinImageCount, 0);
        m_windowData->FrameIndex = 0;
        m_swapchainRebuild = false;
        return m_windowData->Swapchain != VK_NULL_HANDLE;
    }

    void RuntimeProfiler::Draw()
    {
        if (!m_window) return;
        if (glfwWindowShouldClose(m_window))
        {
            Shutdown();
            return;
        }
        auto *previousContext = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(m_context);

        auto &windowData = *m_windowData;
        int width = 0, height = 0;
        glfwGetFramebufferSize(m_window, &width, &height);
        // A minimised window has no framebuffer; the UI still runs so input and capture state stay current.
        bool drawable = width > 0 && height > 0 && windowData.SemaphoreCount > 0;
        if (width > 0 && height > 0 && (m_swapchainRebuild || width != windowData.Width || height != windowData.Height))
            drawable = RebuildSwapchain(width, height) && windowData.SemaphoreCount > 0;

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        if (ImGui::Begin("Runtime Profiler", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
        {
            ImGui::TextDisabled("Game frame timings exclude profiler window rendering.");
            m_panel.Render();
        }
        ImGui::End();
        ImGui::Render();
        auto *drawData = ImGui::GetDrawData();

        const VkDevice device = m_device->GetPresentationContext()->device;
        const VkQueue queue = m_device->GetPresentationContext()->queue;
        const auto semaphores = drawable ? windowData.FrameSemaphores[windowData.SemaphoreIndex]
                                         : ImGui_ImplVulkanH_FrameSemaphores{};
        // A zero timeout skips the frame rather than stall the game when no image is free.
        const VkResult acquired = drawable
                                      ? vkAcquireNextImageKHR(device, windowData.Swapchain, 0, semaphores.ImageAcquiredSemaphore,
                                                              VK_NULL_HANDLE, &windowData.FrameIndex)
                                      : VK_NOT_READY;
        if (acquired == VK_ERROR_OUT_OF_DATE_KHR || acquired == VK_SUBOPTIMAL_KHR)
            m_swapchainRebuild = true;
        if (acquired == VK_SUCCESS || acquired == VK_SUBOPTIMAL_KHR)
        {
            auto &frame = windowData.Frames[windowData.FrameIndex];
            vkWaitForFences(device, 1, &frame.Fence, VK_TRUE, UINT64_MAX);
            vkResetFences(device, 1, &frame.Fence);
            vkResetCommandPool(device, frame.CommandPool, 0);
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(frame.CommandBuffer, &begin);
            VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            pass.renderPass = windowData.RenderPass;
            pass.framebuffer = frame.Framebuffer;
            pass.renderArea.extent = {static_cast<std::uint32_t>(windowData.Width), static_cast<std::uint32_t>(windowData.Height)};
            pass.clearValueCount = 1;
            pass.pClearValues = &windowData.ClearValue;
            vkCmdBeginRenderPass(frame.CommandBuffer, &pass, VK_SUBPASS_CONTENTS_INLINE);
            ImGui_ImplVulkan_RenderDrawData(drawData, frame.CommandBuffer);
            vkCmdEndRenderPass(frame.CommandBuffer);
            vkEndCommandBuffer(frame.CommandBuffer);

            const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &semaphores.ImageAcquiredSemaphore;
            submit.pWaitDstStageMask = &waitStage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &frame.CommandBuffer;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &semaphores.RenderCompleteSemaphore;
            VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            present.waitSemaphoreCount = 1;
            present.pWaitSemaphores = &semaphores.RenderCompleteSemaphore;
            present.swapchainCount = 1;
            present.pSwapchains = &windowData.Swapchain;
            present.pImageIndices = &windowData.FrameIndex;
            VkResult presented = VK_SUCCESS;
            {
                auto lock = m_device->LockQueue();
                if (vkQueueSubmit(queue, 1, &submit, frame.Fence) == VK_SUCCESS)
                    presented = vkQueuePresentKHR(queue, &present);
            }
            if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR)
                m_swapchainRebuild = true;
            windowData.SemaphoreIndex = (windowData.SemaphoreIndex + 1) % windowData.SemaphoreCount;
        }
        ImGui::SetCurrentContext(previousContext);
    }

    void RuntimeProfiler::Shutdown()
    {
        if (!m_window) return;
        auto *previousContext = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(m_context);
        const auto context = m_device ? m_device->GetPresentationContext() : std::nullopt;
        {
            std::unique_lock<std::recursive_mutex> lock;
            if (m_device)
            {
                lock = m_device->LockQueue();
                vkDeviceWaitIdle(context->device);
            }
            if (m_vulkanBackend) ImGui_ImplVulkan_Shutdown();
            if (m_windowData && context)
            {
                if (m_windowData->Swapchain)
                    ImGui_ImplVulkanH_DestroyWindow(context->instance, context->device, m_windowData.get(), nullptr);
                if (m_windowData->Surface)
                    vkDestroySurfaceKHR(context->instance, m_windowData->Surface, nullptr);
            }
        }
        if (m_glfwBackend) ImGui_ImplGlfw_Shutdown();
        if (m_context) ImGui::DestroyContext(m_context);
        ImGui::SetCurrentContext(previousContext == m_context ? nullptr : previousContext);
        glfwDestroyWindow(m_window);
        m_window = nullptr;
        m_context = nullptr;
        m_windowData.reset();
        m_device = nullptr;
        m_vulkanBackend = m_glfwBackend = m_swapchainRebuild = false;
        profiler.StopCapture();
    }
}
