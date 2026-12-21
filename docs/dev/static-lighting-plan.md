# Static lighting plan: baked GI and probes for whole levels (2026-12-17)

Status: Phase 0, Phase 1 (32 resident reflection captures from 256), Phase 2a (multi-page atlas), Phase 2b
(section-owned pages, with banded uploads and section volumes) and Phase 4 (sparse adaptive probe volume) done, plus
the Lighting panel (8ff8f35e: one panel to bake, see status and issues, and pick Draft/Standard/High quality). Phase 3
(GPU baker): lightmap integration and probe volumes on the GPU, and Auto Bake (rebaking as the scene changes), done
and uncommitted; lightmap bakes checked in the editor, Auto Bake not yet seen on screen; the compute denoiser and
progressive preview dropped (results at the end). Remaining work: "Remaining steps" at the end.

PlutoGE already bakes lightmaps (Realtime/Mixed/Baked light modes, shadowmask, directional lightmaps, sky
visibility), ambient probe volumes with a live sky, and reflection captures relit from those volumes
([BAKED_LIGHTING.md](../BAKED_LIGHTING.md), [BAKED_ENVIRONMENT_LIGHTING.md](../BAKED_ENVIRONMENT_LIGHTING.md)). This
plan removes the limits that stop that path from carrying a whole static level the way Frostbite-era games used
precomputed lighting: baked light where nothing moves, realtime work only for what does.

## Current limits

| Limit | Where | Effect |
| --- | --- | --- |
| ~~4 reflection captures per frame~~ (Phase 1: 32 resident, 256 per scene) | `float4 iblSettings[4]` (`SceneLightingParameters.slang`) | No capture per room or street in a city or interior level |
| ~~One lightmap atlas page (default 2048)~~ (Phase 2: pages, streamed with sections) | BAKED_LIGHTING.md "Limits" | Large scenes lower texel density to fit |
| ~~8 probe volumes, uniform grids of at most 16384 cells~~ (Phase 4: one adaptive volume per level, 2M probes) | ambient-probe-grids.md | Dense city coverage means many hand-placed volumes |
| ~~CPU baker~~ (Phase 3: lightmap texels on the GPU, 14-45x; probes 10x) | `bake/BakeKernel`, `lightmap/LightmapBake` | 21 s for RocketLeg (16 threads); minutes for a city |
| Fixed sun | Shadow mask and bounce baked for one direction | No day cycle |
| ~~GI effects still run over baked scenes~~ (Phase 0: Realtime GI Off While Baked) | DDGI/SSGI skip lightmapped pixels but keep their update cost | The performance case for baking is not collected |

## Phases

### Phase 0: baseline and a baked GI tier (small)

- Bake fixed-time copies of an interior scene and a large outdoor one and measure GPU time against the DDGI path:
  opaque pass, GI passes, VGPRs, memory.
- Skip DDGI and SSGI when the scene's baked lighting covers the view, so a baked scene stops paying for realtime GI.
  Moving objects keep their light from the probes.
- Output: a table of the milliseconds the baked path saves, which decides whether the later phases are worth doing.

### Phase 1: clustered reflection captures (medium, done without clustering: see results)

- Capture parameters move from the 4-entry uniform array to a storage buffer; atlases into one prefiltered array
  (32-64 resident captures).
- Per-tile/per-froxel capture lists, built like deferred local lights' tiles. `DeferredSurfaceLighting` reads the
  tile list; forward and glass pipelines read the froxel list.
- Keep box projection, relighting from the probe volume and per-capture blend weights. Keep capture lookups out of
  lightmapped surface shaders (the 128-VGPR cliff, docs/dev/rendering-performance.md).
- Tests: more than four overlapping captures, priority and blending, forward and deferred paths matching
  (`CheckBakedEnvironmentRendering`).

### Phase 2: multi-page lightmaps and streaming (medium)

- **2a (done):** float texture arrays in the RHI. `LightmapRect` gains a page index; `.plutolightmap` version 3 holds
  pages; Max Atlas Pages setting (default 4, older scenes 1). Every page stays resident.
- **2b (done):** pages grouped by scene-streaming section, loaded and unloaded with their geometry. The persistent
  scene's Baked Lighting lists its Streamed Sections and bakes them with it. Each section gets an atlas of its own,
  with rects keyed by the section file's entity IDs, re-keyed when the section loads.
- Tests: file round trip, sampling the correct page, streaming a page in and out (2b).

### Phase 3: GPU baker (large, done: see results)

- The bake integrator on hardware rays over `RayTracingScene`: gather, sky visibility, shadowmask, directionality and
  the à-trous denoiser in compute, with the same results as the CPU kernel.
- The CPU kernel stays as the reference and the fallback for CI and machines without ray tracing.
- Progressive bakes: the editor viewport refines over time; editing one object rebakes the draws near it.
- Tests: CPU and GPU bakes agree within noise, including the existing reference values (3/pi on open ground, the
  box occlusion check).

### Phase 4: sparse adaptive probe volume (large, done: see results)

- Bricks placed automatically from static geometry, dense near surfaces and sparse in open air (as in UE's volumetric
  lightmaps or Unity's adaptive probe volumes).
- Each probe keeps today's data (SH, distance map, sky visibility, sun visibility), so `AmbientProbeSampling` mainly
  changes how it finds the brick.
- Covers terrain, foliage and moving objects across a level and removes the 8-volume / 16384-cell limits. Existing
  grids still load and act as overrides.

### Phase 5: time-of-day keyframes (medium, optional)

- Bake the sun's bounce for K sun directions (6-8 over the day) and blend the nearest two at runtime. The sun's direct
  light and shadows stay realtime (Mixed, All Realtime); the sky is already live.
- Costs K bounce layers; may be limited to probes plus a half-resolution lightmap layer.

### Phase 6: polish (small)

- Lightmap chart seam stitching.
- An L1 SH directional lightmap mode (three layers) so light of different colours from different sides stays separate.
- Baked AO for foliage and instanced meshes, which are never lightmapped.

## Open decisions

- Target scenes: new interior/arena levels, CityDriving, or both. CityDriving has a day cycle, so it benefits fully
  only from Phase 5.
- If bake time is the bottleneck, Phase 3 comes before Phase 2.

## Phase 0 results (2026-12-17)

Scene: Bistro (`S:/PlutoGE/SCGI`, night, 26 lights), copies only, with a camera added (the scene has none; it is
viewed through the editor camera). The baked copy uses Lighting Mode Baked, a Mixed sun, shadowmask, directional
lightmaps and its Ambient Light Volume enabled (inactive in the source scene). Bake: 37.6 s on the CPU (16 threads),
1516 draws, 3208 probes. Benchmark: `PlutoGERuntime --benchmark-project S:/PlutoGE/SCGI/scgi.plutoproject <csv> 300 200
--frozen-render --quality=ultra --window=1920x1080 --upscaler=none --scene=<copy>`, RTX 4070 SUPER.

| Run | Frame (mean) | DDGI | SSGI | Mean luma |
| --- | --- | --- | --- | --- |
| A Realtime, GI on | 8.8 ms | 1.23 ms | 1.62 ms | 15.8 |
| B Realtime, GI off | 5.6 ms | - | - | 27.2 |
| C Baked, GI on | 8.8 ms | 0.63 ms | 1.66 ms | 12.7 |
| C, SSGI disabled | 6.8 ms | on | - | 12.7 |
| C, DDGI disabled | 7.5 ms | - | on | 16.6 |
| D Baked, GI off | 5.9 ms | - | - | 16.6 |
| E Baked, Realtime GI: Off While Baked | 5.9 ms | - | - | identical to D |

Findings:

1. **Baking saved nothing while GI ran** (A = C = 8.8 ms). SSGI kept its full cost (about 2 ms) on the baked scene
   and changed 0.1% of the pixels. DDGI still cost 1.3 ms.
2. **Realtime GI: Off While Baked** (new Baked Lighting setting, built in this phase) saves 2.9 ms of 8.8 (33%).
   New Baked Lighting objects default to it; older scenes load as Alongside Bake.
3. **DDGI over a baked scene darkens it**: C is 25% darker than both D (bake alone) and A (DDGI alone), concentrated
   on lightmapped ground and facades. It looks like occlusion applied twice (DDGI reflection or sky occlusion on
   top of the lightmap's sky visibility). Not investigated yet; it matters only for Alongside Bake.
4. **One oversized draw ruined the whole atlas.** Bistro's static `Floor` is a built-in plane scaled 10 km x 10 km.
   The layout lowered *every* draw's density until it fit: 0.19 texels/m instead of 4. Fixed: such draws are capped
   at a quarter of the atlas and lose density alone (`kMaxTargetAtlasFraction`), and the report names them. The
   rebake reached 2.9 texels/m: still below 4 because the single 2048 page is full. That is Phase 2's case.
5. **Bake time is not the bottleneck at Bistro's size** (19-38 s). Phase 2 (pages) before Phase 3 (GPU baker).
6. Lighting coverage at the benchmark view: everything lightmapped except the 16 draws whose generated lightmap UVs
   fall outside 0..1 (ironwork) and the moving sphere.

Not yet measured: an interior with many captures (Phase 1's case) and a large outdoor scene. CityDriving has a day
cycle, so it is Phase 5's case.

## Phase 2a results (2026-12-17)

Same Bistro copy, Max Atlas Pages 4, Realtime GI Off While Baked.

| Bake | Density | Atlas | Bake time | GPU memory | Frame (same session) |
| --- | --- | --- | --- | --- | --- |
| One page | 2.9 texels/m | 1995x1976 | 37.6 s | 94 MB | 3.9 ms (GPU 3.90) |
| Pages | 4 texels/m | 2 pages of 2048x2048 | 49.2 s | 201 MB | 3.9 ms (GPU 4.03) |

- The run E scene measured 5.9 ms in Phase 0 and 3.9 ms in this session, with the same build settings, so frame
  times compare only within one session.
- The final image changed little: 1.1% of pixels differ by more than 8 of 255. The lightmap debug view shows no
  page mix-ups.
- Seven draws are now capped instead of three. The cap is a quarter of a page, and more draws pass it at 4 texels/m.
- The file and GPU cost scale with pages × layers: three layers of 2048² RGBA16F is 96 MB a page.

## Phase 2b results (2026-12-18)

Design decisions:

- **Who bakes a section: the persistent scene.** Its Baked Lighting lists Streamed Sections (scene references, a list
  of scene pickers in the inspector). Bake Lighting loads each section, so their geometry and lights take part with the
  scene's. Each section's draws go into an atlas of their own. The output lives in the persistent scene
  ("Lightmap Sections") and the section files are never rewritten. A section's lighting depends on the scene around it,
  so its bake belongs to that scene.
- **The rect key is the section file's entity ID, not an index.** Entity IDs are already stable across saves of the
  section file. Streaming already remaps them when it adopts a section, so `Scene::AdoptSectionEntities` now returns
  that remap and `BakedLightingComponent::AttachSection` re-keys the section's rects with it. This removes the blocker
  2a named without a new key scheme.
- **Fixed slots in one texture array.** Shaders and draw records are unchanged. Every slot has the bake's page size
  (the largest page of any atlas in it); smaller pages sit top-left with rects scaled to the slot. The scene's own
  pages take the first slots and sections take the first free run, so loading or unloading a section never moves
  other rects and never rebuilds other meshes' commands. The renderer rewrites only the changed slots
  (`UpdateTexture` now takes RGBA16F single-level arrays) and re-creates the texture only when the slots outgrow it,
  or fill under half of it.
- **The atlas is read off the game thread.** `SceneStreaming::Load` finds the section's bake, and the worker that reads
  the scene file reads the `.plutolightmap` too. Activation only attaches it and uploads the slots.

Verified: `PlutoGEBakedLightingTests` (residency and streamed-section bake, including cross-section shadowing and slot
reuse), `PlutoGEVulkanRhiTests --lightmap-debug-views` (a slot written in place on the GPU, read through moved rects),
and the existing streaming, lightmap layer, shadowmask and linked-model persistence suites. Not yet tried in the editor
by hand or on a real streamed level: no project streams sections yet, so there is no benchmark of upload hitches or
memory saved.

Follow-ups, done the same day:

- **Upload without a stall.** `IRenderDevice::WriteTextureLayerRows` writes rows of one array slice without waiting
  for the GPU. `RhiSceneRenderer::WriteLightmapSlots` writes a section's new slots about 16 MB per frame, and the
  scene's own or already-visible slots whole. A grown texture is created empty with spare slots, so the first section
  no longer copies every page in one frame. Draws must never read a half-written slot: the renderer marks finished
  slots in a `LightmapUploadLedger` shared through the residency, and `SceneStreaming` keeps the section in Ready
  (pages reserved, `BakedLightingComponent::ReserveSection`) until they are all uploaded, then loads its entities with
  their rects. Fallbacks: nothing waits without a renderer (server, tests); after 120 frames the section loads anyway
  and its rects publish when the upload completes (`PublishUploadedSections`). Verified by
  `PlutoGEVulkanStreamedLightmapUploadTests` (real frames: a 32 MB slot takes two) and the ledger checks in
  `PlutoGEBakedLightingTests`.
- **Section volumes.** Ambient Light Volumes inside section files are baked with the level and stored in "Lightmap
  Sections" (version 2) by file entity ID; `ApplySectionVolumes` gives them their probes as the section loads. A bake
  of the ambient volumes alone now loads the sections too, so the persistent scene's volumes see their geometry. This
  is uniform volumes, not Phase 4's paged bricks: the probes stay in memory with the persistent scene, and sections'
  volumes count towards the renderer's eight.
- **Warning.** A section whose static meshes the active bake does not cover logs why it has no lightmaps.

Still open: a real streamed level to measure activation delay and memory saved; two renderers on one scene share the
ledger (the slower may read a slot a few frames early).

## Phase 1 results (2026-12-18)

Design, as built (user's choice: a texture array filled by a GPU copy):

- **Parameters stay in the frame uniform.** The four-entry arrays grew to `PLUTO_MAX_IBL_CAPTURES` (32,
  `ReflectionCaptureConfig.h`, shared by C++ and Slang), with `iblParameters` (count, slot resolution). The frame
  uniform is 16 KB at most (static_assert in `BasicRenderer.cpp`). A storage buffer was not needed at 32.
- **One RGBA16F `Sampler2DArray`** (binding 27, replacing bindings 27-30): slots of 2S x 6S, captures in the top-left
  corner of a slot. `ICommandContext::CopyTextureToLayer` (Vulkan: `vkCmdBlitImage`, same size, converting formats)
  copies an atlas into its layer only when the layer's capture or revision changes. The deferred recorder replays it;
  the async compute context refuses it.
- **Resident set.** The scene holds 256 captures. `RhiSceneRenderer::SelectResidentCaptures` takes the 32 nearest the
  camera (distance to the box) among those ready to draw, in scene order, before draws are built. Reflection previews
  in the editor now name captures by scene index and the renderer maps them to slots, so a preview never shows the
  wrong capture.
- **Shaders.** No per-capture weight array, which would cost registers. `CaptureBlend` iterates captures most
  specific first with a running coverage and stops at full coverage. `iblCaptureMask` tests the 32 boxes once per
  pixel, and every loop visits only the set bits. Without the mask, 32 captures cost 9.1 ms in the benchmark, because
  each of the lit shader's several capture loops tested all 32 boxes.
- **GPU prefilter for baked captures** (`BakedCapturePrefilter`): the CPU prefilter took 585 ms per 256-texel
  capture (146 ms at 128). That was tolerable with four captures but would stall about 18 s for 32. The realtime
  captures' compute prefilter now builds baked atlases too, in RGBA16F (half the old RGBA32F memory), recorded in
  `Prepare` before the frame. Atlases are kept for 600 frames after leaving the resident set. The CPU path remains
  for packages without the shader.

Benchmark (Vega 8, 1080p, editors closed, `--reflection-capture-bench`, two repeats agree within 0.02 ms):

| Setup | Opaque pass |
| --- | --- |
| No captures | 1.80 ms |
| 4 captures | 3.41 ms |
| 32 captures, room quadrants | 5.53 ms |
| 32 overlapping, all covering, 3 m blends (worst case) | 21.2 ms |

These are remeasured (2026-12-18, two repeats within 0.01 ms). The first figures (1.88, 2.88, 4.85 and 30.5 ms, and
the before-the-mask 3.30 and 9.12 ms) came from a benchmark camera whose projection was not reverse-Z, so the depth
test kept the farthest surfaces. Only the comparisons within that set hold.

First frame with 32 new 256-texel captures: 0.32 s, against about 18.7 s for the CPU prefilter. 29 ms when they are
cached.

Not done, by measurement: per-tile/per-froxel lists. 32 room captures cost 3.7 ms over no captures.
The remaining slow case is deep soft overlap, where every capture with weight needs a radiance sample, and tiling
would not remove that. Clustering is the next step if a real level shows capture cost dominating.

Verified:
- `--ibl-only`: 41 captures with the covering one in a late slot at a smaller resolution; preview mapping; GPU/CPU
  prefilter parity at five roughness values.
- `--deferred-captures`, `--realtime-captures`, `--transparency-only`, the full `PlutoGEVulkanRhiTests`
  run, and the IBL capture, baked lighting, streaming, deferred capture, lightmap layer and shadowmask suites.
- The editor, runtime, server and RenderSceneShot build.

Not verified:
- `PlutoGEBakedEnvironmentLightingTests` (antivirus link lock).
- A real interior level, or the editor by hand (Capture Budget now goes to 256; previews of captures outside the 32
  show red).
- Memory on a level with many 256-texel captures: 192 MB for a full array, plus cached atlases.

## Phase 4 results (2026-12-18)

Design, as built (user's choices: compact per-probe data with distances only, and the whole level resident). User
documentation: [ADAPTIVE_PROBE_VOLUMES.md](../ADAPTIVE_PROBE_VOLUMES.md).

- **Component.** `AdaptiveProbeVolumeComponent`: an axis-aligned box with Probe Spacing, Detail Levels (1-4), Probe
  Budget, the grids' bake settings, Blend Distance, Sky Lighting and Reflection Occlusion. The bake is stored in a
  `.plutoprobes` file the scene references (`Baked Data`), saved by the editor after a bake like lightmap atlases.
- **Bricks.** 4 x 4 x 4 probes spanning 3 x 3 x 3 cells; refinement factor 3; every probe on the finest lattice, so
  shared border probes are baked once. Nodes refine where static triangles pass within one finest cell (a
  triangle-box SAT test). Over budget, every level's spacing widens just enough to fit (a step from the measured
  excess, then three bisection steps), keeping the levels. The first version dropped whole levels (spacing x3) and on
  Basin fell back to a uniform 4.5 m grid.
- **Probe data.** 25 RGBA16F texels (about 220 bytes with the index): L2 SH, sky and sun visibility, relocation offset
  and validity in the SH texels' alpha, then 64 half-float ray distances. No hit normals: visibility is the grids'
  distance-only path. The per-probe bake is the grids' `BakeProbe`, factored out of `BuildProbeVolume`.
- **Stitching.** Border probes next to a coarser brick take that brick's interpolated SH and visibility, so light is
  continuous across a change of level.
- **GPU.** Index (R32Uint, binding 28) and data (RGBA16F, binding 29), uploaded whole when the bake changes; four frame
  uniform lanes (`adaptiveProbe[4]`). Block entries carry the brick's level in their top two bits, and bricks are
  aligned to their size, so the lookup is two dependent index reads and then the eight probe indices. Grids composite
  first and override; the adaptive volume fills what they leave, in the forward path, the deferred probe resolve and
  shadowmask sun visibility.

Benchmark (Vega 8, 1080p, `--adaptive-probe-bench`, eight-room corridor, every probe valid and unoccluded):

| Path | Grid, 0.5 m (12,348 probes) | Adaptive, 0.5 m, 3 levels (38,134 probes, 8 MB) |
| --- | --- | --- |
| Deferred probe resolve, trace | 1.76 ms | 1.95 ms |
| Forward opaque pass | 13.7 ms | 13.3 ms |

Remeasured after fixing the benchmark camera, which was not reverse-Z and drew the farthest surfaces. On that camera,
the visibility rewrite took the trace from 2.34 to 2.03 ms and the forward pass from 16.1 to 14.1 ms.

Visibility was 0.8 ms of the first version's 2.34 ms trace: per-texel octahedral wraps, normalizes and address
divisions. The probe's address is now computed once, and the clamped cell's directions without wrapping.

A real level (ThirdPersonProject Basin, fitted to its static meshes, 544 x 58 x 542 m, `RenderSceneShot --bake-ambient
--fit-adaptive 0.5 3`): 205,480 probes in 6,785 bricks, 3 levels, the budget widening 0.5 m to 4.2 m (37.8 m coarsest),
43 MB. Bake 54 s: geometry collection 12 s and BVH 26 s (shared by every bake), layout about 15 s over 32.7 million
triangles (several budget attempts), probes 2.8 s. Ground-covering levels are where bricks cost most: each brick keeps a
slab at least three cells thick around the terrain.

Verified:
- `PlutoGEAdaptiveProbeVolumeTests`; `PlutoGEBakedLightingTests` with the end-to-end bake; `PlutoGEVulkanRhiTests
  --adaptive-probes` and `--ibl-only` (forward and deferred against a CPU mirror of the shader); the full
  `PlutoGEVulkanRhiTests` run; the IBL capture, component registry, shadowmask and deferred capture suites (grid
  bakes after the `BakeProbe` refactor).
- The editor, runtime, server and RenderSceneShot build.

Not verified:
- `PlutoGEBakedEnvironmentLightingTests` (antivirus link lock).
- The editor by hand: the inspector, Bake Probes, saving `.plutoprobes` after a bake, the viewport box. (Loading a
  component's file back is tested in `PlutoGEAdaptiveProbeVolumeTests`.)
- Basin's adaptive lighting on screen, or its GPU cost (only the corridor benchmark was timed).

Follow-ups, all done:
- Fog reads the adaptive volume's sky visibility (ab38ac58). That work also fixed fog's frame prefix, misread since
  Phase 1 raised the capture count.
- Probe debug spheres show adaptive probes, include the live sky, and spend their limit only on probes in front of the
  camera (b63d8bf1).
- Bricks page with streamed sections. A node refined only for sections' geometry becomes a fallback brick, drawn while
  none of its sections is loaded. The bricks refining it page in with a section (`AdaptiveProbeTextures`: free pages,
  rewritten records and index entries, no re-creation). The `.plutoprobes` format is now version 2. Both textures were
  also created with a full mip chain they never read; they now have one level.
- The layout's triangle pass runs on all cores, and shared probes are found with a flat hash table. A
  200,000-triangle, 2-million-probe plan went from about 750 to about 160 ms: the probe table from 440 to 116 ms, the
  triangle pass from 52 to 35 ms on mesh-ordered triangles. On randomly ordered triangles the threaded pass is slower,
  because merging the workers' maps costs more than it saves.

## Phase 3 results (2026-12-21, uncommitted)

User documentation: [BAKED_LIGHTING.md](../BAKED_LIGHTING.md) "GPU baking".

Design, as built:
- **Scope.** Only the per-texel integration moved: Baked lights' direct light, the shadow mask, sky visibility, gather
  paths with bounces and directionality. Rasterisation, the à-trous denoiser and dilation stay on the CPU (together
  well under a second on Bistro). Probe volumes and captures still bake on the CPU.
- **One device.** `render::GpuLightmapBaker` runs on the host's own Vulkan device, not a second one: the backend loads
  device functions into volk's global table, and DLSS can wrap the device in a Streamline proxy, so two devices in one
  process are not safe. The bake thread queues jobs; the device's thread records them in `Pump` within a ray budget
  (32 M rays per pump), and chunks of 65,536 texels come back through `QueueBufferReadback`. The editor pumps between
  frames (`EditorShell`, beside `StartPendingLightingBake`); the synchronous `SceneBaker::Bake` pumps on its calling
  thread. A cancelled bake abandons its future at once; the baker drops the job at the next pump. Sessions' GPU memory
  is only freed on the device's thread (in `Pump`, or in the baker's destructor).
- **Same integrator.** `LightmapBakeIntegrate.slang` is a line-by-line port of the CPU `Integrator`: the same hash,
  radical inverse, Cranley-Patterson rotation, per-texel rotation of the sky directions, cosine sampling, light paths,
  soft-sun cone, `SkyVisibilityAccumulator` and variance estimate, seeded by the atlas index. So CPU and GPU agree
  texel by texel, not just in the mean.
- **Scene.** `bake/GpuBakeScene` packs the bake's triangles into four buckets (casting/non-casting x opaque/masked), a
  BLAS each; TLAS instance masks let shadow rays skip non-casting geometry, and masked buckets are non-opaque and
  alpha-tested in the ray query loop. Albedo textures go as RGBA8 with the CPU's channel rules, the sky as the
  cubemap itself (nearest) or a 128² per face table of the physical sky (bilinear).
- **Shader graphs.** Graph materials run the renderer's bytecode interpreter (`ShaderGraphEvaluation.slang`) at each
  hit, with the CPU's sampling rules (wrap/clamp, nearest, texel-centre offset, sRGB slots, the material prologue). A
  first version shaded graph triangles from samples at their corners: fast, but RocketLeg's triplanar, alpha-tested
  ArenaNet then let through far less sky (sky visibility 0.217 against 0.277).
- **Edge samples.** Texels snapped to a chart's edge sat exactly in the plane of the surface the triangle meets there
  (the bottom row of a wall in the floor, 1,429 RocketLeg texels). With a hit distance minimum of 1e-7, whether their
  downward rays hit the floor was rounding: the CPU's Moller-Trumbore let them through, the hardware's watertight
  test did not. Samples are now pulled a ray epsilon inside every edge (CPU and GPU alike), which also stops that
  leak on the CPU: against the old CPU bake it darkens RocketLeg's contact rows (wall bottoms, goal and pitch
  borders), 7% of texels by more than 10%, and lowers mean sky visibility from 0.2771 to 0.2750.

Bake times (RTX 4070 SUPER, Ryzen 7 9700X with 16 threads, Release, pipeline cache warm; the lightmap stage):

| Scene | CPU | GPU | Speed-up |
| --- | --- | --- | --- |
| Bistro (2.83 M triangles, 2 pages, 1 baked light) | 50.1 s | 3.7 s (2.7 s after the passes below) | 14x (18x) |
| RocketLeg (108,600 triangles, 7,184 graph triangles, physical sky) | 58.0 s | 1.3 s (1.1 s) | 45x (52x) |

A bake's first GPU run after the shader changes also compiles the pipeline (2-3 s). Packing the GPU scene on the CPU
(`BuildGpuBakeScene`) costs Bistro 1.1 s more; it took 2.4 s until the texture buffer was sized once rather than
re-reserved per texture. Bistro's whole bake (geometry, BVH, layout, probes, lightmaps) is 7.5 s of wall time against
52.7 s.

Parity, per texel before denoising (a temporary in-process check that integrated every texel on both):
- RocketLeg, 682,803 texels: sky visibility agrees everywhere within 2 of 64 rays (none off by more than 0.05);
  irradiance differs by more than 10% on 0.67% of texels, both ways (1,802 brighter on the GPU, 1,438 on the CPU,
  0.06% of the total), single gather paths that part ways after a bounce and then catch or miss a thin emissive strip.
- Bistro atlases: irradiance p99 difference 0, 0.007% of texels more than 10% off; mask and sky identical.
- RocketLeg atlases (after denoising): irradiance 0.63% of texels more than 10% off, sky visibility 0.004%; means
  0.03541 against 0.03544 and 0.27731 on both.

Verified:
- `PlutoGEVulkanGpuLightmapBakeTests` (new: CPU/GPU parity on two scenes, cancel); `PlutoGEBakedLightingTests`,
  `PlutoGELightmapLayerTests`, `PlutoGEBakedEnvironmentLightingTests`, `PlutoGEMapBakeTests`,
  `PlutoGEEditorLightingPanelTests`, `PlutoGEVulkanIblCaptureTests` after the edge-sample change.
- The editor and RenderSceneShot build.

Not verified:
- Machines without ray queries (the fallback path is the CPU code as before; `Create` returns why).
- Very large scenes' GPU memory: the CPU fallback on an allocation failure has not been triggered for real.

Editor check on screen (2026-12-21, scratch copy of RocketLeg): Bake Lighting and Ctrl+Alt+B integrate on the GPU,
the progress bar moves, Cancel Bake stops at once ("The last bake was cancelled"), Use Baked shows a result matching
the Realtime view's overall light. It found two problems, both fixed:
- **The editor ran at 3-8 fps during a bake.** Each GPU thread integrated a whole texel, so any dispatch lasted at
  least one texel's work (100 ms at Standard, several hundred at High) however few texels it covered, and the ray
  budget could not shorten it. Each chunk now runs in passes, each a share of every texel's sky directions and gather
  samples (about 64 rays per thread), with running sums in the texel's result record between passes; the sequences
  depend only on the sample index, so the results are bit for bit those of one pass. `SetFrameBudget(1/30)` then
  scales the rays per pump from the time between pumps. A High bake: 9.1 s at 3-8 fps before, 6.9 s at about 30 fps
  after. Headless, the passes are faster too (RocketLeg 1.24 to 1.11 s, Bistro integration about 2.4 to 1.25 s).
- **The first bake of a session waited about 3 s** for the pipeline to compile. The editor now creates the baker
  (whose pipeline compiles on the device's compile threads) when the open scene has Baked Lighting.

CPU stages around the GPU, after the GPU made them the larger share (Bistro, before -> after):
- The BVH is built on the bake thread, beside packing the GPU scene, instead of in `PrepareSceneBake` on the
  editor's thread: the editor's preparation 2.4 -> 1.0 s. Probes and the CPU integrator wait for it
  (`LightmapBakeInput::awaitAcceleration`); GPU integration never does.
- Dilation and half-float packing run on every core: 755 -> 290 ms, the same atlas.
- Packing the GPU scene: 2.4 -> 1.1 s (texture buffer sized once; vertices in parallel).
- Whole bake wall time 6.7 -> 5.5 s. Lightmap stage: rasterise 0.40 s, GPU integration 1.25 s, denoise 0.66 s,
  dilate and pack 0.31 s.

Robustness: a session whose buffers or acceleration structures cannot be created (out of device memory, or a buffer
over 2 GiB, which every desktop GPU binds but not more) fails its jobs, and those bakes integrate on the CPU; exceptions
in the device thread's pump become job failures instead of reaching the host's frame loop.

Not done, by decision:
- **The denoiser in compute.** It takes 0.66 s on Bistro, but by then the results are on the CPU: moving it means a
  round trip of the whole atlas (positions, normals, owners, values and variances: some 500 MB for Bistro's 8.4 M
  texels) for perhaps 0.4 s. Worth it only if the integration's results stay on the GPU, which would also move
  dilation and the atlas build there.
- **A progressive preview.** A coarse pass shown first pays off when bakes take minutes; at 1-6 s it does not.

Probe volumes on the GPU (done after the on-screen check):
- `LightmapBakeIntegrate.slang` gained a second entry point, `probeMain` (module `LightmapBakeProbes`): `BakeProbe`
  line for line, with the lightmap kernel's tracing, materials and lights. The 64 placement directions and the
  quadrature (with the environment's radiance per direction) are uploaded, so the GPU traces the CPU's exact rays.
- `GpuLightmapBaker::Session::BakeProbes` shares the texels' queue, chunks (16,384 probes, results 1,184 bytes each in
  a buffer that exists only while probes bake), per-pass shares of the quadrature, frame budget and cancel. A probe's
  running SH, sky and irradiance sums live in its result record between passes; placement and the distance map run in
  the first pass, the sun and Baked lights in the last.
- `SceneBaker` sends a volume's probes in batches of 32,768, two in flight (results never all in memory), converts
  them in parallel, and applies the volume's own inside test; grid and adaptive volumes both. Failure falls back to the
  CPU loop; so do probe diagnostics. GPU probes need no BVH, so they bake while it builds; only the CPU fallback
  waits. The GPU session now opens for probes-only bakes too (the editor's Bake Probes, `--bake-ambient`).
- Bistro with an Adaptive Probe Volume over the town (0.5 m asked, 3 levels: 210,310 probes in 7,140 bricks): probes
  0.19 s against 1.92 s, the probe stage 0.97 s against 3.6 s, the whole probes-only bake 2.9 s against 4.5 s. The
  files differ in 0.5% of their half floats, nearly all by rounding: one probe of 123,105 valid changes validity, sky
  and sun visibility are identical, SH differ in a few hundred halves by an ulp, distances in 1% (10 grazing hits more
  than 10% off).
- The parity test found that a probe starting exactly on a face or edge is a tie CPU and GPU break differently; the
  test's volumes sit off the scene's lattice.
- Basin could not be re-measured: its scene names a library artifact that is no longer on disk (the project needs a
  reimport, which writes into it). `--fit-adaptive` on Bistro spans 14 km (its 10 km floor plane) and runs out of
  memory in the layout on both paths (the CPU's bad_alloc, a crash with the GPU scene also resident): a layout limit,
  not a baking one.

Rebaking as the scene changes: Auto Bake (done; the user asked for the industry-standard behaviour):
- Modelled on Unity's Auto Generate (Unreal and Godot rebake only on request and show lighting as out of date): an
  opt-in setting, saved with the scene on its Baked Lighting object (so a scene without baked lighting never bakes by
  itself, and a team shares the choice), shown as a checkbox under the Lighting panel's status and in the inspector.
- `EditorShell::UpdateAutoBake`, once a frame: a key (`ComputeAutoBakeKey`: the lighting fingerprint, the bake
  settings, streamed sections and the probe volumes' boxes), checked four times a second. When it differs from what the
  lighting matches, and has been still for a second with no mouse button held, a full bake starts at the panel's
  quality. A change under a running Auto Bake cancels it (quietly: no report) and the next starts after edits settle.
  Cancel Bake, and a bake that fails or cannot start, count as done for that key, so nothing retries in a loop. A scene
  opens matched to its saved bake when the saved fingerprint agrees.
- Results stay in memory: no atlas or `.plutoprobes` files, no scene save, no reflection capture placement (which
  saves the scene). The scene is marked changed. `SaveSceneToPath` writes the atlas and adaptive probes first
  (`SaveAutoBakedLighting`), because the scene file names only saved atlases: a scene saved without them would load
  with no lightmaps. Closing without saving keeps the last saved bake.
- Tests: Auto Bake persistence (`PlutoGEBakedLightingTests`); the panel test draws the new controls. The scheduling is
  editor-shell code with no test harness: not yet seen on screen.

## Remaining steps

Verification of what is built:
1. ~~See Auto Bake on screen~~ done 2026-12-21 (scratch RocketLeg): toggle, edit, settle, editing during a bake,
   undo, save and reopen all behave. Found and fixed on the way: the editor locked the scene during an Auto Bake
   (it now stays editable; a change, or Play, cancels it and drops its results); the bake became an undo step, so
   Ctrl+Z took the lighting back while Auto Bake thought it current; an edit in a bake's last 250 ms could be
   stamped up to date. The Lighting panel gained a setup guide (docs/BAKED_LIGHTING.md, The Lighting panel).
2. ~~See a probes-only bake on the GPU in the editor~~ done 2026-12-21 (Bake Probes Only: "Baking probes on the
   GPU", 3960 cells). Found: its scene save skipped an Auto Bake's unsaved atlas (the scene got the new fingerprint
   with the old atlas file) and left the scene marked changed; both direct saves now write those files first and mark
   the scene clean.
3. A machine without ray queries (or a forced failure) and a real out-of-memory fallback, both still untested.
4. Basin: reimport the project (writes into it: the user's call), then re-measure its 205,480-probe volume.

Fixes found on the way:
5. ~~The adaptive layout runs out of memory on huge boxes~~ fixed 2026-12-21: the planner proves a spacing over
   budget before allocating (largest triangle inside the box over a brick's largest cross-section, and a per-worker
   cap on marked bricks), then widens as before. Bistro's `--fit-adaptive 0.5 3` now bakes in 3.4 s, at a 73 m
   finest spacing: the fit itself is the problem. ~~Fit without outliers~~ done 2026-12-21 as automatic probes (below):
   `FitAutomaticProbeBounds` gives Bistro 132 x 44 x 127 m at 1.33 m. Add Adaptive Probe Volume starts from that box
   once it is baked; `--fit-adaptive` still fits mesh bounds (it has no triangles to hand).
6. DDGI over a baked scene darkens it about 25% against bake-only and DDGI-only (suspected double occlusion; see
   Phase 0 results).

Done 2026-12-21 at the user's request (no volume as a constraint; "baked lighting is pixelated"):
- **Automatic probes** (docs/ADAPTIVE_PROBE_VOLUMES.md, Automatic probes): with no Adaptive Probe Volume placed, every
  bake fits an adaptive probe volume to the static geometry without outliers and the Baked Lighting object keeps it
  (`<scene>_AutoProbes.plutoprobes`). Placed volumes are optional overrides; Ambient Light Volumes are legacy local
  overrides. The old fallback, a uniform grid in an Ambient Light Volume object the bake created, is gone (kept as
  `SceneBakeSettings::AutomaticProbes::Grid` for the grid tests). Shadowmask status and automatic reflection captures
  read adaptive probes too. Bistro: 231,085 probes, 49 MB, 0.2 s on the GPU.
- **Pixelated lightmaps**, three causes found on RocketLeg and Bistro, each fixed:
  - bilinear reads showed texel steps on baked shadow edges: bicubic B-spline filtering, 4 bilinear taps per layer,
    on by default (Lightmap Filter; the panel's "Smooth lightmap filtering");
  - large draws were capped at a quarter of the page: RocketLeg's arena floor baked at 1.57 texels/m (64 cm texels).
    With more than one page a draw may now fill a page when that keeps half its density; a 10 km plane keeps the
    small cap. Scenes saved before Max Atlas Pages still load with 1 page, and the report now says to raise it;
  - fireflies from small emitters (Bistro's coloured bulbs) spread into texel-sized blotches by the denoiser: a
    despeckle pass first (a texel over 3x every same-surface neighbour), mean brightness within 0.3%.

Done 2026-12-21, second round (user's Bistro: "still pixelated", two warnings it could not fix, "baked looks different
to realtime"):
- **Duplicate Baked Lighting**: the scene held two. The first was switched off on 12-17, so a lighting setting created
  a second; switching the first back on put it in use again. Both wrote `bistro.plutolightmap`, so whichever had not
  baked last showed garbled light. `Scene::EnsureBakedLighting` now switches a switched-off one back on (editor and
  `SceneBaker`); the panel shows "switched off" (**Switch On**) and duplicates (**Keep First / Second**,
  `EditorShell::KeepOnlyBakedLighting`).
- **Baked vs realtime**: the user's sun was Baked, so its shadows were lightmap texels and static surfaces had no sun
  highlights. Guide step 3 now treats a Baked sun as optional and offers **Make Sun Mixed**. With a Mixed sun and
  "Every object" shadows, Bistro's street matches realtime closely. Remaining differences: alpha-tested foliage
  (hedges bake blotchy; probe-lit they match) and the 10 km ground plane (20 m texels, so its bounce is too bright).
  Behind the level, the backs of one-sided facades are black: a lightmap stores one side.
- **Anti-aliased shadow mask** (and Baked lights' direct shadows): rays over the texel's footprint
  (`TraceBakeTexelLightVisibility`, CPU and GPU). 14% partial texels in Bistro's mask; bake 17 to 23 s.
- **Fixable warnings**: Light With Probes (unusable UVs, cut-out meshes), Use Lower Lightmap Scale (oversized draws).
  Overlapping lightmap UVs are now detected (grid raster, more than 10% covered twice); cut-out lightmapped meshes are
  reported (Bistro: 124).
- Still open: the leftover full-level Ambient Light Volume in the user's Bistro hides the automatic probes (delete
  it); the ground plane should be split or lit from probes.
  Draft quality (32 samples) stays blotchy on dim surfaces by design; Standard is clean.
- Not yet seen on screen: the panel's Automatic probes controls and Smooth lightmap filtering checkbox (checked through
  `PlutoGEEditorLightingPanelTests` and its rendered panel only).

Making Auto Bake cheaper on large scenes:
7. Gather the scene for a bake off the editor's thread (about a second's pause on Bistro, every Auto Bake).
8. Rebake only what changed: draws whose charts see the changed objects, and probes near them (the plan's original
   "editing one object rebakes the draws near it"); keep the GPU scene between bakes and update changed instances.
9. Watch sky changes too (Physical Sky, environment map), for Auto Bake and the Out of date status.

Later phases:
10. Phase 5, time of day (optional): bounce baked for 6-8 sun directions, blended at runtime.
11. Phase 6, polish: chart seam stitching, an L1 SH directional lightmap mode, baked AO for foliage and instances.
12. The open decision on target scenes (new interiors and arenas, CityDriving): CityDriving's day cycle needs Phase 5.
