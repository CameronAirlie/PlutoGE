#include "Fullscreen.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "AtmosphereCommon.slang"
// The Physically Based atmosphere's look-up tables (AtmosphereConfig.h), one fragment entry each, drawn by
// AtmosphereLuts.h. The block's lanes are the sky's (PhysicalSkyLayout.h); the aerial perspective also reads its
// camera (view, projection, flipY, cameraPosition).

[[vk::binding(0, 0)]]
cbuffer Parameters : register(b0, space0)
{
    PostProcessParameterBlock pass;
};
[[vk::binding(PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT, 0)]]
Sampler2D transmittanceLut : register(t3, space0);
[[vk::binding(PLUTO_ATMOSPHERE_MULTI_SCATTERING_SLOT, 0)]]
Sampler2D multiScatteringLut : register(t4, space0);

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id: SV_VertexID)
{
    return fullscreenVertex(id);
}

float3 sampleTransmittance(float radius, float cosZenith)
{
    return transmittanceLut.SampleLevel(atmosphereTransmittanceUv(radius, cosZenith), 0.0).rgb;
}

float3 sampleMultiScattering(float radius, float cosSunZenith)
{
    const float2 uv = float2(cosSunZenith * 0.5 + 0.5,
                             (radius - PLUTO_ATMOSPHERE_BOTTOM_RADIUS) /
                                 (PLUTO_ATMOSPHERE_TOP_RADIUS - PLUTO_ATMOSPHERE_BOTTOM_RADIUS));
    // Address texel centres so both ends of each axis are exact.
    const float size = PLUTO_ATMOSPHERE_MULTI_SCATTERING_SIZE;
    return multiScatteringLut.SampleLevel((saturate(uv) * (size - 1.0) + 0.5) / size, 0.0).rgb;
}

struct AtmosphereIntegration
{
    float3 luminance;
    float3 multiScatteringTransfer; // fms: the fraction of light scattered again (multiple scattering pass)
    float3 transmittance;
};

// Single scattering of a unit-illuminance sun along a ray (Hillaire 2020): `multipleScattering` adds the
// multiple-scattering LUT, `isotropic` uses a uniform phase (the multiple-scattering pass), `ground` adds the
// sunlit ground the ray ends on. `throughGround` marches on past the planet's surface with samples held at ground
// level: scene geometry, which bounds the aerial perspective, is often below the world's y = 0.
AtmosphereIntegration integrateAtmosphere(AtmosphereMedium medium, float3 origin, float3 direction, float3 sun,
                                          float maximumDistance, int steps, bool multipleScattering,
                                          bool isotropic, bool ground, bool throughGround = false)
{
    AtmosphereIntegration result;
    result.luminance = 0.0;
    result.multiScatteringTransfer = 0.0;
    result.transmittance = 1.0;
    const float top = atmosphereRaySphere(origin, direction, PLUTO_ATMOSPHERE_TOP_RADIUS);
    if (top < 0.0)
        return result;
    const float planet = throughGround ? -1.0 : atmosphereRaySphere(origin, direction, PLUTO_ATMOSPHERE_BOTTOM_RADIUS);
    const float end = min(planet > 0.0 ? planet : top, maximumDistance);
    const float cosine = dot(direction, sun);
    const float isotropicPhase = 1.0 / (4.0 * kAtmospherePi);
    const float rayleighPhase = isotropic ? isotropicPhase : atmosphereRayleighPhase(cosine);
    const float miePhase = isotropic ? isotropicPhase : atmosphereMiePhase(medium.mieAnisotropy, cosine);
    const float step = end / float(steps);
    float3 throughput = 1.0;
    for (int index = 0; index < steps; ++index)
    {
        const float t = (float(index) + 0.3) * step;
        float3 position = origin + direction * t;
        const float3 up = normalize(position);
        const float radius = max(length(position), PLUTO_ATMOSPHERE_BOTTOM_RADIUS + 0.0005);
        position = up * radius;
        const AtmosphereSample media = sampleAtmosphere(medium, radius - PLUTO_ATMOSPHERE_BOTTOM_RADIUS);
        const float3 stepTransmittance = exp(-media.extinction * step);
        const float cosSun = dot(sun, up);
        // The planet's shadow: sunlight that would pass through the ground.
        const float shadow = atmosphereRaySphere(position + up * 0.001, sun, PLUTO_ATMOSPHERE_BOTTOM_RADIUS) >= 0.0
                                 ? 0.0 : 1.0;
        const float3 sunTransmittance = sampleTransmittance(radius, cosSun) * shadow;
        const float3 scattering = media.rayleigh + media.mie;
        float3 source = sunTransmittance * (media.rayleigh * rayleighPhase + media.mie * miePhase);
        if (multipleScattering)
            source += scattering * sampleMultiScattering(radius, cosSun);
        const float3 extinction = max(media.extinction, 0.000001);
        // Integrated analytically over the step (energy conserving, Hillaire 2015).
        result.luminance += throughput * (source - source * stepTransmittance) / extinction;
        result.multiScatteringTransfer += throughput * (scattering - scattering * stepTransmittance) / extinction;
        throughput *= stepTransmittance;
    }
    if (ground && planet > 0.0 && planet <= maximumDistance)
    {
        const float3 position = origin + direction * planet;
        const float radius = length(position);
        const float3 up = position / radius;
        const float cosSun = dot(sun, up);
        result.luminance += throughput * sampleTransmittance(radius, cosSun) * saturate(cosSun) *
                            medium.groundAlbedo / kAtmospherePi;
    }
    result.transmittance = throughput;
    return result;
}

[shader("fragment")]
float4 transmittanceMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = input.position.xy /
                      float2(PLUTO_ATMOSPHERE_TRANSMITTANCE_WIDTH, PLUTO_ATMOSPHERE_TRANSMITTANCE_HEIGHT);
    float radius, cosZenith;
    atmosphereTransmittanceRadiusZenith(uv, radius, cosZenith);
    const AtmosphereMedium medium = decodeAtmosphere(pass.parameters);
    const float3 origin = float3(0.0, radius, 0.0);
    const float3 direction = float3(sqrt(max(1.0 - cosZenith * cosZenith, 0.0)), cosZenith, 0.0);
    const float end = atmosphereRaySphere(origin, direction, PLUTO_ATMOSPHERE_TOP_RADIUS);
    const int steps = 40;
    const float step = max(end, 0.0) / float(steps);
    float3 depth = 0.0;
    for (int index = 0; index < steps; ++index)
    {
        const float3 position = origin + direction * ((float(index) + 0.5) * step);
        depth += sampleAtmosphere(medium, length(position) - PLUTO_ATMOSPHERE_BOTTOM_RADIUS).extinction * step;
    }
    return float4(exp(-depth), 1.0);
}

// Higher-order scattering as an isotropic source (Hillaire 2020 section 5.5): the second order from 64 directions,
// summed as the geometric series 1 / (1 - fms).
[shader("fragment")]
float4 multiScatteringMain(FullscreenVertexOutput input) : SV_Target
{
    const float size = PLUTO_ATMOSPHERE_MULTI_SCATTERING_SIZE;
    const float2 uv = saturate((input.position.xy - 0.5) / (size - 1.0));
    const float cosSun = uv.x * 2.0 - 1.0;
    const float radius = PLUTO_ATMOSPHERE_BOTTOM_RADIUS +
                         uv.y * (PLUTO_ATMOSPHERE_TOP_RADIUS - PLUTO_ATMOSPHERE_BOTTOM_RADIUS - 0.01) + 0.0005;
    const AtmosphereMedium medium = decodeAtmosphere(pass.parameters);
    const float3 origin = float3(0.0, radius, 0.0);
    const float3 sun = float3(sqrt(max(1.0 - cosSun * cosSun, 0.0)), cosSun, 0.0);
    float3 luminance = 0.0, transfer = 0.0;
    const int rows = 8;
    for (int row = 0; row < rows; ++row)
        for (int column = 0; column < rows; ++column)
        {
            const float theta = 2.0 * kAtmospherePi * (float(column) + 0.5) / float(rows);
            const float cosPhi = 1.0 - 2.0 * (float(row) + 0.5) / float(rows);
            const float sinPhi = sqrt(max(1.0 - cosPhi * cosPhi, 0.0));
            const float3 direction = float3(sinPhi * cos(theta), cosPhi, sinPhi * sin(theta));
            const AtmosphereIntegration result =
                integrateAtmosphere(medium, origin, direction, sun, 1.0e9, 20, false, true, true);
            luminance += result.luminance;
            transfer += result.multiScatteringTransfer;
        }
    // Uniform sphere samples, each weighted by the isotropic phase: the averages.
    const float weight = 1.0 / float(rows * rows);
    luminance *= weight;
    transfer *= weight;
    return float4(luminance / max(1.0 - transfer, 0.0001), 1.0);
}

// The sky from the camera's altitude for a unit-illuminance sun (atmosphereSkyViewUv).
[shader("fragment")]
float4 skyViewMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = input.position.xy / float2(PLUTO_ATMOSPHERE_SKY_VIEW_WIDTH, PLUTO_ATMOSPHERE_SKY_VIEW_HEIGHT);
    const float radius = atmosphereCameraRadius(atmosphereCameraAltitude(pass.cameraPosition.y));
    float cosViewZenith, azimuth;
    atmosphereSkyViewAngles(uv, radius, cosViewZenith, azimuth);
    const float sinViewZenith = sqrt(max(1.0 - cosViewZenith * cosViewZenith, 0.0));
    const float3 direction = float3(sinViewZenith * cos(azimuth), cosViewZenith, sinViewZenith * sin(azimuth));
    const float sunHeight = normalize(pass.parameters[PLUTO_SKY_LANE_SUN].xyz).y;
    const float3 sun = float3(sqrt(max(1.0 - sunHeight * sunHeight, 0.0)), sunHeight, 0.0);
    const AtmosphereMedium medium = decodeAtmosphere(pass.parameters);
    const AtmosphereIntegration result = integrateAtmosphere(medium, float3(0.0, radius, 0.0), direction, sun,
                                                             1.0e9, 30, true, false, false);
    return float4(result.luminance, 1.0);
}

// In-scattering (rgb, unit-illuminance sun) and mean transmittance (a) from the camera to each slice's far
// distance, along the ray of each of a 32 x 32 grid of screen positions. pass.cameraPosition.w is the aerial
// perspective scale in km per world unit.
[shader("fragment")]
float4 aerialPerspectiveMain(FullscreenVertexOutput input) : SV_Target
{
    const uint2 pixel = uint2(input.position.xy);
    const uint slice = pixel.x / PLUTO_ATMOSPHERE_AP_SIZE;
    const float2 screenUv = (float2(pixel.x % PLUTO_ATMOSPHERE_AP_SIZE, pixel.y) + 0.5) / PLUTO_ATMOSPHERE_AP_SIZE;
    const float3 direction =
        reconstructWorldRay(orientFullscreenUv(screenUv, pass.flipY), pass.view, pass.projection, pass.flipY);
    const float radius = atmosphereCameraRadius(atmosphereCameraAltitude(pass.cameraPosition.y));
    const float3 sun = normalize(pass.parameters[PLUTO_SKY_LANE_SUN].xyz);
    const AtmosphereMedium medium = decodeAtmosphere(pass.parameters);
    const float distance = atmosphereAerialSliceDistance(float(slice) + 1.0);
    const AtmosphereIntegration result = integrateAtmosphere(medium, float3(0.0, radius, 0.0), direction, sun,
                                                             distance, int(slice) + 4, true, false, false, true);
    return float4(result.luminance, dot(result.transmittance, float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0)));
}
