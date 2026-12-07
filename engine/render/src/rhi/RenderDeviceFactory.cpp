#include "PlutoGE/render/rhi/RenderDeviceFactory.h"

#include "PlutoGE/render/rhi/vulkan/VulkanBootstrap.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"

#include <exception>

namespace PlutoGE::render::rhi
{
    RenderDeviceCreationResult CreateRenderDevice(GraphicsApi graphicsApi)
    {
        return CreateRenderDevice(graphicsApi, SwapchainDescriptor{});
    }

    RenderDeviceCreationResult CreateRenderDevice(GraphicsApi graphicsApi, const SwapchainDescriptor &presentation)
    {
        RenderDeviceCreationResult result;
        result.requestedApi = graphicsApi;
        result.activeApi = graphicsApi;

        const auto info = vulkan::ProbeVulkanDevice();
        if (!info.available)
        {
            result.error = info.error;
            return result;
        }
        try
        {
            result.device = presentation.nativeWindow
                                ? std::make_unique<vulkan::VulkanDevice>(presentation)
                                : std::make_unique<vulkan::VulkanDevice>();
            result.deviceName = info.deviceName;
        }
        catch (const std::exception &exception)
        {
            result.error = exception.what();
        }
        return result;
    }
}
