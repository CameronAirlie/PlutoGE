#pragma once

#include "PlutoGE/render/rhi/Resource.h"

#include <glm/glm.hpp>

#include <array>
#include <span>

namespace PlutoGE::render
{
    // The Physically Based atmosphere's look-up tables (AtmosphereConfig.h, shaders/AtmosphereLuts.slang). Each frame
    // with that sky draws the sky view and the aerial perspective volume for its camera; the transmittance and
    // multiple-scattering tables depend only on the atmosphere's medium and redraw when it changes.
    class AtmosphereLuts
    {
    public:
        using ShaderCode = rhi::GraphicsPipelineDescriptor::ShaderCode;
        enum Pass : std::size_t
        {
            Transmittance,
            MultipleScattering,
            SkyView,
            AerialPerspective,
            PassCount,
        };
        // Fragment entries in Pass order, sharing one vertex shader.
        bool Initialize(rhi::IRenderDevice &device, const ShaderCode &vertex, std::span<const ShaderCode, PassCount> fragments);
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }

        // Draws the tables for one sky. `block` is a BasicPostProcessParameters with the sky's lanes, the camera
        // (view, projection, flipY, cameraPosition) and nothing else read. `fallback` stands in for the
        // multiple-scattering table while it is being drawn.
        void Record(rhi::ICommandContext &commands, std::span<const std::byte> block,
                    const std::array<glm::vec4, 4> &medium, rhi::SamplerHandle sampler, rhi::TextureHandle fallback);

        [[nodiscard]] rhi::TextureHandle Table(Pass pass) const noexcept { return m_tables[pass].Get(); }
        // Draws the medium's tables again at the next Record (after a device reset, say).
        void Invalidate() noexcept { m_mediumValid = false; }
        void Shutdown();

    private:
        rhi::IRenderDevice *m_device = nullptr;
        std::array<rhi::GraphicsPipeline, PassCount> m_pipelines;
        std::array<rhi::Texture, PassCount> m_tables;
        rhi::Buffer m_parameters;
        std::array<glm::vec4, 4> m_medium{};
        bool m_mediumValid = false;
    };
}
