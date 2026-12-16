# Light channels

Light channels decide which point, spot and rect lights reach which meshes. Use them to light a character, a weapon
in a first-person view or a hero prop with its own rim or fill light, without that light spilling onto the room
around it. Unreal calls this "Lighting Channels"; Unity HDRP calls it "Light Layers".

## Using channels

There are eight channels, numbered 1 to 8. Every light and mesh starts on channel 1 alone, so scenes that never touch
channels light as before.

| Component | Property | Effect |
| --- | --- | --- |
| Light (point, spot, rect) | Light Channels | The channels the light reaches. |
| Mesh | Light Channels | The channels the mesh receives lights on. |

A light reaches a mesh when the two share at least one channel. In the inspector, each channel is a toggle button and
the highlighted ones are on. At least one channel always stays on: clearing the last one returns to channel 1.

Example: put a character's meshes on channels 1 and 2 and its rim light on channel 2 alone. The rim light then lights
only the character, and the room's lights (channel 1) still light the character as well.

## What channels do not affect

- The sun (directional lights), the sky, reflection captures and baked lighting reach every channel.
- Volumetric fog and particles are lit by every local light, whatever its channels.
- Shadows are unchanged: a light still casts shadows from meshes it does not light.

## Cost

Meshes on channel 1 alone shade in the deferred local-light pass and may draw through the GPU-driven path. Meshes on any
other channels shade in the forward pass, which costs a little more per pixel under many lights, and they batch
separately. Keep channels for the few meshes that need them.

## Code

`scene::Light::lightChannels` and `MeshComponent::SetLightChannels` hold the masks (bit i is channel i + 1). The renderer
reads them as `render::BasicPointLight::lightChannels` and `render::BasicDraw::lightChannels`. The light's mask is in
its record's `extra.y` (`LocalLightRecords.slang`). The draw's mask is in `BasicSurfaceParameters.textures.z`, which
`BasicLit.slang` reads as `surfaceLightChannels()`. Saved as "Light Channels": always on lights, and on meshes only
when it is not channel 1.
