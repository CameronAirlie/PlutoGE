#pragma once

namespace PlutoGE::render
{
    // Whether a frame adds reflection captures' reflections in screen space (DeferredSurfaceLighting), and with that
    // which of its lightmapped surfaces leave them out of the geometry pass. Pure, so the decision can be tested and
    // changed apart from the pass.
    //
    // The win is occupancy, not arithmetic: on GCN a lightmapped surface's shader sits above 128 VGPRs (one wave per
    // SIMD) with captures in it. Two paths set that peak together, the capture blend and the in-shader directional
    // filter that shadow terminators fall back to; with either alone the shader stays above 128. So by default captures
    // defer only in frames whose directional shadow needs no such filter on static surfaces (an exact shadow mask, or
    // no realtime directional shadow), where both paths leave together (docs/dev/rendering-performance.md).
    struct DeferredCapturePolicy
    {
        struct Frame
        {
            bool deviceSupported = false;       // the pass initialised (Vulkan, shaders present)
            bool specialised = false;           // pipelines take specialisation constants
            bool diagnosticOutput = false;      // a debug view or diagnostic layout needs the forward path's outputs
            bool captures = false;              // a reflection capture is active this frame
            bool lightmapSkyVisibility = false; // lightmaps hold sky visibility: lightmapped surfaces need no volumes
            bool exactDirectionalShadow = false; // static surfaces need no in-shader directional shadow filter
            bool surfaceTargets = false;        // the geometry layout already writes normal, material and albedo
        };

        // Off restores forward capture reflections everywhere (for comparisons).
        bool enabled = true;
        // Defer captures only where the shadow filter leaves the surface shader too (see above). Off defers them
        // wherever else they can, which is correct but, on GCN, gains nothing for the pass it adds.
        bool requireExactDirectionalShadow = true;
        // Whether the geometry pass may add the normal, material and albedo targets just for this pass. Without it the
        // pass runs only when other effects already need them (SSAO, SSR, SSGI, decals, deferred local lights).
        bool addSurfaceTargets = true;

        [[nodiscard]] bool Active(const Frame &frame) const noexcept
        {
            return enabled && frame.deviceSupported && frame.specialised && !frame.diagnosticOutput && frame.captures &&
                   frame.lightmapSkyVisibility && (frame.exactDirectionalShadow || !requireExactDirectionalShadow) &&
                   (frame.surfaceTargets || addSurfaceTargets);
        }
    };
}
