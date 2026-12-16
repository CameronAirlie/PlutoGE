#include "PlutoGE/render/DdgiSettings.h"
#include "PlutoGE/render/DdgiPacket.h"
#include "PlutoGE/render/DdgiConfig.h"

#include <algorithm>
#include <cmath>

namespace PlutoGE::render
{
    namespace
    {
        struct QualityLevel
        {
            glm::ivec3 counts;
            float spacing;
            std::uint32_t rays, probesPerFrame;
            int voxelResolution, voxelCascades;
        };
        // Each level roughly doubles the per-frame ray budget of the one before. All use four probe cascades (a
        // ~48-unit finest grid reaching ~1,250 units at the fourth, so the volume's fading edge lies far enough out for
        // aerial perspective to soften it) refreshing the finest every seven to nine frames, and three voxel cascades.
        constexpr std::array<QualityLevel, 4> QualityLevels{{
            {{16, 8, 16}, 3.0f, 64, 768, 64, 3},
            {{24, 12, 24}, 2.0f, 96, 1728, 64, 3},
            {{32, 16, 32}, 1.5f, 128, 3072, 128, 3},
            {{32, 16, 32}, 1.5f, 192, 4096, 128, 3},
        }};
        constexpr int QualityCascades = 4;

        float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

        // The settings' switches, packed into lane 2.y as bits (small integers stay exact in a float).
        enum DdgiPacketFlag : std::uint32_t
        {
            RelocationFlag = 1u << 0,
            ClassificationFlag = 1u << 1,
            MultipleBouncesFlag = 1u << 2,
            RelocateFromThinSurfacesFlag = 1u << 3,
            GlossyReflectionsFlag = 1u << 4,
            TransparentSurfacesFlag = 1u << 5,
            SurfaceCacheFlag = 1u << 6,
            ReflectionTraceFlag = DdgiReflectionTraceFlag,
        };
        // The reflection trace's roughness, in hundredths, above the flags (DdgiReflectionTraceRoughnessShift).

        float PackFlags(const DdgiSettings &settings)
        {
            std::uint32_t flags = 0;
            flags |= settings.relocation ? RelocationFlag : 0u;
            flags |= settings.classification ? ClassificationFlag : 0u;
            flags |= settings.multipleBounces ? MultipleBouncesFlag : 0u;
            flags |= settings.relocateFromThinSurfaces ? RelocateFromThinSurfacesFlag : 0u;
            flags |= settings.glossyReflections ? GlossyReflectionsFlag : 0u;
            flags |= settings.transparentSurfaces ? TransparentSurfacesFlag : 0u;
            flags |= settings.surfaceCache.enabled ? SurfaceCacheFlag : 0u;
            flags |= settings.reflectionTrace ? ReflectionTraceFlag : 0u;
            flags |= static_cast<std::uint32_t>(std::lround(settings.reflectionTraceRoughness * 100.0f))
                     << DdgiReflectionTraceRoughnessShift;
            return static_cast<float>(flags);
        }
    }

    DdgiSettings DdgiSettings::Sanitized() const
    {
        DdgiSettings result = *this;
        result.grid = grid.Sanitized();
        result.intensity = std::clamp(Finite(intensity, 1.0f), 0.0f, 8.0f);
        result.hysteresis = std::clamp(Finite(hysteresis, 0.97f), 0.0f, 0.99f);
        result.stableHysteresis = std::clamp(Finite(stableHysteresis, 0.98f), result.hysteresis, 0.99f);
        result.normalBias = std::clamp(Finite(normalBias, 0.2f), 0.0f, 1.0f);
        result.leakReduction = std::clamp(Finite(leakReduction, 0.3f), 0.0f, 1.0f);
        result.viewBias = std::clamp(Finite(viewBias, 0.3f), 0.0f, 1.0f);
        result.minFrontfaceDistance = std::clamp(Finite(minFrontfaceDistance, 0.2f), 0.0f, 0.45f);
        result.brightnessClamp = std::clamp(Finite(brightnessClamp, 32.0f), 0.1f, 10000.0f);
        result.reflectionOcclusion = std::clamp(Finite(reflectionOcclusion, 1.0f), 0.0f, 1.0f);
        // Hundredths: the packet carries it so (DdgiReflectionTraceRoughnessShift).
        result.reflectionTraceRoughness =
            std::round(std::clamp(Finite(reflectionTraceRoughness, 0.5f), 0.05f, 1.0f) * 100.0f) / 100.0f;
        result.applyResolutionDivisor = applyResolutionDivisor >= 2 ? 2 : 1;
        result.fallbackProbeStride = std::clamp(fallbackProbeStride, 0, 16);
        result.surfaceCache.distance = std::clamp(Finite(surfaceCache.distance, 0.0f), 0.0f, 100000.0f);
        result.surfaceCache.minimumRadius = std::clamp(Finite(surfaceCache.minimumRadius, 0.2f), 0.0f, 100.0f);
        result.debugView = std::clamp(debugView, PLUTO_DDGI_VIEW_NONE, PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE);
        result.probeRadius = std::clamp(Finite(probeRadius, 0.15f), 0.02f, 0.45f);
        result.voxels.resolution = voxels.resolution > 64 ? 128 : 64;
        result.voxels.cascades = std::clamp(voxels.cascades, 1, 3);
        result.voxels.volumeSize = std::clamp(Finite(voxels.volumeSize, 48.0f), 4.0f, 512.0f);
        result.voxels.updateSpeed = std::clamp(Finite(voxels.updateSpeed, 1.0f), 0.125f, 16.0f);
        result.voxels.localLightBounce = std::clamp(Finite(voxels.localLightBounce, 1.0f), 0.0f, 16.0f);
        result.voxels.secondaryBounce = std::clamp(Finite(voxels.secondaryBounce, 1.0f), 0.0f, 1.0f);
        result.voxels.commandBudget = std::clamp(voxels.commandBudget, 1, 256);
        return result;
    }

    DdgiSettings ApplyDdgiQuality(DdgiSettings base, DdgiQuality quality)
    {
        const auto &level = QualityLevels[static_cast<std::size_t>(quality)];
        base.grid.counts = level.counts;
        base.grid.spacing = level.spacing;
        base.grid.blendedRays = level.rays;
        base.grid.probesPerFrame = level.probesPerFrame;
        base.grid.cascades = QualityCascades;
        base.voxels.resolution = level.voxelResolution;
        base.voxels.cascades = level.voxelCascades;
        return base;
    }

    bool MatchesDdgiQuality(const DdgiSettings &settings, DdgiQuality quality)
    {
        return ApplyDdgiQuality(settings, quality) == settings;
    }

    bool DdgiViewReplacesImage(int debugView)
    {
        return debugView != PLUTO_DDGI_VIEW_NONE && debugView != PLUTO_DDGI_VIEW_PROBES;
    }

    // Lanes: 0 = probe counts, spacing; 1 = intensity, hysteresis, normal bias, view bias; 2 = probes per frame,
    // flags (DdgiPacketFlag), fallback probe stride, debug view; 3 = voxel resolution, cascades, volume size, update speed; 4 = inject
    // local lights, local light bounce, secondary bounce, voxelization command budget; 5.xy = debug probe radius,
    // brightness clamp (5.zw carry the camera's clip planes); 6.x = minimum frontface distance, 6.y = surface cache
    // distance, 6.z = probe cascades, 6.w = reflection occlusion, 7.x = surface cache minimum radius, 7.y = stable hysteresis, 7.z = leak reduction, 7.w = ray source.
    // Quality is the number of blended rays per probe. 5.x's sign carries the apply resolution: negative for a
    // per-pixel apply (applyResolutionDivisor 1).
    BasicPostProcessEffect EncodeDdgiPacket(const DdgiSettings &input, const void *historyOwner)
    {
        const auto settings = input.Sanitized();
        BasicPostProcessEffect packet{BasicPostProcessEffectType::DDGI};
        packet.historyOwner = historyOwner;
        packet.quality = settings.grid.blendedRays;
        packet.parameters[0] = {glm::vec3(settings.grid.counts), settings.grid.spacing};
        packet.parameters[1] = {settings.intensity, settings.hysteresis, settings.normalBias, settings.viewBias};
        packet.parameters[2] = {static_cast<float>(settings.grid.probesPerFrame), PackFlags(settings),
                                static_cast<float>(settings.fallbackProbeStride), static_cast<float>(settings.debugView)};
        packet.parameters[3] = {static_cast<float>(settings.voxels.resolution), static_cast<float>(settings.voxels.cascades),
                                settings.voxels.volumeSize, settings.voxels.updateSpeed};
        packet.parameters[4] = {settings.voxels.injectLocalLights ? 1.0f : 0.0f, settings.voxels.localLightBounce,
                                settings.voxels.secondaryBounce, static_cast<float>(settings.voxels.commandBudget)};
        packet.parameters[5].x = settings.applyResolutionDivisor >= 2 ? settings.probeRadius : -settings.probeRadius;
        packet.parameters[5].y = settings.brightnessClamp;
        packet.parameters[6].x = settings.minFrontfaceDistance;
        packet.parameters[6].y = settings.surfaceCache.distance;
        packet.parameters[7].x = settings.surfaceCache.minimumRadius;
        packet.parameters[6].z = static_cast<float>(settings.grid.cascades);
        packet.parameters[6].w = settings.reflectionOcclusion;
        packet.parameters[7].y = settings.stableHysteresis;
        packet.parameters[7].z = settings.leakReduction;
        packet.parameters[7].w = static_cast<float>(settings.raySource);
        return packet;
    }

    DdgiSettings DecodeDdgiPacket(const BasicPostProcessEffect &packet)
    {
        const auto &lanes = packet.parameters;
        DdgiSettings settings;
        settings.grid.counts = glm::ivec3(glm::round(glm::vec3(lanes[0])));
        settings.grid.spacing = lanes[0].w;
        settings.grid.blendedRays = packet.quality;
        settings.grid.probesPerFrame = static_cast<std::uint32_t>(std::max(lanes[2].x, 0.0f));
        settings.intensity = lanes[1].x;
        settings.hysteresis = lanes[1].y;
        settings.normalBias = lanes[1].z;
        settings.viewBias = lanes[1].w;
        const auto flags = static_cast<std::uint32_t>(std::max(std::lround(lanes[2].y), 0L));
        settings.relocation = (flags & RelocationFlag) != 0;
        settings.classification = (flags & ClassificationFlag) != 0;
        settings.multipleBounces = (flags & MultipleBouncesFlag) != 0;
        settings.relocateFromThinSurfaces = (flags & RelocateFromThinSurfacesFlag) != 0;
        settings.glossyReflections = (flags & GlossyReflectionsFlag) != 0;
        settings.transparentSurfaces = (flags & TransparentSurfacesFlag) != 0;
        settings.surfaceCache.enabled = (flags & SurfaceCacheFlag) != 0;
        settings.reflectionTrace = (flags & ReflectionTraceFlag) != 0;
        settings.reflectionTraceRoughness =
            static_cast<float>((flags >> DdgiReflectionTraceRoughnessShift) & 0x7Fu) / 100.0f;
        settings.surfaceCache.distance = lanes[6].y;
        settings.surfaceCache.minimumRadius = lanes[7].x;
        settings.fallbackProbeStride = static_cast<int>(std::lround(lanes[2].z));
        settings.debugView = static_cast<int>(std::lround(lanes[2].w));
        settings.voxels.resolution = static_cast<int>(std::lround(lanes[3].x));
        settings.voxels.cascades = static_cast<int>(std::lround(lanes[3].y));
        settings.voxels.volumeSize = lanes[3].z;
        settings.voxels.updateSpeed = lanes[3].w;
        settings.voxels.injectLocalLights = lanes[4].x > 0.5f;
        settings.voxels.localLightBounce = lanes[4].y;
        settings.voxels.secondaryBounce = lanes[4].z;
        settings.voxels.commandBudget = static_cast<int>(std::lround(lanes[4].w));
        settings.probeRadius = std::abs(lanes[5].x);
        settings.applyResolutionDivisor = lanes[5].x < 0.0f ? 1 : 2;
        settings.brightnessClamp = lanes[5].y;
        settings.minFrontfaceDistance = lanes[6].x;
        settings.grid.cascades = static_cast<int>(std::lround(lanes[6].z));
        settings.reflectionOcclusion = lanes[6].w;
        settings.stableHysteresis = lanes[7].y;
        settings.leakReduction = lanes[7].z;
        settings.raySource = static_cast<DdgiRaySource>(std::clamp(static_cast<int>(std::lround(lanes[7].w)), 0, 2));
        return settings.Sanitized();
    }
}
