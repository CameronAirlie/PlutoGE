#include "RealtimeReflectionCaptures.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/ShaderArtifacts.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_set>

namespace PlutoGE::render
{
    namespace
    {
        constexpr rhi::Format CaptureFormat = rhi::Format::R16G16B16A16Float;
        // ReflectionCapturePrefilter.slang bindings and group size.
        constexpr std::uint32_t ParametersSlot = 0, SourceSlot = 1, TargetSlot = 2, GroupSize = 8;
        // Cube faces in the order of baked captures (EditorSceneRenderService::CaptureIbl, IblPrefilter.h).
        constexpr glm::vec3 FaceDirections[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        constexpr glm::vec3 FaceUps[] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        constexpr std::uint32_t AllFaces = 0x3Fu;
        // Shadows in a capture: cascades (complete every frame, unlike virtual pages), no farther than this, at no
        // more than this resolution. Captures are small; their shadows need not match the frame's.
        constexpr float CaptureShadowDistance = 80.0f;
        constexpr std::uint32_t CaptureShadowResolution = 1024;

        struct alignas(16) PrefilterParameters
        {
            glm::uvec4 capture{0u}; // x resolution, y face or level, z max level, w samples
        };

        int CaptureResolution(int requested)
        {
            const auto clamped = static_cast<unsigned>(std::clamp(requested, RealtimeReflectionCaptures::MinResolution,
                                                                  RealtimeReflectionCaptures::MaxResolution));
            return static_cast<int>(std::bit_floor(clamped));
        }

        rhi::GraphicsPipeline CreatePipeline(rhi::IRenderDevice &device, const rhi::ComputePipelineDescriptor::ShaderCode &shader,
                                             const char *name)
        {
            if (shader.spirv.empty())
                return {};
            return CreateScreenSpaceComputePipeline(device, shader, {.textures = {SourceSlot}, .storageImages = {TargetSlot}},
                                                    name);
        }
    }

    RealtimeReflectionCaptures::RealtimeReflectionCaptures(rhi::IRenderDevice &device) : m_device(device) {}

    RealtimeReflectionCaptures::~RealtimeReflectionCaptures() = default;

    bool RealtimeReflectionCaptures::Any(std::span<const scene::IblCaptureVolume> captures) noexcept
    {
        return std::ranges::any_of(captures, [](const auto &capture) { return capture.realtime && capture.realtime->source; });
    }

    bool RealtimeReflectionCaptures::EnsureRenderer()
    {
        if (m_renderer)
            return true;
        if (m_rendererFailed)
            return false;
        // The shipped shader package, as the editor's baked captures load it: only scenes with realtime captures pay
        // for a second renderer.
        const auto shaders = ShaderArtifactLibrary{}.LoadBasicRendererPackage();
        m_copy = CreatePipeline(m_device, shaders.reflectionCaptureCopy, "Reflection capture face copy");
        m_prefilter = CreatePipeline(m_device, shaders.reflectionCapturePrefilter, "Reflection capture prefilter");
        auto renderer = std::make_unique<RhiSceneRenderer>();
        if (!m_copy || !m_prefilter || !renderer->Initialize(m_device, shaders))
        {
            m_rendererFailed = true;
            return false;
        }
        renderer->SetSceneEffectsEnabled(false);
        renderer->SetRealtimeReflectionCapturesEnabled(false);
        renderer->SetSubmissionLabel("Reflection captures");
        m_renderer = std::move(renderer);
        m_sampler = rhi::Sampler(m_device, m_device.CreateSampler({false, false, "Reflection capture face sampler"}));
        m_uniforms.Initialize(m_device, "Reflection capture parameters");
        return true;
    }

    void RealtimeReflectionCaptures::Update(rhi::ICommandContext &commands, const scene::Scene &scene,
                                            std::span<const scene::IblCaptureVolume> captures,
                                            RenderCommandView renderCommands, RenderCommandView shadowCommands,
                                            const BasicLighting &lighting,
                                            std::span<const BasicPostProcessEffect> atmosphere,
                                            const TexturePixelReader &reader)
    {
        ++m_frame;
        m_facesRendered = 0;
        std::erase_if(m_captures, [&](const auto &entry) { return m_frame - entry.second.lastUsed > RetainFrames; });
        if (!Any(captures) || !EnsureRenderer())
            return;
        m_uniforms.BeginFrame();
        commands.BeginGpuScope("Realtime reflection captures");
        for (const auto &volume : captures)
        {
            if (!volume.realtime || !volume.realtime->source)
                continue;
            auto &capture = m_captures[volume.realtime->source];
            capture.lastUsed = m_frame;
            const int resolution = CaptureResolution(volume.realtime->resolution);
            if (capture.resolution != resolution)
            {
                const auto texture = [&](std::uint32_t width, const char *name)
                {
                    return rhi::Texture(m_device, m_device.CreateTexture(
                        {.width = width, .height = static_cast<std::uint32_t>(resolution) * 6, .format = CaptureFormat,
                         .debugName = name, .sampled = true, .storage = true, .mipLevels = 1}));
                };
                capture = {.resolution = resolution,
                           .faces = texture(static_cast<std::uint32_t>(resolution), "Reflection capture faces"),
                           .atlas = texture(static_cast<std::uint32_t>(resolution) * 2, "Reflection capture atlas"),
                           .lastUsed = m_frame};
            }
            const int faces = std::clamp(volume.realtime->facesPerFrame, 1, 6);
            for (int count = 0; count < faces; ++count)
            {
                RenderFace(commands, scene, volume, capture, capture.nextFace, renderCommands, shadowCommands, lighting,
                           atmosphere, reader);
                capture.capturedFaces |= 1u << capture.nextFace;
                capture.nextFace = (capture.nextFace + 1) % 6;
                ++m_facesRendered;
            }
            // The atlas follows the faces as they change; before all six exist it would show unrendered ones.
            if (capture.capturedFaces == AllFaces)
            {
                Prefilter(commands, capture);
                capture.ready = true;
            }
        }
        commands.EndGpuScope();
    }

    void RealtimeReflectionCaptures::RenderFace(rhi::ICommandContext &commands, const scene::Scene &scene,
                                                const scene::IblCaptureVolume &volume, Capture &capture, int face,
                                                RenderCommandView renderCommands, RenderCommandView shadowCommands,
                                                const BasicLighting &lighting,
                                                std::span<const BasicPostProcessEffect> atmosphere,
                                                const TexturePixelReader &reader)
    {
        const auto &realtime = *volume.realtime;
        CameraData camera;
        camera.view = glm::lookAt(realtime.center, realtime.center + FaceDirections[face], FaceUps[face]);
        camera.nearPlane = 0.05f;
        camera.farPlane = std::max(realtime.farPlane, 1.0f);
        // Reversed Z, as Camera::GetCameraData and the editor's captures.
        camera.projection = glm::perspective(glm::radians(90.0f), 1.0f, camera.farPlane, camera.nearPlane);
        camera.renderRuntimeUI = false;

        BasicLighting faceLighting = lighting;
        faceLighting.localIblEnabled = false; // no capture reflects captures, its own last result least of all
        faceLighting.shadowMethod = ShadowMethod::Cascaded;
        faceLighting.shadowDistance = std::min(std::max(faceLighting.shadowDistance, 1.0f), CaptureShadowDistance);
        faceLighting.shadowResolution = std::min(faceLighting.shadowResolution, CaptureShadowResolution);

        // The capture's own object stays out of it: a car must not see its own body from the inside.
        const std::unordered_set<scene::EntityID> excluded(realtime.excludedEntities.begin(), realtime.excludedEntities.end());
        const auto filter = [&](RenderCommandView view)
        {
            std::vector<const RenderCommand *> kept;
            kept.reserve(view.size());
            for (const auto &command : view)
                if (excluded.empty() || !excluded.contains(command.ownerEntity))
                    kept.push_back(&command);
            return kept;
        };
        const auto keptCommands = filter(renderCommands);
        const auto keptShadows = filter(shadowCommands);
        const auto resolution = static_cast<std::uint32_t>(capture.resolution);
        m_renderer->ResetTemporalHistory();
        if (!m_renderer->Render(resolution, resolution, camera, faceLighting, RenderCommandView(keptCommands),
                                RenderCommandView(keptShadows), {}, atmosphere, reader, PostProcessDebugView::None, false,
                                &scene, std::nullopt, {}, true, std::nullopt, BasicRenderer::RecordingMode::Append))
            return;
        commands.BindPipeline(m_copy.Get());
        commands.BindUniformBuffer(ParametersSlot, m_uniforms.Push(PrefilterParameters{
            {resolution, static_cast<std::uint32_t>(face), 0u, 0u}}));
        commands.BindTexture(SourceSlot, m_renderer->GetColorTexture(), m_sampler.Get());
        commands.BindStorageImage(TargetSlot, capture.faces.Get());
        commands.Dispatch((resolution + GroupSize - 1) / GroupSize, (resolution + GroupSize - 1) / GroupSize, 1);
    }

    void RealtimeReflectionCaptures::Prefilter(rhi::ICommandContext &commands, Capture &capture)
    {
        const auto resolution = static_cast<std::uint32_t>(capture.resolution);
        const auto maxLevel = static_cast<std::uint32_t>(std::bit_width(resolution) - 1);
        commands.BindPipeline(m_prefilter.Get());
        commands.BindTexture(SourceSlot, capture.faces.Get(), m_sampler.Get());
        commands.BindStorageImage(TargetSlot, capture.atlas.Get());
        for (std::uint32_t level = 0; level <= maxLevel; ++level)
        {
            const std::uint32_t size = std::max(resolution >> level, 1u);
            commands.BindUniformBuffer(ParametersSlot, m_uniforms.Push(PrefilterParameters{
                {resolution, level, maxLevel, PrefilterSamples}}));
            commands.Dispatch((size + GroupSize - 1) / GroupSize, (size * 6 + GroupSize - 1) / GroupSize, 1);
        }
    }

    std::optional<RealtimeReflectionCaptures::Atlas> RealtimeReflectionCaptures::Find(const void *source) const
    {
        const auto found = m_captures.find(source);
        if (found == m_captures.end() || !found->second.ready)
            return std::nullopt;
        return Atlas{found->second.atlas.Get(), static_cast<float>(found->second.resolution)};
    }
}
