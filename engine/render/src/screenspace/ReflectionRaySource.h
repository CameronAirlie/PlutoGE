#pragma once

#include "ScreenSpacePass.h"

namespace PlutoGE::render
{
    // Where stochastic screen-space reflections get their rays (ScreenSpaceReflections::Record). Without a source they
    // march the depth buffer; a source traces the same rays another way (RayTracedReflections: hardware ray queries)
    // and also writes the radiance each ray met, so hits the screen does not show still reflect.
    struct ReflectionRayTrace
    {
        // The stochastic stages' parameter block (SSRStochastic.slang's lanes 0..6), for the source to extend.
        BasicPostProcessParameters parameters;
        // The half-resolution surface guide the rays leave from (ScreenSpaceGuide).
        rhi::TextureHandle guide;
        // Storage images at the guide's size: SSRStochasticRays.slang's ray encoding, and the radiance per ray.
        rhi::TextureHandle rays, radiance;
        std::uint32_t width = 0, height = 0;
    };

    class IReflectionRaySource
    {
    public:
        virtual ~IReflectionRaySource() = default;
        // Records the trace outside rendering, writing every texel of `trace.rays` and `trace.radiance`. False when it
        // cannot run, before recording anything (the caller then marches the screen).
        virtual bool Trace(rhi::ICommandContext &commands, const ScreenSpaceView &view, const ReflectionRayTrace &trace) = 0;
    };
}
