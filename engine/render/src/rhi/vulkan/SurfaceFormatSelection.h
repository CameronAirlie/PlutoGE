#pragma once
// Picks the swapchain's surface format for a display output mode (rhi::DisplayOutputMode, docs/HDR_OUTPUT.md). Pure
// so tests can feed it the format lists of displays they do not have.
#include "PlutoGE/render/rhi/RenderDevice.h"

#include <volk.h>

#include <optional>
#include <span>

namespace PlutoGE::render::rhi::vulkan
{
    struct SurfaceFormatChoice
    {
        VkSurfaceFormatKHR format{};
        DisplayOutputMode mode = DisplayOutputMode::Sdr;
    };

    // The surface format `mode` presents with, or nothing when the surface does not offer it.
    [[nodiscard]] inline std::optional<VkSurfaceFormatKHR> FindSurfaceFormat(std::span<const VkSurfaceFormatKHR> formats,
                                                                              DisplayOutputMode mode)
    {
        const auto find = [&](VkFormat format, VkColorSpaceKHR space) -> std::optional<VkSurfaceFormatKHR>
        {
            for (const auto &candidate : formats)
                if (candidate.format == format && candidate.colorSpace == space)
                    return candidate;
            return std::nullopt;
        };
        switch (mode)
        {
        case DisplayOutputMode::Hdr10:
            if (auto format = find(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)) return format;
            if (auto format = find(VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)) return format;
            return find(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_HDR10_ST2084_EXT);
        case DisplayOutputMode::ScRgb:
            return find(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
        case DisplayOutputMode::Sdr:
            break;
        }
        // SDR: an 8-bit UNORM format (frames are already display encoded), else an sRGB one, in the sRGB space.
        for (const auto format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
            if (auto found = find(format, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)) return found;
        for (const auto format : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB})
            if (auto found = find(format, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)) return found;
        return std::nullopt;
    }

    // The format for `requested`, falling back to SDR (and then to the surface's first format) when it is not offered.
    [[nodiscard]] inline SurfaceFormatChoice SelectSurfaceFormat(std::span<const VkSurfaceFormatKHR> formats,
                                                                 DisplayOutputMode requested)
    {
        if (requested != DisplayOutputMode::Sdr)
            if (const auto format = FindSurfaceFormat(formats, requested))
                return {*format, requested};
        if (const auto format = FindSurfaceFormat(formats, DisplayOutputMode::Sdr))
            return {*format, DisplayOutputMode::Sdr};
        return {formats.empty() ? VkSurfaceFormatKHR{} : formats.front(), DisplayOutputMode::Sdr};
    }
}
