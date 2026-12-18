# Reflections

Reflections on smooth surfaces come from several layers. Each later layer replaces part of what the earlier ones
left, following the environment-specular replacement contract (`ScreenSpaceLighting`). Ordered from broad to precise:

| Layer | Source | Sees |
| --- | --- | --- |
| Sky | Physical sky or flat ambient | Only the sky |
| Reflection captures | `IblCaptureComponent`, baked or [realtime](#realtime-reflection-captures) | Surroundings from one point, prefiltered by roughness |
| DDGI | The probe volume's sky visibility and glossy radiance ([DDGI](DDGI.md)) | Whether the sky is occluded; blurry light along the lobe |
| Ray-traced reflections | SSR's **Ray Traced** option ([below](#ray-traced-reflections)) | Static geometry anywhere, on- or off-screen |
| Screen-space reflections | The SSR effect | Anything on screen, including skinned and moving objects |

A rough surface stops at the layers that suit it. A mirror-like one, such as car paint or a polished floor, uses all of
them.

## Clear-coat reflection lobes

A clear-coated material, such as car paint, has two specular lobes: a smooth coat over a base that may be rougher. Lobe
selection lives in `ReflectionLobes.slang`. The geometry pass writes the coat into the G-buffer: material `.z` holds
the coat factor and coat roughness (`encodeClearCoatLayer`). Pixels whose captures are deferred
(`SurfaceNormalMarks.slang`) still use that channel for capture relighting.

Every reflection pass traces the sharper lobe (`reflectionTraceRoughness`). It replaces only that lobe's share of the
environment reflection (`ReflectionLobes::traced`): the coat's share, plus the base's share where the two lobes are
alike. A rough base under a mirror coat therefore gets mirror-sharp screen-space and ray-traced reflections from the
coat, and keeps its own glossy reflection from the environment. DDGI's reflection occlusion uses the same roughness and
total response.

The material debug view's blue channel now shows the coat code rather than emission.

## Ray-traced reflections

Ray-traced reflections are enabled with the SSR effect's **Ray Traced** setting. They need a GPU with hardware ray
tracing and SSR's Stochastic technique; without either the setting does nothing.

- **Ray Traced Max Distance** (default 0, unlimited): how far rays travel. An unlimited ray that leaves the scene above
  the horizon sees the sky; with a limit it keeps the environment reflection instead.
- SSR's own **Max Roughness** and **Intensity** apply: reflections blur with roughness and fade out towards Max
  Roughness exactly as screen-space ones do. (An earlier "Ray Traced Max Roughness" setting is ignored when loaded.)

Hardware rays are a ray source of stochastic SSR (`IReflectionRaySource`, `screenspace/ReflectionRaySource.h`). Without
one, `SSRStochastic.slang` marches each half-resolution pixel's GGX visible-normal ray against the depth buffer. With
Ray Traced on, `RayTracedReflections` traces that same ray (`SSRStochasticRays.slang` holds the sampling both use)
against `RayTracingScene` and writes the radiance it met. SSR's ray reuse, temporal accumulation and guided upsample then
integrate the lobe for both. Where the screen shows the hit itself (its depth matches), reuse takes the lit scene colour,
which includes moving and skinned geometry; elsewhere it takes the traced radiance, and rays that leave for the sky take
the sky. Rays that miss below the horizon, or meet a back face, keep the environment reflection.

`RayTracingScene` is shared by DDGI's hardware rays, traced shadows and these reflections. When DDGI traces with
hardware rays, reflections reuse the scene DDGI built (this frame or last, so the effect order does not matter) and
reach only as far as DDGI's probe volume. Otherwise they trace draws within 250 m of the camera, or within the max
distance, re-centred every 32 m.

Hits are shaded exactly as DDGI's hardware rays shade theirs (`RayTracedHitShading.slang`):

- the material's mean albedo and emission, or its textures where the device supports textured hits;
- the sun, with a shadow ray and the cloud shadow map;
- local lights, unshadowed;
- the DDGI volume's irradiance where it covers the hit, otherwise the sky's.

Limitations:

- The traced scene holds static opaque GI geometry only. Skinned meshes, moving objects and transparent surfaces
  reflect only where they are on screen.
- Reflections are resolved at half resolution, like stochastic SSR, so mirror reflections are slightly soft.
- Off-screen hits use their material's diffuse response only (no specular), like DDGI's.

### When it seems to do nothing

The profiler's "Ray-traced reflections" line (also printed by RenderSceneShot) shows "Tracing (N instances)" or why it
did not run. Only surfaces in the G-buffer are traced: a material with Alpha Mode Blend renders in the transparent pass
and keeps its capture/sky reflection, even when its alpha is 1. Imported models (Sketchfab glTF in particular) often mark
car paint Blend, so set such materials to Opaque. Surfaces rougher than SSR's Max Roughness are not traced either.

The settings travel in SSR's effect lane 7. Lanes 5.zw of every depth-reading effect hold the camera's clip planes
(`RhiSceneRenderer`), which once overwrote the max distance and capped every ray at the near plane.

## Realtime reflection captures

This is the approach racing and open-world games use for cars: a cube map rendered around the object every frame.
Set an `IblCaptureComponent`'s **Update Mode** to **Realtime** and attach it to the car (or as a child of it).

| Setting | Use |
| --- | --- |
| Projection | **Infinite** for a capture that moves with an object (reflections look it up by direction); **Box** for a room whose lighting changes |
| Faces Per Frame | 1-6 cube faces re-rendered each frame; the default 2 refreshes the whole capture every three frames |
| Face Interval | Seconds between face updates once all six faces exist (0, the default, updates every frame). Each face re-records a scene pass on the CPU, so 1/30 s keeps a car's reflections live at a fraction of the cost on fast machines |
| Exclude Own Hierarchy | Leaves the owner entity and its descendants out of the capture, so the car does not see its own body from inside |
| Resolution | Face size, rounded down to a power of two between 32 and 512; 128 suits a car |
| Far Plane | How far each face renders |
| Size, Blend Distance, Priority, Intensity | As for baked captures: the box where surfaces use it |

`RealtimeReflectionCaptures`, owned by `RhiSceneRenderer`, renders the faces before the view that begins the frame's
command recording, in the same recording (`RhiSceneRenderer::Prepare`, so games that record on the render thread get
them too). Each face goes through a nested scene renderer with scene effects off, two cascades of sun shadows up to 80 m
at up to 1024 texels, no local-light shadows, and captures off, so no capture reflects another. A face starts from the
whole scene, not what the camera sees, and keeps what lies in its own view and spans at least a texel
(`ReflectionCaptureCulling.h`). A compute pass
copies each face into a strip. Once all six faces exist, a GGX prefilter (`ReflectionCapturePrefilter.slang`) rebuilds
the atlas in the layout baked captures use (`IblPrefilter.h`), so surfaces read both kinds the same way.

Realtime captures are reflections only. They carry no irradiance, so diffuse light under them stays whatever the sky,
ambient volume, lightmap or DDGI gives (`IblCaptureSpecularOnly` in `BakedEnvironment.slang`). They are not relit
from ambient volumes either: they show the live scene already.

Costs and limitations:

- Every face is a scene render at the face resolution, recorded on the main thread. Its CPU cost follows the number of
  objects in its view, so a shorter Far Plane helps in dense scenes. The nested renderer and its shader package load the first
  time a scene has a realtime capture, which can cause a one-off hitch.
- Faces do not run DDGI or other scene effects, so interiors seen in a capture are lit by the sky and lights only.
- The nested renderer keeps its own copies of scene-wide GPU data it draws with, such as lightmap and probe atlases.
- Overlay cameras (camera stacks) do not show realtime captures; only the view that begins the frame renders them.
- The 32 captures nearest the camera, baked and realtime together, apply to a frame. A scene holds up to 256
  ([BAKED_ENVIRONMENT_LIGHTING.md](BAKED_ENVIRONMENT_LIGHTING.md#how-many-reflection-captures)).

## Code map

| File | Role |
| --- | --- |
| `shaders/ReflectionLobes.slang` | Coat encoding, trace roughness, replaceable lobe share |
| `shaders/RayTracedHitShading.slang` | Hit materials and lights, shared by the DDGI hardware trace and reflections |
| `src/raytracing/RayTracedLighting.{h,cpp}` | CPU packing of those lights |
| `shaders/RayTracedReflections.slang`, `src/raytracing/RayTracedReflections.{h,cpp}` | Hardware ray source for stochastic SSR |
| `src/screenspace/ReflectionRaySource.h`, `shaders/SSRStochasticRays.slang` | The ray-source seam and the rays both sources trace |
| `src/reflections/RealtimeReflectionCaptures.{h,cpp}`, `shaders/ReflectionCapturePrefilter.slang` | Realtime captures |
| `scene/components/IblCaptureComponent`, `scene::IblCaptureVolume::Realtime` | Capture settings |

## Tests

- `PlutoGEVulkanRayTracedReflectionTests` (`--ray-traced-reflections`): through the adapter's packet (clip planes in
  5.zw included), a mirror floor reflects an off-screen emitter, a 0.35-roughness floor reflects it blurred, and a
  floor beyond SSR's max roughness is unchanged. Skipped without hardware ray tracing.
- `PlutoGEVulkanRealtimeCaptureTests` (`--realtime-captures`, also part of `--ibl-only`): off-screen reflection
  through a realtime capture, exclusion of the owner, an update on the next frame, and unchanged diffuse light.
- `PlutoGEVulkanIblCaptureTests`: realtime capture settings round-trip and build the volume, including the excluded
  hierarchy.
- `--surface-layers`, `--ssr-only` and `--deferred-captures` cover the clear-coat lobes.
