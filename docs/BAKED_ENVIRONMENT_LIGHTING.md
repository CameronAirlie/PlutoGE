# Baked environment lighting

Baked ambient volumes ([ambient-probe-grids.md](ambient-probe-grids.md)) and reflection captures give low-end GPUs
ambient light, reflections and occlusion for well under a millisecond. Three additions keep them correct when the sky
or time of day changes:

| Feature | What it fixes | Where to set it |
| --- | --- | --- |
| **Live sky** | Baked volumes no longer freeze the sky at bake time. They follow the current physical sky, including time of day and night. | Ambient Light Volume > **Sky Lighting** |
| **Sky reflection occlusion** | Glossy surfaces indoors stop reflecting a sky their probes cannot see. | Ambient Light Volume > **Reflection Occlusion** |
| **Capture relighting** | Captures darken in corners their capture point could not see into, and follow the live sky. | Reflection Capture > **Relight From Ambient Volume** |

All three are on by default. They need no post-processing effect, so they work on every graphics preset, including
Low, which disables SSAO, GI and SSR. For a low-end target, combine them with material ambient occlusion maps and
contact shadows. SSAO and DDGI can be enabled on higher presets and work alongside them.

Static geometry can also be lightmapped, with baked shadows and bounce light, while lights choose Realtime, Mixed or
Baked modes: see [BAKED_LIGHTING.md](BAKED_LIGHTING.md). **Scene > Lighting > Bake Lighting** bakes lightmaps and
ambient volumes together. Moving objects take baked light from the ambient volumes described here.

## Using it

Captures can also be **Realtime**: re-rendered while the scene runs, reflections only, for moving objects such as
cars. See [Reflections](REFLECTIONS.md#realtime-reflection-captures).

1. Add an **Ambient Light Volume** around the playable space and a **Physical Sky** to the scene.
2. Leave **Sky Lighting** on **Live** and click **Bake This Volume**. The inspector shows `Sky: live`.
3. Place reflection captures as usual. **Relight From Ambient Volume** is on for each one.
4. Change the sun direction or time of day. Volumes and captures follow without a rebake.

Settings:

- **Sky Lighting** (`Live`, `Baked`). Live stores only how much sky each probe sees; the renderer applies the current
  sky. Baked keeps the sky radiance as it was during the bake. Use Baked when the sky never changes and you want the
  bake to stay exactly as it was. A scene without a physical sky (an environment map) is always baked. Changing the
  mode requires a rebake; the inspector says so.
- **Reflection Occlusion** (0–1, default 1). How strongly the probes' sky visibility darkens reflections of the sky.
  It applies immediately, without a rebake. Lower it if a volume's coarse probe spacing darkens reflections near
  windows.
- **Relight From Ambient Volume** (reflection capture, default on). Turn it off for captures that must look exactly as
  captured, such as a capture of an emissive sign.

Scripts and code: `AmbientLightVolumeComponent::SetSkyLighting`, `SetReflectionOcclusion`,
`IblCaptureComponent::SetRelightFromAmbient`, and `SceneBakeSettings::probeLiveSky` for bakes without components.

### Fog inside volumes

Volumetric fog is lit by the whole sky unless it lies inside an ambient volume baked with sky visibility. There, each
fog point takes the share of the sky the volume's probes see, interpolated between the eight nearest probes (no
normal and no surface visibility tests: fog is a medium), and composited over overlapping volumes as surfaces are. A
cave or a closed room therefore holds dark fog, while fog under open sky is unchanged. Only volumes with typed
descriptors (every volume the scene renderer prepares) take part. Code: `shaders/FogAmbientVolumes.slang`; test:
`PlutoGEVulkanFogAmbientVolumeTests` / `PlutoGEOpenGLFogAmbientVolumeTests`.

## How it works

**Live sky.** The baker traces the same rays as before. A ray that leaves the scene is now recorded as sky
visibility, not added to the probe's SH. Visibility is stored per probe as a linear function of the surface normal:
`visibility(n) = w + dot(xyz, n)`, the cosine-convolved L1 SH of which directions reach the sky. For a probe above open ground it
is 1 facing up, 1/2 facing sideways and 0 facing down; in a sealed room it is 0. Each frame the CPU projects the physical sky
into L2 SH (`render/SkyIrradiance.h`) with the same sky model the baker samples. It reprojects only when the sky or
its sun changes. The shader adds `scale * visibility(n) * sky(n)` to the probe's SH light. `scale` is π times the
bake's bounce strength, so a live bake matches a baked one under the sky it was baked with: an unoccluded probe facing
up reproduces it to within a few percent (`PlutoGEIblCaptureTests`).

Only light arriving straight from the sky is live. Light bounced from surfaces, including the sun's bounce, stays as
baked. The factorisation `∫visible sky ≈ visibility × ∫sky` is exact for open probes and uniform skies, and close for
the smooth skies a physical sky produces.

**Sky reflection occlusion.** The probes' interpolated visibility is evaluated along the reflection's dominant
direction (GGX, leaning towards the normal for rough lobes) and scales the sky part of the environment reflection.
The reflection target's alpha keeps the remaining sky share, so DDGI's reflection occlusion only acts on what is left.

**Capture relighting.** Inside a volume, each capture's reflection is scaled by the luminance of the volume's
irradiance over the capture's own irradiance at the surface normal (Lazarov, *Getting More Physical in Call of Duty:
Black Ops II*, 2013). The factor is limited to 4: a capture made at night and shown at noon stays dimmer than it
should. Capture under representative lighting.

**Cost.** Sky visibility is packed into the spare `.w` channels of the SH rows the shader already loads, so it costs
no extra texture reads. The live sky adds nine uniform reads per pixel. On the forward path, which Low uses, there are
no extra passes. With the deferred probe resolve (layouts with albedo and indirect targets, for example with SSAO),
the half-resolution trace writes a second target with sky visibility. The composite then reads the environment
reflection and writes the adjusted one to a target that SSR and DDGI read. A layout without an environment reflection
target gains one in that case.

Lightmapped surfaces take their diffuse light from the lightmap, so only the reflection terms remain for them. A
lightmap with a sky visibility layer (BAKED_LIGHTING.md) holds those too, and its surfaces read nothing from the
volumes. For older bakes without it: when the resolve applies the reflection terms, lightmapped pixels defer them too (`SurfaceProbeReflections` in `SurfaceNormalMarks.slang`):
the trace evaluates the grid at half resolution and the composite upsamples only sky visibility and capture relighting
(`reflectionGridAt`), adding no irradiance. Without that resolve they sample the grid in the forward pass. A forward
grid sample is the most expensive path in `BasicLit.slang`: on RocketLeg at 2008x1188 on a Vega 8 it cost about
12 ms of a 28 ms opaque pass when every lightmapped pixel took it.

### How many reflection captures

A scene holds up to 256 reflection captures (`scene::kMaxIblCaptureVolumes`), baked and realtime together. Each frame
uses the 32 nearest the camera (`PLUTO_MAX_IBL_CAPTURES`, `ReflectionCaptureConfig.h`), measured to their boxes, so
an interior can have a capture per room. `RhiSceneRenderer::SelectResidentCaptures` picks them before draws are built
and keeps the scene's order (most specific first), which is the order the shaders blend them in.

- **One texture array.** Every resident capture's atlas is copied into one RGBA16F array of 2S x 6S slots, S being
  the largest resident capture's resolution rounded up to a power of two (`BasicRenderer::PrepareCaptureArray`,
  binding 27). The copy is a GPU blit (`ICommandContext::CopyTextureToLayer`), made only when a slot's capture or its
  revision changes. Smaller captures sit in the top-left corner of their slot.
- **GPU prefilter.** Baked captures are GGX-prefiltered on the GPU by the realtime captures' compute shader
  (`BakedCapturePrefilter`, `ReflectionCapturePrefilter.slang`), recorded before the frame that first needs them.
  The CPU path (`BuildIblPrefilterAtlas`) takes about 0.6 s per 256-texel capture and now runs only when the shader
  package lacks the prefilter. The two agree within half-float precision (`--ibl-only`).
- **Retention.** A baked capture's atlas stays in memory for 600 frames after it leaves the resident set, so captures
  at the edge of the set don't rebuild each time they return.
- **Per-pixel cost.** The shaders test the resident boxes once per pixel (`iblCaptureMask`). Each blend after that
  visits only the captures that contain the point, and stops once they cover it fully (`CaptureBlend`).

Cost on a Ryzen 5700G's Vega 8 at 1920 x 1080, opaque pass, in an interior corridor of eight rooms
(`PlutoGEVulkanRhiTests --reflection-capture-bench`):

| Captures | Opaque pass | First frame (atlases built) |
| --- | --- | --- |
| None | 1.80 ms | |
| 4, two rooms each | 3.41 ms | |
| 32, a quarter room each (0.5 m blends) | 5.53 ms | 0.32 s for 32 new 256-texel captures, 29 ms when cached |
| 32 all covering every pixel, 3 m blends | 21.2 ms | |

Keep blend distances short where captures overlap. Every capture that still has weight at a point costs a radiance
sample, so many deep, soft overlaps are the slow case. Memory: each resident slot is 2S x 6S RGBA16F, 6 MB at
S = 256, so 192 MB for 32 slots. Each cached baked atlas takes the same again until it is released.

There is no per-tile or per-froxel capture list. The per-pixel mask was enough for the benchmark above. A clustered
list is the next step if a scene's capture cost dominates.

### Deferred capture reflections

Under reflection captures a lightmapped surface's diffuse light stays its texels'; only its reflection changes. On
Vulkan, when lightmaps hold sky visibility, those surfaces leave the capture blend to a screen-space pass: the
capture term of `DeferredSurfaceLighting`, decided by `DeferredCapturePolicy`. It shares the pass with deferred local
lights (docs/dev/deferred-local-lights.md), so a frame deferring both reads the G-buffer once. Their pipelines (`kSurfaceDeferredCaptures`) still weigh the
captures, which is box tests on uniforms. They scale the sky reflection by the coverage the captures leave and mark
covered pixels in the normal's alpha (`SurfaceNormalMarks.slang`). The pass then adds coverage times the blended,
relit capture reflection to the scene colour, and to the environment reflection target when there is one. It runs
straight after the geometry pass, over the screen tiles where eligible draws meet a capture's box
(`DeferredCapturePixelRegion`).

Relighting needs the luminance of the pixel's lightmap texel, which the G-buffer did not hold. It travels in the
material target's z, the emission strength that only the material debug view shows. It is log-encoded in 8 bits
against the brightest relighting capture's mean radiance (`encodeCaptureRelight`, `CaptureRelightReference`), 1/16
stop apart and dithered. Code 0 means the pixel has none.

Eligible draws are lightmapped standard materials, opaque or alpha-tested, without clear coat, sheen or transmission
(`DeferredCaptureEligible`). Others blend captures in place. The point is the surface shader's registers, not its
arithmetic (docs/dev/rendering-performance.md, "Surface specialisation"). `PLUTO_DEFERRED_CAPTURES=0` or
`BasicRenderer::SetDeferredCaptures` turns the pass off for comparisons.

## Code map

| Piece | File |
| --- | --- |
| Bake data | `scene/BakedProbeVolume.h` (`skyVisibility`, `skyIrradianceScale`) |
| Authoring and persistence | `AmbientLightVolumeComponent`, `IblCaptureComponent` (volume bake data version 3; 1 and 2 still load) |
| Baking | `SceneBaker.cpp` `BuildProbeVolume` |
| Sky projection and visibility maths | `render/SkyIrradiance.h` |
| Atlas packing, per-volume parameters | `RhiSceneRenderer.cpp` (`AmbientVolumeSky`), `AmbientProbeVolumeParameters` |
| Probe sampling | `AmbientProbeSampling.slang` (`DiffuseGridSample`, `liveSkyRadiance`) |
| Reflection terms | `BakedEnvironment.slang`, used by `BasicLit.slang` and `DiffuseProbeResolve.slang` |
| Deferred resolve | `DeferredProbeIrradiance` (reflection pipelines and output target) |
| Deferred capture reflections | `DeferredSurfaceLighting.{h,cpp,slang}` (`DeferredCaptureTerm`), `DeferredCapturePolicy.h`, `encodeCaptureRelight` in `BakedEnvironment.slang` |
| Capture residency and array | `RhiSceneRenderer::SelectResidentCaptures`/`BuildBakedCapture`, `reflections/BakedCapturePrefilter`, `BasicRenderer::PrepareCaptureArray`, `ReflectionCaptureConfig.h`, `iblCaptureMask`/`CaptureBlend` in `BakedEnvironment.slang` |

To extend: new per-probe data goes in the atlas (`PLUTO_AMBIENT_PROBE_ROWS`; rows 6–9 still have free `.w`
channels). New per-volume data goes in `AmbientProbeVolumeParameters` (`worldToGridRows[2].w` is free). New
reflection terms belong in `BakedEnvironment.slang`, so the forward and deferred paths stay identical. Natural next
steps:

- A live sun bounce: bake the directional light's bounce into its own SH and scale it by the current sun colour and
  intensity.
- Baked per-vertex AO for small-scale occlusion without SSAO.

## Tests

- `PlutoGEBakedEnvironmentLightingTests`: visibility maths, sky projection against brute-force integration, the
  projection cache, scene lighting, and volume and capture persistence, including version 2 bakes.
- `PlutoGEIblCaptureTests` (Vulkan and OpenGL): live bakes leave the sky out of the SH. Sealed rooms see no sky. Live
  reconstruction matches a baked-sky bake. Mode changes ask for a rebake.
- `PlutoGEVulkanIblTests` / `PlutoGEOpenGLIblTests` (`CheckBakedEnvironmentRendering`): live sky brightness, enclosed
  probes, baked mode, sky reflection occlusion at strengths 0, 0.5 and 1, and capture relighting. Each check runs on
  the forward path and the deferred resolve, and the two paths must agree.
- `PlutoGEDeferredCaptureTests` (CPU): the policy, eligibility, the pass's screen region and the relight reference.
  `PlutoGEVulkanDeferredCaptureTests` (`DeferredCaptureChecks.h`): deferred captures and the exact shadow mask against
  the forward path on a lightmapped scene under shadowmask, with two overlapping captures, one relighting and fading
  out.
- `PlutoGEVulkanIblTests` (`CheckIblRendering`) also covers 41 captures, where the one covering the receiver is resident
  in a late array slot at a smaller resolution than the others. It also checks that a reflection preview maps its
  scene index to that slot, that a capture outside the 32 previews as rejected, and that the GPU and CPU prefilters
  agree at roughness 0.02 to 1.
- `PlutoGEVulkanRhiTests --reflection-capture-bench`: the interior capture benchmark above. It is not a test.
