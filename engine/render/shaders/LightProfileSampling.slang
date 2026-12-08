// Photometric light profiles (docs/LIGHT_PROFILES.md; render/LightProfile.h): the share of a light's peak intensity it
// sends towards a direction, read from the profile atlas (render/src/lighting/LightProfileAtlas.h). No bindings:
// includers pass their atlas, so any pass with the frame's lights can shade with profiles.
#ifndef PLUTO_LIGHT_PROFILE_SAMPLING
#define PLUTO_LIGHT_PROFILE_SAMPLING
#include "../include/PlutoGE/render/LightProfileConfig.h"

// `axisLayer`: the luminaire's nadir (vertical angle 0, unit) and its atlas layer, negative for none. `right`: the
// direction of horizontal angle 0 (unit, across the axis). `fromLight`: unit, from the light towards the receiver.
// 1 for lights without a profile.
float sampleLightProfile(Sampler2D atlas, float4 axisLayer, float3 right, float3 fromLight)
{
    if (axisLayer.w < 0.0)
        return 1.0;
    const float3 axis = axisLayer.xyz;
    const float vertical = acos(clamp(dot(fromLight, axis), -1.0, 1.0)) * (1.0 / 3.14159265358979);
    // Horizontal angle in [0, 1) turns: 0 along `right`, a quarter turn along cross(axis, right).
    const float x = dot(fromLight, right);
    const float y = dot(fromLight, cross(axis, right));
    float horizontal = atan2(y, x) * (0.5 / 3.14159265358979);
    horizontal = horizontal < 0.0 ? horizontal + 1.0 : horizontal;
    // Texel centres span each table: the first and last columns are 0 and 180 degrees, the first and last rows 0 and
    // 360, so filtering stays inside the layer.
    const float2 texels = float2(PLUTO_LIGHT_PROFILE_VERTICAL, PLUTO_LIGHT_PROFILE_HORIZONTAL * PLUTO_LIGHT_PROFILE_CAPACITY);
    const float2 texel = float2(vertical * (PLUTO_LIGHT_PROFILE_VERTICAL - 1),
                                floor(axisLayer.w + 0.5) * PLUTO_LIGHT_PROFILE_HORIZONTAL +
                                    horizontal * (PLUTO_LIGHT_PROFILE_HORIZONTAL - 1)) + 0.5;
    return atlas.SampleLevel(texel / texels, 0.0).r;
}
#endif
