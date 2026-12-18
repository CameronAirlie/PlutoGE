#pragma once

#include "../screenspace/ScreenSpacePass.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/RenderCommandView.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "PlutoGE/scene/Scene.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace PlutoGE::render
{
    class RhiSceneRenderer;
    class Texture;

    // Realtime reflection captures (scene::IblCaptureVolume::realtime, IblCaptureComponent::UpdateMode::Realtime;
    // docs/REFLECTIONS.md): the GTA/Forza-style cube map around a moving object, re-rendered while the scene runs.
    //
    // Each frame renders a few of a capture's six faces with a nested scene renderer (scene effects off, cascaded
    // sun shadows, no local-light shadows, captures off so none reflects itself), leaving out its owner's render
    // commands, into the same command recording as the frame that reads it. A face draws only what it can resolve
    // (ReflectionCaptureCulling.h), so its cost follows its small image rather than the scene. A compute pass copies each face into the capture's face strip and, once all
    // six exist, a GGX prefilter (ReflectionCapturePrefilter.slang) rebuilds the reflection atlas in the layout baked
    // captures use (IblPrefilter.h), so surface shaders read realtime and baked captures alike.
    //
    // The nested renderer and its shader package are created on first use: scenes without realtime captures pay
    // nothing. Owned by RhiSceneRenderer.
    class RealtimeReflectionCaptures
    {
    public:
        using TexturePixelReader = std::function<std::vector<std::byte>(const Texture &)>;
        // Face resolutions are powers of two in this range.
        static constexpr int MinResolution = 32, MaxResolution = 512;
        // Frames a capture's resources outlive its last use.
        static constexpr std::uint64_t RetainFrames = 120;
        // GGX samples per prefiltered texel, as the CPU prefilter.
        static constexpr std::uint32_t PrefilterSamples = 128;

        explicit RealtimeReflectionCaptures(rhi::IRenderDevice &device);
        ~RealtimeReflectionCaptures();
        RealtimeReflectionCaptures(const RealtimeReflectionCaptures &) = delete;
        RealtimeReflectionCaptures &operator=(const RealtimeReflectionCaptures &) = delete;

        [[nodiscard]] static bool Any(std::span<const scene::IblCaptureVolume> captures) noexcept;
        // Records this frame's faces of every realtime capture among `captures`, and their prefilter, into `commands`'
        // open recording, outside a rendering pass. `sceneCommands` are the whole scene's, not those the frame's camera
        // sees: captures look every way. `atmosphere` and `reader` are the frame's; `lighting` is the frame's lighting,
        // which captures adapt.
        void Update(rhi::ICommandContext &commands, const scene::Scene &scene,
                    std::span<const scene::IblCaptureVolume> captures, RenderCommandView sceneCommands,
                    const BasicLighting &lighting, std::span<const BasicPostProcessEffect> atmosphere,
                    const TexturePixelReader &reader);

        // A capture's reflection atlas and its face resolution, once every face has been captured.
        struct Atlas
        {
            rhi::TextureHandle texture;
            float resolution = 0.0f;
            // Changes each time the atlas is prefiltered again (BasicIblCapture::revision).
            std::uint64_t revision = 0;
        };
        [[nodiscard]] std::optional<Atlas> Find(const void *source) const;
        [[nodiscard]] std::size_t CaptureCount() const noexcept { return m_captures.size(); }
        // Faces rendered by the last Update.
        [[nodiscard]] std::uint32_t FacesRendered() const noexcept { return m_facesRendered; }

    private:
        struct Capture
        {
            int resolution = 0;
            rhi::Texture faces, atlas;
            int nextFace = 0;
            std::uint32_t capturedFaces = 0; // bit per face rendered at least once
            bool ready = false;
            std::uint64_t revision = 0; // prefilters so far
            std::uint64_t lastUsed = 0;
            std::optional<std::chrono::steady_clock::time_point> lastFaces; // when faces were last rendered
        };

        bool EnsureRenderer();
        void RenderFace(rhi::ICommandContext &commands, const scene::Scene &scene, const scene::IblCaptureVolume &volume,
                        Capture &capture, int face, RenderCommandView sceneCommands, const BasicLighting &lighting,
                        std::span<const BasicPostProcessEffect> atmosphere, const TexturePixelReader &reader);
        void Prefilter(rhi::ICommandContext &commands, Capture &capture);

        rhi::IRenderDevice &m_device;
        std::unique_ptr<RhiSceneRenderer> m_renderer;
        bool m_rendererFailed = false;
        rhi::GraphicsPipeline m_copy, m_prefilter;
        rhi::Sampler m_sampler;
        ScreenSpaceUniforms m_uniforms;
        std::unordered_map<const void *, Capture> m_captures;
        std::uint64_t m_frame = 0;
        std::uint32_t m_facesRendered = 0;
        // Scratch of RenderFace: the commands a face draws and those that shadow it.
        std::vector<const RenderCommand *> m_faceCommands, m_faceShadowCommands;
    };
}
