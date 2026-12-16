# Virtual shadow maps

Status: GPU-driven directional VSM is the current RHI default. Spot shadows also use VSM. Resource budgets
and compatibility limitations still apply. September 2026.

## Selecting the shadow method

Directional lights default to Virtual Shadow Maps. An explicitly saved Cascaded
selection stays Cascaded; lights without a saved method inherit VSM. The choice
and update budgets are serialized as component properties and shared between
editor and runtime through `scene::ApplyDirectionalShadowSettings`. Direct RHI
callers use `BasicLighting::shadowMethod`.

The RHI implementation supports Vulkan and OpenGL through explicit storage-buffer,
compute, indexed-indirect and shader-clip-distance capabilities. Active VSM never
allocates or falls back to cascades. Unsupported devices, missing shaders,
draw-chunk overflow, and shadow-casting vertex-deforming or masked shader graphs
disable directional shadows with a profiler diagnostic. Non-casting ones only
receive: planning reads the coverage depth prepass, which evaluates their graphs
exactly, so they disable VSM only when planning must draw receiver depth itself. Opaque fragment-only graphs and
standard texture alpha masks are supported. Select Cascaded explicitly when
needed.
This directional shadow-method setting does not select point/spot shadow paths.
See [default behavior](VSM_DEFAULT.md).

## Architecture and frame sequence

`VirtualShadowMaps` owns clipmap policy, GPU resources and VSM pass recording. `BasicRenderer` supplies immutable mesh revisions, draw signatures and a mesh-submission callback. Scene properties are translated separately from renderer implementation. Shared constants and data layouts live in `VirtualShadowConfig.h` and `VirtualShadowCommon.slang`.

1. Render current-frame receiver depth, including alpha-masked receivers. With the depth prepass, `BasicRenderer` renders its coverage depth first and passes it to `Prepare` instead whenever it contains every receiver (graphs reading scene textures are excluded from it), so receivers are rasterized once per frame; the result is identical. Reconstruct visible world positions in compute and select levels using pixel footprints. Atomically mark and compact unique page requests, including the shadow filter guard.
2. Use world-stable fine clipmaps (four up to a 256 m shadow distance, more beyond it; see [VSM in dense foliage](dev/vsm-dense-foliage.md)), each representing a 16,384-square virtual map with 128-square pages, plus a coarse root level covering the outer fine level's extent. Absolute light-space coordinates preserve cached content while the camera scrolls. Projection changes invalidate affected content; depth recentering uses hysteresis. A turning directional light renders a second, incoming clipmap behind the presented one (see [Light turns](#light-turns)).
3. Retain requested resident pages in a runtime-sized pool (256, 576, or 1024 pages). Directional root coverage reserves 64 pages when enabled; each active spotlight reserves four coarse pages. Directional and local fine requests share the remaining capacity; an incoming clipmap takes only what they leave spare. Allocation stays GPU-driven. New pages take free slots in order: slots holding no usable depth, then pages unrequested for at least 32 frames, then pages unrequested more recently. Pages drop out of the request set for a frame whenever jitter moves receivers across a level boundary, so taking slots in index order overwrote them and redrew them when they came back (see [VSM in dense foliage](dev/vsm-dense-foliage.md#page-reuse-order)).
4. Compute page content signatures from intersecting caster chunks. Signatures cover mesh revisions, transforms/instances, submesh ranges, bounds and alpha material inputs. Caster movement, removal and changed materials invalidate affected content. Unknown bounds conservatively intersect every page. Each caster chunk serves a set of levels (all of them unless it is a LOD variant), and caster/page membership records are page-major, so the waves planning a page read them contiguously. A record holds the frame it was evaluated and the caster's model mask (8 bytes); it stays valid until the caster's generation or the page's epoch moves past that frame.
5. Select dirty updates using an age-aware GPU sort. Overdue pages precede new coarse coverage, dirty resident content, new fine coverage, and last the incoming clipmap's pages (coarse first), which still age into the overdue class. Pages whose moving casters changed do not queue: they redraw those casters over the cached static layer in the same frame, on an allowance of their own (see [Motion updates](dev/vsm-dense-foliage.md#motion-updates)). Page and triangle budgets normally bound work; the configurable oversized-page escape admits one aged expensive page to guarantee progress. Generate caster/page lists and indexed-indirect arguments on the GPU. Clear only dirty physical tiles with a generated depth-clear draw, then instance each caster chunk across its selected pages. Hardware clip distances confine geometry to each physical tile.
6. Publish new mappings after rendering and resource barriers. Lighting checks filter-footprint residency and tries coarser VSM coverage when fine pages are missing. Dirty resident pages retain usable depth while deferred; new or reassigned pages remain invalid until rendered. No cascade filter runs while VSM is active.

Surface, fog and glass-fog shading use VSM coverage. Missing volume depth
conservatively suppresses directional scattering. Voxel GI retains a separate
volume-space injection shadow map, not a cascade fallback. Persistent maps and
asynchronous diagnostics are independent: no CPU readback determines allocation
or submission. See [exclusive VSM rendering](vsm-exclusive-shadow-path.md).

## Light turns

Every directional page is drawn for one light direction, so any change of direction gives every clipmap level a new projection epoch and invalidates all of its pages at once. Rendering them again under the page and triangle budgets takes several frames. Previously receivers showed missing or coarse shadows meanwhile, which was a visible flash every time a day cycle stepped the sun.

`VirtualShadowLightTransition` (`VirtualShadowLightTransition.h`, CPU only) now turns the clipmaps instead:

1. The presented clipmap (level slots `0..root`, the only one receivers sample) keeps the old direction. An incoming clipmap for the new direction occupies slots `PLUTO_VSM_INCOMING_BASE..`. Each incoming level mirrors its presented counterpart's grid, texels and caster LOD masks.
2. The incoming clipmap is requested from the same receiver depth, planned, scheduled and rendered by the ordinary GPU passes, but it gets only the pool capacity and update budget the presented clipmap and spot lights leave spare. A light turn therefore never costs on-screen coverage.
3. The publish pass counts requested incoming pages without depth (`PLUTO_VSM_STATS_INCOMING_PENDING`). When a completed GPU frame from after the turn began reports zero, the next frame promotes the clipmap. The reset pass moves incoming pages to their presented levels and releases the old ones. The presented clipmap takes the incoming projections exactly, so the pages and their caster memberships stay valid.
4. The turn's target is fixed while it is in progress. A light that keeps moving is followed one completed turn at a time.

Shadows trail the light by the frames a turn takes, while shading turns at once. Some cases cut over immediately and invalidate everything, as before:
- turns of 15° or more (`MaxTransitionDegrees`, for example a time skip or teleport);
- a jump of that size during a turn;
- the first frame, a cleared cache or a pool resize.

A turn still incomplete after 240 frames (`MaxTransitionFrames`, when the pool or budgets cannot hold both clipmaps) is promoted anyway. The profiler statistics `lightTurnInProgress`, `lightTurnFrames` and `incomingPending` show transitions.

Cost: while a turn is in progress, requests and planning cover both clipmaps, and the incoming pages render within the existing budgets. A step costs no more rendering than an immediate invalidation; the work is spread over more frames. Level-indexed GPU tables (page table, request mask and lists) hold 26 levels instead of 17, about 1.6 MiB more. Caster reach culling (`DirectionalShadowReach`) uses the light's current direction. It is conservative and applies only to skinned casters or scenes over the chunk limit, so a turn's sub-degree lag does not drop casters in practice.

`PlutoGEVirtualShadowClipmapTests` covers the transition state machine and the two-clipmap projections. `--vsm-only` on both RHI executables turns the sun 0.5° with one page update per frame and requires the shadowed pixel to stay shadowed on every frame until the turn completes by residency.

## Surface level transitions

Directional surface shadows blend adjacent resident clipmaps across the outer
10% of a clipmap window and as the receiver footprint approaches the next
resolution threshold. The depth-request pass uses the same transition rule and
requests both filter footprints in that band. Each level keeps its own
receiver-plane correction, texel-scaled bias and filter; blending their visibility
avoids a sudden change in shadow edge width at the level boundary.

Only the immediate resident neighbour participates. Missing pages retain the
existing coherent coarse fallback; they are never blended as lit samples. The
legacy **Shadow Cascade Blend Distance** setting does not control VSM transitions.
The transition band adds page requests and a second surface filter where both
levels are resident, within the existing pool and update budgets.

Validation (14 October 2026): Vulkan and OpenGL `--shadows-only` pass,
including a magnified clipmap-edge regression. That regression fails with the
previous surface shader (both probes remain in the fine-level diagnostic colour)
and passes with blending. OpenGL validation used an isolated SSAO depth-shader
override removing its unused `GL_EXT_samplerless_texture_functions` requirement;
the unchanged startup path otherwise fails on this driver. Vulkan
`--vsm-performance` also passes cache, update-budget and submission checks.

## Performance controls and instrumentation

Directional-light properties expose **VSM Page Updates per Frame** (default 64, range 1â€“256) and **VSM Triangle Budget per Frame** (default 1,000,000, range 1â€“16,000,000). These normally limit atlas updates; an enabled aged oversized-page update may exceed the triangle budget. Counters report the actual submitted work; receiver depth and ordinary scene rendering are additional work. Deferred pages may retain older resident depth or use coarser VSM coverage. Large meshes should have accurate bounds and useful submesh or LOD granularity.

There is one indexed-indirect command per caster chunk, rather than one CPU command per caster/page pair. Shadow clusters contain up to 1024 triangles and 16 instances; the whole-draw fallback uses up to 64 instances; GPU page instancing still incurs actual geometry work, which the triangle budget bounds. The implementation supports up to 8192 chunks; its buffers grow with the chunks a scene needs rather than to the limit. Each frame uses the finest chunking that fits (`SelectVirtualShadowChunking`): mesh clusters with coarser LODs for coarse levels, then clusters alone, then each draw whole with each of up to 16 models planned separately, then whole draws of up to 64 models. A scene with more caster chunks than whole draws fit first drops rigid casters outside the directional shadow reach (`DirectionalShadowReach`, otherwise applied only to skinned casters, so small scenes keep stable page caching); if the casters in reach still exceed capacity, that frame uses cascaded shadow maps and the profiler reports "Cascaded shadow maps (fallback: more casters in reach than VSM accepts)" and the rigid casters dropped. Large maps should instance repeated scenery (foliage) so they stay within the VSM budget.

### CPU preparation

`VirtualShadowMaps::Prepare` reuses the whole previous preparation when every packet is immutable
(`BasicDraw::preparationRevision`) and unchanged. Otherwise:

- **Caster packets** keep their page chunks (index ranges, instance subsets, cluster bounds and the merged-cluster
  plan) by preparation revision, not by their position in the caster list. Casters entering or leaving the list as the
  camera moves (shadow distances, LOD changes) only rewrite list positions: the caster record, its indirect command
  and its batched draw record. A changed packet rebuilds alone. A content check (mesh, range, transform and instance
  array) guards against a revision reaching another draw. Unrevised packets rebuild every frame.
- **Batched page draws** read their models from a record heap (`GpuRecordHeap`, `ChangedBufferRecords.h`). Each
  packet's models upload once, when it is first prepared, and keep their place while it stays prepared. Released
  ranges are reused only after frames in flight finish. Unrevised packets rewrite their range in place where it
  differs. Unbatched page draws and receivers keep their per-chunk uniforms.
- **Receivers** are prepared, and count against the 4096-chunk limit, only when planning renders receiver depth itself.
  With the coverage-depth prepass they cost nothing, so a large visible list cannot exceed the VSM capacity.
- A chunk's page-signature identity is derived the same way whether its packet was rebuilt or reused. Arena meshes
  previously changed identity between those two paths, which dirtied their pages once more.

`--vsm-performance` covers packet reuse across list moves, single-packet rebuilds and idle-frame reuse.

The physical D32 atlas and companion R32 attachment occupy 32, 72, or 128 MiB in total, depending on the selected pool tier.
Page tables, requests, caster lists, indirect arguments, receiver targets and
uniforms add further allocations; use the profiler's resource estimates.
Disabling VSM releases its resources. Active VSM should report zero allocated
cascade targets, hits and updates.

GPU scopes distinguish receiver depth, GPU planning and atlas rendering. The profiler reports current CPU submission counts separately from delayed GPU statistics: requested/resident/dirty/updated/deferred pages, hits, evictions, overflow, nonempty indirect draws, caster/page pairs and triangles. Diagnostic readbacks reuse staging buffers and existing frame completion; unavailable readback slots skip a sample without adding a wait. Vulkan post-processing now exposes individual effect timings as well as inclusive parent scopes. Do not sum parent and child scopes.

## Historical implementation measurements

The captures and validation notes below describe earlier revisions, including
the former cascade fallback and opt-in behavior. They are retained as measurement
history, not current setup instructions. Current behavior is described above and
in [VSM defaults](VSM_DEFAULT.md) and the [exclusive-path report](vsm-exclusive-shadow-path.md).

### Supplied performance capture

The supplied 582Ã—507 capture reported 39.17 ms average frame time, 47.33 ms GPU frame time, 24.53 ms GPU VSM time, 7422 caster/page pairs, 21,887,083 VSM triangles, 7883 shadow draw calls, 256 dirty pages and zero cache hits. This motivated depth-based requests, stable clipmaps, GPU indirect submission, bounded updates and cheaper missing-page filtering. The same capture reported 19.96 ms post-processing GPU time, so optimizing VSM alone cannot establish an overall frame-time target. Presentation fence waits reflect outstanding GPU work and should not be treated as a separate additive rendering cost.

These changes are not a measured before/after result for that scene. Use the same camera, content, debugger state, resolution and effects when comparing captures. Per-effect timings now make the post-processing contribution easier to isolate.

The synthetic 120-caster Vulkan workload on AMD Radeon(TM) Graphics measured:

| Workload | GPU frame | VSM planning | VSM atlas rendering | VSM triangles/frame | Total indexed commands/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Stationary | 1.60 ms | 0.72 ms | 0.008 ms | 0 | 122 |
| Camera movement | 2.80 ms | 0.73 ms | 0.008 ms | 0 | 602 |
| Animated caster | 3.61 ms | 0.75 ms | 0.79 ms | 768,000 | 602 |

Values average 15 samples after warm-up per scenario. Stationary and camera-motion samples retained 64 cache hits; the intentionally unbounded animated caster invalidated all requested pages, with 62 deferred updates using cascade fallback. These results demonstrate cache reuse and bounded work, not target-scene shadow coverage or final performance. GPU timings vary by load and hardware.

## Validation

### Performance follow-up after scene validation

The next supplied capture reported 25.47 ms average frame time (previously 39.17 ms), 22.94 ms scene GPU time, 72 requested/resident/cached VSM pages and no dirty pages or VSM triangles. VSM atlas rendering was 0.01 ms. The user confirmed acceptable visuals and deferred camera-motion shadow glitches; this follow-up targets performance.

Post-processing remained the dominant scope at 21.82 ms. Individual child scopes originally used TOP-to-BOTTOM timestamps, which could include unfinished preceding passes. They now use completion timestamps at both boundaries; parent scopes remain inclusive and should not be added to their children. These timings describe completion intervals, not isolated execution times or guaranteed additive savings.

SSR now transforms the ray origin once per pixel and directions once per ray, reusing their affine form through marching and binary refinement. Depth intersection reconstructs only homogeneous W and view Z. The 16-ray estimator, configured march/refinement counts, material response and hit criteria are unchanged. `PlutoGEVulkanRhiTests --ssr-performance` measured 17.63 ms before and 11.89 ms after for reflections at 582Ã—507 on AMD Radeon(TM) Graphics, averaging 32 frames after warm-up (about 33% lower). This is a controlled reflection workload, not a predicted improvement for the user's scene.

Diffuse VCT GI now skips cone tracing for fully metallic receivers, whose contribution is zero, and computes the shared cone origin/voxel size once per pixel. Debug views retain their existing behavior. The full Vulkan rendering suite and focused VCT cache tests passed, including rough/dielectric/metallic SSR checks and local-bounce/cache regressions.

### Reproduction

The subsequent scene capture reported 22.74 ms average frame time, 21.31 ms scene GPU time, 7.37 ms SSR and 5.61 ms geometry. All 78 requested VSM pages were cached, with no updates. A further SSR optimization compares reverse-Z depth directly during marching and refinement, retaining view-space reconstruction for the final thickness test. The same controlled benchmark decreased from 11.89 to 9.33 ms (about 22%). All nine RGBA8 snapshots from smooth, rough and dielectric checks were byte-identical to the previous shader. Optional snapshot output is available with `--ssr-performance <output.rgba>`; it contains nine consecutive 582Ã—507 RGBA8 images. The visible workload differed between scene captures (40 draws versus 45 previously), so their frame times are observational rather than a controlled benchmark.

- `PlutoGEVirtualShadowClipmapTests` checks world-coordinate reuse under sub-page motion and page scrolling, and projection epoch changes under light rotation.
- Shared GPU shadow checks exercise depth requests, residency, stationary cache reuse, scrolling, movement/removal, alpha masks, overflow and budget fallback, and runtime switching. Run either RHI executable with `--shadows-only`.
- `PlutoGEVulkanRhiTests --vsm-performance` runs a synthetic 120-caster workload at 582Ã—507 with deliberately unknown bounds. It checks stationary convergence and bounded page updates, triangle counts and CPU indexed submissions during camera and caster movement. It is a regression workload, not a reproduction of the supplied scene.
- `PlutoGEVirtualShadowMapCacheTests` retains coverage of the standalone CPU reference allocator; the renderer uses GPU residency rather than that allocator.

RelWithDebInfo builds passed for the editor, runtime and both RHI test executables; Slang compiled the VSM shaders for both APIs. The full Vulkan suite and all three focused VSM CTest cases passed on AMD Radeon(TM) Graphics. The Vulkan suite also checks nested GPU timing under query-budget exhaustion. OpenGL's focused executable still exits during window creation, so no OpenGL runtime pass is claimed.

## Remaining limits

At the time of these measurements, VSM was opt-in and maintained fallback
cascades. That path has been replaced by default, exclusive VSM rendering.
Geometry remains culled at caster-chunk bounds, not meshlet or triangle level;
this does not provide Nanite-style geometry virtualization. The fixed physical
pool can overflow, and restrictive budgets can retain coarse VSM coverage or
older depth for expensive pages. Performance remains workload-dependent.

OpenGL runtime acceptance was incomplete for this earlier delivery. Later focused
backend results are recorded in the exclusive-path report; target-scene acceptance
still requires testing the intended content and hardware.

## Reference

[Epic: Virtual Shadow Maps](https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine) describes screen-depth requests, 16K virtual maps, 128-square pages, directional clipmaps and cache invalidation. PlutoGE uses software page-table addressing and requires no sparse-memory support. VSM redistributes shadow resolution; it still needs filtering, receiver bias and handling of grazing light angles.

## Related cascade correction

Both lit paths now filter consecutive shadow texels with a separable tent, pairing adjacent weights into bilinear comparisons. The RHI path retains receiver-plane correction at each texel centre. Screen-space blur radius no longer spreads the RHI shadow-map samples apart. This removes the coverage plateaus left by the first bilinear-only correction. Both projection builders fit actual camera FOV; the legacy XY padding is reduced to a filter-sized guard plus a small world-space margin. Sphere quantization and world-anchored snapping remain.

Tradeoffs: default softness uses at most 36 depth reads per cascade in both paths. Maximum softness (4) uses at most 100; zero softness reduces to four. This costs more than the original sparse filters, but evaluates the full footprint rather than leaving gaps. Actual-FOV fitting improves density but changes texel scale during FOV animation. Validate aiming/sprinting in the target scene. A future explicit stable-FOV envelope could trade density for FOV-animation stability without imposing a universal 90-degree minimum.

## Validation of the cascade correction

- Built `PlutoGERhiShaders`, `PlutoGERender`, `PlutoGEVulkanRhiTests` and `PlutoGEOpenGLRhiTests` in RelWithDebInfo. Slang generated both GLSL and SPIR-V successfully.
- Full Vulkan RHI suite passed. The new shared GPU regression test reported 252 distinct intermediate coverage levels in a magnified coarse shadow edge.
- Negative controls: the original binary PCF produced eight intermediate levels and failed the initial coverage check. The first bilinear-grid correction fails the new screen-space-radius independence check. The current tent filter passes both coverage checks and the straight-edge plateau check (longest intermediate plateau: one pixel). Fixed shaders were restored after each control.
- OpenGL runtime validation remains incomplete: CTest exited with 0xc0000409 before reporting test output; an unsandboxed focused retry returned 1, the window-creation failure path. No OpenGL runtime pass is claimed.
- The screenshot's exact scene and animated-FOV behavior have not been visually revalidated. The GPU check isolates shadow filtering and does not measure scene performance or cascade fitting.

Focused reproduction: `build/tests/RelWithDebInfo/PlutoGEVulkanRhiTests.exe --shadows-only` (or the corresponding OpenGL executable). The shared test also runs as part of each existing RHI suite.

### Scene-specific follow-up

Read-only inspection of `D:/PlutoProjects/SSS/Assets/Scenes/Main.plutoscene` found resolution 2048, four cascades, resolution falloff 0.75, near distance 8, softness 1, and screen-space radius 4. The previous RHI shader used the maximum of softness and screen-space radius as shadow-map tap spacing, so this scene sampled at four-texel intervals. The revised filter uses only shadow softness for its footprint. A GPU regression verifies that enabling the screen-space radius-four setting leaves RHI shadow-map coverage unchanged. The scene file was not modified.

## Spotlight shadows

Surface lighting supports up to 256 local lights of any type, spotlights among them, using
inverse-square attenuation and editable inner/outer cone angles. Their defaults
preserve the original 0.9–0.975 cosine falloff.
The first four eligible shadow-casting spots use perspective VSM projections,
independently of the directional shadow toggle or legacy cascaded selection.
Each spot requests visible fine pages at configurable 512, 1024, or 2048 resolution (default 2048), backed by a four-page, 256-square coarse map. These pages use GPU residency, caster signatures, age-aware updates, indirect page rasterization, and a subtexel tent comparison filter. They do not allocate a
conventional spotlight shadow texture. Additional spots contribute unshadowed light.

Spot position, direction and range invalidate the projection epoch; camera motion
does not. Caster movement, masks and instances use the shared VSM invalidation path.
Spot page frusta conservatively cull caster spheres in homogeneous coordinates.
New coarse spot pages and directional root pages receive priority before new fine refinement; overdue pages take precedence over both.
The page and triangle update budgets apply to their combined work.

Select a Spot light in the inspector to edit **Inner Cone Angle (degrees)** and
**Outer Cone Angle (degrees)**. These are full opening angles: the inner cone is
fully lit and fades to zero at the outer cone. The outer angle is clamped to
1–179 degrees; the inner angle is clamped to 0–outer. Settings survive scene and
prefab serialization. Older scenes retain the original cone width. Changing the
outer angle also changes the VSM projection and invalidates its cached pages.

## Dense foliage and dynamic casters

Instanced chunks plan and cost each model separately, and swaying is decided per page. Fine clipmap levels follow the shadow distance (4 up to
256 m, at most 8), so the root is `VirtualShadowParameters::levels.x` rather than a constant. Dynamic (unrevised)
casters draw over a cached static layer. Instanced casters draw coarser LODs into levels whose texels cannot resolve their own (in practice the root). See [VSM in dense foliage](dev/vsm-dense-foliage.md).

## Quality and freshness controls

See [VSM quality and freshness](vsm-quality-and-freshness.md) for pool tiers, update-policy guarantees, geometry clustering, spotlight refinement, diagnostics, and regression coverage.

For immutable CPU preparation reuse, per-level budget diagnostics, and the
continuous/historical dirty-age distinction, see
[shadow face caching and diagnostics](shadow-face-caching-and-diagnostics.md).

See [renderer structural review](renderer-structural-review.md) for incremental
packet preparation, Vulkan indirect batching, tighter page bounds, optional
adaptive budgeting, and the remaining architectural priorities.
