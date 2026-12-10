// The rays stochastic reflections trace (SSRStochastic.slang), shared by both trace sources: the screen-space march
// (SSRStochastic.slang traceMain) and hardware ray queries (RayTracedReflections.slang). Both sample the same GGX
// visible-normal ray for a trace pixel, so the reuse, temporal and composite stages treat their rays alike.
//
// Includers declare `pass` (PostProcessParameterBlock, SSRStochastic.slang's lanes) and include SSRCommon.slang and
// ScreenSpaceGuideCommon.slang first.
//
// Ray texel (rgba16f): octahedral view-space direction, travel, 1; zero where the pixel has no ray. Travel is the hit
// distance along the ray (view-space units), MissTravel where the ray met nothing it can show (the environment
// reflection stands), and SkyTravel where it left the scene for the open sky, whose radiance the source wrote to its
// radiance texel (hardware rays only).
#ifndef PLUTO_SSR_STOCHASTIC_RAYS
#define PLUTO_SSR_STOCHASTIC_RAYS

static const float MissTravel = -1.0;
static const float SkyTravel = -2.0;

int2 traceSize() { return int2(pass.parameters[5].xy); }
int2 fullSize() { return int2(round(1.0 / pass.inverseResolution)); }

// The receiver a trace pixel describes, in view space.
struct Receiver
{
    float3 position, normal, view;
    float roughness, ndotv;
    // Below the roughness cutoff, in front of the camera and with a ray interval to march.
    bool traced;
};

float reflectionRoughnessFade(float roughness)
{
    const float maxRoughness = pass.parameters[2].x > 0.0 ? min(pass.parameters[2].x, 1.0) : 1.0;
    return (1.0 - roughness) *
        (maxRoughness < 1.0 ? 1.0 - smoothstep(maxRoughness - 0.15, maxRoughness, roughness) : 1.0);
}

Receiver loadReceiver(Sampler2D guideSource, int2 pixel)
{
    const GuideSurface surface = decodeGuide(guideSource.Load(int3(pixel, 0)));
    Receiver receiver;
    receiver.roughness = clamp(surface.roughness, 0.04, 1.0);
    receiver.position = viewPositionFromLinearDepth(guideRepresentativeUv(pixel, traceSize(), fullSize()),
                                                    surface.depth, pass);
    receiver.normal = normalize(mul((float3x3)pass.view, surface.normal));
    receiver.view = -normalize(receiver.position);
    receiver.ndotv = dot(receiver.normal, receiver.view);
    const float start = max(pass.parameters[0].w, 0.001);
    receiver.traced = surface.depth > 0.0 && pass.parameters[0].x > 0.0 && pass.parameters[0].y > start &&
                      reflectionRoughnessFade(receiver.roughness) > 0.0 && receiver.ndotv > 0.0;
    return receiver;
}

// The share of GGX's long tail that is never sampled. With one ray per pixel, the rare far-off-lobe directions
// flip between hit and miss from frame to frame and dominate the residual noise; trimming them (as Frostbite's
// stochastic SSR does) slightly narrows rough reflections. The constant pdf factor cancels in reuseMain's ratio.
static const float LobeTailTrim = 0.1;

// Per-pixel, per-frame sample of the visible-normal distribution (R2 sequence over frames).
float2 lobeSample(int2 pixel)
{
    const float2 rotation = reflectionSampleRotation(float2(pixel));
    const float2 u = frac(rotation + pass.parameters[5].z * float2(0.754877666, 0.569840291));
    return float2(u.x * (1.0 - LobeTailTrim), u.y);
}

// The view-space ray `receiver` traces this frame, false below its horizon (no sample, as the reference path
// discards it).
bool sampleReflectionRay(Receiver receiver, int2 pixel, out float3 ray)
{
    const float alpha = receiver.roughness * receiver.roughness;
    const ReflectionLobe lobe = makeReflectionLobe(receiver.normal, receiver.view, receiver.ndotv, alpha);
    const float2 u = lobeSample(pixel);
    ray = reflect(-receiver.view, lobe.halfVector(u.x, 6.283185307 * u.y));
    return dot(receiver.normal, ray) > 0.0;
}

#endif
