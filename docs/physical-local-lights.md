# Point and spot light attenuation

Point/spot intensity is interpreted as candela, with one world unit equal to one metre. Away from the source, incident illumination is intensity divided by distance squared, multiplied by color and the receiving surface cosine. Spotlights additionally apply their existing cone factor. Directional-light behavior is unchanged.

By default a light's culling/shadow radius is automatic: sqrt(intensity * brightest color channel / 0.01), corresponding to a 0.01-lux cutoff. The last 10% fades smoothly to zero. This threshold is an engine approximation: physical lights have no finite range. Within 1 cm of the ideal point source, attenuation is capped to avoid division by zero.

Examples for white sources: 1 cd gives a 10 m cutoff, 4 cd gives 20 m, and 100 cd gives 100 m. Four times the intensity doubles the radius. These radii are performance bounds, not distances with uniform illumination.

## Range limit

Bright lights reach far: a 450 cd street lamp's automatic range is about 210 m, although past 20 m it adds well under a lux. Every pixel inside that sphere shades the light, so a city of such lamps loops over many lights per pixel for nothing. **Range (0 = Auto)** (`Light::rangeLimit`, `LightComponent.Range` in C#) caps the radius in metres for point, spot and rect lights. Limits longer than the automatic range change nothing, so a light dimmed to intensity 0 still turns off.

The limit cuts the light off: it still fades over the last 10%, so pick a distance where the light is already faint next to its surroundings (a few percent of its brightest), or past anything it can reach, such as the ground under a downward spot's cone. Direct lighting, shadow maps, traced shadows, fog, particles, GI injection, the light selector and baking all use the limited radius. A light whose limited sphere lies outside the view ranks below every light in view for the shading budget (`PLUTO_MAX_LOCAL_LIGHTS`).

The editor viewport's "lights over budget" and "shadows over budget" warnings (`FrameStats::droppedLocalLights`, `droppedLocalShadows`) count only lights whose range reaches the view: a light left out behind the camera or round a corner changes nothing on screen. The view test uses the side planes only, so lamps far down a straight street still count. Shortening ranges therefore lowers both counts as well as the shading cost. `PlutoGERenderSceneShot` prints them as "Local lights: N shaded, M over budget; ...". Direct lighting, shadows, viewport gizmos, VCT, particles, transparent materials, and CPU/GPU baking use the new model. Local Light Bounce remains an optional artistic GI multiplier.

Old scene Range properties are accepted and ignored, and disappear when saved. Numeric intensity values are retained; old lighting appearance cannot be preserved at every distance because the falloff law changed. Re-tune intensities and rebake probe volumes as needed. Low-level BasicPointLight packets still carry an explicit internal cutoff for renderer callers; the scene adapter always derives it. C++ callers of the removed LightComponent::SetRange should set intensity instead.

Point and spot lights may also have an emitter shape (**Source Radius**, and **Source Length** for point lights), which
softens and sizes their highlights without changing falloff or shadows; see [Surface lighting](SURFACE_LIGHTING.md#spherical-and-tube-lights).

Reference: [Khronos KHR_lights_punctual](https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_lights_punctual/README.md).
