#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/QualityDetail.h"
#include "PlutoGE/render/TextureResolution.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace PlutoGE::render
{
    enum class GraphicsPreset : std::uint32_t { Low, Medium, High, Ultra };

    // Runtime quality ceilings (docs/GraphicsPresets.md). Authored scene settings remain intact; a ceiling never raises
    // an authored value or enables an effect the scene author disabled. Every member's default is "no cap", which is
    // also what a disabled policy (`enabled` false) applies.
    //
    // The members are described, ranged and given their tier defaults in one table (GraphicsQualitySettings.h): add a
    // member here, its entry there, and apply it below or where its subsystem is prepared.
    struct GraphicsQuality
    {
        // Accepted ranges, shared with the settings table.
        static constexpr std::uint32_t MinShadowResolution = 256, MaxShadowResolution = 8192;
        static constexpr std::uint32_t MinShadowCascades = 1, MaxShadowCascades = 4;
        static constexpr float MinShadowDistance = 1.0f, MaxShadowDistance = 10000.0f;
        static constexpr float MinGrassDensity = 0.1f, MinGrassDistance = 0.25f;
        // Water's screen-space reflection steps on tiers without screen-space reflections (BasicLighting).
        static constexpr std::uint32_t WaterReflectionStepsWithoutReflections = 16;
        static constexpr std::uint32_t MinFogSteps = 4, MaxFogSteps = 64;
        static constexpr float MinFogResolution = 0.25f, MinFogFroxelDetail = 0.25f;
        static constexpr float MinTextureDetail = 0.25f;
        static constexpr std::uint32_t MinAnisotropy = 1, MaxAnisotropy = 16;
        static constexpr float MinMeshDetail = 0.25f, MinDrawDistance = 0.25f;
        static constexpr float MinDecalDistance = 5.0f, MaxDecalDistance = 10000.0f;
        static constexpr std::uint32_t MinSpotShadowResolution = 512, MaxSpotShadowResolution = 2048;
        static constexpr std::uint32_t MinAmbientOcclusionSamples = 4, MaxAmbientOcclusionSamples = 32;
        static constexpr std::uint32_t MinReflectionSteps = 8, MaxReflectionSteps = 128;
        static constexpr std::uint32_t MinGiRays = 32, MaxGiRays = 256;
        static constexpr std::uint32_t MinCloudSteps = 8, MaxCloudSteps = 128;
        static constexpr float MinCloudResolution = 0.25f, MinParticleDensity = 0.1f;
        static constexpr std::uint32_t MinPointShadowResolution = 128, MaxPointShadowResolution = 512;
        static constexpr std::uint32_t MinLocalShadowMaps = 0, MaxLocalShadowMaps = 32;
        static constexpr std::uint32_t MinBloomPasses = 1, MaxBloomPasses = 8;
        // DepthOfFieldQuality and MotionBlurQuality: Balanced, High, Cinematic.
        static constexpr std::uint32_t MaxEffectQualityLevel = 2;
        static constexpr std::uint32_t MinSsgiSteps = 4, MaxSsgiSteps = 32, MinSsgiRays = 1, MaxSsgiRays = 4;
        static constexpr std::uint32_t MinVctCones = 1, MaxVctCones = 6;
        static constexpr float MinVctTraceResolution = 0.25f;
        static constexpr float MinRenderScale = 0.5f;

        bool enabled = false;

        // Textures. Detail is the share of material textures' resolution uploaded (TextureResolutionPolicy: 0.5 drops
        // each texture's largest mip level, a quarter of its memory). Anisotropy caps material samplers' anisotropic
        // filtering.
        float textureDetail = 1.0f;
        std::uint32_t anisotropicFiltering = MaxAnisotropy;

        // Geometry (ViewDetail): mesh LOD selection scale, share of authored draw distances, and the distance beyond
        // which decals are not drawn.
        float meshDetail = 1.0f;
        float drawDistance = 1.0f;
        float decalDistance = MaxDecalDistance;

        // Shadows.
        std::uint32_t shadowResolution = 2048;
        std::uint32_t shadowCascades = 4;
        float shadowDistance = 150.0f;
        bool cascadedShadows = false;
        // Spot lights' virtual shadow map resolution (BasicLighting::virtualShadowSpotResolution).
        std::uint32_t spotShadowResolution = MaxSpotShadowResolution;
        // Point lights' cube-face resolution in the point shadow atlas (BasicLighting::pointShadowResolution).
        std::uint32_t pointShadowResolution = MaxPointShadowResolution;
        // Local lights given shadow maps in the local light shadow atlas (BasicLighting::localShadowMapLimit).
        std::uint32_t localShadowMaps = MaxLocalShadowMaps;
        // Screen-space contact shadows from the sun and local lights.
        bool contactShadows = true;
        // Distant shadows past the shadow distance: terrain and forest canopies (BasicLighting::distantShadows).
        bool distantShadows = true;
        // Contact-hardening sun shadows (BasicLighting::shadowSourceAngle): off, shadows keep the fixed softness.
        bool contactHardeningShadows = true;
        // Traced shadows: local lights without a shadow map tested against the world (walls, floors, terrain) so their
        // light stops there (BasicPointLight::tracedShadows, RenderingSettings::tracedShadowLights).
        bool tracedShadows = true;
        // Swaying foliage sways in the sun's virtual shadow maps too (within the wind's Shadow Sway Distance). Off, its
        // shadows hold the rest pose and stay cached: under a dense canopy that sway redraws most visible shadow pages
        // every frame (about 5 ms on an integrated GPU), while the plants themselves still sway.
        bool foliageShadowSway = true;

        // Lighting. Each effect is allowed or skipped, and its sample counts capped.
        bool ambientOcclusion = true;
        std::uint32_t ambientOcclusionSamples = MaxAmbientOcclusionSamples;
        bool globalIllumination = true;
        // DDGI rays per probe. A change rebuilds the probe volume, which then converges afresh.
        std::uint32_t giRays = MaxGiRays;
        // Screen-space GI march steps and rays per pixel; voxel cone tracing GI's cones and trace resolution share.
        std::uint32_t ssgiSteps = MaxSsgiSteps;
        std::uint32_t ssgiRays = MaxSsgiRays;
        std::uint32_t vctCones = MaxVctCones;
        float vctTraceResolution = 1.0f;
        bool reflections = true;
        std::uint32_t reflectionSteps = MaxReflectionSteps;
        // A Physical Sky set to the Physically Based atmosphere (AtmosphereConfig.h) keeps it; off, it draws with the
        // analytic model (about 0.3 ms less on an integrated GPU, no aerial perspective).
        bool physicallyBasedSky = true;
        // Volumetric clouds. Fog is not skipped by any tier: the fog ceilings make it cheaper instead.
        bool volumetrics = true;
        std::uint32_t cloudSteps = MaxCloudSteps;
        float cloudResolution = 1.0f;

        // Volumetric fog ceilings (docs/FOG.md). The scene's height fog and fog volumes always draw; these cap how
        // many steps each pixel's march takes, the share of the view's resolution the fog is traced at (0.5 is half,
        // 0.25 a quarter) and the share of the froxel grid's resolution along each axis (0.5 lights an eighth of it).
        // Volumetric Distance is not capped: a shorter one costs more where fog volumes or glowing lights lie beyond
        // it, whose analytic segments every pixel then evaluates.
        std::uint32_t fogSteps = MaxFogSteps;
        float fogResolution = 1.0f;
        float fogFroxelDetail = 1.0f;

        // Effects: the share of each particle system's emission (Scene::SimulationDetail), so fewer particles are both
        // simulated and drawn.
        float particleDensity = 1.0f;

        // Post-processing: the share of the output resolution views with TAA render at (TAA upsamples to the output),
        // switches, bloom's downsample passes, and depth of field's and motion blur's quality levels (0 Balanced,
        // 1 High, 2 Cinematic).
        float renderScale = 1.0f;
        bool bloom = true;
        std::uint32_t bloomPasses = MaxBloomPasses;
        bool depthOfField = true;
        std::uint32_t depthOfFieldQuality = MaxEffectQualityLevel;
        bool motionBlur = true;
        std::uint32_t motionBlurQuality = MaxEffectQualityLevel;

        // Vegetation. Foliage detail caps BasicLighting::foliageDetail: below 1, instanced foliage takes coarser LODs,
        // and hands over to its impostors, from nearer. Terrain layers may use stochastic anti-tiling, which fetches
        // each layer map twice: off, they tile plainly (about 1.4 ms of a 24 ms frame in SurvivalGame's forest on a
        // Vega 8). Grass ceilings are shares of each layer's authored values: density scales clumps per square metre,
        // distance scales its draw, full-density and LOD distances together.
        float foliageDetail = 1.0f;
        bool terrainAntiTiling = true;
        float grassDensity = 1.0f;
        float grassDistance = 1.0f;

        bool operator==(const GraphicsQuality &) const = default;

        // Every setting within its range (GraphicsQualitySettings.h).
        [[nodiscard]] bool IsValid() const noexcept;
        // A built-in tier: each setting's tier default (GraphicsQualitySetting::tiers), enabled.
        [[nodiscard]] static GraphicsQuality FromPreset(GraphicsPreset preset);

        void Apply(BasicLighting &lighting) const noexcept
        {
            if (!enabled) return;
            if (!physicallyBasedSky) lighting.physicalSkyAtmosphere = glm::vec4(0.0f);
            lighting.shadowResolution = std::min(lighting.shadowResolution, shadowResolution);
            lighting.shadowCascadeCount = std::min(lighting.shadowCascadeCount, shadowCascades);
            lighting.shadowDistance = lighting.shadowDistance > 0 ? std::min(lighting.shadowDistance, shadowDistance) : shadowDistance;
            if (lighting.shadowCasterDistance > 0)
                lighting.shadowCasterDistance = std::min(lighting.shadowCasterDistance, shadowDistance);
            if (cascadedShadows) lighting.shadowMethod = ShadowMethod::Cascaded;
            lighting.virtualShadowSpotResolution = std::min(lighting.virtualShadowSpotResolution, spotShadowResolution);
            lighting.pointShadowResolution = std::min(lighting.pointShadowResolution, pointShadowResolution);
            lighting.localShadowMapLimit = std::min<std::size_t>(lighting.localShadowMapLimit, localShadowMaps);
            lighting.foliageDetail = std::min(lighting.foliageDetail, foliageDetail);
            lighting.drawDistanceScale = std::min(lighting.drawDistanceScale, drawDistance);
            if (!contactShadows) lighting.contactShadowLength = 0.0f;
            if (!contactHardeningShadows) lighting.shadowSourceAngle = 0.0f;
            if (!distantShadows)
            {
                lighting.distantShadows.terrain = lighting.distantShadows.canopy = false;
                lighting.distantShadows.impostorGroundShading = 0.0f;
                lighting.distantShadows.terrainSkyOcclusion = 0.0f;
            }
            // Water keeps its scene reflections without screen-space reflections, traced coarsely.
            if (!reflections) lighting.waterReflectionSteps = std::min(lighting.waterReflectionSteps, WaterReflectionStepsWithoutReflections);
            // No caster's sway reaches this many texels on any level, so every page keeps the rest pose (an infinite
            // value would read as "sway at every level").
            if (!foliageShadowSway) lighting.wind.shadowSwayMinTexels = std::numeric_limits<float>::max();
            if (!terrainAntiTiling) lighting.terrainAntiTiling = false;
        }

        // Caps an effect packet's sample counts and trace resolution. Each type's lanes are as its packer writes them;
        // types without a ceiling are left alone.
        void Apply(BasicPostProcessEffect &effect) const noexcept
        {
            if (!enabled) return;
            switch (effect.type)
            {
            case BasicPostProcessEffectType::PhysicalSky: // atmosphere.x: the Physically Based model
                if (!physicallyBasedSky) effect.atmosphere = glm::vec4(0.0f);
                break;
            case BasicPostProcessEffectType::SSAO: // quality: kernel samples (AdaptSsao)
                effect.quality = std::min(effect.quality, ambientOcclusionSamples);
                break;
            case BasicPostProcessEffectType::SSR: // quality: ray march steps (AdaptSsr)
                effect.quality = std::min(effect.quality, reflectionSteps);
                break;
            case BasicPostProcessEffectType::DDGI: // quality: blended rays per probe (EncodeDdgiPacket)
                effect.quality = std::min(effect.quality, giRays);
                break;
            case BasicPostProcessEffectType::SSGI: // quality: march steps; lane 1.x: rays per pixel (AdaptSsgi)
                effect.quality = std::min(effect.quality, ssgiSteps);
                effect.parameters[1].x = std::min(effect.parameters[1].x, static_cast<float>(ssgiRays));
                break;
            case BasicPostProcessEffectType::VCTGI: // quality: cones; lane 2.z: trace resolution divisor (AdaptVctgi)
                effect.quality = std::min(effect.quality, vctCones);
                effect.parameters[2].z = std::max(effect.parameters[2].z, static_cast<float>(ResolutionDivisor(vctTraceResolution)));
                break;
            case BasicPostProcessEffectType::Bloom: // quality: downsample passes (AdaptBloom)
                effect.quality = std::min(effect.quality, bloomPasses);
                break;
            case BasicPostProcessEffectType::DepthOfField: // quality: DepthOfFieldQuality
                effect.quality = std::min(effect.quality, depthOfFieldQuality);
                break;
            case BasicPostProcessEffectType::MotionBlur: // quality: MotionBlurQuality
                effect.quality = std::min(effect.quality, motionBlurQuality);
                break;
            case BasicPostProcessEffectType::VolumetricCloud:
            {
                // quality: primary steps in bits 0-7, light steps above them (SceneEnvironment).
                const auto primary = std::min(effect.quality & 0xFFu, cloudSteps);
                effect.quality = (effect.quality & ~0xFFu) | primary;
                effect.volumetricResolutionDivisor = std::max(effect.volumetricResolutionDivisor, ResolutionDivisor(cloudResolution));
                break;
            }
            case BasicPostProcessEffectType::VolumetricFog: // PackHeightFogEffect: steps in quality
                effect.quality = std::min(effect.quality, fogSteps);
                effect.volumetricResolutionDivisor = std::max(effect.volumetricResolutionDivisor, ResolutionDivisor(fogResolution));
                break;
            default:
                break;
            }
        }
        // The froxel grid's resolution share this allows (1 without a tier).
        [[nodiscard]] float FogFroxelDetail() const noexcept { return enabled ? fogFroxelDetail : 1.0f; }

        [[nodiscard]] ViewDetail GetViewDetail() const noexcept
        {
            if (!enabled) return {};
            return {meshDetail, drawDistance};
        }

        // Device-wide: renderers sharing a device share their material textures (RhiSceneRenderer).
        [[nodiscard]] TextureResolutionPolicy GetTextureResolution() const noexcept
        {
            return enabled ? TextureResolutionPolicy::FromDetail(textureDetail) : TextureResolutionPolicy{};
        }

        [[nodiscard]] MaterialSampling GetMaterialSampling() const noexcept
        {
            if (!enabled) return {};
            return {.maxAnisotropy = static_cast<float>(anisotropicFiltering)};
        }

        // What the scene simulates (hosts pass it to Scene::SetSimulationDetail each frame).
        [[nodiscard]] SimulationDetail GetSimulationDetail() const noexcept
        {
            return {.particleEmission = enabled ? particleDensity : 1.0f};
        }

        // The distance beyond which decals are not drawn.
        [[nodiscard]] float DecalDistance() const noexcept
        {
            return enabled && decalDistance < MaxDecalDistance ? decalDistance : std::numeric_limits<float>::infinity();
        }

        // Local lights carry their own contact-shadow length; scale it by this (0 or 1).
        [[nodiscard]] bool AllowsContactShadows() const noexcept { return !enabled || contactShadows; }
        // Local lights carry their own traced-shadow flag; clear it unless this allows them.
        [[nodiscard]] bool AllowsTracedShadows() const noexcept { return !enabled || tracedShadows; }
        // A Physically Based sky's atmosphere (BasicPostProcessEffect::atmosphere); clear it unless this allows it.
        [[nodiscard]] bool AllowsPhysicallyBasedSky() const noexcept { return !enabled || physicallyBasedSky; }
        // The share of the output resolution a view with native TAA renders at (step 13 of
        // docs/dev/renderer-parity-plan.md). SDK upscalers keep their own quality modes.
        [[nodiscard]] float RenderScale() const noexcept { return enabled ? std::clamp(renderScale, MinRenderScale, 1.0f) : 1.0f; }

        // Caps a detail grass layer's density and distances; the renderer sanitizes the result.
        void Apply(DetailGrassLayer &layer) const noexcept
        {
            if (!enabled) return;
            layer.density *= grassDensity;
            layer.fullDensityDistance *= grassDistance;
            layer.drawDistance *= grassDistance;
            layer.lod1Distance *= grassDistance;
            layer.lod2Distance *= grassDistance;
        }

        [[nodiscard]] bool Allows(BasicPostProcessEffectType type) const noexcept
        {
            if (!enabled) return true;
            switch (type)
            {
            case BasicPostProcessEffectType::SSAO: return ambientOcclusion;
            case BasicPostProcessEffectType::SSGI:
            case BasicPostProcessEffectType::DDGI:
            case BasicPostProcessEffectType::VCTGI: return globalIllumination;
            case BasicPostProcessEffectType::SSR: return reflections;
            // Fog is the scene's own medium (a Height Fog, Fog Volumes): every tier draws it, at its fog ceilings.
            case BasicPostProcessEffectType::VolumetricCloud: return volumetrics;
            case BasicPostProcessEffectType::Bloom:
            case BasicPostProcessEffectType::LensFlare: return bloom;
            case BasicPostProcessEffectType::DepthOfField: return depthOfField;
            case BasicPostProcessEffectType::MotionBlur: return motionBlur;
            default: return true;
            }
        }

    private:
        // A trace resolution share as a whole divisor of the view, 1 to 4.
        [[nodiscard]] static std::uint32_t ResolutionDivisor(float share) noexcept
        {
            return static_cast<std::uint32_t>(std::clamp(std::lround(1.0f / std::max(share, 0.25f)), 1l, 4l));
        }
    };
}

// The settings table defines IsValid and FromPreset; including it here keeps them available to every user.
#include "PlutoGE/render/GraphicsQualitySettings.h"
