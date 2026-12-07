#pragma once

#include "PlutoGE/render/rhi/RenderDevice.h"

#include <memory>
#include <string>

namespace PlutoGE::render::rhi
{
    struct RenderDeviceCreationResult
    {
        std::unique_ptr<IRenderDevice> device;
        GraphicsApi requestedApi = GraphicsApi::Vulkan;
        GraphicsApi activeApi = GraphicsApi::Vulkan;
        std::string deviceName;
        std::string error;

        [[nodiscard]] explicit operator bool() const noexcept { return device != nullptr; }
    };

    // Creates the Vulkan device. There is no fallback backend: on failure `error` says why.
    [[nodiscard]] RenderDeviceCreationResult CreateRenderDevice(GraphicsApi graphicsApi);
    [[nodiscard]] RenderDeviceCreationResult CreateRenderDevice(GraphicsApi graphicsApi,
                                                                const SwapchainDescriptor &presentation);
}
