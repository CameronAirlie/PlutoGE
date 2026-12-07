#pragma once
// A CPU ImGui renderer backend for editor UI tests. It needs no GPU or graphics API, so panel tests run on any
// machine (including CI runners without a GPU), and Capture still produces a reviewable image.
//
// It follows the shape of ImGui's own backends: call ImGui_ImplSoftware_Init() after creating the context,
// ImGui_ImplSoftware_NewFrame() before ImGui::NewFrame(), ImGui_ImplSoftware_RenderDrawData() after
// ImGui::Render() (it only acknowledges texture requests; textures stay in ImGui's CPU memory), and
// ImGui_ImplSoftware_WritePpm() to rasterise the last frame's draw data to a binary PPM file.
//
// Rasterisation is point-sampled and unfiltered: good enough to review layout, not a pixel reference.
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace PlutoGE::testing::imgui_software
{
    struct Color
    {
        float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
    };

    inline Color Unpack(ImU32 value)
    {
        return {static_cast<float>((value >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f,
                static_cast<float>((value >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
                static_cast<float>((value >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f,
                static_cast<float>((value >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f};
    }

    inline Color Sample(const ImTextureData *texture, float u, float v)
    {
        if (!texture || !texture->Pixels || texture->Width <= 0 || texture->Height <= 0)
            return {1.0f, 1.0f, 1.0f, 1.0f};
        const int x = std::clamp(static_cast<int>(u * static_cast<float>(texture->Width)), 0, texture->Width - 1);
        const int y = std::clamp(static_cast<int>(v * static_cast<float>(texture->Height)), 0, texture->Height - 1);
        const unsigned char *texel = texture->Pixels + (x + y * texture->Width) * texture->BytesPerPixel;
        if (texture->Format == ImTextureFormat_Alpha8)
            return {1.0f, 1.0f, 1.0f, static_cast<float>(texel[0]) / 255.0f};
        return {texel[0] / 255.0f, texel[1] / 255.0f, texel[2] / 255.0f, texel[3] / 255.0f};
    }

    // Rasterises the draw data into an RGB image (top row first) cleared to `clear`.
    inline std::vector<float> Rasterize(const ImDrawData &drawData, int width, int height, Color clear)
    {
        std::vector<float> rgb(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3);
        for (std::size_t pixel = 0; pixel < rgb.size(); pixel += 3)
        {
            rgb[pixel] = clear.r;
            rgb[pixel + 1] = clear.g;
            rgb[pixel + 2] = clear.b;
        }
        const ImVec2 origin = drawData.DisplayPos;
        const ImVec2 scale = drawData.FramebufferScale;
        for (const ImDrawList *list : drawData.CmdLists)
        {
            for (const ImDrawCmd &command : list->CmdBuffer)
            {
                if (command.UserCallback)
                    continue; // Callbacks (including ImDrawCallback_ResetRenderState) carry no geometry here.
                const int clipMinX = std::max(0, static_cast<int>((command.ClipRect.x - origin.x) * scale.x));
                const int clipMinY = std::max(0, static_cast<int>((command.ClipRect.y - origin.y) * scale.y));
                const int clipMaxX = std::min(width, static_cast<int>(std::ceil((command.ClipRect.z - origin.x) * scale.x)));
                const int clipMaxY = std::min(height, static_cast<int>(std::ceil((command.ClipRect.w - origin.y) * scale.y)));
                if (clipMinX >= clipMaxX || clipMinY >= clipMaxY)
                    continue;
                // Font atlases arrive as ImTextureData; images registered by ID only (editor textures) draw untextured.
                const ImTextureData *texture = command.TexRef._TexData;
                for (unsigned int element = 0; element + 2 < command.ElemCount; element += 3)
                {
                    const ImDrawVert *vertices[3];
                    for (int corner = 0; corner < 3; ++corner)
                        vertices[corner] = &list->VtxBuffer[static_cast<int>(
                            command.VtxOffset + list->IdxBuffer[static_cast<int>(command.IdxOffset + element) + corner])];
                    float px[3], py[3];
                    for (int corner = 0; corner < 3; ++corner)
                    {
                        px[corner] = (vertices[corner]->pos.x - origin.x) * scale.x;
                        py[corner] = (vertices[corner]->pos.y - origin.y) * scale.y;
                    }
                    const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
                    if (std::abs(area) < 1e-8f)
                        continue;
                    const int minX = std::max(clipMinX, static_cast<int>(std::floor(std::min({px[0], px[1], px[2]}))));
                    const int minY = std::max(clipMinY, static_cast<int>(std::floor(std::min({py[0], py[1], py[2]}))));
                    const int maxX = std::min(clipMaxX, static_cast<int>(std::ceil(std::max({px[0], px[1], px[2]}))));
                    const int maxY = std::min(clipMaxY, static_cast<int>(std::ceil(std::max({py[0], py[1], py[2]}))));
                    const Color colors[3] = {Unpack(vertices[0]->col), Unpack(vertices[1]->col), Unpack(vertices[2]->col)};
                    for (int y = minY; y < maxY; ++y)
                    {
                        for (int x = minX; x < maxX; ++x)
                        {
                            const float sx = static_cast<float>(x) + 0.5f, sy = static_cast<float>(y) + 0.5f;
                            float w0 = ((px[1] - sx) * (py[2] - sy) - (px[2] - sx) * (py[1] - sy)) / area;
                            float w1 = ((px[2] - sx) * (py[0] - sy) - (px[0] - sx) * (py[2] - sy)) / area;
                            float w2 = 1.0f - w0 - w1;
                            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                                continue;
                            const float u = w0 * vertices[0]->uv.x + w1 * vertices[1]->uv.x + w2 * vertices[2]->uv.x;
                            const float v = w0 * vertices[0]->uv.y + w1 * vertices[1]->uv.y + w2 * vertices[2]->uv.y;
                            const Color texel = Sample(texture, u, v);
                            const float r = (w0 * colors[0].r + w1 * colors[1].r + w2 * colors[2].r) * texel.r;
                            const float g = (w0 * colors[0].g + w1 * colors[1].g + w2 * colors[2].g) * texel.g;
                            const float b = (w0 * colors[0].b + w1 * colors[1].b + w2 * colors[2].b) * texel.b;
                            const float a = (w0 * colors[0].a + w1 * colors[1].a + w2 * colors[2].a) * texel.a;
                            float *destination = &rgb[(static_cast<std::size_t>(y) * width + x) * 3];
                            destination[0] = r * a + destination[0] * (1.0f - a);
                            destination[1] = g * a + destination[1] * (1.0f - a);
                            destination[2] = b * a + destination[2] * (1.0f - a);
                        }
                    }
                }
            }
        }
        return rgb;
    }
}

inline bool ImGui_ImplSoftware_Init()
{
    ImGuiIO &io = ImGui::GetIO();
    io.BackendRendererName = "PlutoGE software (tests)";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
    ImGuiPlatformIO &platform = ImGui::GetPlatformIO();
    platform.Renderer_TextureMaxWidth = platform.Renderer_TextureMaxHeight = 8192;
    return true;
}

inline void ImGui_ImplSoftware_NewFrame() {}

// Acknowledges ImGui's texture requests. Pixels stay in ImTextureData, which the rasteriser samples directly.
inline void ImGui_ImplSoftware_UpdateTextures(ImVector<ImTextureData *> *textures)
{
    if (!textures)
        return;
    for (ImTextureData *texture : *textures)
    {
        if (texture->Status == ImTextureStatus_WantCreate)
        {
            texture->SetTexID(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(texture)));
            texture->SetStatus(ImTextureStatus_OK);
        }
        else if (texture->Status == ImTextureStatus_WantUpdates)
            texture->SetStatus(ImTextureStatus_OK);
        else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0)
        {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

inline void ImGui_ImplSoftware_RenderDrawData(ImDrawData *drawData)
{
    if (drawData)
        ImGui_ImplSoftware_UpdateTextures(drawData->Textures);
}

inline void ImGui_ImplSoftware_Shutdown()
{
    for (ImTextureData *texture : ImGui::GetPlatformIO().Textures)
        if (texture->RefCount == 1)
        {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    ImGuiIO &io = ImGui::GetIO();
    io.BackendRendererName = nullptr;
    io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
}

// Rasterises ImGui::GetDrawData() (the last ImGui::Render()) at width x height and writes a binary PPM.
inline bool ImGui_ImplSoftware_WritePpm(const std::string &path, int width, int height,
                                        PlutoGE::testing::imgui_software::Color clear = {0.1f, 0.1f, 0.1f, 1.0f})
{
    const ImDrawData *drawData = ImGui::GetDrawData();
    if (!drawData || width <= 0 || height <= 0)
        return false;
    const auto rgb = PlutoGE::testing::imgui_software::Rasterize(*drawData, width, height, clear);
    std::ofstream file(path, std::ios::binary);
    if (!file)
        return false;
    file << "P6\n" << width << " " << height << "\n255\n";
    std::vector<unsigned char> bytes(rgb.size());
    for (std::size_t index = 0; index < rgb.size(); ++index)
        bytes[index] = static_cast<unsigned char>(std::lround(std::clamp(rgb[index], 0.0f, 1.0f) * 255.0f));
    file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}
