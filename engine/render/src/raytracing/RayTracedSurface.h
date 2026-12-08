#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Resource.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <unordered_map>

namespace PlutoGE::render
{
    // A traced draw's surface, indexed by the hit's instance custom index (RayTracedInstance in RayTracedScene.slang).
    // Every instance of a draw shares its draw's record.
    //
    // The first three members are the surface's means over its textures, which every hit can use. The rest let ray
    // sources that sample textures (DDGIRayQueryTrace.slang with PLUTO_RT_TEXTURED_HITS) find the hit triangle's
    // texture coordinates and the material's textures; a zero geometry address means the means are all there is.
    struct alignas(16) RayTracedInstance
    {
        glm::vec4 albedo{0.0f};   // rgb mean diffuse reflectance
        glm::vec4 emission{0.0f}; // rgb mean emitted radiance
        glm::vec4 foliage{0.0f, 0.0f, 0.0f, 1.0f}; // rgb diffuse transmittance, a chance a ray stops at a triangle
        // Device addresses of the vertex and index buffers: vertices low, high, indices low, high words.
        glm::uvec4 geometry{0u};
        // x the draw's first index in the index buffer (the hit's primitive index counts from it), y the base colour's
        // bindless texture index, z the emission's (PLUTO_RT_NO_TEXTURE for the mean), w PLUTO_RT_SURFACE_* flags.
        glm::uvec4 surface{0u, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, 0u};
        glm::vec4 albedoFactor{0.0f};   // rgb: the sampled base colour times this is the diffuse reflectance
        glm::vec4 emissionFactor{0.0f}; // rgb: the sampled emission times this is the emitted radiance
        glm::vec4 uvScale{1.0f, 1.0f, 0.0f, 0.0f}; // xy: BasicDraw::uvScale, for both texture coordinate sets
    };
    static_assert(sizeof(RayTracedInstance) == 128);

    // Where a traced draw's triangles are, for hits that read their vertices: the vertex and index buffers' device
    // addresses (IRenderDevice::GetBufferDeviceAddress) and the first index of the traced range, counted from the start
    // of the index buffer, as the bottom level's triangles are.
    struct RayTracedGeometryAddresses
    {
        std::uint64_t vertices = 0, indices = 0;
        std::uint32_t firstIndex = 0;
        [[nodiscard]] bool Valid() const noexcept { return vertices != 0 && indices != 0; }
    };

    // The textures a draw's hits sample: those whose texels its surface means stand in for. Null where the mean does as
    // well: no texture, an emission texture read through a channel mask, or a base colour whose metallic share is not
    // known (a metallic texture without its mean, BasicDraw::meanMetalness).
    struct RayTracedSurfaceTextures
    {
        rhi::TextureHandle baseColor, emission;
        [[nodiscard]] bool Any() const noexcept { return static_cast<bool>(baseColor) || static_cast<bool>(emission); }
    };
    [[nodiscard]] RayTracedSurfaceTextures RayTracedTexturesOf(const BasicDraw &draw) noexcept;

    // Bindless indices of RayTracedTexturesOf's textures; rhi::InvalidBindlessIndex for those not sampled.
    struct RayTracedTextureIndices
    {
        std::uint32_t baseColor = rhi::InvalidBindlessIndex, emission = rhi::InvalidBindlessIndex;
    };

    // The record of `draw`'s hits: its means and, with valid geometry addresses and at least one texture index, what
    // textured hits need. Pure, so the layout and factors are checked without a device.
    [[nodiscard]] RayTracedInstance MakeRayTracedInstance(const BasicDraw &draw, const RayTracedGeometryAddresses &geometry = {},
                                                          const RayTracedTextureIndices &textures = {}) noexcept;

    // Bindless registrations of the textures a ray-traced scene's records name, one per texture with a shared sampler
    // (trilinear, repeating). A top-level build acquires the textures of its records between BeginBuild and EndBuild;
    // EndBuild releases those it no longer names (the device keeps a released slot until frames recorded before it
    // complete). Textures the bindless table refuses (still uploading, or the table full) get no index, and their
    // records use the means.
    class RayTracedTextureTable
    {
    public:
        // False when the device has no bindless table.
        bool Initialize(rhi::IRenderDevice &device);
        void Shutdown();
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }
        void BeginBuild() noexcept { ++m_build; }
        [[nodiscard]] std::uint32_t Acquire(rhi::TextureHandle texture);
        void EndBuild();
        [[nodiscard]] std::size_t Size() const noexcept { return m_entries.size(); }

    private:
        struct Entry
        {
            std::uint32_t index = rhi::InvalidBindlessIndex;
            std::uint64_t lastBuild = 0;
        };

        rhi::IRenderDevice *m_device = nullptr;
        rhi::Sampler m_sampler;
        std::unordered_map<std::uint64_t, Entry> m_entries; // by packed texture handle
        std::uint64_t m_build = 0;
    };
}
