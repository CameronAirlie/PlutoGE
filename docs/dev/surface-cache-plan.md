# Surface cache plan (Flax-style Global Surface Atlas)

Status: steps 1-4 built, 2026-12-08. Follows the [lighting parity programme](lighting-parity-plan.md), whose five steps are done.

| Step | State |
| --- | --- |
| 1 Card layout, allocator, residency | Done (`surfacecache/`, `PlutoGESurfaceCacheTests`) |
| 2 Scene and capture | Done, with the debug views (`SurfaceCacheScene`, `SurfaceCacheRenderer::DrawDebug`, `PlutoGEVulkanSurfaceCacheTests`) |
| 3 Lighting | Done (`SurfaceCacheLighting`); the lamp-behind-a-wall image test is still to do |
| 4 Voxel consumer | Done behind DDGI's **Surface Cache** setting, off by default (`SurfaceCacheGrid`, `SurfaceCacheRenderer`, `VCTRelightSurfaceCache.slang`) |
| 5 Hardware-hit consumer | Done, not run on RT hardware (`DDGIRayQueryTrace.slang`, `SurfaceCacheEmptyLookup`) |
| 6 Reflections | Done: DDGI's Reflection Trace (`DDGIReflectionTrace.slang`, `PlutoGEVulkanDdgiReflectionTraceTests`) |
| 7 Distance-field decision | |
| 8 Extensions | |

## Why

GI rays in PlutoGE compute the light at every hit from scratch:

- **Hardware source** (`DDGIRayQueryTrace.slang`): a shadow ray for the sun, up to 16 local lights *unshadowed*,
  and the probes' own irradiance. Textures are sampled only on devices with textured hits.
- **Voxel source** (`DDGIVoxelTrace.slang`, VCT): light is evaluated at voxel centres (`VCTRelight.slang`) on one
  quantized representative surface per voxel, with local lights unshadowed.

Flax (master `ef78cc6`, `Engine/Renderer/GI/GlobalSurfaceAtlasPass.cpp`) splits this in two. Each object's surface
properties are captured once into an atlas. The atlas is lit in texture space over several frames. A ray hit then
*looks up* light that is already shadowed, textured and multi-bounce. That is the main reason Flax's off-screen GI and
reflections look right on surfaces the camera never saw.

A surface cache gives PlutoGE:

1. **Shadowed local lights** in bounce light. Today a lamp behind a wall still lights the hit.
2. **Texture-accurate bounce on every GPU**, not only devices with bindless textures and 64-bit integers.
3. **Cheaper hits.** A lookup replaces a shadow ray and a 16-light loop per ray. The lighting is amortized over
   frames, and shared by every ray that lands on the same texels.
4. **One radiance source for several consumers**: DDGI probes, the glossy radiance atlas, SSR's miss fallback, and
   the voxel scene's injected light.

## How Flax does it (reference)

From the Flax source (`GlobalSurfaceAtlasPass.cpp`, `Shaders/GI/GlobalSurfaceAtlas.hlsl` and `.shader`):

- **Atlas.** One 2D atlas, 2048² by default (`Graphics::GlobalSurfaceAtlasResolution`), with five layers:
  - emissive (R11G11B10F);
  - GBuffer0 (albedo) and GBuffer1 (normal), in GBuffer formats;
  - lighting (R11G11B10F);
  - depth (D16).
- **Tiles.** Each object gets up to six tiles, one per face of its oriented bounding box, rendered orthographically
  along that axis.
  - Size: the face's extent times 10 texels per metre, scaled down to 0.2 between 20 m and 50 m from the camera.
  - Clamped to 8-192 texels, snapped down to multiples of 8, with 1 px of padding.
  - Faces under 4 texels and objects under 0.2 m radius are skipped.
  - A tile is reallocated only when its ideal size moves by 32 texels or more.
  - At most 500 new objects are added per frame. Above 90% use, the atlas is defragmented by copying, not redrawing.
- **Updates.** Dirty objects are redrawn. Lighting is redrawn on a cadence: every 10 frames for dynamic objects, 200
  for static ones, jittered per light. DDGI bounce light is refreshed every 4 frames.
- **Lighting pass.** `PS_Lighting` lights each tile texel:
  - direct light from each light, with shadows from a Global SDF ray (`RayTraceGlobalSDF`);
  - plus `SampleDDGIIrradiance` times the bounce intensity, so the probes feed the atlas and the atlas feeds the
    probes (infinite bounces).
- **Lookup.**
  - Objects are culled into a 40³ grid of chunks around the camera (`CS_CullObjects`, up to 511 objects per 4³-chunk
    group).
  - At a hit, `SampleGlobalSurfaceAtlas` walks the chunk's objects. It projects the hit into each overlapping tile,
    depth-tests against the tile's depth, weights by how squarely the tile faces the normal, and averages.
  - Missing data shows pink in the debug view.
- **Tracer.** Probe rays march the **Global SDF**: cascaded R8_SNORM clipmaps assembled from per-model SDFs baked at
  import, with 32³ chunks and heightfields for terrain. Flax has no hardware ray tracing path.

## What PlutoGE already has

- **Two ray tracers** behind `IDdgiRaySource`: `VoxelDdgiRaySource` and `RayQueryDdgiRaySource`. There are matching
  light-occlusion sources behind `ILightOcclusionSource`. The surface cache is a *hit-shading* layer, so it
  plugs into both without a new tracer.
- **A per-draw hit record** (`RayTracedInstance`, `raytracing/RayTracedSurface.h`). The record is the natural place
  to name a draw's cards. A hardware hit needs no grid search.
- **Material evaluation outside the camera**: the VCT voxelizer (`VCTVoxelize.slang`) and the GPU-driven bindless
  material table (`BindlessMaterialTable`, `GpuDrivenOpaque.h`). Card capture can draw every material through one
  bindless pipeline.
- **Stable GI draw lists** (`RayTracingScene::InputSignature`, retained packets with `preparationRevision`).
  These say which cards are still valid.
- **Shadows reaching off-screen**: VSM clipmaps around the camera, distant shadow lanes, and the voxel or RT
  occlusion sources for local lights.
- **The DDGI irradiance** the cache needs for multiple bounces, already bound by every hit shader (`DDGICommon.slang`).

What it lacks is a distance field. The plan does not depend on one: steps 1-6 shade hits from both existing tracers.
Step 7 makes an SDF tracer a separate decision.

## Design

New module `engine/render/src/surfacecache/`, one responsibility per file:

| File | Role | Device? |
| --- | --- | --- |
| `include/PlutoGE/render/SurfaceCacheConfig.h` | C++/Slang constants: tile limits, texels per unit, layer formats, grid size | no |
| `CardLayout.h/.cpp` | A draw's cards: the six OBB faces, ideal resolution (distance scaling), keep or refit | no |
| `AtlasAllocator.h/.cpp` | Rectangle packing (skyline, 8-texel granularity), free, defragmentation plan | no |
| `SurfaceCacheScene.h/.cpp` | Cards per traced draw, keyed like `RayTracingScene`; dirty tracking, LRU eviction, budgets | uses the device |
| `SurfaceCacheCapture.h/.cpp` | Orthographic raster of dirty cards into the material layers through the bindless material table | yes |
| `SurfaceCacheLighting.h/.cpp` | Texture-space lighting of scheduled card texels (direct, shadowed, DDGI bounce, emission) | yes |
| `SurfaceCacheGrid.h/.cpp` | Culls card objects into a camera-centred chunk grid for position-only lookups | yes |
| `shaders/SurfaceCacheSampling.slang` | `surfaceCacheRadiance(position, normal, threshold, out coverage)` and `surfaceCacheRadianceOf(object, ...)` | — |
| `SurfaceCacheBinding` | `Describe`/`Bind` for consumers, as `RayTracedSceneBinding` and `VoxelSceneBinding` do | — |

The rules from the parity programme still apply:

- **A layer, not a flag on everything.** With the cache off, nothing is allocated and every consumer shades hits as
  today. Each consumer falls back per hit wherever coverage is low (no card, or a depth mismatch).
- **Extension points stay explicit.** DDGI gets `DdgiHitLighting { Direct, SurfaceCache }` beside `DdgiRaySource`.
  Consumers bind the cache through `SurfaceCacheBinding` and call `SurfaceCacheSampling.slang`. The cache holds no
  consumer-specific code.
- **Pure logic is CPU-tested.** Card sizing, packing, eviction and scheduling have no device dependency.

### Atlas layers

The default is 2048², with 1024² at Low and 4096² at Ultra (a new `GraphicsQualitySettings` row). The layers:

| Layer | Format | Contents |
| --- | --- | --- |
| Albedo | RGBA8 sRGB | diffuse reflectance (base colour less metal), a = coverage (cutouts) |
| Normal | RGBA8 | octahedral world normal (xy); z = whether the texel holds a surface |
| Emission | R11G11B10F | emitted radiance |
| Depth | R16 unorm | depth along the card's axis, 0-1 across the box |
| Radiance | R11G11B10F | lit result: direct + bounce + emission, what consumers read |

Total memory is 18 MiB at 1024², 72 MiB at 2048² and 288 MiB at 4096². Low therefore stays inside the Vega 8 budget
([DDGI cost](../DDGI.md#cost)). Flax's TODOs (block-compressing material layers, folding emission into
albedo) are left as later memory work.

### Cards

- **Which draws get cards:** draws for which `RayTracingScene::Traceable` holds, with a bounding radius at least
  `Surface Cache Minimum Radius`. The default is 0.2 units, as Flax uses; it reuses the
  `rayTracedMinimumInstanceRadius` idea. Draws are kept within the DDGI reach (`RayTracedSceneSettings`).
- **Card sizing** follows Flax:
  - texels per unit times a distance scale (1 → 0.2 between two distances);
  - clamped to 8-192 texels, snapped to 8;
  - refit only past a 32-texel change;
  - faces under 4 texels dropped.
- **Instances** of one draw (foliage, scattered props) each get cards, as in Flax. Shared material cards are an
  extension (step 8).
- **Terrain** uses heightfield cards: a top-down card per terrain tile, captured from the terrain material. Its depth
  is the heightfield, so no OBB faces are needed.
- **Skinned and transparent geometry** get no cards and fall back to today's shading, as the RT scene already excludes
  them.

### Capture

- Dirty cards are rasterized into all material layers at once. Each card has its own viewport and an orthographic
  projection along its axis.
- The draw goes through a capture variant of the GPU-driven bindless pipeline, so one pipeline serves every standard
  material. Shader-graph materials need a capture entry point. The voxelizer already evaluates graphs off-camera; the
  plan reuses its evaluation path.
- Budget: N cards or M texels per frame, nearest first. New objects are capped per frame, as Flax caps them at 500.
- A card is captured again when:
  - the draw's retained packet changes (`preparationRevision`, mesh revision);
  - a texture mean or texture handle changes (the `InputSignature` rules);
  - the card is refit.

### Lighting

Texture-space compute over scheduled texels:

- **Sun:** the VSM clipmap where it covers the texel, otherwise the distant shadow lanes, otherwise one ray through the
  active occlusion source (`ILightOcclusionSource`: voxel march or ray query).
- **Local lights:** the frame's point, spot and rect lights whose ranges reach the card. A card selects them as VCT
  injection selects up to 16 per cascade; the camera's `LightClusterGrid` does not cover off-screen texels. Shadows
  come from the occlusion source, and light profiles use `sampleLightProfile`. This makes bounce light respect walls
  and IES shapes.
- **Bounce:** `ddgiIrradiance(position, normal)` times albedo, from the previous frame's probes. This is the infinite
  bounce loop.
- **Emission** is added last.

Scheduling follows Flax's cadence but is driven by budget:

- cards whose material was recaptured, or that a changed light's bounds touch, go first;
- then a sweep relights every card every *K* frames (static) or *k* frames (dynamic);
- bounce is refreshed every 4 frames.

### Lookup

- **Hardware hits:** the hit record names the draw's card object. `surfaceCacheRadianceOf(object, position, normal)`
  projects the hit into the up to three cards facing the normal, depth-tests, and blends by normal weight. There is
  no grid search.
- **Position-only hits** (voxel marches, SSR, an SDF later):
  - `SurfaceCacheGrid` culls card objects into a 32³-40³ chunk grid around the camera, with object lists in a byte
    buffer, as `CS_CullObjects` does;
  - the lookup walks the hit's chunk;
  - the surface threshold scales with the tracer's tolerance (`IDdgiRaySource::SurfaceTolerance`).
- **Coverage** says how much of the result came from cards. Consumers blend to their current shading by it, so a hit
  on uncaptured geometry is never black.

## Steps

The steps are ordered so that each can be verified on the development GPU (Vega 8, no ray queries) before the next
starts. Only the hardware-hit consumer (step 5) needs RT hardware to verify.

1. **Card layout and allocator (CPU).** `SurfaceCacheConfig.h`, `CardLayout`, `AtlasAllocator`, LRU eviction and
   defragmentation planning.
   - *Tests:* sizing at the distance thresholds, snapping, the refit hysteresis, packing without overlap, free and
     reuse, a defragmentation that preserves contents, and eviction order.
   - *As built:* cards are rectangular (each side from its own face extent), not Flax's squares, so walls waste less
     atlas. `AtlasAllocator` is a shelf allocator with height classes (8-192) that merges freed spans and returns empty
     shelves' rows; `Repack`/`Adopt` plan a compaction. `CardResidency` admits up to 500 new objects a frame, refits past
     32 texels and evicts objects unused for `retainFrames`.
   - When the atlas is full, `CardResidency` first evicts stale objects (not requested last frame or this one).
   - New and refitted objects may then *displace* an object still in use that has not been requested yet this frame.
     Requests come nearest first, so that object lies farther away. Displacement takes the farthest such object whose
     card the new card fits in, and at most `maxDisplacedPerFrame` (64) a frame.
   - An object filling in faces it lacks takes only free space and stale objects.
   - Repacks happen below 90% use, at most once every `repackIntervalFrames` (300) after the first, and list the copies
     (`Moves`).
   - The first version evicted any object not yet requested this frame. In the Basin (6,044 objects, about 1,230
     resident), a face that never fit then evicted every farther object, and those came back next frame. Each frame
     recaptured 64 cards and repacked, costing about 4 ms. `CheckDisplacement` covers the fix: a full atlas settles,
     and a nearer object displaces the farthest one.
2. **Scene and capture.** `SurfaceCacheScene` with the per-frame budget, and the capture pipeline for standard
   materials. Includes a **debug view**: the atlas itself, and card coverage on screen in pink where texels are
   missing, as in Flax.
   - *Tests:* a red quad's card reads back red albedo, its normal and its depth. Recapture after a material change.
     Nothing is recaptured for a static scene over 100 frames.
   - *As built:*
     - `SurfaceCacheObjects` picks the objects: traceable draws (`RayTracingScene::Traceable`), nearest first. Each has
       a box from the mesh's local bounds (`BasicDraw::localBoundsMin/Max`, set with the occlusion bounds), or the
       bounding sphere's cube; flat meshes are widened to 1% of their largest side.
     - Keys hash the buffers, index range and model matrix, because draws carry no stable entity id. Non-instanced
       draws that moved this frame are skipped, so a moving object keeps no cards. Revisions hash the mesh revision,
       the material's `MakeRayTracedInstance` record, its texture handles and the box.
     - `SurfaceCacheScene` drives `CardResidency` and captures up to 64 dirty cards a frame in one pass. It clears
       each card's region, then draws the mesh with an orthographic projection along the face axis.
     - Capture binds the base colour and emission textures to slots, not the bindless table, so it runs on every GPU.
       Shader-graph materials are captured from their mean colours (`RayTracedSurfaceTextures` rules).
     - The layers differ from the table above, because the RHI has no R11G11B10F or R16 formats:
       - emission is RGBM in RGBA8, with a range of `PLUTO_SURFACE_CACHE_EMISSION_RANGE` (64);
       - normal is `n * 0.5 + 0.5` in RGB, with a = coverage;
       - depth is D32F and is sampled.
     - The RHI has no texture copy either, so cards moved by a repack are captured again
       (`CardResidency::Settings::movesKeepContents = false`).
     - The test reads back albedo, normals, padding, RGBM emission and a textured card. Depth is not read back, since
       the readback path is RGBA8 only.
     - The debug views came with step 4, as they read the lookup. They are DDGI **Debug View** options and are drawn by
       `SurfaceCacheRenderer::DrawDebug` (`SurfaceCacheDebug.slang`) over DDGI's output:
       - **Surface Cache Atlas**: the radiance atlas, tone mapped;
       - **Surface Cache Coverage**: the scene in grey where the cache holds a pixel's surface, pink where it does not;
       - **Surface Cache Radiance**: the cache's radiance at each pixel, dark pink where it holds none.

       Card Bounds is not built.
3. **Lighting.** Sun with VSM or occlusion-source shadows, clustered local lights with occlusion and profiles, DDGI
   bounce, emission. Change-driven scheduling.
   - *Tests:*
     - a wall's cache radiance against the analytic sun term;
     - a lamp behind a wall leaves the far side's cache dark, which the hit shading today does not;
     - a light change relights only the cards within its bounds.
   - *As built:*
     - `SurfaceCacheLighting` writes an RGBA16F radiance layer with a compute pass over 8 x 8 tiles of the scheduled
       cards. Each texel's world position comes from its card (`SurfaceCacheCardToWorld`) and its depth.
     - Its radiance is albedo x (direct / pi + DDGI irradiance) + emission:
       - the sun is shadowed by an optional shadow map (`SurfaceCacheLightingInputs::Shadow`, the form of VCT's
         voxel shadow map);
       - up to 16 local lights use VCT injection's attenuation;
       - the bounce comes from `DdgiForwardResources` (`DDGIForward.slang`).
     - `SurfaceCacheRelightSchedule` (CPU-tested) relights the cards captured this frame, then sweeps the rest so each
       card is relit about every 30 frames. After any change of `SurfaceCacheLightingInputs::signature`, the sweep runs
       at the full budget (65k texels a frame) until every card is relit.
     - The sun takes its shadow from the virtual shadow maps where they hold a resident page for the texel
       (`SurfaceCacheLightingInputs::virtualShadows`), else from the shadow map. Distant-shadow lanes are not used.
     - Local lights are shaped by their photometric profiles (`profileAxisLayer`, `profileRight`, the profile atlas).
       When a voxel scene is given, segments from texels to lights farther than two voxels march it
       (`VoxelSceneSampling.slang segmentVisibility`), so walls stop light.
     - `signature` covers only global light (sun, shadows, bounce). Local lights are compared one by one with last
       frame's: a changed, added or removed light makes the cards of every object its range sphere reaches priority
       cards, relit that frame (old and new positions both).
     - `Settings::bounce` turns DDGI's bounce off; consumers that add their own bounce (VCT) use the cache without it.
     - *Tests:* `PlutoGEVulkanSurfaceCacheTests` checks:
       - the analytic sun on a white floor;
       - a point light's inverse-square falloff at three reconstructed texel positions;
       - a shadow map's shadow, emission and dark padding;
       - that a static frame relights one card;
       - that a light out of reach relights no card, and one over a quad relights its two.

       `PlutoGESurfaceCacheTests` checks the card-to-world mapping and the schedule. Profiles, VSM shadows and voxel
       occlusion are not checked on the device. The lamp-behind-a-wall image test is still to do.
4. **Voxel consumer.** `VCTRelight` takes voxel radiance from the surface cache where coverage is high, and keeps
   voxel-centre lighting elsewhere. This is the change that improves every GPU.
   - *Tests:* the existing VCT and DDGI image regressions stay within tolerance with the cache off. With the cache on,
     the red-emitter bounce and the shadowed-lamp case improve. Measure the Vega 8 cost at Low and Medium.
   - *As built:*
     - **Lookup grid.** `SurfaceCacheGrid` rebuilds each frame on the CPU: a camera-centred grid of 16³ chunks, spanning
       the largest voxel cascade. Each chunk lists the resident objects whose world box, widened by the coarsest
       voxel, overlaps it. Each object has a 128-byte `SurfaceCacheObjectRecord` (world-to-local rows, box, six packed
       cards).
     - **Binding.** `SurfaceCacheBinding` binds the grid and the radiance, depth and emission layers at bindings 56-61,
       through command slots 34-39 (the RHI's slots stop at 48).
     - **Sampling.** `SurfaceCacheSampling.slang surfaceCacheRadiance(world, normal, threshold, directOnly, coverage)`
       walks the chunk's objects (32 at most). For each object whose box holds the position, it projects the position
       into up to three cards facing the normal, weighted by facing². It keeps texels that were lit and whose captured
       surface lies up to the threshold behind the position, but no more than half a texel's depth error (more on a
       slope) in front of it. Tolerances use each local axis' own scale, from the world-to-local rows. It returns
       their blend with its coverage.
     - **Behind-surface rule** (2026-12-17). The depth window was symmetric at first, and in box units of the mean
       scale. A position behind a captured surface (inside the object, or past a thin wall) then took that surface's
       light. Voxels straddling a 0.3 roof keep one record normal (`InterlockedMax` picks +X, +Y or +Z), so with
       their centre in the room below they took the sunlit top. Hardware hits, whose threshold grows with
       distance, could take a building's roof for its floors. `PlutoGEVulkanDdgiSurfaceCacheLeakTests` measures a
       sealed one-mesh room under the sun: the cache lit it to 1.28 of the sunlit ground (0.15 without the cache);
       now it adds nothing.
     - **VCT consumer.** `VCTRelightSurfaceCache.slang` is `VCTRelight` with `PLUTO_VCT_SURFACE_CACHE` defined. For
       non-foliage voxels it blends the voxel-centre direct light towards the cache's by coverage. When the record's
       face lies beyond the centre, it looks up the opposite face, the one on the centre's side. The cache feeds VCT
       direct light only: its bounce is off and `directOnly` drops emission, because VCT carries emission and its own
       bounce.
     - **In the frame.** `SurfaceCacheRenderer` runs scene, lighting and grid, and draws the debug views.
       `BasicRenderer::RenderDdgi` updates it before the voxel scene when DDGI's **Surface Cache** is on and the voxel
       source is used. `SurfaceCacheInputs` lights it as voxel injection does: the sun unless Baked, and local lights
       only when injected, scaled by the local light bounce. It adds:
       - profiles;
       - the VSM receivers;
       - the coarsest finished cascade's injection shadow;
       - last frame's voxel scene for occlusion.
     - **Rolling refresh.** While the cache runs, each valid cascade relights one z-slab in eight every fourth frame
       (`VctSlabRegion`), so the voxels follow the cache as it relights. That publishes only the slab; the secondary
       field keeps its gather.
     - **Settings:** DDGI's **Surface Cache** (off by default), **Surface Cache Distance** (0: unlimited) and
       **Surface Cache Minimum Radius** (0.2). They travel in the packet's flags lane and lanes 6.y and 7.x.
     - **Profiler:** RHI Surface Cache, with Capture and Lighting below it. **Frame stats:** `surfaceCache*`.
     - *Measured on the Vega 8* (Basin, DDGI preset, 640 x 360, `--ddgi-scene ... "Surface Cache=1" timeonly=1`): once
       settled, about 0.5 ms for lighting, about 0 for capture, 0.05 ms for the VCT relight and 0.26 ms for voxel
       publication. The image changes by 0.5 levels on average (at most 12), darkening the far hall's ceiling where
       voxel light leaked. The red-emitter and shadowed-lamp image cases and Low/Medium SurvivalGame costs are not
       measured yet.
     - *Tests:*
       - `PlutoGESurfaceCacheTests`: object records, the grid (chunk lists, boundaries, margin, residency) and slab
         regions;
       - `PlutoGEDdgiProbeGridTests`: the settings and debug views round-trip the packet;
       - `PlutoGEVulkanSurfaceCacheTests`: lookups through the debug views (cached radiance, emission, coverage, pink
         where uncached, nothing when disabled).
5. **Hardware-hit consumer.** `DDGIRayQueryTrace.slang` replaces `directLight` and textured sampling with
   `surfaceCacheRadianceOf` where coverage is high, behind `DdgiHitLighting::SurfaceCache`.
   - *Tests:* the CPU tests cover record wiring. Mark the step **unverified until run on RT hardware**, as step 5 of the
     parity programme was.
   - *As built* (renderer parity step 18):
     - The cache now runs whichever ray source DDGI uses: `RenderDdgi` updates it before choosing the voxel scene.
     - `RayQueryDdgiRaySource::SetSurfaceCache` binds the lookup into the trace. Without one it binds
       `SurfaceCacheEmptyLookup`, which reports no coverage.
     - A solid hit blends its direct light and emission towards `surfaceCacheRadiance` (emission included) by coverage,
       with a depth tolerance of half the ray's footprint, at least 5 cm. Foliage hits keep their own shading. The
       volume's irradiance still adds the bounce.
     - There is no separate Hit Lighting switch: DDGI's **Surface Cache** turns it on.
     - Compiled and bound, but not run: the development GPU has no ray queries.
6. **Reflections.** SSR's miss fallback and DDGI glossy radiance gain from steps 4-5 automatically.
   - Add an optional *reflection trace*: one ray (voxel or RT) per rough-enough pixel, shaded from the cache, for
     sharp off-screen reflections. Flax's "software reflections" mode is the reference.
   - *Tests:* a mirror floor beside an off-screen red wall reflects red where SSR misses.
   - *As built* (renderer parity step 18; [DDGI.md](../DDGI.md#reflection-trace)):
     - DDGI's **Reflection Trace** and **Reflection Trace Roughness** (0.5) run a half-resolution voxel march per glossy
       pixel, shaded from the cache where it covers the hit. `DDGIApply` replaces the blocked share of the sky
       reflection with it, in place of the probes' radiance lobe.
     - Voxel source only: hardware rays already have Ray Traced Reflections.
     - The test is `PlutoGEVulkanDdgiReflectionTraceTests` (metal floor, red wall above the screen): 76/0/0 red where
       traced, sky past the wall, and an edge step of 22 against the probes' 5. Its harness has no surface cache, so the
       cache-shaded path was exercised only on Basin.
7. **Decision point: a distance-field tracer.** Measure steps 4-6 on the Vega 8. Build Flax's Global SDF only if the
   voxel tracer stays the quality or cost bottleneck. That work is per-model SDFs baked at import into cooked assets,
   cascaded R8_SNORM clipmaps composed in 32³ chunks, and an `SdfDdgiRaySource` plus `SdfLightOcclusionSource`. The
   cache's position-only lookup (step 2's grid) is already what an SDF tracer needs, so this step adds a tracer and
   changes no consumer.
8. **Extensions** (each optional):
   - **Shared material cards:** albedo, normal, emission and depth are object-space for rigid meshes. Instances of a
     mesh and material could share one capture, with only lower-resolution radiance per instance. This is a large win
     for LakeDistrict-style scenes with about 111k instances.
   - **Block-compressed material layers.**
   - **Persisting static cards** with the lightmap bake.

## Settings and editor

- **DDGI effect:**
  - **Hit Lighting** (Direct / Surface Cache), on by default once steps 4-5 are validated;
  - **Surface Cache Distance**;
  - **Minimum Radius**.
- **`GraphicsQualitySettings`:** atlas resolution, texels per unit, capture and lighting budgets per frame. These are
  ceilings, as every other row is.
- **Profiler:** **RHI Surface Cache / Capture**, **/ Lighting** and **/ Grid** lines.
- **Frame stats:** cards resident, captured and lit; atlas use; evictions.
- **Debug views:** Atlas, Coverage, Card Bounds and Cache Radiance, on the existing DDGI debug selector.

## Risks

- **Concave and enclosed surfaces.** Six box faces cannot see inside a cup or the inner walls of one mesh that is a
  whole room. Flax has the same limit. Depth tests reject such hits, and coverage hands them back to today's shading.
  Large interiors should be split into meshes, which import may suggest.
- **Card count in instanced scenes.** Per-instance cards would overrun the atlas, so step 8's shared cards matter
  there. Until then, the minimum radius and reach keep the count bounded, and the rest falls back.
- **Light leaking through thin walls in texture space.** A card texel is lit at its own position, so it is only as
  good as the shadow lookup there. The VSM covers the camera's surroundings; farther texels use the occlusion
  source's precision (one voxel on the voxel source).
- **Cost on the Vega 8.** Capture and lighting are budgeted, but the first fill after a scene load or camera cut is
  large. Measure it with the cold-launch harness before choosing defaults.
- **Latency.** Light changes reach bounce light after a capture or lighting sweep, as probes already lag. The
  change-driven priority (step 3) keeps it to a few frames for local edits.

## Validation

As in the parity programme:

- build with `PlutoGERhiShaders` and copy the shaders into `runtime/Release/Shaders`;
- run `PlutoGEShaderSizeBudgets` after any lit-shader change;
- run the DDGI, VCT, GPU-driven, light-visibility and light-profile suites at every step;
- commit one step at a time.
