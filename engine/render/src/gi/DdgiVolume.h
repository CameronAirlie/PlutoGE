#pragma once

#include "DdgiRaySource.h"
#include "VoxelSceneBinding.h"
#include "../surfacecache/SurfaceCacheGrid.h"
#include "../screenspace/ScreenSpacePass.h"
#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/DdgiProbeGrid.h"
#include "PlutoGE/render/DdgiSettings.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/PhysicalSkyLayout.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace PlutoGE::render
{
    // Mirrors DdgiParameters in DDGICommon.slang.
    struct alignas(16) DdgiGpuParameters
    {
        std::array<glm::vec4, PLUTO_DDGI_MAX_CASCADES> cascadeOrigins{};
        std::array<glm::ivec4, PLUTO_DDGI_MAX_CASCADES> cascadeCells{};
        glm::ivec4 counts{0};
        glm::uvec4 volume{0u};
        glm::uvec4 rays{0u};
        std::array<glm::vec4, 3> rotation{};
        glm::vec4 blend{0.0f};
        glm::vec4 bias{0.0f};
        std::array<glm::vec4, 3> surfaceRegions{};
        glm::vec4 surface{0.0f};
        glm::vec4 state{0.0f};
        glm::vec4 apply{0.0f};
        glm::vec4 reflection{0.0f};
        glm::vec4 temporal{0.0f};
        glm::vec4 sampling{0.0f};
        glm::uvec4 atlas{0u};
        glm::vec4 sky{0.0f};
        // xyz the camera's position, w 1 while the volume has two or more cascades (DDGICommon.slang ddgiReachFade).
        glm::vec4 reach{0.0f};
        std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> physicalSkyParameters{};
        glm::vec4 physicalSkySettings{0.0f};
        CloudOcclusionParameters clouds{};
    };
    static_assert(sizeof(DdgiGpuParameters) ==
                  16 * (21 + 2 * PLUTO_DDGI_MAX_CASCADES + PLUTO_SKY_LANE_COUNT) + sizeof(CloudOcclusionParameters));

    // Mirrors DdgiForwardParameters in DDGICommon.slang (PLUTO_DDGI_FORWARD): what forward-shaded surfaces' lookups read.
    // All zero is a frame without a volume.
    struct alignas(16) DdgiForwardGpuParameters
    {
        std::array<glm::vec4, PLUTO_DDGI_MAX_CASCADES> cascadeOrigins{};
        std::array<glm::ivec4, PLUTO_DDGI_MAX_CASCADES> cascadeCells{};
        glm::ivec4 counts{0};
        glm::uvec4 volume{0u};
        glm::vec4 bias{0.0f};
        std::array<glm::vec4, 3> surfaceRegions{};
        glm::vec4 surface{0.0f};
        glm::vec4 apply{0.0f};
        glm::vec4 sampling{0.0f};
        glm::uvec4 atlas{0u};
        glm::vec4 reach{0.0f};
        // DdgiGpuParameters::reflection: glass and transparent surfaces occlude their sky reflections with it.
        glm::vec4 reflection{0.0f};
    };
    static_assert(sizeof(DdgiForwardGpuParameters) == 16 * (12 + 2 * PLUTO_DDGI_MAX_CASCADES));
    // The forward lanes of `parameters` (the occlusion volume left out: forward lookups never read it).
    [[nodiscard]] DdgiForwardGpuParameters MakeDdgiForwardParameters(const DdgiGpuParameters &parameters) noexcept;

    // Mirrors the fog pass's DDGI block (FogProbeLighting.slang: DdgiForwardParameters with PLUTO_DDGI_FOG): the forward
    // lanes, the probe occlusion volume read when traced (sampling.y), and the fog's own settings. All zero lookup lanes
    // are a frame without a volume.
    struct alignas(16) FogDdgiGpuParameters
    {
        DdgiForwardGpuParameters lookup{};
        // x Sky Occlusion, y Shadow Sky Occlusion (HeightFogSettings); set by the renderer: z 1 when it drew the probe
        // light volume, w 1 when it averaged the haze's sky share (FogFroxels.slang).
        glm::vec4 fogSky{0.0f};
    };
    static_assert(sizeof(FogDdgiGpuParameters) == sizeof(DdgiForwardGpuParameters) + 16);

    // What volumetric fog binds to light itself with the probes (FogProbeLighting.slang), valid for the frame of the
    // Update that produced it: the lookup lanes (pushed by the fog with its own settings), the probe ambient texture
    // (DdgiConfig.h) and the probe occlusion volume.
    struct DdgiFogResources
    {
        DdgiForwardGpuParameters lookup{};
        rhi::TextureHandle ambient;
        rhi::BufferHandle occlusion;
        [[nodiscard]] bool Valid() const noexcept { return ambient && occlusion && lookup.volume.x > 0u; }
    };

    // What forward-shaded surfaces bind to read the volume (DDGIForward.slang), valid for the frame of the Update that
    // produced it.
    struct DdgiForwardResources
    {
        rhi::BufferHandle parameters;
        rhi::TextureHandle states, irradiance, distance;
        rhi::SamplerHandle pointSampler, linearSampler;
        [[nodiscard]] bool Valid() const noexcept { return parameters && states && irradiance && distance; }
    };

    // What rays that leave the scene see: the physical sky, or the flat ambient term without it. Matches the
    // environment the geometry pass lights surfaces with, so an unoccluded volume reproduces that lighting.
    struct DdgiEnvironment
    {
        bool physicalSky = false;
        std::array<glm::vec4, PLUTO_SKY_LANE_COUNT> skyParameters{};
        float skyExposure = 0.0f;
        float ambientIntensity = 0.0f;
        // Clouds over the scene: misses see their overcast base where they block the sky.
        CloudOcclusionParameters clouds{};
    };

    // What DDGI's reflection trace marches this frame (DdgiSettings::reflectionTrace): the voxel scene with its surface
    // records, and optionally a binder for the surface cache's lookup (SurfaceCacheBinding). Without a binder the trace
    // binds an empty lookup and shades every hit from the voxels.
    struct DdgiReflectionTraceInputs
    {
        DdgiVoxelScene scene;
        std::function<void(rhi::ICommandContext &)> bindSurfaceCache;
        [[nodiscard]] bool Valid() const noexcept { return scene.Valid() && scene.surfaceRecords[0]; }
    };

    // Camera-centred cascades of irradiance probes, updated progressively from a ray source and applied to the
    // G-buffer in screen space (docs/DDGI.md). Each frame:
    //
    //   Update  recentres every cascade (probes that enter one lose their history), lists this frame's probes per
    //           cascade (DdgiProbeScheduler, DdgiGridSettings::CascadeBudget), has the ray source trace them all in one
    //           dispatch, then relocates and classifies them, has the ray source trace their visibility into the
    //           probe occlusion volume (with Leak Reduction), and blends their rays into the shared irradiance and
    //           visibility atlases (DDGIProbeUpdate.slang).
    //   Apply   replaces the diffuse ambient light of every lit opaque pixel with the volume's, and occludes the sky
    //           reflected where the probes see no sky (DDGIApply.slang, DDGIReflection.slang). With the Reflection
    //           Trace, glossy pixels first march the voxel scene along their reflection (DDGIReflectionTrace.slang).
    //
    // Depends on the RHI, the screen-space infrastructure, IDdgiRaySource, and for the reflection trace the voxel scene
    // and surface cache bindings.
    class DdgiVolume
    {
    public:
        struct Shaders
        {
            ScreenSpaceShaderCode reset, state, blendIrradiance, blendDistance;
            ScreenSpaceFullscreenShader apply;
            // The "Probes" debug view's sphere impostors; optional.
            ScreenSpaceFullscreenShader probes;
            // Half-resolution gather and its interpolating apply (DdgiSettings::applyResolutionDivisor); optional.
            ScreenSpaceFullscreenShader gather, upsampledApply;
            // The radiance atlas' blend (DdgiSettings::glossyReflections); optional; without it reflections use the
            // irradiance atlas.
            ScreenSpaceShaderCode blendRadiance;
            // The reflection trace (DdgiSettings::reflectionTrace); optional.
            ScreenSpaceShaderCode reflectionTrace;
        };
        struct Stats
        {
            std::uint32_t probesTraced = 0, probesReset = 0, raysScheduled = 0, framesPerSweep = 0;
            // Pixels the last Apply's reflection trace covered (one per half-resolution texel; 0 when it did not run).
            std::uint32_t reflectionTraceTexels = 0;
        };

        bool Initialize(rhi::IRenderDevice &device, const Shaders &shaders);
        [[nodiscard]] bool Available() const noexcept;

        // Records this frame's probe update outside rendering. Probes keep their history while `rays` is not ready.
        void Update(rhi::ICommandContext &commands, const DdgiSettings &settings, const DdgiEnvironment &environment,
                    glm::vec3 cameraPosition, IDdgiRaySource &rays);
        // Replaces the ambient diffuse light in `lighting` with the volume's and occludes the sky share of its
        // environment reflection (when `lighting` has one), outside rendering. Returns the relit colour, indirect term
        // and environment reflection (owned by the volume until the next Apply), or `lighting` before any Update.
        // `trace` enables the Reflection Trace when the settings ask for it (null skips it). `voxels`, the voxel scene
        // the probes trace, moves lookups at inside corners clear of the adjacent surface's voxels (DDGICommon.slang
        // ddgiClearOfSurfaces); null (hardware rays, whose surfaces need no clearing) leaves the normal offset alone.
        [[nodiscard]] ScreenSpaceLighting Apply(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                                const ScreenSpaceLighting &lighting,
                                                const DdgiReflectionTraceInputs *trace = nullptr,
                                                const DdgiVoxelScene *voxels = nullptr);
        // Whether the shaders for the Reflection Trace loaded.
        [[nodiscard]] bool ReflectionTraceAvailable() const noexcept { return static_cast<bool>(m_reflectionTrace); }

        // The volume as forward-shaded surfaces read it, after an Update with Transparent Surfaces on; empty otherwise.
        // Valid until the next Update.
        [[nodiscard]] DdgiForwardResources ForwardResources() const noexcept;
        // The volume as volumetric fog reads it, after any Update; empty before one. Valid until the next Update.
        [[nodiscard]] DdgiFogResources FogResources() const noexcept;

        // Discards every probe's history at the next Update (scene change).
        void InvalidateHistory() noexcept { m_resetAll = true; }
        // Releases the screen-sized outputs.
        void ReleaseTargets() noexcept;
        // Releases everything, including probe data.
        void ReleaseResources() noexcept;
        [[nodiscard]] const Stats &FrameStats() const noexcept { return m_stats; }

    private:
        void EnsureResources(const DdgiGridSettings &grid);
        // Leak Reduction needs exact visibility; without it the occlusion volume is neither traced nor read.
        [[nodiscard]] bool OcclusionTraced() const noexcept { return m_settings.leakReduction > 0.0f; }
        // Glossy reflections need the radiance atlas and its blend.
        [[nodiscard]] bool RadianceBlended() const noexcept
        { return m_settings.glossyReflections && static_cast<bool>(m_blendRadiance); }
        // Creates or releases the radiance atlas to match RadianceBlended(); a new atlas restarts every probe's history.
        void EnsureRadianceAtlas();
        [[nodiscard]] DdgiGpuParameters BuildParameters(std::uint32_t listedProbes, float resetProbes) const;

        rhi::IRenderDevice *m_device = nullptr;
        rhi::GraphicsPipeline m_reset, m_state, m_blendIrradiance, m_blendDistance, m_blendRadiance, m_apply, m_probes;
        rhi::GraphicsPipeline m_gather, m_upsampledApply, m_reflectionTrace;
        rhi::Sampler m_pointSampler, m_linearSampler;
        // One ring per value type (ScreenSpaceUniforms reuses buffers by size): forward parameters are smaller.
        ScreenSpaceUniforms m_volumeUniforms, m_screenUniforms, m_forwardUniforms, m_traceVoxelUniforms,
            m_applyVoxelUniforms;
        // What the screen passes bind as the voxel scene's atlases without one (no cascades: never read).
        rhi::Texture m_emptyVoxelAtlas;
        // The reflection trace's lookup when no surface cache is given.
        SurfaceCacheEmptyLookup m_traceEmptyCache;
        rhi::Texture m_irradiance, m_distance, m_states, m_rays;
        // Each probe's mean radiance over every direction (DdgiConfig.h, probe ambient), for volumetric fog.
        rhi::Texture m_ambient;
        // Hit radiance by direction (PLUTO_DDGI_RADIANCE_*), while RadianceBlended().
        rhi::Texture m_radiance;
        // Probe occlusion volume (DDGICommon.slang ddgiOcclusionIndex), traced by the ray source.
        rhi::Buffer m_probeList, m_occlusion;
        ScreenSpaceTarget m_color, m_indirect, m_environmentSpecular;
        // Half-resolution gathers (DDGIApply.slang gatherMain).
        ScreenSpaceTarget m_gatheredIrradiance, m_gatheredRadiance, m_gatheredFar;
        // The reflection trace's half-resolution result (DDGIReflectionTrace.slang).
        ScreenSpaceTarget m_tracedReflection;
        DdgiGridSettings m_grid;
        std::vector<DdgiProbeGrid> m_cascades;
        std::vector<DdgiProbeScheduler> m_schedulers;
        DdgiSettings m_settings;
        DdgiEnvironment m_environment;
        glm::vec3 m_cameraPosition{0.0f};
        // Global probe indices: this frame's traced probes, those it resets, and the list uploaded to the GPU.
        std::vector<std::uint32_t> m_listed, m_entered, m_upload, m_scratch;
        std::uint64_t m_updates = 0;
        float m_surfaceTolerance = 0.0f;
        DdgiSurfaceRegions m_surfaceRegions;
        bool m_hasResources = false, m_resetAll = true;
        // This frame's forward parameter block (ForwardResources), pushed by Update.
        rhi::BufferHandle m_forwardParameters;
        // This frame's lookup lanes for fog (FogResources), set by Update; volume.x 0 before one.
        DdgiForwardGpuParameters m_fogLookup{};
        Stats m_stats;
    };
}
