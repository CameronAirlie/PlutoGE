#include "DdgiVolume.h"

#include <cstdlib>
#include <string_view>
#include "PlutoGE/render/DdgiConfig.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace PlutoGE::render
{
    namespace
    {
        constexpr rhi::Format DataFormat = rhi::Format::R16G16B16A16Float;
        // DDGIProbeUpdate.slang bindings.
        constexpr std::uint32_t VolumeSlot = 0, ProbeListSlot = 1, StateImageSlot = 2, RayTextureSlot = 3,
                                IrradianceImageSlot = 5, DistanceImageSlot = 6, RadianceImageSlot = 7,
                                AmbientImageSlot = 8;
        // DDGIApply.slang bindings.
        constexpr std::uint32_t ScreenSlot = 1, DepthSlot = 2, NormalSlot = 3, AlbedoSlot = 4, MaterialSlot = 5,
                                SceneSlot = 6, IndirectSlot = 7, StateTextureSlot = 8, IrradianceTextureSlot = 9,
                                DistanceTextureSlot = 10, EnvironmentSpecularSlot = 11, OcclusionSlot = 12,
                                GatheredIrradianceSlot = 13, GatheredRadianceSlot = 14, GatheredFarSlot = 15,
                                RadianceTextureSlot = 16, TracedReflectionSlot = 17;
        // The voxel scene lookups clear inside corners with (DDGICommon.slang ddgiClearOfSurfaces).
        constexpr VoxelSceneBinding::Slots ApplyVoxelSlots{PLUTO_DDGI_APPLY_VOXEL_PARAMETERS_BINDING,
                                                           PLUTO_DDGI_APPLY_VOXEL_ATLAS_BINDING};
        // DDGIReflectionTrace.slang bindings (the voxel scene's are VoxelSceneBinding's, 4 and 8-13; the surface cache's
        // SurfaceCacheBinding's).
        constexpr std::uint32_t TraceVolumeSlot = 0, TraceScreenSlot = 1, TraceOutputSlot = 2, TraceStateSlot = 3,
                                TraceFirstSurfaceSlot = 5, TraceIrradianceSlot = 14, TraceDistanceSlot = 15,
                                TraceOcclusionSlot = 16, TraceDepthSlot = 17, TraceNormalSlot = 18, TraceMaterialSlot = 19;
        constexpr std::uint32_t ReflectionTraceGroup = 8;
        // Sharpness of the visibility moments' cosine lobe (RTXGI's default).
        constexpr float DistanceExponent = 50.0f;
        // Sharpness of the sky visibility lobe (half power at about 17 degrees): wide enough to hold a few rays per
        // update, narrow enough to tell a window from the wall beside it.
        constexpr float SkyVisibilityExponent = 16.0f;
        // Sharpness of the radiance atlas' lobe (half power at about 23 degrees, a little wider than a texel): about the
        // spread of a reflection lobe at roughness 0.4, and wide enough to hold several hit rays per update, which the
        // noise-aware hysteresis then averages.
        constexpr float RadianceExponent = 8.0f;
        // Reflection visibility is read at least this far above the receiver's tangent plane (sine of about 24
        // degrees), clearing the sky visibility lobe's half-power width and a texel, so probes do not see the
        // receiver's own surface as an occluder.
        constexpr float ReflectionMinimumElevation = 0.4f;
        // An irradiance texel's change between updates, in standard errors of the update's own ray estimate, below
        // which it is treated as noise (stable hysteresis) and above which as a real change (hysteresis). Within one
        // standard error is noise two times in three; beyond three, one time in a few hundred.
        constexpr float NoiseChange = 1.0f, RealChange = 3.0f;

        rhi::Texture CreateDataTexture(rhi::IRenderDevice &device, glm::uvec2 size, const char *name)
        {
            return rhi::Texture(device, device.CreateTexture({.width = size.x, .height = size.y, .format = DataFormat,
                .usage = rhi::TextureUsage::Sampled, .debugName = name, .sampled = true, .storage = true,
                .mipLevels = 1}));
        }

        rhi::GraphicsPipeline CreateUpdatePipeline(rhi::IRenderDevice &device, const ScreenSpaceShaderCode &shader,
                                                   const char *name, bool writesRadiance = false)
        {
            rhi::ComputePipelineDescriptor descriptor;
            descriptor.computeShader = shader;
            descriptor.debugName = name;
            const auto bind = [&](std::uint32_t slot, rhi::ResourceBindingType type)
            { descriptor.resourceBindings.push_back({slot, 0, slot, type, rhi::ShaderStageMask::Compute}); };
            bind(VolumeSlot, rhi::ResourceBindingType::UniformBuffer);
            bind(ProbeListSlot, rhi::ResourceBindingType::StorageBuffer);
            bind(StateImageSlot, rhi::ResourceBindingType::StorageImage);
            bind(RayTextureSlot, rhi::ResourceBindingType::SampledTexture);
            bind(IrradianceImageSlot, rhi::ResourceBindingType::StorageImage);
            bind(DistanceImageSlot, rhi::ResourceBindingType::StorageImage);
            // The probe ambient: reset and classification mark it without data, the irradiance blend writes it.
            bind(AmbientImageSlot, rhi::ResourceBindingType::StorageImage);
            if (writesRadiance)
                bind(RadianceImageSlot, rhi::ResourceBindingType::StorageImage);
            return rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptor));
        }

        rhi::GraphicsPipeline CreateScreenPipeline(rhi::IRenderDevice &device, const ScreenSpaceFullscreenShader &shader,
                                                   std::vector<rhi::Format> formats, const char *name,
                                                   bool readsGathers = false)
        {
            rhi::GraphicsPipelineDescriptor descriptor;
            descriptor.vertexShader = shader.vertex;
            descriptor.fragmentShader = shader.fragment;
            descriptor.colorFormat = formats.front();
            if (formats.size() > 1)
                descriptor.colorFormats = std::move(formats);
            descriptor.depthFormat = rhi::Format::Undefined;
            descriptor.cullMode = rhi::CullMode::None;
            descriptor.depthTest = false;
            descriptor.depthWrite = false;
            descriptor.debugName = name;
            // The probe impostors read the parameters and probe states in the vertex stage too.
            for (const auto slot : {VolumeSlot, ScreenSlot})
                descriptor.resourceBindings.push_back(
                    {slot, 0, slot, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics});
            for (const auto slot : {DepthSlot, NormalSlot, AlbedoSlot, MaterialSlot, SceneSlot, IndirectSlot,
                                    StateTextureSlot, IrradianceTextureSlot, DistanceTextureSlot,
                                    EnvironmentSpecularSlot, RadianceTextureSlot, TracedReflectionSlot})
                descriptor.resourceBindings.push_back(
                    {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::AllGraphics});
            descriptor.resourceBindings.push_back(
                {OcclusionSlot, 0, OcclusionSlot, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Fragment});
            VoxelSceneBinding::Describe(descriptor.resourceBindings, ApplyVoxelSlots, rhi::ShaderStageMask::Fragment);
            if (readsGathers)
                for (const auto slot : {GatheredIrradianceSlot, GatheredRadianceSlot, GatheredFarSlot})
                    descriptor.resourceBindings.push_back(
                        {slot, 0, slot, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
            return rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(descriptor));
        }

        rhi::GraphicsPipeline CreateReflectionTracePipeline(rhi::IRenderDevice &device, const ScreenSpaceShaderCode &shader)
        {
            rhi::ComputePipelineDescriptor descriptor;
            descriptor.computeShader = shader;
            descriptor.debugName = "DDGI reflection trace";
            const auto bind = [&](std::uint32_t slot, rhi::ResourceBindingType type)
            { descriptor.resourceBindings.push_back({slot, 0, slot, type, rhi::ShaderStageMask::Compute}); };
            bind(TraceVolumeSlot, rhi::ResourceBindingType::UniformBuffer);
            bind(TraceScreenSlot, rhi::ResourceBindingType::UniformBuffer);
            bind(TraceOutputSlot, rhi::ResourceBindingType::StorageImage);
            bind(TraceStateSlot, rhi::ResourceBindingType::SampledTexture);
            for (std::uint32_t cascade = 0; cascade < 3; ++cascade)
                bind(TraceFirstSurfaceSlot + cascade, rhi::ResourceBindingType::StorageImage);
            for (const auto slot : {TraceIrradianceSlot, TraceDistanceSlot, TraceDepthSlot, TraceNormalSlot, TraceMaterialSlot})
                bind(slot, rhi::ResourceBindingType::SampledTexture);
            bind(TraceOcclusionSlot, rhi::ResourceBindingType::StorageBuffer);
            VoxelSceneBinding::Describe(descriptor);
            SurfaceCacheBinding::Describe(descriptor.resourceBindings, rhi::ShaderStageMask::Compute);
            return rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptor));
        }
    }

    bool DdgiVolume::Initialize(rhi::IRenderDevice &device, const Shaders &shaders)
    {
        if (!HasShader(shaders.reset) || !HasShader(shaders.state) || !HasShader(shaders.blendIrradiance) ||
            !HasShader(shaders.blendDistance) || !HasShader(shaders.apply))
            return false;
        m_reset = CreateUpdatePipeline(device, shaders.reset, "DDGI probe reset");
        m_state = CreateUpdatePipeline(device, shaders.state, "DDGI probe relocation and classification");
        m_blendIrradiance = CreateUpdatePipeline(device, shaders.blendIrradiance, "DDGI irradiance blend");
        m_blendDistance = CreateUpdatePipeline(device, shaders.blendDistance, "DDGI visibility blend");
        if (HasShader(shaders.blendRadiance))
            m_blendRadiance = CreateUpdatePipeline(device, shaders.blendRadiance, "DDGI radiance blend", true);
        // Scene colour, indirect term and environment reflection.
        m_apply = CreateScreenPipeline(device, shaders.apply, {DataFormat, DataFormat, DataFormat}, "DDGI apply");
        if (HasShader(shaders.probes))
            m_probes = CreateScreenPipeline(device, shaders.probes, {DataFormat}, "DDGI probe spheres");
        if (HasShader(shaders.gather) && HasShader(shaders.upsampledApply))
        {
            m_gather = CreateScreenPipeline(device, shaders.gather, {DataFormat, DataFormat, DataFormat}, "DDGI gather");
            m_upsampledApply = CreateScreenPipeline(device, shaders.upsampledApply, {DataFormat, DataFormat, DataFormat},
                                                    "DDGI interpolated apply", true);
        }
        if (HasShader(shaders.reflectionTrace))
        {
            m_reflectionTrace = CreateReflectionTracePipeline(device, shaders.reflectionTrace);
            if (!m_traceEmptyCache.Initialize(device, "DDGI reflection trace empty surface cache"))
                m_reflectionTrace.Reset();
        }
        m_pointSampler = rhi::Sampler(device, device.CreateSampler({false, false, "DDGI point sampler"}));
        m_linearSampler = rhi::Sampler(device, device.CreateSampler({true, false, "DDGI atlas sampler"}));
        m_volumeUniforms.Initialize(device, "DDGI volume parameters");
        m_screenUniforms.Initialize(device, "DDGI screen parameters");
        m_forwardUniforms.Initialize(device, "DDGI forward parameters");
        m_traceVoxelUniforms.Initialize(device, "DDGI reflection trace voxel parameters");
        m_applyVoxelUniforms.Initialize(device, "DDGI apply voxel parameters");
        // A depth above one makes a 3D image, as the voxel atlases are.
        m_emptyVoxelAtlas = rhi::Texture(device, device.CreateTexture({.width = 2, .height = 2, .format = DataFormat,
            .usage = rhi::TextureUsage::Sampled, .debugName = "DDGI empty voxel atlas", .sampled = true, .depth = 2,
            .mipLevels = 1}));
        m_device = &device;
        return Available();
    }

    bool DdgiVolume::Available() const noexcept
    {
        return m_device && m_reset && m_state && m_blendIrradiance && m_blendDistance && m_apply;
    }

    void DdgiVolume::EnsureResources(const DdgiGridSettings &grid)
    {
        if (m_hasResources && grid == m_grid)
        {
            EnsureRadianceAtlas();
            return;
        }
        m_grid = grid;
        m_cascades.clear();
        m_schedulers.assign(static_cast<std::size_t>(grid.cascades), {});
        for (int cascade = 0; cascade < grid.cascades; ++cascade)
        {
            m_cascades.emplace_back(grid, cascade);
            m_schedulers[static_cast<std::size_t>(cascade)].Reset(grid.ProbeCount());
        }
        const auto tiles = DdgiAtlasTiles(grid.TotalProbes());
        m_irradiance = CreateDataTexture(*m_device, tiles * glm::uvec2(PLUTO_DDGI_IRRADIANCE_TILE), "DDGI irradiance");
        m_distance = CreateDataTexture(*m_device, tiles * glm::uvec2(PLUTO_DDGI_DISTANCE_TILE), "DDGI visibility");
        m_states = CreateDataTexture(*m_device, tiles, "DDGI probe states");
        m_ambient = CreateDataTexture(*m_device, tiles, "DDGI probe ambient");
        m_rays = CreateDataTexture(*m_device, {grid.TracedRays(), grid.FrameBudget()}, "DDGI rays");
        // This frame's listed probes followed by those it resets: at most a full budget plus every probe.
        m_probeList = rhi::Buffer(*m_device, m_device->CreateBuffer(
            {(static_cast<std::size_t>(grid.TotalProbes()) + grid.FrameBudget()) * sizeof(std::uint32_t),
             rhi::BufferUsage::Storage, "DDGI probe list"}));
        // Every probe's visibility is traced before a lookup first weighs it; starting fully visible keeps the
        // volume defined regardless.
        const std::vector<std::uint32_t> visible(static_cast<std::size_t>(grid.TotalProbes()) *
                                                     PLUTO_DDGI_OCCLUSION_SUBDIVISION * PLUTO_DDGI_OCCLUSION_SUBDIVISION *
                                                     PLUTO_DDGI_OCCLUSION_SUBDIVISION,
                                                 ~0u);
        m_occlusion = rhi::Buffer(*m_device, m_device->CreateBuffer(
            {visible.size() * sizeof(std::uint32_t), rhi::BufferUsage::Storage, "DDGI probe occlusion"},
            std::as_bytes(std::span(visible))));
        m_radiance.Reset();
        m_resetAll = true;
        m_hasResources = true;
        EnsureRadianceAtlas();
    }

    void DdgiVolume::EnsureRadianceAtlas()
    {
        if (RadianceBlended() == static_cast<bool>(m_radiance))
            return;
        if (!RadianceBlended())
        {
            m_radiance.Reset();
            return;
        }
        // The other atlases keep their history, but a fresh radiance atlas holds no data until every probe has blended
        // into it once: restarting all probes keeps the fresh-probe logic (one flag for every atlas) exact.
        m_radiance = CreateDataTexture(*m_device, DdgiAtlasTiles(m_grid.TotalProbes()) * glm::uvec2(PLUTO_DDGI_RADIANCE_TILE),
                                       "DDGI radiance");
        m_resetAll = true;
    }

    DdgiGpuParameters DdgiVolume::BuildParameters(std::uint32_t listedProbes, float resetProbes) const
    {
        const auto &grid = m_grid;
        const auto tiles = DdgiAtlasTiles(grid.TotalProbes());
        DdgiGpuParameters parameters;
        for (const auto &cascade : m_cascades)
        {
            const auto index = static_cast<std::size_t>(cascade.Cascade());
            parameters.cascadeOrigins[index] = {cascade.Origin(), cascade.Spacing()};
            parameters.cascadeCells[index] = {cascade.OriginCell(), 0};
        }
        parameters.counts = {grid.counts, static_cast<int>(tiles.x)};
        parameters.volume = {static_cast<std::uint32_t>(grid.cascades), grid.ProbeCount(), grid.TotalProbes(), 0u};
        parameters.rays = {PLUTO_DDGI_FIXED_RAYS, grid.blendedRays, listedProbes, grid.TracedRays()};
        const auto rotation = DdgiRayRotation(m_updates);
        for (int row = 0; row < 3; ++row)
            parameters.rotation[row] = {rotation[0][row], rotation[1][row], rotation[2][row], 0.0f};
        // Visibility moments only need distances up to a cell diagonal plus bias (in each cascade's spacings);
        // clamping keeps them precise.
        parameters.blend = {m_settings.hysteresis, m_settings.brightnessClamp, DistanceExponent, 1.5f * std::sqrt(3.0f)};
        // Lookups must clear the probes embedded in or behind the surface. Visibility separates them only as sharply
        // as the ray source places surfaces, so the normal offset is at least one and a half times that tolerance.
        // Lookups move along the normal only, never towards the camera, so a surface's light does not depend on the
        // viewpoint (y is unused).
        const float minimumBias = 1.5f * m_surfaceTolerance;
        parameters.bias = {m_settings.normalBias, 0.0f, minimumBias, minimumBias};
        // Where the source's tolerance is coarser (the voxel scene's outer cascades), the minimum follows it there
        // (DDGICommon.slang ddgiMinimumBias).
        parameters.surfaceRegions = m_surfaceRegions.boxes;
        parameters.surface = {static_cast<float>(m_surfaceRegions.count), m_surfaceRegions.resolution, 0.0f, 0.0f};
        // Relocation: 0 off, 1 on, 2 also out of thin surfaces.
        const float relocation = !m_settings.relocation ? 0.0f : m_settings.relocateFromThinSurfaces ? 2.0f : 1.0f;
        parameters.state = {relocation, m_settings.classification ? 1.0f : 0.0f,
                            m_settings.minFrontfaceDistance, m_settings.multipleBounces ? 1.0f : 0.0f};
        parameters.apply = {m_settings.intensity, static_cast<float>(m_settings.debugView), m_settings.probeRadius,
                            resetProbes};
        parameters.reflection = {m_settings.reflectionOcclusion, ReflectionMinimumElevation, SkyVisibilityExponent,
                                 RadianceExponent};
        parameters.temporal = {std::max(m_settings.stableHysteresis, m_settings.hysteresis), NoiseChange, RealChange,
                               0.0f};
        // z: reflections read the radiance atlas (its texels share the visibility atlas' size, ddgiAtlas.zw).
        // w: the fallback lattice (DDGICommon.slang ddgiIsFallbackProbe), which classification needs to tell apart.
        parameters.sampling = {m_settings.leakReduction, OcclusionTraced() ? 1.0f : 0.0f, m_radiance ? 1.0f : 0.0f,
                               m_settings.classification ? static_cast<float>(m_settings.fallbackProbeStride) : 0.0f};
        parameters.atlas = {tiles * glm::uvec2(PLUTO_DDGI_IRRADIANCE_TILE), tiles * glm::uvec2(PLUTO_DDGI_DISTANCE_TILE)};
        // Without the physical sky the geometry pass lights a surface with albedo * ambient: a uniform sky of
        // radiance `ambient`, whose cosine-weighted mean radiance (this volume's convention) is `ambient` too.
        parameters.sky = {m_environment.physicalSky ? 1.0f : 0.0f, std::max(m_environment.ambientIntensity, 0.0f),
                          0.0f, 0.0f};
        // A single cascade is a local volume: fading it by distance would light only its middle, so it keeps the fade
        // over its outermost cell (PLUTO_DDGI_REACH_FADE).
        parameters.reach = {m_cameraPosition, grid.cascades > 1 ? 1.0f : 0.0f};
        parameters.physicalSkyParameters = m_environment.skyParameters;
        parameters.physicalSkySettings = {m_environment.physicalSky ? 1.0f : 0.0f,
                                          std::max(m_environment.skyExposure, 0.0f), 1.0f, 0.0f};
        parameters.clouds = m_environment.clouds;
        return parameters;
    }

    DdgiForwardGpuParameters MakeDdgiForwardParameters(const DdgiGpuParameters &parameters) noexcept
    {
        DdgiForwardGpuParameters forward;
        forward.cascadeOrigins = parameters.cascadeOrigins;
        forward.cascadeCells = parameters.cascadeCells;
        forward.counts = parameters.counts;
        forward.volume = parameters.volume;
        forward.bias = parameters.bias;
        forward.surfaceRegions = parameters.surfaceRegions;
        forward.surface = parameters.surface;
        forward.apply = parameters.apply;
        forward.sampling = parameters.sampling;
        forward.sampling.y = 0.0f;
        forward.atlas = parameters.atlas;
        forward.reach = parameters.reach;
        forward.reflection = parameters.reflection;
        return forward;
    }

    DdgiForwardResources DdgiVolume::ForwardResources() const noexcept
    {
        if (!m_forwardParameters || !m_hasResources)
            return {};
        return {.parameters = m_forwardParameters, .states = m_states.Get(), .irradiance = m_irradiance.Get(),
                .distance = m_distance.Get(), .pointSampler = m_pointSampler.Get(),
                .linearSampler = m_linearSampler.Get()};
    }

    DdgiFogResources DdgiVolume::FogResources() const noexcept
    {
        if (!m_hasResources)
            return {};
        return {.lookup = m_fogLookup, .ambient = m_ambient.Get(), .occlusion = m_occlusion.Get()};
    }

    void DdgiVolume::Update(rhi::ICommandContext &commands, const DdgiSettings &settings,
                            const DdgiEnvironment &environment, glm::vec3 cameraPosition, IDdgiRaySource &rays)
    {
        m_forwardParameters = {};
        m_fogLookup = {};
        if (!Available())
            return;
        m_settings = settings.Sanitized();
        m_environment = environment;
        m_cameraPosition = cameraPosition;
        EnsureResources(m_settings.grid);
        m_volumeUniforms.BeginFrame();
        m_screenUniforms.BeginFrame();
        m_forwardUniforms.BeginFrame();
        m_traceVoxelUniforms.BeginFrame();
        const auto &grid = m_grid;
        m_stats = {.framesPerSweep = grid.FramesPerSweep(0)};

        // Recentre every cascade; a cascade that moved by its own size (or a full reset) restarts all its probes.
        std::array<DdgiProbeGrid::Scroll, DdgiGridSettings::MaxCascades> scrolls{};
        bool everyCascadeReset = true;
        for (std::size_t index = 0; index < m_cascades.size(); ++index)
        {
            scrolls[index] = m_cascades[index].Recenter(cameraPosition);
            everyCascadeReset = everyCascadeReset && scrolls[index].reset;
        }
        const bool resetAll = m_resetAll || everyCascadeReset;
        m_entered.clear();
        for (std::size_t index = 0; index < m_cascades.size(); ++index)
        {
            const auto &cascade = m_cascades[index];
            m_scratch.clear();
            if (resetAll || scrolls[index].reset)
            {
                m_schedulers[index].Reset(grid.ProbeCount());
                if (!resetAll)
                    for (std::uint32_t probe = 0; probe < grid.ProbeCount(); ++probe)
                        m_entered.push_back(cascade.GlobalIndex(probe));
                continue;
            }
            cascade.AppendEnteredProbes(scrolls[index], m_scratch);
            m_schedulers[index].Enqueue(m_scratch);
            for (const auto probe : m_scratch)
                m_entered.push_back(cascade.GlobalIndex(probe));
        }
        m_listed.clear();
        if (rays.Ready())
        {
            for (std::size_t index = 0; index < m_cascades.size(); ++index)
            {
                m_schedulers[index].Next(grid.CascadeBudget(static_cast<int>(index)), m_scratch);
                for (const auto probe : m_scratch)
                    m_listed.push_back(m_cascades[index].GlobalIndex(probe));
            }
            m_surfaceTolerance = rays.SurfaceTolerance();
            m_surfaceRegions = rays.SurfaceToleranceRegions();
        }
        m_upload = m_listed;
        m_upload.insert(m_upload.end(), m_entered.begin(), m_entered.end());
        if (!m_upload.empty())
            m_device->UpdateBuffer(m_probeList.Get(), 0, std::as_bytes(std::span(m_upload)));
        const auto listed = static_cast<std::uint32_t>(m_listed.size());
        const auto gpuParameters = BuildParameters(listed, resetAll ? -1.0f : static_cast<float>(m_entered.size()));
        const auto parameters = m_volumeUniforms.Push(gpuParameters);
        // Transparent surfaces read the volume as this update leaves it (the transparency pass follows the lighting
        // stage), with the apply's lanes: no reset count, the probe states this update writes.
        if (m_settings.transparentSurfaces)
        {
            auto applied = gpuParameters;
            applied.apply.w = 0.0f;
            m_forwardParameters = m_forwardUniforms.Push(MakeDdgiForwardParameters(applied));
        }
        // Fog follows (FogComposite) and reads the volume as this update leaves it, with the probe occlusion volume
        // while it is traced: fog has no surface normal to keep it off the far side of a wall.
        m_fogLookup = MakeDdgiForwardParameters(gpuParameters);
        m_fogLookup.apply.w = 0.0f;
        m_fogLookup.sampling.y = gpuParameters.sampling.y;
        const auto bindUpdate = [&](const rhi::GraphicsPipeline &pipeline)
        {
            commands.BindPipeline(pipeline.Get());
            commands.BindUniformBuffer(VolumeSlot, parameters);
            commands.BindStorageBuffer(ProbeListSlot, m_probeList.Get());
            commands.BindStorageImage(StateImageSlot, m_states.Get());
            commands.BindTexture(RayTextureSlot, m_rays.Get(), m_pointSampler.Get());
            commands.BindStorageImage(IrradianceImageSlot, m_irradiance.Get());
            commands.BindStorageImage(DistanceImageSlot, m_distance.Get());
            commands.BindStorageImage(AmbientImageSlot, m_ambient.Get());
        };
        // Reset and classification write the probe ambient's no-data marker with the states.
        const std::array states{m_states.Get(), m_ambient.Get()};

        const auto resetCount = resetAll ? grid.TotalProbes() : static_cast<std::uint32_t>(m_entered.size());
        if (resetCount > 0)
        {
            commands.BeginGpuScope("RHI DDGI / Probe reset");
            bindUpdate(m_reset);
            commands.Dispatch((resetCount + PLUTO_DDGI_STATE_GROUP - 1) / PLUTO_DDGI_STATE_GROUP, 1, 1);
            commands.ComputeImageBarrier(states);
            commands.EndGpuScope();
            m_resetAll = false;
            m_stats.probesReset = resetCount;
        }
        if (listed == 0)
            return;

        commands.BeginGpuScope("RHI DDGI / Trace");
        rays.Trace(commands, {.volumeParameters = parameters, .probeList = m_probeList.Get(), .rays = m_rays.Get(),
                              .probeStates = m_states.Get(), .irradiance = m_irradiance.Get(),
                              .distance = m_distance.Get(), .occlusion = m_occlusion.Get(),
                              .pointSampler = m_pointSampler.Get(), .linearSampler = m_linearSampler.Get(),
                              .probes = listed, .tracedRays = grid.TracedRays()});
        const std::array rayImage{m_rays.Get()};
        commands.ComputeImageBarrier(rayImage);
        commands.EndGpuScope();

        commands.BeginGpuScope("RHI DDGI / Relocate and classify");
        bindUpdate(m_state);
        commands.Dispatch((listed + PLUTO_DDGI_STATE_GROUP - 1) / PLUTO_DDGI_STATE_GROUP, 1, 1);
        commands.ComputeImageBarrier(states);
        commands.EndGpuScope();

        // From the probes' new positions; the trace above read the volume, so its reads are ordered first.
        if (OcclusionTraced())
        {
            commands.BeginGpuScope("RHI DDGI / Probe visibility");
            rays.TraceVisibility(commands, {.volumeParameters = parameters, .probeList = m_probeList.Get(),
                                            .probeStates = m_states.Get(), .occlusion = m_occlusion.Get(),
                                            .pointSampler = m_pointSampler.Get(), .probes = listed});
            commands.ShaderMemoryBarrier();
            commands.EndGpuScope();
        }

        commands.BeginGpuScope("RHI DDGI / Blend");
        bindUpdate(m_blendIrradiance);
        commands.Dispatch(listed, 1, 1);
        const std::array irradiance{m_irradiance.Get(), m_ambient.Get()};
        commands.ComputeImageBarrier(irradiance);
        // Before the visibility blend, which clears the fresh flag this blend reads too.
        if (m_radiance)
        {
            bindUpdate(m_blendRadiance);
            commands.BindStorageImage(RadianceImageSlot, m_radiance.Get());
            commands.Dispatch(listed, 1, 1);
            const std::array radiance{m_radiance.Get()};
            commands.ComputeImageBarrier(radiance);
        }
        bindUpdate(m_blendDistance);
        commands.Dispatch(listed, 1, 1);
        const std::array blended{m_distance.Get(), m_states.Get()};
        commands.ComputeImageBarrier(blended);
        commands.EndGpuScope();

        ++m_updates;
        m_stats.probesTraced = listed;
        m_stats.raysScheduled = listed * grid.TracedRays();
    }

    ScreenSpaceLighting DdgiVolume::Apply(rhi::ICommandContext &commands, const ScreenSpaceView &view,
                                          const ScreenSpaceLighting &lighting, const DdgiReflectionTraceInputs *trace,
                                          const DdgiVoxelScene *voxels)
    {
        m_stats.reflectionTraceTexels = 0;
        if (!Available() || !m_hasResources || !lighting.color || !lighting.indirect)
            return lighting;
        const rhi::TextureDescriptor output{.width = view.width, .height = view.height, .format = DataFormat,
            .usage = rhi::TextureUsage::ColorAttachment, .debugName = "DDGI lit scene", .sampled = true};
        m_color.Ensure(*m_device, output);
        auto indirectOutput = output;
        indirectOutput.debugName = "DDGI indirect";
        m_indirect.Ensure(*m_device, indirectOutput);
        auto environmentOutput = output;
        environmentOutput.debugName = "DDGI environment specular";
        m_environmentSpecular.Ensure(*m_device, environmentOutput);
        auto parameters = BuildParameters(0, 0.0f);
        // Without the geometry pass's environment reflection there is nothing to occlude; the indirect term stands
        // in for the unread binding.
        const bool reflections = static_cast<bool>(lighting.environmentSpecular);
        if (!reflections)
            parameters.reflection.x = 0.0f;
        const auto environmentSpecular = reflections ? lighting.environmentSpecular : lighting.indirect;
        // The reflection trace replaces the probes' reflection where the sky is blocked, so it needs reflection
        // occlusion; the probe spheres view draws over the scene and does not read it.
        const bool traced = trace && trace->Valid() && m_reflectionTrace && m_settings.reflectionTrace && reflections &&
                            parameters.reflection.x > 0.0f && view.material && m_settings.debugView != PLUTO_DDGI_VIEW_PROBES;
        parameters.sky.z = traced ? m_settings.reflectionTraceRoughness : 0.0f;
        const auto volume = m_volumeUniforms.Push(parameters);
        const auto screen = m_screenUniforms.Push(MakeScreenSpaceParameters(view, 0, {}));
        if (traced)
        {
            const rhi::TextureDescriptor traceTarget{.width = (view.width + 1) / 2, .height = (view.height + 1) / 2,
                .format = DataFormat, .usage = rhi::TextureUsage::Sampled, .debugName = "DDGI reflection trace",
                .sampled = true, .storage = true, .mipLevels = 1};
            m_tracedReflection.Ensure(*m_device, traceTarget);
            commands.BeginGpuScope("RHI DDGI / Reflection trace");
            commands.BindPipeline(m_reflectionTrace.Get());
            VoxelSceneBinding::Bind(commands, VoxelSceneBinding::Upload(m_traceVoxelUniforms, trace->scene), trace->scene);
            if (trace->bindSurfaceCache)
                trace->bindSurfaceCache(commands);
            else
                m_traceEmptyCache.Bind(commands);
            commands.BindUniformBuffer(TraceVolumeSlot, volume);
            commands.BindUniformBuffer(TraceScreenSlot, screen);
            commands.BindStorageImage(TraceOutputSlot, m_tracedReflection.Get());
            commands.BindTexture(TraceStateSlot, m_states.Get(), m_pointSampler.Get());
            for (std::uint32_t cascade = 0; cascade < 3; ++cascade)
                commands.BindStorageImage(TraceFirstSurfaceSlot + cascade,
                                          trace->scene.surfaceRecords[cascade < trace->scene.validCascades ? cascade : 0]);
            commands.BindTexture(TraceIrradianceSlot, m_irradiance.Get(), m_linearSampler.Get());
            commands.BindTexture(TraceDistanceSlot, m_distance.Get(), m_linearSampler.Get());
            commands.BindStorageBuffer(TraceOcclusionSlot, m_occlusion.Get());
            commands.BindTexture(TraceDepthSlot, view.depth, m_pointSampler.Get());
            commands.BindTexture(TraceNormalSlot, view.normal, m_pointSampler.Get());
            commands.BindTexture(TraceMaterialSlot, view.material, m_pointSampler.Get());
            commands.Dispatch((traceTarget.width + ReflectionTraceGroup - 1) / ReflectionTraceGroup,
                              (traceTarget.height + ReflectionTraceGroup - 1) / ReflectionTraceGroup, 1);
            const std::array tracedImage{m_tracedReflection.Get()};
            commands.ComputeImageBarrier(tracedImage);
            commands.EndGpuScope();
            m_stats.reflectionTraceTexels = traceTarget.width * traceTarget.height;
        }
        // The voxel scene lookups clear inside corners with, or one without cascades (which lookups never sample).
        DdgiVoxelScene clearance;
        if (voxels && voxels->Valid())
            clearance = *voxels;
        else
        {
            clearance.atlases.fill(m_emptyVoxelAtlas.Get());
            clearance.sampler = m_linearSampler.Get();
        }
        const auto clearanceParameters = VoxelSceneBinding::Upload(m_applyVoxelUniforms, clearance);
        // Bound before rendering begins too, so any change of the atlases' layout is recorded outside it.
        const auto bindClearance = [&] { VoxelSceneBinding::Bind(commands, clearanceParameters, clearance, ApplyVoxelSlots); };
        const auto bindApply = [&](const rhi::GraphicsPipeline &pipeline)
        {
            commands.BindPipeline(pipeline.Get());
            bindClearance();
            commands.BindUniformBuffer(VolumeSlot, volume);
            commands.BindUniformBuffer(ScreenSlot, screen);
            commands.BindTexture(DepthSlot, view.depth, m_pointSampler.Get());
            commands.BindTexture(NormalSlot, view.normal, m_pointSampler.Get());
            commands.BindTexture(AlbedoSlot, view.albedo, m_pointSampler.Get());
            commands.BindTexture(MaterialSlot, view.material, m_pointSampler.Get());
            commands.BindTexture(SceneSlot, lighting.color, m_pointSampler.Get());
            commands.BindTexture(IndirectSlot, lighting.indirect, m_pointSampler.Get());
            commands.BindTexture(StateTextureSlot, m_states.Get(), m_pointSampler.Get());
            commands.BindTexture(IrradianceTextureSlot, m_irradiance.Get(), m_linearSampler.Get());
            commands.BindTexture(DistanceTextureSlot, m_distance.Get(), m_linearSampler.Get());
            commands.BindTexture(EnvironmentSpecularSlot, environmentSpecular, m_pointSampler.Get());
            // Without the radiance atlas (ddgiSampling.z 0) the irradiance atlas stands in for the unread binding.
            commands.BindTexture(RadianceTextureSlot, m_radiance ? m_radiance.Get() : m_irradiance.Get(),
                                 m_linearSampler.Get());
            commands.BindStorageBuffer(OcclusionSlot, m_occlusion.Get());
            // Without the trace (ddgiSky.z 0) the irradiance atlas stands in for the unread binding.
            commands.BindTexture(TracedReflectionSlot, traced ? m_tracedReflection.Get() : m_irradiance.Get(),
                                 m_pointSampler.Get());
        };

        // Probe lookups for one pixel in four, interpolated at full resolution; or for every pixel.
        // PLUTO_DDGI_FULL_RESOLUTION_APPLY=1 gathers every pixel, for comparisons.
        static const bool fullResolution = [] {
            const char *value = std::getenv("PLUTO_DDGI_FULL_RESOLUTION_APPLY");
            return value && std::string_view(value) == "1";
        }();
        const bool interpolated = m_settings.applyResolutionDivisor >= 2 && !fullResolution && m_gather &&
            m_upsampledApply && m_settings.debugView != PLUTO_DDGI_VIEW_PROBES;
        if (interpolated)
        {
            const rhi::TextureDescriptor gather{.width = (view.width + 1) / 2, .height = (view.height + 1) / 2,
                .format = DataFormat, .usage = rhi::TextureUsage::ColorAttachment, .debugName = "DDGI gathered irradiance",
                .sampled = true};
            m_gatheredIrradiance.Ensure(*m_device, gather);
            auto radiance = gather;
            radiance.debugName = "DDGI gathered reflection";
            m_gatheredRadiance.Ensure(*m_device, radiance);
            auto far = gather;
            far.debugName = "DDGI gathered far side";
            m_gatheredFar.Ensure(*m_device, far);
            commands.BeginGpuScope("RHI DDGI / Gather");
            bindClearance();
            rhi::RenderingInfo gatherInfo;
            gatherInfo.colorAttachments = {m_gatheredIrradiance.Get(), m_gatheredRadiance.Get(), m_gatheredFar.Get()};
            gatherInfo.width = gather.width;
            gatherInfo.height = gather.height;
            gatherInfo.clearColor = gatherInfo.clearDepth = false;
            commands.BeginRendering(gatherInfo);
            bindApply(m_gather);
            commands.Draw(3);
            commands.EndRendering();
            commands.EndGpuScope();
        }
        commands.BeginGpuScope("RHI DDGI / Apply");
        bindClearance();
        rhi::RenderingInfo info;
        info.colorAttachments = {m_color.Get(), m_indirect.Get(), m_environmentSpecular.Get()};
        info.width = view.width;
        info.height = view.height;
        info.clearColor = info.clearDepth = false;
        commands.BeginRendering(info);
        bindApply(interpolated ? m_upsampledApply : m_apply);
        if (interpolated)
        {
            commands.BindTexture(GatheredIrradianceSlot, m_gatheredIrradiance.Get(), m_pointSampler.Get());
            commands.BindTexture(GatheredRadianceSlot, m_gatheredRadiance.Get(), m_pointSampler.Get());
            commands.BindTexture(GatheredFarSlot, m_gatheredFar.Get(), m_pointSampler.Get());
        }
        commands.Draw(3);
        commands.EndRendering();
        commands.EndGpuScope();

        if (m_settings.debugView == PLUTO_DDGI_VIEW_PROBES && m_probes)
        {
            commands.BeginGpuScope("RHI DDGI / Probe spheres");
            info.colorAttachments = {m_color.Get()};
            commands.BeginRendering(info);
            bindApply(m_probes);
            commands.Draw(6 * m_grid.TotalProbes());
            commands.EndRendering();
            commands.EndGpuScope();
        }
        return {m_color.Get(), m_indirect.Get(), reflections ? m_environmentSpecular.Get() : rhi::TextureHandle{}};
    }

    void DdgiVolume::ReleaseTargets() noexcept
    {
        m_color.Reset();
        m_indirect.Reset();
        m_environmentSpecular.Reset();
        m_gatheredIrradiance.Reset();
        m_gatheredRadiance.Reset();
        m_gatheredFar.Reset();
        m_tracedReflection.Reset();
    }

    void DdgiVolume::ReleaseResources() noexcept
    {
        ReleaseTargets();
        m_irradiance.Reset();
        m_distance.Reset();
        m_radiance.Reset();
        m_states.Reset();
        m_ambient.Reset();
        m_rays.Reset();
        m_probeList.Reset();
        m_forwardParameters = {};
        m_fogLookup = {};
        m_volumeUniforms.Reset();
        m_screenUniforms.Reset();
        m_forwardUniforms.Reset();
        m_traceVoxelUniforms.Reset();
        m_cascades.clear();
        m_schedulers.clear();
        m_hasResources = false;
        m_resetAll = true;
    }
}
