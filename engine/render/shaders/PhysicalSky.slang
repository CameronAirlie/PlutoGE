#include "Fullscreen.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "PhysicalSkyCelestial.slang"
#include "AtmosphereCommon.slang"

[[vk::binding(0, 0)]]
cbuffer Parameters : register(b0, space0)
{
    PostProcessParameterBlock pass;
};
[[vk::binding(1, 0)]]
Sampler2D sceneTexture : register(t1, space0);
[[vk::binding(2, 0)]]
Sampler2D depthTexture : register(t2, space0);
// The Physically Based atmosphere (atmosphereMain, AtmosphereConfig.h).
[[vk::binding(PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT, 0)]]
Sampler2D atmosphereTransmittance : register(t3, space0);
[[vk::binding(PLUTO_ATMOSPHERE_SKY_VIEW_SLOT, 0)]]
Sampler2D atmosphereSkyView : register(t5, space0);
[[vk::binding(PLUTO_ATMOSPHERE_AP_SLOT, 0)]]
Sampler2D atmosphereAerialVolume : register(t6, space0);

[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id: SV_VertexID)
{
    return fullscreenVertex(id);
}

// Lanes follow PhysicalSkyLayout.h. worldToLocal rotates world directions
// into the celestial (star) frame; its third row is the celestial pole.
[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float3 direction = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);
    // Take derivatives before the depth test diverges the quad.
    const float pixelAngle = max(length(ddx(direction)), length(ddy(direction)));
    const float4 scene = sceneTexture.Sample(uv);
    if (depthTexture.Sample(uv).r > 0.000001)
        return scene;

    const PhysicalSky sky = decodePhysicalSky(pass.parameters, pass.exposure);
    const float3 celestial = transformWorldToLocalDirection(direction, pass.worldToLocal, pass.flipY);
    const float3 celestialPole = mul(float4(0.0, 0.0, 1.0, 0.0), pass.worldToLocal).xyz;

    float moonCoverage;
    float3 radiance = physicalSkyAtmosphere(sky, direction) + physicalSkySunDisc(sky, direction) +
                      physicalSkyMoonDisc(sky, direction, celestialPole, moonCoverage);
    radiance += physicalSkyNightEmission(sky, direction, celestial, pixelAngle, pass.time) * (1.0 - moonCoverage);
    return float4(physicalSkyResolve(sky, direction, radiance), scene.a);
}

// The Physically Based atmosphere (AtmosphereConfig.h): the sky from the sky view LUT, the sun disc through the
// transmittance LUT, and aerial perspective over opaque surfaces when pass.cameraPosition.w (km per world unit) is
// positive. The night sky, moon and stars are the analytic model's.
[shader("fragment")]
float4 atmosphereMain(FullscreenVertexOutput input) : SV_Target
{
    const float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    const float3 direction = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);
    const float pixelAngle = max(length(ddx(direction)), length(ddy(direction)));
    const float4 scene = sceneTexture.Sample(uv);
    const float depth = depthTexture.Sample(uv).r;
    const PhysicalSky sky = decodePhysicalSky(pass.parameters, pass.exposure);
    if (depth > 0.000001)
    {
        const float scale = pass.cameraPosition.w;
        if (scale <= 0.0)
            return scene;
        const float3 position =
            reconstructWorldPosition(uv, depth, pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
        const float4 aerial =
            atmosphereAerialPerspective(atmosphereAerialVolume, input.uv, length(position - pass.cameraPosition.xyz) * scale);
        return float4(scene.rgb * aerial.a + aerial.rgb * atmosphereSunRadiance(sky) * sky.exposure, scene.a);
    }

    const float3 celestial = transformWorldToLocalDirection(direction, pass.worldToLocal, pass.flipY);
    const float3 celestialPole = mul(float4(0.0, 0.0, 1.0, 0.0), pass.worldToLocal).xyz;
    const float radius = atmosphereCameraRadius(atmosphereCameraAltitude(pass.cameraPosition.y));
    const float3 sunTransmittance =
        atmosphereTransmittance.SampleLevel(atmosphereTransmittanceUv(radius, sky.sunDirection.y), 0.0).rgb;

    float moonCoverage;
    float3 radiance = atmosphereSkyRadiance(sky, atmosphereSkyView, pass.cameraPosition.y, direction) +
                      physicalSkySunDiscThrough(sky, direction, sunTransmittance) +
                      physicalSkyMoonDisc(sky, direction, celestialPole, moonCoverage);
    radiance += physicalSkyNightEmission(sky, direction, celestial, pixelAngle, pass.time) * (1.0 - moonCoverage);
    return float4(physicalSkyResolve(sky, direction, radiance), scene.a);
}
