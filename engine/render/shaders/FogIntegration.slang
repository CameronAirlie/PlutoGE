#ifndef PLUTO_FOG_INTEGRATION
#define PLUTO_FOG_INTEGRATION

// Density is extinction per world unit at heightOffset; sunlight and ambient use the same
// integral so the analytical tail cannot introduce a second fog layer.
float heightFogOpticalDepth(float density, float falloff, float heightOffset,
                           float startHeight, float directionY, float distance)
{
    if (density <= 0.0 || distance <= 0.0) return 0.0;
    falloff = max(falloff, 0.0);
    float span = abs(falloff * directionY * distance);
    float average = span < 0.001 ? 1.0 - span * 0.5 + span * span / 6.0
                                : (1.0 - exp(-span)) / span;
    float denseHeight = min(startHeight, startHeight + directionY * distance);
    float logDepth = log(density) + log(distance) + log(average) -
                     falloff * (denseHeight - heightOffset);
    return exp(clamp(logDepth, -80.0, 80.0));
}

float infiniteHeightFogOpticalDepth(float density, float falloff, float heightOffset,
                                   float startHeight, float directionY)
{
    if (density <= 0.0) return 0.0;
    float slope = max(falloff, 0.0) * directionY;
    // A horizontal or descending ray through a nonzero exponential medium
    // has infinite optical depth. Upward rays have a finite closed-form limit.
    if (slope <= 0.0) return 80.0;
    return exp(clamp(log(density) - falloff * (startHeight - heightOffset) -
                     log(slope), -80.0, 80.0));
}

// Direct light reaching a point inside the height fog. The medium above the
// point attenuates the light first, so a dense layer darkens toward its base
// instead of glowing uniformly. Light from below the horizon is extinguished.
float heightFogSunTransmittance(float density, float falloff, float heightOffset,
                                float height, float lightDirectionY)
{
    return exp(-infiniteHeightFogOpticalDepth(density, falloff, heightOffset, height, lightDirectionY));
}

// Distance along a ray at which its accumulated optical depth reaches
// opticalDepth. Callers keep opticalDepth below the ray's total depth.
float heightFogDistanceAtOpticalDepth(float density, float falloff, float heightOffset,
                                      float startHeight, float directionY, float opticalDepth)
{
    if (density <= 0.0 || opticalDepth <= 0.0) return 0.0;
    falloff = max(falloff, 0.0);
    float slope = falloff * directionY;
    // In log space and unclamped: a ray starting hundreds of e-foldings above the layer must still find it far below,
    // not where a clamped start density would put it.
    float logStartDensity = log(density) - falloff * (startHeight - heightOffset);
    // Distance in a homogeneous medium with the start density, and |slope| times it.
    float logHomogeneous = log(opticalDepth) - logStartDensity;
    float logSpan = log(max(abs(slope), 1e-30)) + logHomogeneous;
    if (logSpan < -6.9) return exp(min(logHomogeneous, 80.0));
    // depth(s) = startDensity * (1 - exp(-slope * s)) / slope, inverted for s.
    if (slope < 0.0)
        return (logSpan > 30.0 ? logSpan : log(1.0 + exp(logSpan))) / -slope;
    return -log(max(1.0 - exp(min(logSpan, 0.0)), 0.000001)) / slope;
}

// Analytic segments are lit at one representative point: the distance before
// which half of the segment's single scattering, 1 - T, is accumulated.
float heightFogScatteringMidpoint(float density, float falloff, float heightOffset,
                                  float startHeight, float directionY, float segmentDepth, float segmentLength)
{
    float halfDepth = -log(0.5 + 0.5 * exp(-segmentDepth));
    return min(heightFogDistanceAtOpticalDepth(density, falloff, heightOffset, startHeight, directionY, halfDepth),
               segmentLength);
}

float fogShadowWeight(float distance, float detailDistance)
{
    // Fade to the distant lighting model over the final fifth of coverage.
    return 1.0 - smoothstep(detailDistance * 0.8, detailDistance, distance);
}
// The horizon haze (docs/FOG.md): a layer of air over the whole world, apart from the height fog. Its extinction at
// and below the base height is 3 * strength / distance, so at strength 1 it hides 95% of what lies Haze Distance away
// there, and above the base it divides by e every Haze Height metres. The haze therefore lies over the lowlands and
// thins toward the clouds: a camera within it sees a band at the horizon, and one above it sees a layer below.
// `haze` is VolumetricFog lane 3 (y strength, z height in metres, w distance in metres) and `baseHeight` the fog's base
// (lane 1.y). HeightFog.h HazeExtinction mirrors the extinction.
float hazeExtinction(float4 haze) { return haze.y > 0.0 ? 3.0 * haze.y / max(haze.w, 1.0) : 0.0; }

// The haze's optical depth along a ray from `startHeight` rising `directionY` per metre: over `distance` metres, or
// without end when `infinite` (the sky, where a level or falling ray never leaves it).
float hazeOpticalDepth(float4 haze, float baseHeight, float startHeight, float directionY, float distance,
                       bool infinite)
{
    const float extinction = hazeExtinction(haze);
    if (extinction <= 0.0 || (!infinite && distance <= 0.0)) return 0.0;
    const float falloff = 1.0 / max(haze.z, 1.0);
    if (infinite)
    {
        if (directionY <= 0.0) return 80.0;
        const float belowLength = max(baseHeight - startHeight, 0.0) / directionY;
        return min(extinction * belowLength + infiniteHeightFogOpticalDepth(extinction, falloff, baseHeight,
                                                                            max(startHeight, baseHeight), directionY),
                   80.0);
    }
    // The part of the ray below the base, where the haze is even: until a rising ray crosses the base, or from where a
    // falling one does. The rest is the exponential layer above it.
    float belowStart = 0.0, belowEnd = 0.0;
    if (abs(directionY) < 1e-6)
        belowEnd = startHeight < baseHeight ? distance : 0.0;
    else
    {
        const float crossing = clamp((baseHeight - startHeight) / directionY, 0.0, distance);
        if (directionY > 0.0)
            belowEnd = crossing;
        else
        {
            belowStart = crossing;
            belowEnd = distance;
        }
    }
    const float belowLength = belowEnd - belowStart;
    const float aboveStart = directionY > 0.0 ? belowEnd : 0.0;
    return min(extinction * belowLength + heightFogOpticalDepth(extinction, falloff, baseHeight,
                                                                startHeight + directionY * aboveStart, directionY,
                                                                distance - belowLength),
               80.0);
}
#endif
