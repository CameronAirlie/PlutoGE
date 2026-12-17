# Rendering, effects, and audio

[Manual](../README.md) · Previous: [Gameplay](gameplay.md) · Next: [Game systems](game-systems.md)

## Establish a visual baseline

Work from the game camera at the intended output resolution. Start with a simple
opaque material, a directional light, and restrained post-processing. Add one
effect at a time and compare the same view. Rendering paths are evolving across
OpenGL and Vulkan; availability and appearance of advanced effects must be tested
in the actual backend and exported runtime you intend to use.

The [rendering support reference](../RENDERING.md) lists current backend and
post-process coverage, shader build requirements, and compatibility limits.

Keep an inexpensive test room containing a rough wall, a smooth object, glass,
a moving character, and a point light. It makes changes to exposure, shadows,
reflections, and temporal effects easier to diagnose than a fully dressed level.

## Meshes, materials, and shader graphs

MeshComponent supplies visible geometry and its material assignments. Shared
materials affect all users of that asset; create separate material assets when
two props need independent appearance. Per-instance mesh color/emission controls
are available through the managed Mesh wrapper.

In the Material Editor, start with base color and the appropriate surface mode,
then add textures and tune roughness/metallic response where exposed. Check
normal-map appearance under a moving light. A texture that looks correct alone
can still be assigned to the wrong channel or used with unexpected UVs.

**Example: painted metal crate.** Assign a painted base-color texture, keep the
paint predominantly nonmetallic, and use moderate roughness. Compare to an exposed
metal patch under the same environment. Save the material and inspect every
submesh of the imported crate, since one object may use several material slots.

Use a Shader Graph when ordinary material properties cannot express the effect.
Begin with a constant output, save and assign the graph-backed material, and
verify it on a primitive before adding texture samples or procedural operations.
For an animated effect, test during Play as well as in the asset preview. Treat
graph compile errors in the Console as the first diagnostic for a missing effect.

For glass, inspect overlapping surfaces and the background through them. Opacity,
refraction, sorting, and reflections interact, so opaque-material expectations do
not transfer directly. The [glass implementation notes](../rhi-glass.md) describe
the renderer path; verify its current behavior in your selected backend.

## Cameras and composition

CameraComponent controls the game view, including main-camera selection and field
of view. Frame the scene with the authored camera; the editor viewport can hide
clipping, framing, or UI placement problems. Choose clipping distances that cover
your game space without needlessly extending the depth range.

**Example: close third-person camera.** Begin with the Follow rig from the first
game guide. Walk beside a wall and inspect whether the camera clips it. Adjust
collision radius and padding, then test a doorway and a low ceiling. A camera
focus inside solid geometry cannot be fixed just by extending the boom. See
[camera rigs](../CAMERA_RIGS.md) for precise settings and runtime examples.

## Lights and shadows

| Light | Use | First settings to inspect |
| --- | --- | --- |
| Directional | Sun/moon or a broad distant source | Direction, color, intensity, shadow distance and resolution |
| Point | Bulb, torch, localized glow | Position, range, intensity, shadow cost |
| Spot | Flashlight or focused fixture | Direction, cone, range, intensity |

**Example: a corridor.** Establish a dim base environment, add one point light
above a doorway, and verify its useful range. Duplicate only after the single
fixture looks correct. Enable shadows where they contribute readable shape;
many overlapping shadowed local lights can be expensive.

For directional shadows, fit the distance to the playable view, then tune detail
near the camera. Increasing resolution everywhere is not a substitute for useful
coverage. Inspect thin geometry, moving casters, and transitions while moving the
camera. If shadows disappear, check light enablement, caster visibility, shadow
distance, and the selected shadow method before changing material settings.

Advanced shadow paths have separate
[virtual shadow map](../virtual-shadow-maps.md) and
[point shadow filtering](../point-shadow-filtering.md) references. Their engineering
notes include implementation constraints; do not assume every quality option has
the same support in both backends.

Directional VSM is now the default for new lights. Active VSM uses no cascade
fallback; unavailable VSM paths report their reason in the profiler. Legacy
Cascaded shadows remain an explicit selection. See [VSM defaults](../VSM_DEFAULT.md)
for shader-graph restrictions and saved-scene compatibility.

## Timeline effects

Add a Sequencer component and open its **Sequencer Editor** to author transform,
camera FOV, light, sound-volume, audio-play and script-event tracks. Bind targets,
capture keys at the playhead, and scrub or play the visual preview. Preview
restores authoring values and does not dispatch audio/script events; runtime
playback does. Track edits participate in scene undo/redo. See
[Sequencer](../SEQUENCER.md) for interpolation and event boundaries.

## Environment lighting, captures, and baking

Environment maps provide surrounding illumination/reflection context. An IBL
Capture volume gives an area a local captured environment, with Size, Intensity,
Blend Distance, Resolution, and Far Plane controlling its extent and capture.
Baked probe data and other scene bake outputs require a deliberate bake workflow.

**Example: reflective indoor room.** Place a capture inside the room and size its
volume to the intended interior. Start at its default resolution, capture/bake
using the available scene workflow, and inspect a smooth test sphere at the
center and near the boundary. Adjust blending at the doorway. Rebuild capture or
bake data after changing walls or major lighting and save the resulting assets.

Use fast bake quality during layout iteration and increase quality after geometry
and lighting stabilize. Generated lighting data must accompany the scene into
the exported build. If editor lighting looks correct but runtime lighting differs,
check saved bake dependencies and startup scene before retuning lights.

## Post-processing and upscaling

Post-processing transforms the camera image. Effects live in `.plutopostprocess`
preset assets, and cameras choose one: select a camera (or the editor camera) and
pick a preset under **Post Processing** in the Inspector. **+** creates a new preset
and the gear opens it in the **Post Process Editor** (Window > Post Process Editor,
or double-click the preset in the Content Browser).

The editor lists the stack grouped by pipeline stage. The renderer always runs the
stages in that order, so dragging only reorders effects within a stage. Changed
settings read in full colour with a reset button beside them, and problems such as
a missing tone mapper or a duplicated effect appear above the tabs. With **Live**
on, edits show on every camera using the preset before they are saved; saving
updates all of them, including the editor viewport, and closing without saving
puts them back. **Used By** lists the cameras in the open scene that use the preset.

Cameras from older scenes may keep their own inline stack. The Inspector offers
**Save as Preset...** to move it into an asset.

Tune in this order so later effects do not obscure fundamental lighting errors:

1. Exposure and tone mapping: keep ordinary surfaces readable in both bright and
   dark areas; test auto exposure while moving between them. Auto exposure
   normally pulls every scene toward mid-grey (**Key Value**), so night and
   interiors brighten to daylight levels. To keep them dark without lowering
   **Max Exposure** for daytime, set **Low Light EV** to the metered EV100 where
   darkening should begin (EV100 = log2(average luminance × 8)) and raise
   **Low Light Darkening**: 0 adapts fully, 1 holds exposure at that level, and
   above 1 gives darker scenes less exposure. Max Exposure then only caps the
   brightest boost.
2. Ambient occlusion and indirect lighting: inspect corners and contact regions;
   excessive occlusion can make every surface look dirty.
3. Reflections: compare smooth and rough surfaces and move objects off screen to
   reveal the limitations of screen-space information.
4. Anti-aliasing/upscaling: inspect moving edges, foliage, particles, and the HUD.
5. Bloom, grading, fog, depth of field, and motion blur: add enough to communicate
   the scene without hiding controls or important targets.

Effect order matters for cost. Place **Bloom**, then **Auto Exposure**, directly
ahead of **Tone Mapping**, **Gamma Correction** or **Color Grading**. In that
order the renderer composites the bloom and applies the exposure inside the tone
and color pass, which saves a full-screen pass for each. The image is the same. An
effect placed between them, such as Chromatic Aberration, keeps the passes
separate. The Profiler shows how many passes were folded on its "Fused post
passes" line.

SSAO approximates local occlusion. SSR and SSGI derive information from the camera
view and cannot represent all off-screen geometry. DDGI traces probes through a voxel
scene instead, with its own setup and cost; see [DDGI](../DDGI.md).
TAA uses temporal history, while FXAA is an image-space edge filter. Evaluate
temporal artifacts in motion, not only in a screenshot.

**Example: emissive sign.** Make its emissive material visible with bloom disabled,
then enable bloom and tune it until the letters remain legible. If the whole scene
is washed out, correct exposure/material intensity before increasing bloom quality.

**HDR displays.** Built games can present in HDR10 or scRGB (Project Settings >
Display > HDR Output) so highlights reach the display's peak brightness; UI stays at
paper white. Without Windows' *Use HDR* the game falls back to SDR and logs why. See
[HDR output](../HDR_OUTPUT.md).

[FSR 2](../FSR2.md), [FSR 3.1](../FSR3.md) and [DLSS](../DLSS.md) have dedicated build/runtime requirements.
Follow those guides before exposing an upscaling option to players; test a fallback
and several output resolutions on the intended hardware.

## Physical sky and volumetric clouds

PhysicalSkyComponent exposes Rayleigh/Mie scattering, ozone, sun and moon colors
and intensity, exposure, and night-sky controls. Its *Atmosphere Model* is
Physically Based for new skies: look-up tables with multiple scattering, a sky
that changes with camera altitude, and *Aerial Perspective* haze over distant
surfaces. Skies saved earlier keep the cheaper Analytic model. See
[atmosphere models](../PHYSICAL_SKY_ATMOSPHERE.md). The sun follows the scene's
directional light; rotate that light to change the time of day. Everything at
night follows from it:

- **Moon.** With *Moon Placement* set to Orbit, the moon trails the sun by
  *Moon Phase* (0 new, 0.5 full) and rises and sets with it. Manual placement
  fixes it by *Moon Azimuth* and *Moon Elevation*. The disc shows the correct
  phase for the sun's position, plus *Moon Earthshine* on the dark side.
- **Moonlight.** With *Moon Casts Light* on, the directional light switches to
  the moon once the sun has set, including its shadows. *Moon Light Intensity*
  is full-moon illuminance as a fraction of the sun light's intensity; it dims
  with the phase. *Moon Sky Intensity* controls the moonlit blue of the sky.
- **Stars and night glow.** *Star Intensity*, *Star Twinkle* and *Milky Way
  Intensity* control the star field, which turns with the sun. *Night
  Intensity* is airglow. *Light Pollution Color/Intensity* adds a city glow
  near the horizon.
- **Celestial frame.** *Latitude* sets the pole's height above north, *North
  Azimuth* the world heading of north (0 is -Z), and *Star Rotation* the
  season. Match these to how your directional light moves.

Changing sky appearance alone is not a complete scripted day/night gameplay
system; drive the directional light from your own time-of-day logic. See
[night sky rendering](../NIGHT_SKY.md) for the model and extension points.

**Example: a moonlit night.** Point the directional light about 30 degrees
below the horizon and leave Moon Phase at 0.5. Raise Moon Light Intensity if
the scene is too dark for play, and tune Exposure rather than the sun light's
intensity, which also sets the moon's brightness.

**Example: a clear outdoor level.** Start from the sky defaults and establish a
readable sun direction and exposure. Add clouds only after terrain and character
lighting work. For clouds, place a Volumetric Cloud volume over the visible area,
then tune Coverage and Density before detail erosion or scattering settings.

Cloud Size defines its region. Wind Direction/Speed animate it. Primary Step Count,
Light Step Count, and Render Scale trade sampling quality for GPU cost. Test from
both the ground and any elevated camera positions; a cloud volume far larger than
the actual playable view may cost more without improving the game.

## Oceans and water areas

OceanComponent provides wave and water appearance settings and editable area
polygons. Shallow/deep colors, opacity, smoothness, visibility depth, refraction,
and foam control the surface; underwater fade, turbidity, and light falloff affect
the view below it. Wave amplitude, length, speed, and choppiness shape motion.

The RHI renderer supports OceanComponent on both OpenGL and Vulkan. Add an enabled
Ocean component to an active entity and position its local Y=0 plane at water
level. No mesh or post-process component is required. With no area polygons the
water is infinite; polygons normally exclude water, while **Invert Area Mask**
restricts it to their union. Polygon coordinates follow the entity's local XZ
plane. The renderer supports up to eight polygons with 32 points each.

RHI water includes animated waves, depth-based refraction, shoreline foam, and
underwater fading. It receives filtered directional shadows from cascaded or
virtual shadow maps. Enable shadows on the scene's directional light and enable
shadow casting on objects above the water. Water does not itself cast shadows.

Surface reflections use the same physical-sky environment as opaque materials,
including sun direction, atmospheric colors, night lighting, and sky exposure.
Without a physical sky, scene ambient intensity supplies the environment light.
Smoothness controls the GGX sun highlight and approximate environment filtering;
Fresnel reflectance increases toward grazing angles. Scattering, wave-crest
lighting, foam, and underwater tint respond to directional and ambient lighting.
Shadowing attenuates direct light while preserving sky illumination.

The ocean supports screen-space reflections of visible opaque geometry, with sky
fallback for misses. Local point/spot lighting is not yet supported by the ocean pass. Virtual shadows can use coarse fallback pages where water has no
opaque receiver requesting finer pages. Water composites before temporal resolve
and transparent geometry without writing water depth or motion vectors; temporal
effects and submerged transparent objects do not yet have full water integration.

**Example: a shallow bay.** Place the water at shoreline height and author its
area/mask to match the bay. Start with modest wave amplitude and adjust shallow
color and visibility depth until the shoreline reads clearly. Move the game camera
across the surface and below it to verify the transition, then add foam.

An animated water surface does not by itself implement swimming, buoyancy,
drowning, or underwater sound gameplay. Implement and test those interactions
separately. Avoid assuming the visible displaced surface is a physics collider.

See [RHI ocean waves and water effects](../OCEAN_WATER_EFFECTS.md) for the wave model, new controls, sampling API, and limitations.

## Particles

Author a `.plutoparticles` asset in the Particle System Editor and assign it to a
Particle System component. Duration, lifetime, speed, size, emission rate, start
color, gravity modifier, emission shape, and simulation space define the basic
effect. Local space follows the emitter; world space lets emitted particles remain
behind as it moves. A moving world-space emitter spreads each frame's rate emission
along the path it travelled, and ages each particle by how long before the frame's
end it was born. So a fast emitter, such as a jet's exhaust or a rocket, leaves a
continuous trail instead of clumps one frame apart. A jump faster than 1200 m/s,
such as a respawn, is a teleport and draws no trail across.

Particles in front of an Ocean disappear, or mostly disappear over deep water. The
ocean is a post-process pass: it shades water over everything that lies above the
seabed's depth, particles included. Spray over the sea is therefore not visible yet.

**Example: sparks on demand.** Create a non-looping asset, turn off Play On Awake,
use a short lifetime, and choose a small cone/sphere shape. Attach this complete
class to its emitter to test ten particles with Space:

```csharp
using PlutoGE.ScriptCore;

public sealed class BurstExample : ScriptBehaviour
{
    private ParticleSystemComponent? particles;
    public override void OnCreate() =>
        particles = GameObject.GetComponent<ParticleSystemComponent>();

    public override void OnUpdate(float deltaTime)
    {
        if (deltaTime > 0 && Input.IsKeyPressed(KeyCode.Space))
            particles?.Emit(10);
    }
}
```

For continuous exhaust, enable looping and emission over time, then test world
space while moving the emitter. As an estimate, live particle population grows
with emission rate multiplied by lifetime. Large transparent particles can also
be expensive because they overlap many screen pixels. `Stop(clear: true)` and
`Clear()` help reset test effects; `Pause()` preserves a different playback state.

## Decals and surface effects

Decals project marks such as impacts onto scene geometry. Author a decal material
and a Decal component for a persistent level mark, or use `Decals.Spawn` for a
runtime hit. Size the projection to the intended mark so it does not reach nearby
unrelated surfaces.

**Example: projectile mark.** Raycast the shot, resolve its surface response, and
spawn the returned decal material at the hit with a finite lifetime and fade.
The [surface response example](../SURFACE_RESPONSES.md#runtime-access) shows the
managed call. Check angled surfaces and edges and cap the number of active marks.
See [decals](../decals.md) for projection behavior and current limits.

## Cloth

ClothComponent simulates a subdivided sheet with gravity, damping, constraints,
wind, optional top-edge pinning, and a floor collision option. Width/Height set
size; Segments X/Y control particle density. Solver Iterations and Constraint
Stiffness influence how strongly the sheet maintains its shape.

**Example: a hanging banner.** Start with the default sheet and Pin Top Edge
enabled. Set its material, place it clear of the wall, and test at low wind
amplitude. Increase resolution only if its silhouette needs finer folds. Adjust
floor offset if using floor collision. That setting is not a general promise of
collision with every scene mesh or animated character.

## Audio emitters, listeners, and environments

SoundEmitterComponent plays an assigned clip: a WAV (PCM 8/16/24/32-bit or float) or an
Ogg Vorbis (`.ogg`) file, decoded once when first loaded. Use spatialization for world sounds
and non-spatial playback for music or UI feedback. SoundListenerComponent defines
the listening position; place the intended listener on the player camera or a
deliberate player audio point and avoid ambiguous multiple active listeners.

**Example: a humming machine.** Import a WAV, assign it to a Sound Emitter on the
machine, enable Looping, Spatialized, and Play On Awake, and start with modest
Volume. Walk toward and around it. If it remains inaudible, check clip assignment,
active emitter/listener, playback state, gain, distance, and the audio device.

**Doppler.** A spatialized sound's pitch shifts with its speed toward or away from the listener. The engine's
strength is gentle (an OpenAL Doppler factor of 0.15, the same on the XAudio2 path). An emitter's **Doppler Scale**
multiplies it for that sound: 1 is the default, 0 turns it off, and 3–5 suits fast vehicles heard from outside (a
jet passing a still camera). The scale applies to the motion *relative* to the listener, so a sound moving with the
listener, such as a car heard from its chase camera, never shifts at any scale. Velocities come from each frame's
movement. A jump faster than 1200 m/s, such as a camera cut or a respawn, counts as a teleport and has no shift.
Spatial sounds normally update 30 times a second. A sound moving faster than 10 m/s relative to the listener updates
every frame, so its pitch and gain glide instead of stepping. The quicker a sound passes, the faster its pitch sweeps
(about 2 × closest distance / speed), so keep cameras that watch fast vehicles pass some distance from their path.
C#: `SoundEmitterComponent.DopplerScale`, and `AirAbsorptionStrength` (how much distance muffles the highs).

Use `PlayOneShot()` for repeatable events such as clicks or impacts, `Play()` for
ordinary playback, and `Stop()`/`Pause()` for their respective transport behavior.
Volume and Pitch can be controlled from C#. Match footstep playback to animation
markers and [surface assets](../SURFACE_RESPONSES.md), rather than spawning an
unrelated timer per sound.

Collider Blocks Audio enables participation in obstruction. Test a wall between
listener and source before building complex interiors.
Occlusion ignores triggers, and hits within 0.3 m of the source, so a sound playing
on a surface (a footstep, an impact) is not muffled by that surface. Turn Blocks
Audio off on character colliders when the listener follows behind a character,
or the character's own body muffles its sounds. `Scene::ComputeAudioOcclusion`
returns the value the audio update uses, for tests and debugging tools. Audio Environment Volume
adds box/sphere regions with presets such as Room, Cave, Forest, and Underwater,
plus blend distance and priority.

**Example: a cave entrance.** Size a Cave volume to the interior, leave a blend
region around the entrance, and compare reverb and filtering while walking in and
out. Tune gain after the acoustic effect is clear. Rendering an underwater view
does not automatically author an underwater audio volume.
