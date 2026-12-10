// Requires PhysicalSkyEnvironment.slang, FogIntegration.slang and the frame's
// sky parameters. Shared by opaque-scene fog, camera-to-glass fog and particle
// fog so all three light the same medium identically.
#include "CloudOcclusion.slang"

// Mean incident sky radiance (isotropic ambient scattering), not surface
// cosine irradiance. Cached in the sky lighting atlas where the includer binds it.
float3 fogEnvironmentLighting(float fallbackAmbient)
{
    if (physicalSkySettings.x <= 0.5) return max(fallbackAmbient, 0.0);
    return max(samplePhysicalSkyMeanRadiance() * physicalSkySettings.z, 0.0);
}

// Height-fog coefficients as packed in VolumetricFog lanes 0.w, 1.x and 1.y.
struct FogMedium
{
    float density;
    float falloff;
    float heightOffset;
};

FogMedium makeFogMedium(float density, float falloff, float heightOffset)
{
    FogMedium medium;
    medium.density = density;
    medium.falloff = falloff;
    medium.heightOffset = heightOffset;
    return medium;
}

// Unoccluded fog lighting per unit opacity. ambientAlbedo scales incident sky
// radiance (environment); sunRadiance already includes the phase function.
struct FogLighting
{
    float3 ambientAlbedo;
    float3 environment;
    float3 sunRadiance;
};

// The light arriving at one fog point, before any medium's albedo or phase: the sky radiance (clouds replace part
// of it with their own base radiance) and the share of the sun that reaches the point (dimmed by clouds and by the
// height fog above it). Every medium at the point (the height fog, fog volumes) shares it.
struct FogIncident
{
    float3 sky;
    float sun;
};

FogIncident fogIncident(float3 environment, FogMedium medium, CloudOcclusionParameters clouds, float3 position,
                        float3 sunDirection, float shadowVisibility)
{
    const CloudLighting cloud = evaluateCloudLighting(clouds, position, sunDirection);
    FogIncident incident;
    incident.sky = environment * cloud.sky + cloud.overcast * (1.0 - cloud.sky);
    incident.sun = shadowVisibility * cloud.sun *
        heightFogSunTransmittance(medium.density, medium.falloff, medium.heightOffset, position.y, sunDirection.y);
    return incident;
}

// Radiance scattered toward the viewer per unit opacity at one fog point.
float3 fogPointRadiance(FogLighting lighting, FogMedium medium, CloudOcclusionParameters clouds,
                        float3 position, float3 sunDirection, float shadowVisibility)
{
    const FogIncident incident = fogIncident(lighting.environment, medium, clouds, position, sunDirection,
                                             shadowVisibility);
    return lighting.ambientAlbedo * incident.sky + lighting.sunRadiance * incident.sun;
}

// Extinction per metre of the height fog at a world height.
float heightFogDensityAt(FogMedium medium, float height)
{
    if (medium.density <= 0.0) return 0.0;
    return medium.density * exp(clamp(-max(medium.falloff, 0.0) * (height - medium.heightOffset), -80.0, 80.0));
}

// The haze (hazeOpticalDepth) lies all along the ray, so it is split at the fog's scattering distance: haze nearer
// than the fog veils it and haze beyond lies behind it. Nearby ground fog therefore stays in front of distant aerial
// perspective, while a distant fog layer recedes into the haze like the scene behind it. fog holds in-scattered
// radiance and transmittance; fogDistance is its opacity-weighted distance. The ray starts at `cameraHeight` and ends
// `distance` away, or never when `sky`. haze holds VolumetricFog lane 3 and `baseHeight` the fog's base. The fog's
// Color (lane 0.rgb) tints the haze's light as it does the height fog's. Max Opacity does not limit the haze: at full
// strength it must hide the height fog's hard edge at the horizon, which a capped haze would let through.
//
// `nearShare` is the share of the haze's light that reaches it within `nearDistance` of the camera (VolumetricFog.slang
// fogHazeSkyShare: dark in a hall, whose walls hide the sky the horizon's light comes from); beyond it the haze keeps
// the horizon's light. The two are weighted by the haze opacity each part of the ray holds.
float4 composeHorizonHazeNear(float4 fog, float fogDistance, float cameraHeight, float baseHeight, float directionY,
                              float distance, bool sky, float4 haze, float3 hazeLighting, float3 tint,
                              float nearDistance, float nearShare)
{
    hazeLighting *= max(tint, 0.0);
    const float total = exp(-hazeOpticalDepth(haze, baseHeight, cameraHeight, directionY, distance, sky));
    if (nearShare < 0.999 && total < 1.0)
    {
        // The near part spans a march, short beside the haze's Height, so its density is taken at its midpoint.
        const float nearLength = sky ? nearDistance : min(nearDistance, distance);
        const float midpointHeight = cameraHeight + directionY * 0.5 * nearLength;
        const float nearDepth = hazeExtinction(haze) * nearLength *
                                exp(-max(midpointHeight - baseHeight, 0.0) / max(haze.z, 1.0));
        hazeLighting *= lerp(1.0, saturate(nearShare), saturate((1.0 - exp(-nearDepth)) / (1.0 - total)));
    }
    const float front = max(exp(-hazeOpticalDepth(haze, baseHeight, cameraHeight, directionY,
                                                  sky ? fogDistance : min(fogDistance, distance), false)),
                            total);
    const float behind = total / max(front, 0.000001);
    const float3 radiance = (1.0 - front) * hazeLighting +
                            front * (fog.rgb + fog.a * (1.0 - behind) * hazeLighting);
    return float4(radiance, front * fog.a * behind);
}

float4 composeHorizonHaze(float4 fog, float fogDistance, float cameraHeight, float baseHeight, float directionY,
                          float distance, bool sky, float4 haze, float3 hazeLighting, float3 tint)
{
    return composeHorizonHazeNear(fog, fogDistance, cameraHeight, baseHeight, directionY, distance, sky, haze,
                                  hazeLighting, tint, 0.0, 1.0);
}

// The haze is a distant, coarse medium, so callers pass one cloud state for its light (hazeCloudLighting): the deck
// at the camera for the sky it sees, and the cloud shadows toward the view for its sun. Its sky comes from the horizon
// ring the sky lighting atlas caches (samplePhysicalSkyHorizon), not the sky model per pixel.
float3 horizonHazeLighting(float3 rayDirection, float ambient, float3 sunlight, CloudLighting cloud)
{
    if (physicalSkySettings.x > 0.5)
    {
        // The actual sky at this azimuth, without the sun disc, which must not turn the haze band into a second sun.
        // Follow sky exposure.
        // At the horizon the haze is the sky's own horizon: that radiance is already the air's in-scattering toward
        // it, sun glow included, so a camera above the layer sees the hazed land meet the sky without a seam.
        const float3 skyHorizon = samplePhysicalSkyHorizon(rayDirection) * cloud.sky;
        // Looking down, the haze is seen over the ground, lit from above by the sun and the blue sky.
        const float3 diffuseSun = samplePhysicalSkySunRadiance() * 0.02 * cloud.sun;
        const float3 distantAir = skyHorizon + diffuseSun * float3(0.25, 0.5, 1.0);
        const float below = smoothstep(0.0, 0.2, max(-rayDirection.y, 0.0));
        // Cloud-base radiance is already scene radiance; only sky light follows sky exposure.
        return lerp(skyHorizon, distantAir, below) * max(physicalSkySettings.y, 0.0) +
               cloud.overcast * (1.0 - cloud.sky);
    }
    const float3 skyLight = float3(0.65, 0.8, 1.0) * max(ambient, 0.0) * cloud.sky + cloud.overcast * (1.0 - cloud.sky);
    return skyLight + float3(0.65, 0.8, 1.0) * max(sunlight, 0.0) * cloud.sun / (4.0 * PI);
}

// The clouds' effect on the haze's light: the deck at the camera (cameraCloudLighting) for its sky, and the share of
// the haze's base around the camera in sunlight (cloudSunAround) for its sun. `cameraPosition` must be the position
// the renderer evaluated the deck at.
CloudLighting hazeCloudLighting(CloudOcclusionParameters clouds, float3 cameraPosition, float baseHeight)
{
    CloudLighting cloud = cameraCloudLighting(clouds, cameraPosition);
    if (cloudLightingActive(clouds))
        cloud.sun = cloudSunAround(clouds, cameraPosition, baseHeight, clouds.cameraLighting.x);
    return cloud;
}
