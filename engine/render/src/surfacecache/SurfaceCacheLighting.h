#pragma once

#include "SurfaceCacheRelight.h"
#include "SurfaceCacheScene.h"

#include "../gi/DdgiVolume.h"
#include "../gi/VoxelSceneBinding.h"
#include "PlutoGE/render/VirtualShadowMaps.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "../screenspace/ScreenSpacePass.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace PlutoGE::render
{
    // A local light as the surface cache lights cards with it: VCT injection's attenuation (no emitter shape), shaped
    // by its photometric profile when it has one. Mirrors SurfaceCacheLocalLight in SurfaceCacheLighting.slang.
    struct alignas(16) SurfaceCacheLocalLight
    {
        glm::vec4 positionRange{0.0f};  // xyz position, w range
        glm::vec4 colorIntensity{0.0f}; // rgb colour, a intensity (the peak intensity with a profile)
        glm::vec4 directionSpot{0.0f};  // xyz direction, w 1 for spots
        glm::vec4 cone{0.0f};           // x outer, y inner cone cosines
        glm::vec4 profileAxisLayer{0.0f, -1.0f, 0.0f, -1.0f}; // the profile's nadir and atlas layer, w < 0 for none
        glm::vec4 profileRight{1.0f, 0.0f, 0.0f, 0.0f};       // its horizontal angle 0
        bool operator==(const SurfaceCacheLocalLight &) const = default;
    };

    // What lights the cards this frame. Every part is optional: a frame without a sun, lights or DDGI lights cards with
    // their emission alone.
    struct SurfaceCacheLightingInputs
    {
        // The directional light: the direction its light travels, and its colour times intensity.
        bool sun = false;
        glm::vec3 sunDirection{0.0f, -1.0f, 0.0f};
        glm::vec3 sunRadiance{0.0f};
        // The sun's virtual shadow maps where they cover a texel with resident pages (the camera's surroundings).
        VirtualShadowReceivers virtualShadows;
        // Elsewhere, an optional shadow map the light's `matrix` projects world positions into (clip space, as the voxel
        // lighting's shadow map). Positions outside both are lit.
        struct Shadow
        {
            rhi::TextureHandle depth;
            glm::mat4 matrix{1.0f};
            bool flipY = false;
            // Stored depth = clip depth * depthScale + depthBias (0-1 clip depth: 1, 0).
            float depthScale = 1.0f, depthBias = 0.0f;
            // Subtracted from the receiver's depth to keep surfaces from shadowing themselves.
            float receiverBias = 0.0015f;
            // The map's width and height, for its 3 x 3 filter.
            std::uint32_t resolution = 1024;
            [[nodiscard]] bool Valid() const noexcept { return depth.IsValid(); }
        } sunShadow;
        // At most MaxLocalLights are used, in order.
        std::vector<SurfaceCacheLocalLight> localLights;
        // The profile atlas the lights' profile layers index (LightProfileAtlas); needed only by profiled lights.
        rhi::TextureHandle profiles;
        // Occlusion of local light: segments from texels to their lights march the voxel scene, so walls stop light.
        // Without it local lights reach every texel in range.
        DdgiVoxelScene voxelScene;
        // The bounce: DDGI's irradiance times albedo (the previous frame's probes, so bounce feeds on itself). Ignored
        // when Settings::bounce is off.
        DdgiForwardResources ddgi;
        // A change relights every card (SurfaceCacheRelightSchedule's catch-up): the sun, its shadows, the bounce. Equal
        // values mean that light is unchanged. Local lights are compared one by one instead: a changed light relights
        // only the cards its range reaches.
        std::uint64_t signature = 0;
    };

    // Lights the surface cache's cards into a radiance layer (docs/dev/surface-cache-plan.md, step 3): for each texel
    // of the scheduled cards, the world position (from the card and its depth), the sun's direct light with its shadow,
    // the local lights, DDGI's bounce times albedo, and emission. Consumers (steps 4-5) read Radiance() where the
    // albedo layer's alpha says a surface was captured.
    //
    //   Radiance  RGBA16F  rgb outgoing diffuse radiance, a 1 where a surface was captured and lit
    //
    // Sun shadows come from the virtual shadow maps where they hold a texel, else the given shadow map. Local lights are
    // occluded through the voxel scene when one is given, and shaped by their photometric profiles.
    class SurfaceCacheLighting
    {
    public:
        static constexpr std::uint32_t MaxLocalLights = 16;

        struct Shaders
        {
            rhi::ComputePipelineDescriptor::ShaderCode lighting;
        };

        struct Settings
        {
            SurfaceCacheRelightSchedule::Settings schedule;
            // Adds DDGI's bounce. Consumers that add their own bounce (VCT's secondary bounce) turn it off, so the
            // radiance holds direct light and emission only.
            bool bounce = true;
            bool operator==(const Settings &) const = default;
        };

        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders, const Settings &settings);
        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
        { return Initialize(device, shaders, Settings{}); }
        void Shutdown();
        [[nodiscard]] bool Available() const noexcept { return m_device != nullptr; }
        void SetSettings(const Settings &settings);

        // Relights this frame's scheduled cards of `scene` (after its Update). Records outside rendering.
        void Update(rhi::ICommandContext &commands, const SurfaceCacheScene &scene, const SurfaceCacheLightingInputs &inputs);

        [[nodiscard]] rhi::TextureHandle Radiance() const noexcept { return m_radiance.Get(); }

        struct Stats
        {
            std::size_t litCards = 0, litTexels = 0, tiles = 0;
            SurfaceCacheRelightSchedule::Stats schedule;
        };
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }

    private:
        bool EnsureRadiance(std::uint32_t size);
        void Upload(rhi::Buffer &buffer, std::size_t &capacity, std::span<const std::byte> bytes, const char *name);

        rhi::IRenderDevice *m_device = nullptr;
        Settings m_settings;
        rhi::GraphicsPipeline m_pipeline; // a compute pipeline (the RHI wraps both alike)
        rhi::Texture m_radiance;
        std::uint32_t m_radianceSize = 0;
        std::uint32_t m_atlasGeneration = 0;
        std::uint64_t m_signature = 0;
        bool m_lightingKnown = false;
        SurfaceCacheRelightSchedule m_schedule;
        rhi::Buffer m_cards, m_tiles;
        std::size_t m_cardCapacity = 0, m_tileCapacity = 0;
        rhi::Sampler m_pointSampler;
        rhi::Texture m_placeholder, m_shadowPlaceholder, m_volumePlaceholder;
        rhi::Buffer m_ddgiPlaceholder, m_virtualShadowPlaceholder;
        ScreenSpaceUniforms m_voxelUniforms;
        rhi::Sampler m_linearSampler;
        // Last frame's local lights, to find the ones that changed.
        std::vector<SurfaceCacheLocalLight> m_lights;
        std::vector<SurfaceCacheCardRef> m_priority;
        ScreenSpaceUniforms m_uniforms;
        std::vector<SurfaceCacheRelightSchedule::Card> m_resident;
        std::vector<glm::uvec2> m_residentPlaces; // object index, face of each resident card
        std::vector<std::uint32_t> m_litCards;
        Stats m_stats;
    };
}
