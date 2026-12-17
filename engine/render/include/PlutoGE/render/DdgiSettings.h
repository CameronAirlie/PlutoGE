#pragma once

#include "PlutoGE/render/DdgiProbeGrid.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace PlutoGE::render
{
    // The surface cache (docs/dev/surface-cache-plan.md): cards of the static traceable geometry, lit in texture space.
    // While on, the voxel scene's direct light comes from the cards where they hold a voxel's surface, so walls stop
    // local light and shadows are per texel, not per voxel.
    struct DdgiSurfaceCacheSettings
    {
        bool enabled = false;
        // Objects farther than this from the camera get no cards (world units); 0 keeps every distance the voxel scene
        // reaches.
        float distance = 0.0f;
        // Objects whose box's half diagonal is under this get no cards.
        float minimumRadius = 0.2f;
        bool operator==(const DdgiSurfaceCacheSettings &) const = default;
    };

    // The voxel scene DDGI's rays march (the cascades of the retired voxel cone traced GI, which keep its VCT names).
    struct DdgiVoxelSettings
    {
        int resolution = 64;
        int cascades = 3;
        float volumeSize = 48.0f;
        float updateSpeed = 1.0f;
        bool injectLocalLights = true;
        float localLightBounce = 1.0f;
        float secondaryBounce = 1.0f;
        int commandBudget = 8;
        bool operator==(const DdgiVoxelSettings &) const = default;
    };

    // What DDGI's probe rays trace: the voxel scene (every GPU) or triangles with hardware ray queries (GPUs with
    // ray tracing). Auto uses hardware when the device has it.
    // Saved stacks' View Bias (retired) adds this share of itself to Normal Bias when they load.
    inline constexpr float DdgiLegacyViewBiasShare = 0.5f;

    enum class DdgiRaySource : std::uint8_t { Auto, Voxels, Hardware };

    // DDGI packet lane 2.y (EncodeDdgiPacket) holds the switches as bits: the Reflection Trace's is this one, and its
    // roughness follows in hundredths from DdgiReflectionTraceRoughnessShift up. Quality tiers clear the switch.
    inline constexpr std::uint32_t DdgiReflectionTraceFlag = 1u << 7;
    inline constexpr std::uint32_t DdgiReflectionTraceRoughnessShift = 8;
    inline constexpr std::array<std::string_view, 3> DdgiRaySourceNames{"Auto", "Voxels", "Hardware"};

    // Dynamic diffuse GI (docs/DDGI.md). Biases and the debug radius are in units of probe spacing.
    struct DdgiSettings
    {
        DdgiGridSettings grid;
        float intensity = 1.0f;
        // Share of a probe's history kept per update when the update's change exceeds its ray noise (real changes).
        float hysteresis = 0.97f;
        // Share kept while the change is within the noise of the update's own rays: each update's rays are a new random
        // sample, so these changes are noise and averaging them longer removes shimmer without delaying real changes.
        // Never below `hysteresis`; equal to it turns the distinction off.
        float stableHysteresis = 0.98f;
        // How far lookups move off the surface along its normal (probe spacings), so probes behind it are not seen.
        // Only the normal: an offset towards the camera (the former View Bias) moved the lookup whenever the camera
        // moved, so a surface's indirect light changed with the viewpoint. 0.35 is the former 0.2 plus half the former
        // view offset (0.3), which kept scenes' brightness (DdgiLegacyViewBiasShare).
        float normalBias = 0.35f;
        // How far lookups trust visibility over normalisation (0-1): a lookup whose probes are mostly occluded from it
        // (all of them outside a room smaller than the probe spacing) fades with the share they see once that share
        // drops below this, rather than spreading the occluded probes' light over it. 0 is standard DDGI.
        float leakReduction = 0.3f;
        bool relocation = true;
        // Relocation also moves probes out of surfaces thinner than the ray source places surfaces (a probe layer in a
        // floor, a thin roof). Off, those probes stay inside and inactive: probes moved out sit right against the
        // surface and make its joins with other surfaces leak and flicker, but a floor on a probe layer then loses its
        // nearest probes.
        bool relocateFromThinSurfaces = false;
        bool classification = true;
        // A probe keeps at least this distance from surfaces when relocation is on.
        float minFrontfaceDistance = 0.2f;
        // Hits reflect the volume's own irradiance, bouncing sky light and further bounces through the scene. The
        // voxel scene's single secondary bounce is then redundant and is not gathered.
        bool multipleBounces = true;
        // Maximum luminance one ray's voxel-scene radiance contributes (sky light is never clamped).
        float brightnessClamp = 32.0f;
        // How much of the sky reflection the probes may remove where they see no sky, replacing it with their light
        // (0 leaves environment reflections as the geometry pass wrote them, 1 follows probe visibility fully).
        float reflectionOcclusion = 1.0f;
        // Probes also keep the radiance of the geometry their rays hit, by direction (a third atlas), and reflections
        // that lose the sky take that light instead of the probes' cosine-blurred irradiance: glossy surfaces indoors
        // reflect their surroundings by direction, and no sky leaks back in. Off saves the atlas
        // (DdgiGridSettings::RadianceAtlasBytes).
        bool glossyReflections = true;
        // Reflection Trace (DDGIReflectionTrace.slang): pixels no rougher than `reflectionTraceRoughness` march the voxel
        // scene along their reflection at half resolution, shading the hit from the surface cache where it holds it, and
        // reflect what they meet where the sky is blocked instead of the probes' 23-degree radiance lobe. Needs the
        // voxel ray source (with hardware rays use Ray Traced Reflections). Needs Reflection Occlusion above zero.
        bool reflectionTrace = false;
        float reflectionTraceRoughness = 0.5f;
        // Fallback probes: probes on a sparse lattice, every this many cells per axis (in absolute cell coordinates, so
        // the lattice does not move with the camera), stay active where nothing is near enough to classify them active.
        // Lookups that no cascade covers (an object in open air, far from every surface) then read the lattice rather
        // than falling back to the geometry pass's unoccluded ambient. 0 turns them off. Costs about 1 / stride^3 of
        // the otherwise inactive probes' full ray budget.
        int fallbackProbeStride = 4;
        // Transparent surfaces (glass, translucent materials) read the volume's irradiance in their own shader, as
        // opaque surfaces receive it in screen space. Off, they keep the sky, capture or ambient-volume light.
        bool transparentSurfaces = true;
        // 2 gathers the probes for one pixel in four and interpolates them (depth- and normal-aware) at full
        // resolution; 1 gathers every pixel. Probe light is low frequency, and the gather was most of the apply's cost.
        int applyResolutionDivisor = 2;
        // PLUTO_DDGI_VIEW_* (DdgiConfig.h).
        int debugView = 0;
        float probeRadius = 0.15f;
        DdgiRaySource raySource = DdgiRaySource::Auto;
        DdgiVoxelSettings voxels;
        DdgiSurfaceCacheSettings surfaceCache;

        [[nodiscard]] DdgiSettings Sanitized() const;
        bool operator==(const DdgiSettings &) const = default;
    };

    enum class DdgiQuality : std::uint8_t { Low, Medium, High, Ultra };
    inline constexpr std::array<std::string_view, 4> DdgiQualityNames{"Low", "Medium", "High", "Ultra"};

    // Probe density, ray count, update rate and voxel detail for a quality level; everything else keeps `base`.
    [[nodiscard]] DdgiSettings ApplyDdgiQuality(DdgiSettings base, DdgiQuality quality);
    // True when the quality-controlled values of `settings` are exactly those of `quality`.
    [[nodiscard]] bool MatchesDdgiQuality(const DdgiSettings &settings, DdgiQuality quality);
    // True for debug views that replace the image rather than drawing over it (every view but None and Probes).
    [[nodiscard]] bool DdgiViewReplacesImage(int debugView);
}
