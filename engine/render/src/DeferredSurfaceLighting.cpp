#include "DeferredSurfaceLighting.h"

#include "LightClusterGrid.h"
#include "SurfaceFeatures.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace PlutoGE::render
{
    namespace
    {
        // DepthReceiverParameters in DepthReceiver.slang.
        struct alignas(16) ReceiverParameters
        {
            glm::mat4 inverseClip{1.0f};
            glm::vec4 resolution{0.0f};
            glm::vec4 settings{0.0f};
        };

        // BasicRenderer binds the capture atlases from this slot (BasicLit.slang iblAtlas0..3).
        constexpr std::uint32_t FirstCaptureAtlasSlot = 27;

        // What the terms read of the geometry layout. Local lights: frame and virtual shadow parameters (uniform slots 0
        // and 1), light cluster masks, cascades (13 to 16, bound with the shadow maps), the virtual shadow atlas and page
        // table (19, 20, spot shadows), the point shadow atlas (21), the light visibility mask, the LTC table and the light
        // profile atlas.
        // Captures: the frame parameters and the capture atlases.
        bool PassReads(const rhi::GraphicsPipelineDescriptor::ResourceBinding &binding)
        {
            switch (binding.type)
            {
            case rhi::ResourceBindingType::UniformBuffer:
                return binding.slot == 0 || binding.slot == 1;
            case rhi::ResourceBindingType::StorageBuffer:
                return binding.slot == LightClusterGrid::MasksSlot || binding.slot == LightClusterGrid::RecordsSlot;
            case rhi::ResourceBindingType::SampledTexture:
                return (binding.slot >= 13 && binding.slot <= 16) || binding.slot == 19 || binding.slot == 20 ||
                       binding.slot == 21 || binding.slot == BasicRenderer::LightVisibilitySlot ||
                       binding.slot == BasicRenderer::LtcTableSlot || binding.slot == BasicRenderer::LightProfileSlot ||
                       binding.slot == BasicRenderer::LightCookieSlot ||
                       (binding.slot >= FirstCaptureAtlasSlot && binding.slot < FirstCaptureAtlasSlot + 4);
            default:
                return false;
            }
        }

        bool Active(const BasicIblCapture &capture) noexcept { return static_cast<bool>(capture.atlas); }

        float Luminance(const glm::vec3 &color) noexcept
        {
            return glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        constexpr std::uint32_t AllTerms = (1u << DeferredSurfaceTermCount) - 1u;
    }

    bool DeferredLocalLightEligible(const BasicDraw &draw) noexcept
    {
        return !draw.shaderGraphProgram && !draw.outlinePass && !UsesSurfaceLayers(draw) &&
               draw.diffuseTransmission <= 0.0f && draw.lightChannels == 1;
    }

    bool DeferredCaptureEligible(const BasicDraw &draw) noexcept
    {
        return DeferredLocalLightEligible(draw) && draw.lightmap.IsValid() && draw.alphaMode != 2 &&
               draw.surfaceType == 0 && !draw.terrainLayers && !draw.impostor && !draw.detailGrass;
    }

    ScreenRegion DeferredCapturePixelRegion(std::span<const BasicDraw> draws, std::span<const BasicIblCapture> captures,
                                            const glm::mat4 &viewProjection, std::uint32_t width, std::uint32_t height,
                                            bool flipY)
    {
        if (std::none_of(captures.begin(), captures.end(), Active))
            return {};
        ScreenTileGrid tiles(viewProjection, width, height, flipY);
        // Each sphere's cube clipped to each capture box: a floor slab only partly inside a capture marks that part.
        const auto markInsideCaptures = [&](const glm::vec3 &center, float radius)
        {
            for (const auto &capture : captures)
            {
                if (!Active(capture)) continue;
                const glm::vec3 low = glm::max(center - glm::vec3(radius), capture.origin);
                const glm::vec3 high = glm::min(center + glm::vec3(radius), capture.origin + capture.size);
                if (!glm::all(glm::lessThanEqual(low, high))) continue;
                std::array<glm::vec3, 8> corners{};
                for (unsigned corner = 0; corner < 8; ++corner)
                    corners[corner] = glm::vec3((corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y,
                                                (corner & 4) ? high.z : low.z);
                tiles.MarkHull(corners);
            }
        };
        for (const auto &draw : draws)
        {
            if (!draw.mesh || draw.outlinePass || !DeferredCaptureEligible(draw))
                continue;
            if (!ForEachDrawSphere(draw, markInsideCaptures))
                tiles.MarkAll();
            if (tiles.Full())
                break;
        }
        return tiles.Region();
    }

    float CaptureRelightReference(std::span<const BasicIblCapture> captures) noexcept
    {
        // The SH constant term evaluates to 0.282095 * c0, as irradiance (BakedEnvironment.slang iblDiffuse).
        constexpr float ConstantBasis = 0.282095f, InversePi = 0.318309886f;
        float reference = 0.0f;
        for (const auto &capture : captures)
            if (Active(capture) && capture.relightFromAmbient)
                reference = std::max(reference, Luminance(glm::vec3(capture.irradiance[0])) * ConstantBasis *
                                                    capture.intensity * InversePi);
        return reference;
    }

    bool DeferredSurfaceLighting::Initialize(rhi::IRenderDevice &device, const rhi::GraphicsPipelineDescriptor &layout,
                                             const Shaders &shaders)
    {
        Shutdown();
        if (shaders.vertex.spirv.empty() || shaders.color.spirv.empty() ||
            shaders.colorAndReflections.spirv.empty())
            return false;
        m_descriptor = {};
        m_descriptor.vertexShader = shaders.vertex;
        m_descriptor.depthFormat = rhi::Format::Undefined;
        m_descriptor.depthTest = m_descriptor.depthWrite = false;
        m_descriptor.cullMode = rhi::CullMode::None;
        // Premultiplied blending of alpha 0 adds the light; each target's alpha (coverage, sky share) stays.
        m_descriptor.blend = {.enabled = true, .preserveDestinationAlpha = true};
        for (const auto &binding : layout.resourceBindings)
            if (PassReads(binding))
            {
                auto fragmentOnly = binding;
                fragmentOnly.stages = rhi::ShaderStageMask::Fragment;
                m_descriptor.resourceBindings.push_back(fragmentOnly);
            }
        for (const auto [slot, binding] : {std::pair{DepthSlot, DepthBinding}, std::pair{NormalSlot, NormalBinding},
                                           std::pair{AlbedoSlot, AlbedoBinding}, std::pair{MaterialSlot, MaterialBinding}})
            m_descriptor.resourceBindings.push_back({slot, 0, binding, rhi::ResourceBindingType::SampledTexture,
                                                     rhi::ShaderStageMask::Fragment});
        m_descriptor.resourceBindings.push_back({ParametersSlot, 0, ParametersBinding, rhi::ResourceBindingType::UniformBuffer,
                                                 rhi::ShaderStageMask::Fragment});
        m_colorFragment = shaders.color;
        m_reflectionsFragment = shaders.colorAndReflections;
        m_parameters = rhi::Buffer(device, device.CreateBuffer(
            {sizeof(ReceiverParameters), rhi::BufferUsage::Uniform, "Deferred surface lighting parameters"}));
        if (!m_parameters) return false;
        m_device = &device;
        // Every term with every feature: the heaviest variant must compile.
        return Pipeline(AllTerms, AllSurfaceFeatures, true) != rhi::PipelineHandle{};
    }

    void DeferredSurfaceLighting::Shutdown()
    {
        m_pipelines.clear();
        m_parameters.Reset();
        m_width = m_height = 0;
        m_device = nullptr;
    }

    void DeferredSurfaceLighting::Prepare(std::uint32_t width, std::uint32_t height, const glm::mat4 &clip)
    {
        if (!m_device) return;
        m_width = width;
        m_height = height;
        // The Vulkan RHI flips its viewport, so row 0 is NDC y = 1 (as DirectionalShadowMask::Prepare).
        const ReceiverParameters parameters{glm::inverse(clip),
            glm::vec4(float(width), float(height), 1.0f / float(width), 1.0f / float(height)), glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)};
        std::byte bytes[sizeof(parameters)];
        std::memcpy(bytes, &parameters, sizeof(parameters));
        m_device->UpdateBuffer(m_parameters.Get(), 0, bytes);
    }

    rhi::PipelineHandle DeferredSurfaceLighting::Pipeline(std::uint32_t terms, std::uint32_t features, bool reflections)
    {
        if (!m_device) return {};
        terms &= AllTerms;
        // The local-light loop reads local lights and, for spot shadows, the virtual shadow maps; layers are always
        // absent. The capture blend specialises on nothing.
        const std::uint32_t surfaceFeatures = (terms & DeferredLocalLightTerm)
            ? (features & (SurfaceLocalLights | SurfaceVirtualShadows | SurfaceCascadedShadows)) | SurfaceReflectionCaptures |
                  SurfaceDiffuseVolumes
            : SurfaceReflectionCaptures | SurfaceDiffuseVolumes;
        const auto keyOf = [&](std::uint32_t features)
        {
            return std::uint64_t(features) | (std::uint64_t(terms) << 32) | (std::uint64_t(reflections) << 40);
        };
        const std::uint64_t key = keyOf(surfaceFeatures);
        const auto create = [&](std::uint32_t surfaceFeatures, rhi::GraphicsPipelineDescriptor::CompileTiming timing)
        {
            auto descriptor = m_descriptor;
            descriptor.compileTiming = timing;
            descriptor.fragmentShader = reflections ? m_reflectionsFragment : m_colorFragment;
            // Both targets are the geometry pass's RGBA16F scene colour and environment reflection.
            constexpr auto TargetFormat = rhi::Format::R16G16B16A16Float;
            descriptor.colorFormat = TargetFormat;
            descriptor.colorFormats = reflections ? std::vector{TargetFormat, TargetFormat} : std::vector{TargetFormat};
            ApplySurfaceFeatures(descriptor, surfaceFeatures);
            for (std::uint32_t bit = 0; bit < DeferredSurfaceTermCount; ++bit)
                descriptor.specializationConstants.push_back({TermConstantIds[bit], (terms >> bit) & 1u});
            descriptor.debugName = reflections ? "Deferred surface lighting (with reflection target)"
                                               : "Deferred surface lighting";
            const auto found = m_pipelines.emplace(keyOf(surfaceFeatures),
                rhi::GraphicsPipeline(*m_device, m_device->CreateGraphicsPipeline(descriptor))).first;
            m_standIns.Created(found->second.Get());
            return found;
        };
        auto found = m_pipelines.find(key);
        if (found == m_pipelines.end())
        {
            found = create(surfaceFeatures, rhi::GraphicsPipelineDescriptor::CompileTiming::Background);
            // The general variant of these terms, at idle priority: the stand-in for the variants a later change of the
            // frame's features needs.
            if (m_pipelineStandIns && surfaceFeatures != AllSurfaceFeatures && !m_pipelines.contains(keyOf(AllSurfaceFeatures)))
                (void)create(AllSurfaceFeatures, rhi::GraphicsPipelineDescriptor::CompileTiming::Idle);
        }
        if (!m_pipelineStandIns) return found->second.Get();
        return m_standIns.Select(*m_device, m_pipelines, key, found->second.Get(), [](std::uint64_t candidate)
        {
            return PipelineVariantTraits{.state = candidate >> 32, .features = candidate & 0xFFFFFFFFu};
        });
    }

    void DeferredSurfaceLighting::Record(rhi::ICommandContext &commands, std::uint32_t terms, std::uint32_t features,
                                         const Targets &targets, const ScreenRegion &region,
                                         const std::function<void(rhi::ICommandContext &)> &bindShared)
    {
        // Only captures write the environment reflection.
        const bool reflections = (terms & DeferredCaptureTerm) && targets.environmentSpecular;
        const auto pipeline = Pipeline(terms, features, reflections);
        if (!pipeline || !(terms & AllTerms) || region.Empty() || !targets.color || !targets.depth || !targets.normal ||
            !targets.albedo || !targets.material)
            return;
        rhi::RenderingInfo info;
        info.colorAttachments = {targets.color};
        if (reflections) info.colorAttachments.push_back(targets.environmentSpecular);
        info.width = m_width;
        info.height = m_height;
        info.clearColor = false;
        info.clearDepth = false;
        commands.BeginRendering(info);
        commands.BindPipeline(pipeline);
        bindShared(commands);
        commands.BindTexture(DepthSlot, targets.depth, targets.pointSampler);
        commands.BindTexture(NormalSlot, targets.normal, targets.pointSampler);
        commands.BindTexture(AlbedoSlot, targets.albedo, targets.pointSampler);
        commands.BindTexture(MaterialSlot, targets.material, targets.pointSampler);
        commands.BindUniformBuffer(ParametersSlot, m_parameters.Get());
        // Disjoint rectangles, so each pixel adds once.
        for (const auto &rectangle : region.rectangles)
        {
            commands.SetScissor(rectangle);
            commands.Draw(3);
        }
        commands.SetScissor({0, 0, m_width, m_height});
        commands.EndRendering();
    }
}
