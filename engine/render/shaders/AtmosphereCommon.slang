#ifndef PLUTO_ATMOSPHERE_COMMON
#define PLUTO_ATMOSPHERE_COMMON
#include "../include/PlutoGE/render/AtmosphereConfig.h"
#include "PhysicalSkyModel.slang"
// The Physically Based atmosphere's medium and look-up table parameterisations (AtmosphereConfig.h). Lengths are km;
// the planet's centre is the origin and +y is up, so the camera sits at (0, bottom radius + altitude, 0).

static const float kAtmospherePi = 3.14159265359;

struct AtmosphereMedium
{
    float3 rayleighScattering; // per km at sea level
    float mieScattering;
    float mieExtinction;
    float3 ozoneAbsorption;
    float mieAnisotropy;
    float3 groundAlbedo;
};

// Earth's atmosphere (Hillaire 2020, Bruneton 2017), scaled by the sky's strength settings (PhysicalSkyLayout.h).
AtmosphereMedium decodeAtmosphere(float4 lanes[PLUTO_SKY_LANE_COUNT])
{
    AtmosphereMedium medium;
    medium.rayleighScattering = float3(5.802, 13.558, 33.1) * 0.001 * max(lanes[PLUTO_SKY_LANE_SUN].w, 0.0);
    const float mie = max(lanes[PLUTO_SKY_LANE_SUN_COLOR].w, 0.0);
    medium.mieScattering = 3.996 * 0.001 * mie;
    medium.mieExtinction = 4.40 * 0.001 * mie;
    medium.ozoneAbsorption = float3(0.650, 1.881, 0.085) * 0.001 * max(lanes[PLUTO_SKY_LANE_GROUND].w, 0.0);
    medium.mieAnisotropy = clamp(lanes[PLUTO_SKY_LANE_MOON_COLOR].w, -0.95, 0.95);
    medium.groundAlbedo = float3(0.3, 0.3, 0.3);
    return medium;
}

struct AtmosphereSample
{
    float3 rayleigh;   // scattering
    float mie;         // scattering
    float3 extinction;
};

AtmosphereSample sampleAtmosphere(AtmosphereMedium medium, float height)
{
    const float h = max(height, 0.0);
    const float rayleighDensity = exp(-h / 8.0);
    const float mieDensity = exp(-h / 1.2);
    const float ozoneDensity = max(0.0, 1.0 - abs(h - 25.0) / 15.0);
    AtmosphereSample result;
    result.rayleigh = medium.rayleighScattering * rayleighDensity;
    result.mie = medium.mieScattering * mieDensity;
    result.extinction = result.rayleigh + medium.mieExtinction * mieDensity + medium.ozoneAbsorption * ozoneDensity;
    return result;
}

float atmosphereRayleighPhase(float cosine)
{
    return 3.0 * (1.0 + cosine * cosine) / (16.0 * kAtmospherePi);
}

// Cornette-Shanks, as Hillaire uses.
float atmosphereMiePhase(float g, float cosine)
{
    const float k = 3.0 / (8.0 * kAtmospherePi) * (1.0 - g * g) / (2.0 + g * g);
    return k * (1.0 + cosine * cosine) / pow(max(1.0 + g * g - 2.0 * g * cosine, 0.0001), 1.5);
}

// Distance along the ray to the sphere of `radius` about the origin: the nearest hit in front, or -1.
float atmosphereRaySphere(float3 origin, float3 direction, float radius)
{
    const float b = dot(origin, direction);
    const float c = dot(origin, origin) - radius * radius;
    const float discriminant = b * b - c;
    if (discriminant < 0.0)
        return -1.0;
    const float root = sqrt(discriminant);
    const float near = -b - root;
    const float far = -b + root;
    return near >= 0.0 ? near : (far >= 0.0 ? far : -1.0);
}

// Bruneton's transmittance parameterisation: x the distance to the top over its range, y the altitude.
float2 atmosphereTransmittanceUv(float radius, float cosZenith)
{
    const float bottom = PLUTO_ATMOSPHERE_BOTTOM_RADIUS, top = PLUTO_ATMOSPHERE_TOP_RADIUS;
    const float horizon = sqrt(top * top - bottom * bottom);
    const float rho = sqrt(max(radius * radius - bottom * bottom, 0.0));
    const float discriminant = radius * radius * (cosZenith * cosZenith - 1.0) + top * top;
    const float distance = max(0.0, -radius * cosZenith + sqrt(max(discriminant, 0.0)));
    const float minimum = top - radius, maximum = rho + horizon;
    return float2((distance - minimum) / max(maximum - minimum, 0.0001), rho / horizon);
}

void atmosphereTransmittanceRadiusZenith(float2 uv, out float radius, out float cosZenith)
{
    const float bottom = PLUTO_ATMOSPHERE_BOTTOM_RADIUS, top = PLUTO_ATMOSPHERE_TOP_RADIUS;
    const float horizon = sqrt(top * top - bottom * bottom);
    const float rho = horizon * uv.y;
    radius = sqrt(rho * rho + bottom * bottom);
    const float minimum = top - radius, maximum = rho + horizon;
    const float distance = minimum + uv.x * (maximum - minimum);
    cosZenith = distance == 0.0 ? 1.0 : (horizon * horizon - rho * rho - distance * distance) / (2.0 * radius * distance);
    cosZenith = clamp(cosZenith, -1.0, 1.0);
}

float atmosphereCameraRadius(float altitude)
{
    return clamp(PLUTO_ATMOSPHERE_BOTTOM_RADIUS + altitude, PLUTO_ATMOSPHERE_BOTTOM_RADIUS + 0.0005,
                 PLUTO_ATMOSPHERE_TOP_RADIUS - 0.01);
}

// The camera's altitude in km from its world height in metres.
float atmosphereCameraAltitude(float worldHeight)
{
    return max(worldHeight, 0.0) * 0.001;
}

// The sky view parameterisation: y the view zenith, warped so the horizon gets the most rows; x the azimuth from
// the sun (the sky is symmetric about the sun's vertical plane), warped toward the sun.
float2 atmosphereSkyViewUv(float radius, float cosViewZenith, float azimuth)
{
    const float bottom = PLUTO_ATMOSPHERE_BOTTOM_RADIUS;
    const float horizonCos = sqrt(max(radius * radius - bottom * bottom, 0.0)) / radius;
    const float beta = acos(clamp(horizonCos, -1.0, 1.0));
    const float zenithHorizon = kAtmospherePi - beta;
    const float viewZenith = acos(clamp(cosViewZenith, -1.0, 1.0));
    float v;
    if (viewZenith < zenithHorizon)
        v = 0.5 * (1.0 - sqrt(max(1.0 - viewZenith / zenithHorizon, 0.0)));
    else
        v = 0.5 * (1.0 + sqrt(max((viewZenith - zenithHorizon) / beta, 0.0)));
    const float u = sqrt(saturate(azimuth / kAtmospherePi));
    return float2(u, v);
}

void atmosphereSkyViewAngles(float2 uv, float radius, out float cosViewZenith, out float azimuth)
{
    const float bottom = PLUTO_ATMOSPHERE_BOTTOM_RADIUS;
    const float horizonCos = sqrt(max(radius * radius - bottom * bottom, 0.0)) / radius;
    const float beta = acos(clamp(horizonCos, -1.0, 1.0));
    const float zenithHorizon = kAtmospherePi - beta;
    float viewZenith;
    if (uv.y < 0.5)
    {
        const float coordinate = 1.0 - 2.0 * uv.y;
        viewZenith = zenithHorizon * (1.0 - coordinate * coordinate);
    }
    else
    {
        const float coordinate = 2.0 * uv.y - 1.0;
        viewZenith = zenithHorizon + beta * coordinate * coordinate;
    }
    cosViewZenith = cos(viewZenith);
    azimuth = uv.x * uv.x * kAtmospherePi;
}

// Azimuth of `direction` from the sun about the vertical, in [0, pi].
float atmosphereAzimuthFromSun(float3 direction, float3 sun)
{
    const float2 view = direction.xz;
    const float2 light = sun.xz;
    const float viewLength = length(view), lightLength = length(light);
    if (viewLength < 0.00001 || lightLength < 0.00001)
        return 0.0;
    return acos(clamp(dot(view / viewLength, light / lightLength), -1.0, 1.0));
}

// The sky view LUT toward `direction` from a camera `worldHeight` metres up: luminance for a unit-illuminance sun.
float3 atmosphereSkyViewLuminance(Sampler2D skyView, float worldHeight, float3 direction, float3 sun)
{
    const float radius = atmosphereCameraRadius(atmosphereCameraAltitude(worldHeight));
    const float2 uv = atmosphereSkyViewUv(radius, direction.y, atmosphereAzimuthFromSun(direction, sun));
    const float2 size = float2(PLUTO_ATMOSPHERE_SKY_VIEW_WIDTH, PLUTO_ATMOSPHERE_SKY_VIEW_HEIGHT);
    return skyView.SampleLevel(clamp(uv, 0.5 / size, 1.0 - 0.5 / size), 0.0).rgb;
}

// The sun's radiance as the atmosphere scatters it: the sky view LUT's unit response scaled by the sky's sun.
float3 atmosphereSunRadiance(PhysicalSky sky)
{
    return sky.sunColor * sky.sunIntensity * PLUTO_ATMOSPHERE_LUMINANCE_SCALE;
}

// physicalSkyAtmosphere for the Physically Based model: the sky view LUT's sunlight plus the shared night sky.
float3 atmosphereSkyRadiance(PhysicalSky sky, Sampler2D skyView, float worldHeight, float3 direction)
{
    return atmosphereSkyViewLuminance(skyView, worldHeight, direction, sky.sunDirection) * atmosphereSunRadiance(sky) +
           physicalSkyNightAtmosphere(sky, direction);
}

// The aerial perspective volume's slice coordinate (0 at the camera, PLUTO_ATMOSPHERE_AP_SLICES at its far end).
float atmosphereAerialSlice(float distance)
{
    return sqrt(saturate(distance / PLUTO_ATMOSPHERE_AP_DISTANCE)) * PLUTO_ATMOSPHERE_AP_SLICES;
}

float atmosphereAerialSliceDistance(float slice)
{
    const float w = slice / PLUTO_ATMOSPHERE_AP_SLICES;
    return w * w * PLUTO_ATMOSPHERE_AP_DISTANCE;
}

// In-scattering (rgb, unit-illuminance sun) and transmittance (a) between the camera and a surface `distance` km
// away at `screenUv` (texture space). Slice s holds the far end of slice s + 1; nearer than slice 0's, the volume
// blends from nothing at the camera.
float4 atmosphereAerialPerspective(Sampler2D volume, float2 screenUv, float distance)
{
    const float size = PLUTO_ATMOSPHERE_AP_SIZE, slices = PLUTO_ATMOSPHERE_AP_SLICES;
    const float position = atmosphereAerialSlice(distance) - 1.0;
    const float first = clamp(floor(position), -1.0, slices - 1.0);
    const float second = min(first + 1.0, slices - 1.0);
    const float blend = saturate(position - first);
    const float2 texel = clamp(screenUv * size, 0.5, size - 0.5);
    float4 near = float4(0.0, 0.0, 0.0, 1.0);
    if (first >= 0.0)
        near = volume.SampleLevel(float2((first * size + texel.x) / (size * slices), texel.y / size), 0.0);
    const float4 far = volume.SampleLevel(float2((second * size + texel.x) / (size * slices), texel.y / size), 0.0);
    return lerp(near, far, blend);
}

#endif
