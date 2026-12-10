#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/DeferredCapturePolicy.h"
#include "PlutoGE/render/DeferredLocalLightPolicy.h"
#include "PlutoGE/render/PipelineStandIns.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "ScreenTileRegion.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>

namespace PlutoGE::render
{
    // The lighting terms opaque surfaces can leave to DeferredSurfaceLighting. Each term has its own geometry-pipeline
    // constant, normal mark (SurfaceNormalMarks.slang) and policy deciding when a frame defers it; the pass evaluates
    // whichever terms the frame defers in one read of the G-buffer. A new term takes the next bit, a constant in
    // DeferredSurfaceLighting.slang (TermConstantIds) and an eligibility rule here.
    enum DeferredSurfaceTerm : std::uint32_t
    {
        // Point, spot and rectangle lights (kSurfaceDeferredLocalLights; DeferredLocalLightPolicy).
        DeferredLocalLightTerm = 1u << 0,
        // Reflection captures on lightmapped surfaces (kSurfaceDeferredCaptures; DeferredCapturePolicy).
        DeferredCaptureTerm = 1u << 1,
    };
    inline constexpr std::uint32_t DeferredSurfaceTermCount = 2;

    // Draws the G-buffer describes completely for local lights: standard materials (no graph lighting), without clear
    // coat, sheen or thin transmission, which the loop reads but the G-buffer does not hold. Others light locally in the
    // forward pass and leave their pixels unmarked.
    [[nodiscard]] bool DeferredLocalLightEligible(const BasicDraw &draw) noexcept;

    // Draws whose capture reflections the G-buffer can rebuild: lightmapped, opaque or alpha-tested draws eligible for
    // local lights, and not terrain, impostors or detail grass, whose shaders read terms the G-buffer does not hold
    // (terrain sky occlusion). Under captures a lightmapped surface's diffuse light stays its texels', so only the
    // reflection needs the captures.
    [[nodiscard]] bool DeferredCaptureEligible(const BasicDraw &draw) noexcept;

    // Where the geometry pass can defer capture reflections: tiles of eligible draws' bounds inside a capture's box
    // (outside every box the captures weigh nothing). Empty when nothing can defer; the whole target when an eligible
    // draw's extent is unknown and a capture is active.
    [[nodiscard]] ScreenRegion DeferredCapturePixelRegion(std::span<const BasicDraw> draws,
                                                          std::span<const BasicIblCapture> captures,
                                                          const glm::mat4 &viewProjection, std::uint32_t width,
                                                          std::uint32_t height, bool flipY);

    // The luminance the geometry pass encodes deferred capture relighting against (BakedEnvironment.slang
    // encodeCaptureRelight): the brightest relighting capture's own mean radiance (its irradiance's constant term).
    // Zero when no active capture relights.
    [[nodiscard]] float CaptureRelightReference(std::span<const BasicIblCapture> captures) noexcept;

    // The deferred terms for eligible opaque surfaces, once per pixel from the G-buffer
    // (shaders/DeferredSurfaceLighting.slang), after the geometry pass and before anything reads the scene colour or the
    // environment reflection (the probe resolve, decals). The geometry pipelines of eligible draws compile each deferred
    // term out and mark their pixels in the normal's alpha.
    //
    // Why deferred: on a GPU where the surface shader's registers limit occupancy, moving a term's registers out of it
    // doubles the waves it keeps in flight (docs/dev/rendering-performance.md), and thin geometry no longer shades the
    // term for helper lanes. Why one pass: on a shared-memory GPU a full-screen pass costs mostly what it reads and
    // blends, which the terms share.
    //
    // The pass reads the resources the geometry pipelines bind and records with their bindings.
    class DeferredSurfaceLighting
    {
    public:
        using ShaderCode = rhi::GraphicsPipelineDescriptor::ShaderCode;
        struct Shaders
        {
            ShaderCode vertex;
            // Adds to the scene colour; and to the scene colour and the environment reflection target.
            ShaderCode color, colorAndReflections;
        };
        // Command slots of what only this pass binds; bindings in DeferredSurfaceLighting.slang and DepthReceiver.slang.
        static constexpr std::uint32_t DepthSlot = 39, ParametersSlot = 40;
        static constexpr std::uint32_t NormalSlot = 42, AlbedoSlot = 43, MaterialSlot = 44;
        static constexpr std::uint32_t DepthBinding = 6, ParametersBinding = 9;
        // Draws with a compiled variant of more features while the frame's own compiles (BasicRenderer::SetPipelineStandIns).
        void SetPipelineStandIns(bool enabled) noexcept { m_pipelineStandIns = enabled; }
        static constexpr std::uint32_t NormalBinding = 12, AlbedoBinding = 13, MaterialBinding = 14;
        // The [vk::constant_id] of each term's constant, by DeferredSurfaceTerm bit.
        static constexpr std::uint32_t TermConstantIds[DeferredSurfaceTermCount] = {20, 21};

        // `layout` is a geometry shading pipeline's descriptor: the pass keeps the bindings its shader reads.
        bool Initialize(rhi::IRenderDevice &device, const rhi::GraphicsPipelineDescriptor &layout, const Shaders &shaders);
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }
        // Writes this frame's parameters: `clip` is the jittered view-projection the coverage depth was drawn with.
        void Prepare(std::uint32_t width, std::uint32_t height, const glm::mat4 &clip);
        struct Targets
        {
            rhi::TextureHandle color, depth, normal, albedo, material;
            // The geometry pass's environment reflection, when its layout writes one; it receives the captures' share.
            rhi::TextureHandle environmentSpecular;
            rhi::SamplerHandle pointSampler;
        };
        // Records the pass outside rendering, once per rectangle of `region` (pixels outside it defer nothing).
        // `terms` are the frame's DeferredSurfaceTerm bits and `features` its SurfaceFeature bits; `bindShared` binds
        // what the geometry pipelines read (frame, light clusters, shadows, contact shadows, capture atlases).
        void Record(rhi::ICommandContext &commands, std::uint32_t terms, std::uint32_t features, const Targets &targets,
                    const ScreenRegion &region, const std::function<void(rhi::ICommandContext &)> &bindShared);
        void Shutdown();

    private:
        rhi::PipelineHandle Pipeline(std::uint32_t terms, std::uint32_t features, bool reflections);

        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipelineDescriptor m_descriptor;
        ShaderCode m_colorFragment, m_reflectionsFragment;
        std::unordered_map<std::uint64_t, rhi::GraphicsPipeline> m_pipelines;
        // A variant with more surface features stands in while one compiles; the terms and targets must match.
        PipelineStandIns<std::uint64_t> m_standIns;
        bool m_pipelineStandIns = false;
        rhi::Buffer m_parameters;
        std::uint32_t m_width = 0, m_height = 0;
    };
}
