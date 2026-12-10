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
tracing; without one the setting does nothing.

- **Ray Traced Max Roughness** (default 0.3): pixels whose trace roughness is above this keep their environment
  reflection. Reflections fade out over the 0.1 below it.
- **Ray Traced Max Distance** (default 0, unlimited): how far rays travel. An unlimited ray that leaves the scene above
  the horizon sees the sky; with a limit it keeps the environment reflection instead.

`RayTracedReflections` runs before the screen-space trace inside `BasicRenderer::RenderSsr`. Each pixel below the
cutoff casts one mirror ray (`RayTracedReflections.slang`) against `RayTracingScene`, the scene DDGI's hardware rays,
traced shadows and these reflections all share. When DDGI updated the scene this frame, its settings stand. Otherwise
the pass traces draws within 250 m of the camera, or within the max distance, and re-centres every 32 m.

Hits are shaded exactly as DDGI's hardware rays shade theirs (`RayTracedHitShading.slang`):

- the material's mean albedo and emission, or its textures where the device supports textured hits;
- the sun, with a shadow ray and the cloud shadow map;
- local lights, unshadowed;
- the DDGI volume's irradiance where it covers the hit, otherwise the sky's.

A ray that meets a back face, or leaves below the horizon, keeps the environment reflection. Screen-space reflections
run next and refine the result wherever the reflected surface is on screen.

Limitations:

- The traced scene holds static opaque GI geometry only. Skinned meshes, moving objects, transparent surfaces and the
  receiver's own car body appear only through screen-space reflections.
- There is one ray per pixel and no denoiser, so it is meant for smooth lobes. Raise the cutoff only for surfaces
  whose roughness is close to it.
- Hits use their material's diffuse response only (no specular), like DDGI's.

### When it seems to do nothing

The profiler's "Ray-traced reflections" line (also printed by RenderSceneShot) shows "Tracing (N instances)" or why the
pass skipped. Only surfaces in the G-buffer are traced: a material with Alpha Mode Blend renders in the transparent pass
and keeps its capture/sky reflection, even when its alpha is 1. Imported models (Sketchfab glTF in particular) often mark
car paint Blend, so set such materials to Opaque. Surfaces rougher than "Ray Traced Max Roughness" are not traced either;
give glossy paint a clear coat so its coat lobe qualifies.
Any opaque surface below the cutoff is traced, coated or not. Scenes built from photogrammetry-style assets (Sponza,
San Miguel) are almost entirely rougher than 0.3, so expect little change there.

The traced scene is shared: when DDGI traces with hardware rays, reflections reuse the scene DDGI built (this frame or
last, so the effect order does not matter) and reach only as far as DDGI's probe volume; without DDGI they build their
own within "Ray Traced Max Distance" (250 m when 0) of the camera.

## Realtime reflection captures

This is the approach racing and open-world games use for cars: a cube map rendered around the object every frame.
Set an `IblCaptureComponent`'s **Update Mode** to **Realtime** and attach it to the car (or as a child of it).

| Setting | Use |
| --- | --- |
| Projection | **Infinite** for a capture that moves with an object (reflections look it up by direction); **Box** for a room whose lighting changes |
| Faces Per Frame | 1-6 cube faces re-rendered each frame; the default 2 refreshes the whole capture every three frames |
| Exclude Own Hierarchy | Leaves the owner entity and its descendants out of the capture, so the car does not see its own body from inside |
| Resolution | Face size, rounded down to a power of two between 32 and 512; 128 suits a car |
| Far Plane | How far each face renders |
| Size, Blend Distance, Priority, Intensity | As for baked captures: the box where surfaces use it |

`RealtimeReflectionCaptures`, owned by `RhiSceneRenderer`, renders the faces before the view that begins the frame's
command recording, in the same recording. Each face goes through a nested scene renderer with scene effects off,
cascaded shadows of up to 80 m at up to 1024 texels, and captures off, so no capture reflects another. A compute pass
copies each face into a strip. Once all six faces exist, a GGX prefilter (`ReflectionCapturePrefilter.slang`) rebuilds
the atlas in the layout baked captures use (`IblPrefilter.h`), so surfaces read both kinds the same way.

Realtime captures are reflections only. They carry no irradiance, so diffuse light under them stays whatever the sky,
ambient volume, lightmap or DDGI gives (`IblCaptureSpecularOnly` in `BakedEnvironment.slang`). They are not relit
from ambient volumes either: they show the live scene already.

Costs and limitations:

- Every face is a full scene render at the face resolution. The nested renderer and its shader package load the first
  time a scene has a realtime capture, which can cause a one-off hitch.
- Faces do not run DDGI or other scene effects, so interiors seen in a capture are lit by the sky and lights only.
- The nested renderer keeps its own copies of scene-wide GPU data it draws with, such as lightmap and probe atlases.
- Overlay cameras (camera stacks) do not show realtime captures; only the view that begins the frame renders them.
- At most four captures, baked and realtime together, apply to a frame.

## Code map

| File | Role |
| --- | --- |
| `shaders/ReflectionLobes.slang` | Coat encoding, trace roughness, replaceable lobe share |
| `shaders/RayTracedHitShading.slang` | Hit materials and lights, shared by the DDGI hardware trace and reflections |
| `src/raytracing/RayTracedLighting.{h,cpp}` | CPU packing of those lights |
| `shaders/RayTracedReflections.slang`, `src/raytracing/RayTracedReflections.{h,cpp}` | The ray-traced reflection pass |
| `src/reflections/RealtimeReflectionCaptures.{h,cpp}`, `shaders/ReflectionCapturePrefilter.slang` | Realtime captures |
| `scene/components/IblCaptureComponent`, `scene::IblCaptureVolume::Realtime` | Capture settings |

## Tests

- `PlutoGEVulkanRayTracedReflectionTests` (`--ray-traced-reflections`): a mirror floor reflects an off-screen emitter;
  rough floors are unchanged. Skipped without hardware ray tracing.
- `PlutoGEVulkanRealtimeCaptureTests` (`--realtime-captures`, also part of `--ibl-only`): off-screen reflection
  through a realtime capture, exclusion of the owner, an update on the next frame, and unchanged diffuse light.
- `PlutoGEVulkanIblCaptureTests`: realtime capture settings round-trip and build the volume, including the excluded
  hierarchy.
- `--surface-layers`, `--ssr-only` and `--deferred-captures` cover the clear-coat lobes.
