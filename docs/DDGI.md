# Dynamic diffuse global illumination (DDGI)

**Dynamic Diffuse GI (Probes)** lights opaque surfaces with a grid of irradiance probes that follows the camera and
updates continuously from the scene. Unlike [ambient probe grids](ambient-probe-grids.md) nothing is baked: moving
lights, opening doors and changing emissive materials change the bounce light within a few frames. The sky is occluded
too, so interiors darken without manual volumes. The probes also occlude the sky in
reflections: where SSR finds no hit, glossy surfaces indoors reflect the probes' light instead of a sky they cannot
see.

## Using it

Add **DDGI** to a camera's post-processing stack (Inspector > Camera > Post Processing > Add Effect). Pick a
**Quality**; the inspector shows what it costs under the parameters:

| Quality | Probes per cascade (finest spacing) | Finest cascade / reach of the fourth | Rays per probe | Probes per frame | Voxels |
| --- | --- | --- | --- | --- | --- |
| Low | 16 x 8 x 16 (3.0) | 45 x 21 x 45 / 1,215 x 567 x 1,215 | 64 | 768 | 64 |
| Medium (default) | 24 x 12 x 24 (2.0) | 46 x 22 x 46 / 1,242 x 594 x 1,242 | 96 | 1,728 | 64 |
| High | 32 x 16 x 32 (1.5) | 47 x 23 x 47 / 1,269 x 621 x 1,269 | 128 | 3,072 | 128 |
| Ultra | 32 x 16 x 32 (1.5) | 47 x 23 x 47 / 1,269 x 621 x 1,269 | 192 | 4,096 | 128 |

Every level uses four **Probe Cascades**: nested grids around the camera, each three times the spacing of the one
inside it, so the volume reaches about 1,250 units with the probe count of four small grids. **Probes Per Frame** is
split 8:4:2:1 between them, so the finest refreshes every seven to nine frames and the widest about eight times less
often. Editing any of those values shows **Custom**, so a camera saved with three cascades (the default until
2026-12-08) shows **Custom** until a level is picked again. With two or more cascades the volume's light fades with
distance from the camera over the last 35% of its reach ([Reach fade](#reach-fade)), so it has no visible edge. One
cascade covers only the finest grid and fades only over its outermost cell; beyond it surfaces keep their unoccluded
ambient light, which shows as a box of probe lighting around the camera in open levels.
[Terrain sky occlusion](DISTANT_SHADOWS.md#terrain-sky-occlusion) darkens valleys past the volume's reach.

Other controls:

- **Intensity** scales the probe lighting.
- **Hysteresis** (default 0.97) is the share of a probe's history kept per update when the lighting really changed.
  Changes that double or halve a probe's brightness (a light switched on) use half of it, so large changes still
  settle in a few updates.
- **Stable Hysteresis** (default 0.98, never below Hysteresis) is the share kept while an update differs from the
  last by no more than its own ray noise. Each update traces a new random set of rays, so even a static scene's
  estimate changes a little every time; averaging those changes longer removes the shimmer without slowing real
  changes. Every texel measures its noise from the update's rays (the standard error of their weighted mean
  luminance): within one standard error the change counts as noise, beyond three as real, blending smoothly between.
  In Basin (Hysteresis 0.9) it halved the indirect light's flicker (0.068 to 0.030 at the pipe racks, 0.107 to 0.051
  in the hall), and an emitter switched off still faded in the same seven frames. Set it equal to Hysteresis to treat
  every change alike.
- **Normal Bias** (in probe spacings, default 0.35) moves lookups off the surface along its normal so probes behind
  it are not seen. Lookups never move towards the camera: the former **View Bias** did (as standard DDGI does), so the
  same surface read different probes from each place it was seen from, and its indirect light changed as the camera
  moved or orbited it (20% at a SSS cloister wall between View Bias 0.3 and 0). Saved stacks with a View Bias load with
  half of it added to their Normal Bias (`DdgiLegacyViewBiasShare`), which keeps their brightness (0.2 + 0.15 read
  within 7% of the former lookup there). The renderer never uses less than one and a half voxels, which is as sharply
  as the voxel scene places surfaces. The voxel is the one of the voxel cascade holding the surface
  (`ddgiMinimumBias`), not the finest: the outer cascades' voxels are two and four times as coarse, and a floor there
  is a slab of them. Offset by the finest voxel, lookups on open ground beyond the finest voxel cascade stayed inside
  that slab and fell to 0.4 of the light hardware rays gave the same ground (now within 2%). The same rule means two
  surfaces closer than one and a half of those voxels (a floor and a roof 1 unit above it, at 0.75-unit voxels) read
  as one slab: the lookup lands above both.
- **Inside corners** (a wall's foot, where a wall meets a ceiling): the normal offset clears the surface a lookup is
  on, not the one beside it. A lookup moved off a wall at its foot stays at floor height, inside the floor's layer of
  voxels, where its probes see it as behind the floor and the occlusion sub-cells see few of them: the bottom of
  every wall went dark, in steps of an occlusion sub-cell (a saw-tooth along the join), and floors beside walls
  darkened in sharp-edged wedges. The view offset used to hide this by pulling lookups towards the camera. With the
  voxel ray source, lookups now leave the other surface's voxels by the slope of the voxel scene's opacity across
  their own surface (`ddgiClearOfSurfaces`): by the opacity times a voxel (at most one voxel, inside the
  one-and-a-half-voxel minimum offset), kept only as far as the opacity falls along it, so a lookup never crosses a
  wall to its far side. The move shrinks as the lookup leaves the voxels, so neighbouring lookups keep their order
  (a larger move folded them together into bands and blobs on vaulted ceilings). In open space nothing moves. It
  costs the screen-space gather one voxel read per lookup, and five more beside another surface: about 0.7 ms of an
  82 ms frame at 1080p on a Radeon Vega 8 in the Sponza-like test scene.
  Forward-shaded (transparent) surfaces and hardware rays (whose surfaces are placed to 0.01) keep the normal
  offset alone.
- **Leak Reduction** (default 0.3, 0 to turn off) stops light leaking into rooms from probes outside them. Each
  lookup weighs its eight surrounding probes by exact visibility from the [probe occlusion volume](#leak-reduction)
  and, when less than this share of their weight can see the surface, fades with that share instead of spreading the
  occluded probes' light over it. It matters most in rooms narrower than about two probe spacings, where every probe
  around the room can be outside it: a sealed 2.4-unit room at Medium received 49% of the outside light without it
  and 5% with it. Costs about 0.08 ms at Medium (1920 x 1080).
- **Probe Relocation** moves probes out of walls and away from nearby surfaces, by up to 0.45 spacings. A probe
  inside a surface thinner than one and a half voxels (a thin roof or wall) stays there, inactive: either side is as
  near, and probes moved out through it made the join of that surface and the ones beneath it flicker. A probe inside
  geometry leaves by the shortest way out with the most open space beyond it, upwards when the room is equal, so a
  probe in a floor rises into the room rather than dropping under it. Outside geometry a probe moves at most seven
  times, then stays where it is until it scrolls out of the volume or the volume resets: near some thin surfaces
  probes never settled and moved and snapped back at every update. A probe inside geometry is not capped: it is
  inactive and lights nothing, and it keeps trying to leave. Far from the camera the voxels are coarser than 0.45
  spacings can clear, so a floor's probes there stay inside until the camera nears; capped, they once stayed inactive
  for good (in Basin's hall mezzanine, red probes along the far end that never recovered).
- **Relocate From Thin Surfaces** (off by default) moves those probes out as well. The voxel scene holds surfaces,
  not solids, so this covers any probe within about a voxel of a surface, such as a whole probe layer lying in a floor
  at a multiple of the probe spacing (shown as red probes in the Probes view). Off, surfaces near them use the next
  probes out, which in Basin's garage changed the floor's light by 1-2%; on, the joins of those surfaces with others
  can leak and flicker (in Basin's hall the beam under the roof did). Moving the floor off the probe layer avoids both.
- **Probe Classification** stops tracing all but 16 rays for probes inside geometry or with no surface within two
  spacings, since nothing samples them. This saves a lot in open areas.
- **Multiple Bounces** (on by default): rays that hit a surface also reflect the volume's own irradiance there. Over a
  few updates this bounces sky light, and every further bounce, through the scene. Without it, interiors only get
  direct and once-bounced light from the voxel scene and look much darker than they should. While it is on, the voxel
  scene's single **Secondary Bounce** is not gathered, since it would count that bounce twice.
- **Brightness Clamp** limits the luminance one ray gathers from the scene, so small, bright emitters do not flicker
  through single rays. Sky light is never clamped.
- **Ray Source** (Auto by default): what probe rays trace. **Voxels** marches the voxel scene, on every GPU.
  **Hardware** traces the scene's triangles with ray queries, on Vulkan GPUs with hardware ray tracing (see
  [Hardware ray tracing](#hardware-ray-tracing)); elsewhere it falls back to voxels. **Auto** uses hardware where the
  device has it.
- **Reflection Occlusion** (default 1) is how much of the sky reflection the probes may remove where they see no sky
  along the reflection, replacing it with their own light from that direction. At 0, surfaces reflect the sky
  wherever SSR finds no hit, as without DDGI. Reflection captures are never occluded: only the sky's share of a
  surface's environment reflection changes. See [Reflection occlusion](#reflection-occlusion).
- **Glossy Reflections** (on by default): the probes also keep the radiance of the geometry their rays hit, by
  direction, and the sky they cannot see along a reflection is replaced by that light. Without it the replacement is
  the probes' irradiance in that direction: a cosine lobe, blurred, and holding whatever sky the lobe sees. With it a
  glossy floor in a room reflects the room's colours by direction where SSR misses, and less sky leaks back in. It
  adds the radiance atlas (about 42 MiB at Medium, the inspector's figure includes it) and one blend dispatch per
  update. Turning it on or off restarts every probe.
- **Reflection Trace** (off by default) and **Reflection Trace Roughness** (0.5): pixels no rougher than that march the
  voxel scene along their reflection and reflect what they meet where the sky is blocked, instead of the radiance
  atlas' 23-degree lobe. A floor then shows the shape of the room beside it, not a blur of its colours. Needs the voxel
  ray source and Reflection Occlusion above 0. Quality tiers below High turn it off (`giReflectionTrace`). See
  [Reflection trace](#reflection-trace).
- **Surface Cache** (off by default), **Surface Cache Distance** (0: as far as the voxel scene reaches) and **Surface
  Cache Minimum Radius** (0.2): cards of the static traced geometry, lit per texel
  ([plan](dev/surface-cache-plan.md)). The voxel scene's direct light comes from them where they hold a voxel's
  surface, so walls stop local light. Hardware rays and the reflection trace shade their hits from them too. Debug
  View's **Surface Cache Atlas**, **Coverage** and **Radiance** show what it holds.
- **Fallback Probe Stride** (default 4, 0 off): probes on a lattice every this many cells per axis stay active where
  classification would switch them off for having no surface within reach. Lookups no cascade covers (an object in
  open air, far from every surface, that is not itself in the ray source) read that lattice instead of keeping the
  geometry pass's unoccluded ambient light. See [Fallback probes](#fallback-probes). Costs about 1/64 of the inactive
  probes' full rays at stride 4.
- **Light Transparent Surfaces** (on by default): glass and translucent materials read the probes in their own shader,
  as opaque surfaces receive them in screen space. See [Transparent surfaces](#transparent-surfaces).
- **Voxel** settings (**Resolution**, **Cascades**, **Volume Size**, **Update Speed**, **Inject Local Lights**,
  **Local Light Bounce**, **Secondary Bounce**, **Voxelization Budget**) configure the voxel scene the rays march.
  Voxel Cone Traced GI was retired (renderer parity step 17); a saved stack that still lists it loads DDGI in its
  place, keeping its voxel settings, and logs one line saying so.
- **Debug View**: **Irradiance** shows the probe lighting alone. **Indirect Lighting** shows the diffuse light the
  surfaces receive. **Probes** draws each probe as a sphere shaded with its irradiance, depth-tested against the scene;
  inactive probes are dark red and probes waiting for their first update purple; fallback probes show their light like
  active ones. **Probe Debug Radius** sizes the
  spheres. **Sky Visibility** shows how much sky the probes see along each pixel's reflection (white: open sky,
  black: fully occluded). **Reflections** shows the environment reflection after occlusion, which SSR falls back to.

[SSGI](SSGI.md) combines
well with DDGI, adding contact-scale bounce on top of it. Project Settings > Quality > Global illumination turns DDGI
off with the other GI effects.

## How it works

The frame runs in this order: geometry pass, DDGI, SSGI, SSAO.

1. **Placement.** Each cascade is centred on the camera and snapped to whole cells of its own spacing
   (`DdgiProbeGrid`). A probe's data lives at its world cell modulo the grid size, so scrolling moves no data. Probes
   that enter a cascade lose their history and are traced first. A cascade only scrolls once the camera is more than a
   cell from its centre, so small motion does not discard the edge slabs. All cascades share the atlases: a probe's
   global index is cascade x probes per cascade + its index in the cascade. What lookups read changes gradually all
   the same ([Moving cameras](#moving-cameras)).
2. **Scheduling.** Each frame traces each cascade's share of **Probes Per Frame** (`DdgiProbeScheduler`): new probes
   first, then recently entered ones again until they have settled (at most three quarters of the share), then a sweep
   that visits every probe once in a scattered order, so refreshes do not travel through the grid as a plane. All cascades' probes are traced, relocated, classified and blended in the same dispatches.
3. **Tracing.** A ray source fills a buffer of (radiance, hit distance) per ray (`IDdgiRaySource`). The current
   source, `VoxelDdgiRaySource`, marches near-ray cones through the VCT voxel cascades (voxelized, relit, with one
   secondary bounce). Transmission that leaves the scene picks up the physical sky (or the flat ambient term), exactly
   as the geometry pass lights surfaces. A ray that leaves above the horizon reports `PLUTO_DDGI_MISS_DISTANCE`; one
   that leaves below it reports the distance travelled, since it slipped through a floor thinner than a voxel or left
   past the cascades' lower faces, where the real world holds ground. Counted as sky, such rays made probes under
   Basin's hall floor (0.03 thick, nothing beneath) see sky downwards, and the undersides of objects and walls near
   them reflected it. With **Multiple Bounces**, a
   hit adds the voxel's albedo times the volume's irradiance at the hit point from the previous update. Each probe
   traces 16 fixed rays for relocation and classification, plus **Rays Per Probe** spherical-Fibonacci rays rotated
   randomly at every update.
4. **Probe update** (`DDGIProbeUpdate.slang`). Relocation and classification use the fixed rays. Rays are then blended
   into two octahedral atlases per probe: 6 x 6 texels of irradiance and 14 x 14 texels of hit distance, squared
   distance and sky visibility (the share of rays that missed), both with a one-texel border. Irradiance keeps
   **Stable Hysteresis** of its history for changes within the update's ray noise and **Hysteresis** beyond it;
   changes that double or halve a probe's luminance (above 0.1) converge at half the hysteresis. A probe's first
   updates after its history was replaced average evenly (the second keeps half, the third two thirds, up to fifteen
   updates), so its first noisy estimate does not linger at a high hysteresis. A probe that was inactive when traced
   has only its fixed rays, so it skips the blends even if classification reactivates it, and blends at its next
   update (blending the other ray slots once replaced its history with another probe's rays). Sky visibility uses
   a wider lobe than the distances (cosine to the 16th, half power at about 17 degrees): a distance texel's lobe holds
   about one ray per update, too few to estimate a share from.
   With **Leak Reduction**, the ray source then traces each listed probe's visibility into the probe occlusion volume
   (below), from the probe's position after relocation.
   With **Glossy Reflections**, a third blend (`blendRadianceMain`) averages the radiance of the rays that *hit*
   geometry into a 14 x 14 radiance tile per probe, in a narrow lobe (cosine to the 8th, half power at about 23
   degrees). Rays that reached the sky are left out, because the visibility atlas' sky share measures them. It uses the
   irradiance blend's noise-aware hysteresis (one shared function) and runs before the visibility blend, which clears
   the fresh flag both read.
5. **Apply** (`DDGIApply.slang`). Each opaque lit pixel interpolates its eight surrounding probes, weighted by
   trilinear position, a smooth backface term, exact visibility from the occlusion volume and Chebyshev visibility,
   and fades where too few of them can see it (see [Leak reduction](#leak-reduction)). The result *replaces* the
   diffuse ambient the
   geometry pass wrote: sky, reflection-capture or baked-grid irradiance times the surface's diffuse response. It fades
   out by distance from the camera ([Reach fade](#reach-fade)), or over the grid's outermost cell with one cascade. Unlit surfaces keep their own ambient light; glass and transparent surfaces
   take the probes in their own shader ([Transparent surfaces](#transparent-surfaces)).
   A pixel uses the finest cascade that contains it and blends into the next one out towards that cascade's edge and
   while its probes are young ([Moving cameras](#moving-cameras)); biases scale with each cascade's spacing. The same pass occludes the pixel's environment reflection (below)
   and writes the result where SSR reads its miss fallback.

### Moving cameras

The cascades follow the camera in whole cells, and a slab of probes without history enters at each step: ten times a
second for the finest cascade at 70 km/h. Two things made that visible as popping, and both are handled in the lookup
and the scheduler:

- **Blend by the camera's distance.** A cascade used to fade over the outermost cell of its grid, so the band it faded
  over jumped a whole cell with the grid, and the ground there switched from the coarse cascade's light to the fine
  one's within a frame. `ddgiCellCoverage` fades by the distance from the camera itself, over the outer 35%
  (`PLUTO_DDGI_CASCADE_FADE`) of the half-extent the grid always keeps around it. At Medium the finest cascade hands
  over between 14 and 21 units horizontally, and between 6 and 9 vertically. The widest cascade keeps the
  [reach fade](#reach-fade), or its outermost cell when it is the only one.
- **Maturity.** A probe's first update is one noisy sample, possibly taken from inside a wall it has yet to leave.
  Each probe counts in proportion to its updates until it has had eight (`PLUTO_DDGI_MATURE_UPDATES`), and the next
  cascade out, whose probes have been in range much longer, supplies the rest (`DdgiCascadeWalk`). Coverage ignores
  maturity, so young probes never let the geometry pass's unoccluded ambient light in: where every cascade is young
  (the first frames, a teleport) the lookup is what it was before.
- **Settling.** The scheduler updates entered probes every frame until they are mature, where they used to wait a
  sweep (eight frames or more) for each update, and three sweeps to appear at all if they started inside geometry.
  **Probes Per Frame** does not change: the sweep slows down while the camera moves fast, and always keeps a quarter of
  the share.

Measured in CityDriving at 60-100 km/h, following fixed points of the road ahead through **Irradiance** captures
(`--capture-sequence`, `rendering-performance.md`): points whose light changed by more than 5% in one frame fell from
3.7% to 1.0%, and the largest change of the whole visible road in one frame from 4.7% to 1.3%. It costs about 0.07 ms
at Medium (1920 x 1080, RTX 4070 SUPER), as more pixels read two cascades.
`PlutoGEVulkanRhiTests --ddgi-moving-camera` follows ground points along a small street the same way and limits the
change per frame (99th percentile 14% before, 1.7% after).

The price is reach: the finest cascade lights less of its own box, above all in height, where grids have few probes
(Medium hands over between 6 and 9 units above the camera instead of at 9 to 11). Where fine detail high up matters,
raise **Probe Count Y**.

### Reach fade

The widest cascade is a box around the camera. Fading its light over the box's outermost cell drew that box on open
ground: past it surfaces fall back to the geometry pass's sky ambient light, which in a valley or under trees is much
brighter than the probes' result, so the line between the two showed from the air. With two or more cascades, a
receiver's probe coverage is scaled by `ddgiReachFade` (`DDGICommon.slang`), a smoothstep over the last
`PLUTO_DDGI_REACH_FADE` (35%) of the horizontal distance from the camera and, separately, of the height above or below
it. Each reach ends one cell of the widest spacing inside the box's half-extent: the camera is never more than a cell
from a cascade's centre, so the fade always ends inside the box. At Medium the fade runs from about 370 to 570 units
horizontally. A gradient that long reads as distance, and aerial perspective hides most of it.

Only receivers fade: multiple-bounce hit lookups (`PLUTO_DDGI_HIT_LOOKUPS`) read every probe the cascades hold. A single
cascade is treated as a local volume and keeps the box-edge fade, since a fade by distance would light only its middle.
Past the volume, [terrain sky occlusion](DISTANT_SHADOWS.md#terrain-sky-occlusion) keeps valleys and the feet of slopes
darker than open ground, so the transition is between two darkened results rather than between probes and open sky.

### Fallback probes

Classification switches a probe off when no surface lies within two spacings of it, because surface lookups only read
the probes at the corners of their cell. Objects that are not in the ray source (transparent surfaces, draws with
`contributesToGi` off) can still sit in open air, where every cascade's probes are off: they then had no probe light at
all and kept the geometry pass's unoccluded ambient light, popping as they moved into and out of covered cells.

- **Lattice.** Probes whose absolute cell coordinates are multiples of **Fallback Probe Stride** on every axis
  (`DDGICommon.slang` `ddgiIsFallbackProbe`) stay active with nothing in reach. Absolute coordinates keep the lattice
  still as cascades scroll, so its probes keep their history. They trace, relocate and blend like any probe and carry
  `PLUTO_DDGI_PROBE_FALLBACK` while that is the only reason they are active.
- **Ordinary lookups skip them.** A cell's corner weights (`ddgiCornerWeight`) ignore fallback-only probes, so every
  lookup the cascades covered before reads exactly the same probes as without fallbacks.
- **Fallback lookup.** Coverage the cascade walk leaves (`ddgiIrradiance`, `ddgiSample`) is filled from the finest
  cascade whose lattice cell around the lookup lies inside it (`ddgiFallbackSample`). It interpolates that cell's eight
  lattice probes, stride cells apart, with the usual trilinear, backface and Chebyshev weights but without the occlusion
  volume, which only describes fine cells. Its coverage rises from zero over the cascade's second cell in from its
  edge: the cascade itself fades over its outermost cell, and a lattice filling that fade would read the same in-reach
  probes and turn the volume's soft edge into a hard one.
- **Surfaces only.** Multiple-bounce hits (`DDGIVoxelTrace.slang`, `DDGIRayQueryTrace.slang`, which define
  `PLUTO_DDGI_HIT_LOOKUPS`) lie on ray-source geometry, which ordinary probes always cover, so they skip the lattice.
  Fallback probes also leave the probe occlusion volume alone (`visibilityMain` skips them): nothing reads their
  entries, and ordinary lookups see the volume exactly as without fallbacks.
- The lattice is off with **Classification** off (every probe is active then).

### Transparent surfaces

The screen-space apply only sees the G-buffer, which transparent surfaces do not write. With **Light Transparent
Surfaces**, the transparent BasicLit pipelines (`Glass.slang`) read the volume themselves through `DDGIForward.slang`:

- The volume pushes a small parameter block each update (`DdgiForwardGpuParameters`, the lookup's lanes only), and
  `BasicRenderer` binds it with the probe states, irradiance and visibility atlases at set 0 bindings no other
  transparent resource uses (`DdgiConfig.h` `PLUTO_DDGI_FORWARD_*`). Without a volume that frame it binds a zero block
  and placeholders, so lookups return no coverage.
- The surface's diffuse ambient (sky, capture or ambient-volume light) is replaced by the volume's irradiance times its
  diffuse response, faded by coverage, before ambient occlusion and the environment reflection, as the screen-space
  apply does for opaque surfaces. Fallback probes cover panes in open air.
- With [Reflection occlusion](#reflection-occlusion) on, the same lookup also reads the probes along the reflection
  (`ddgiForwardSample`), and the sky share of the surface's environment reflection is occluded by their sky visibility
  (`ddgiForwardOcclude`). Without it glass reflected open sky wherever SSR missed, so windscreens and lamp covers
  indoors turned white. Glass occludes its environment reflection's fallback share (what reflection captures leave)
  before SSR replaces what it hits, and its diffuse term reads the probes' irradiance instead of the flat ambient.
  Forward passes bind no radiance atlas, so the occluded sky is replaced by the probes' irradiance along the
  reflection, a blurrier stand-in than glossy reflections' radiance. The block carries the volume's reflection lanes
  (`ddgiReflection`) for this.
- `DDGICommon.slang` serves both: with `PLUTO_DDGI_FORWARD` it declares the forward block under the same names, leaves
  out the update-only functions and reads no occlusion volume.
- Transparent pipelines specialise on `kTranslucencyGlobalIllumination` (`TranslucencyFeatures.h`), on only in frames
  whose volume lights them, so frames without DDGI compile the lookup out.

### Volumetric fog

Each probe also keeps one texel of **probe ambient** (`DdgiConfig.h`): the mean radiance of all its blended rays,
whatever their direction, and the share of them that reached the sky. The blended rays are spread evenly over the
sphere, so their plain mean estimates the mean incident radiance, which an isotropic medium scatters. The irradiance
blend's group reduces it from the rays it has already loaded and blends it with the same noise-aware hysteresis; reset
and classification mark it without data (alpha below zero), so readers need not read the probe states.

Volumetric fog reads it through `FogProbeLighting.slang` (`DDGICommon.slang` with `PLUTO_DDGI_FOG`) to replace the
open sky's light where the volume covers the fog ([FOG.md](FOG.md), "Sky occlusion"). Lookups have no normal: the eight
probes around a point are interpolated, those without data left out, and with Leak Reduction the occlusion volume
drops those the point cannot see (from the point's nearest occlusion sub-cell only, which is one load). The fallback
lattice fills open air. Froxel fog looks the probes up into a half-resolution copy of its froxel grid, premultiplied by
how much sky light it replaces so it filters at the volume's edge, and the froxel injection samples that. `DdgiVolume::FogResources` hands the fog the
lookup lanes, the ambient texture and the occlusion volume after every update, whatever Light Transparent Surfaces is.

### Leak reduction

Standard DDGI divides a lookup's weighted probe light by the sum of the weights, so the result does not depend on
how many probes see the surface. Where Chebyshev visibility rejects all of them, as it does for every probe around a
room narrower than the probe spacing (all outside it), that normalisation scales the rejected probes' tiny weights
back up to their full light: the room is lit from outside. Dropping the normalisation is no answer on its own,
because Chebyshev visibility, being statistical, also rejects every probe beside a wall at grazing angles; there
normalisation is what keeps the wall lit, and a lookup that trusted it went black.

So visibility comes from the scene itself. A **probe occlusion volume** divides every probe cell into 4 x 4 x 4
sub-cells (`PLUTO_DDGI_OCCLUSION_SUBDIVISION`), each holding four-bit visibility from its centre to each of the
cell's eight corner probes, stored like the probe data so scrolling moves nothing (`ddgiOcclusionIndex`). When a
probe updates, the ray source marches the segments from the sub-cells of its eight cells to it
(`IDdgiRaySource::TraceVisibility`; for voxels `segmentVisibility` in `DDGIVoxelTrace.slang`), so the volume follows
moving geometry and relocated probes at the probe update rate. A lookup interpolates its eight nearest sub-cells,
ignoring any that see no probe at all (they lie inside a surface's voxels and say nothing about the open space beside
them), multiplies each corner's weight by its visibility, and scales the result by the visible share of the corners'
unoccluded weight over **Leak Reduction**, at most one: normalised convolution with a certainty floor. Lookups that
see some probes are unchanged, and only where none or almost none do does the light fade.

The voxel march counts a layer only where its opacity exceeds one half, so a segment running beside a wall within
half a voxel of it is not blocked. It counts every layer it touches, including one an end lies in: voxels are coarser
than many rooms (a 0.3-thick wall fills a layer about 1.5 units deep at Medium), and nothing tells which side of the
wall such an end is on. That errs towards darkness at inside corners rather than towards leaks.

Measured with `PlutoGEVulkanRhiTests --ddgi-leakage` (sealed rooms with 0.3-thick walls under flat sky at Medium, five
placements against the grid): an 8-unit room received under 0.05% of the outside light in every placement, where
**Relocate From Thin Surfaces** had let in 4%; a 2.4-unit room 0-17%, 5% on average, against 35-65% without leak
reduction. In Basin it darkened interiors by 5-13%, about as much as the leaks had lit them.

### Reflection occlusion

Where SSR finds no hit (off screen, behind the camera, hidden), surfaces fall back to the environment reflection the
geometry pass wrote: the physical sky, or reflection captures where they cover the surface. Nothing checks whether
the sky is visible, so without DDGI glossy floors indoors reflect it. The probes already know: their rays that leave
the scene reach the sky.

The geometry pass writes the environment reflection with its sky share in alpha (one minus reflection-capture
coverage). `DDGIApply.slang` then, per pixel (`DDGIReflection.slang`):

1. Reads probe sky visibility and probe light along the reflection, with the same eight probes and weights as the
   diffuse lookup. The probe light is the radiance atlas' hit radiance with **Glossy Reflections**, otherwise
   irradiance (`ddgiProbeReflectionRadiance`). The lookup direction leans towards the normal for rough surfaces (GGX's dominant direction) and
   stays at least about 24 degrees above the surface, since the probes see the surface itself just below its
   tangent plane and that surface cannot occlude its own reflection.
2. Replaces `occlusion = Reflection Occlusion x sky share x coverage x (1 - visibility)` of the reflection with the
   probes' light times the surface's split-sum specular response, adjusting the scene colour by the difference.
3. Writes the new reflection as the environment specular target that SSR, later in the frame, uses for misses, so
   SSR's own hits still replace exactly what the colour holds.

The geometry pass writes that target whenever DDGI is on (as for SSR). Sky visibility needs no extra atlas: it
uses the visibility atlas's spare channel.

Irradiance uses the renderer's ambient convention: cosine-weighted mean radiance (irradiance / pi) times
`albedo (1 - F)(1 - metallic)`, which is Lambert's `albedo / pi` times irradiance. (Before 2026-11-24 receivers also
divided by pi, so sky and probe light reached diffuse surfaces at a third of its strength while reflections of the
same sky were full strength; reflections looked far too strong wherever ambient light was the only light.) An unoccluded scene therefore looks as it does without DDGI: the GPU check
measures 0.96 of the flat-ambient brightness on open ground, the difference being ambient Fresnel, which the geometry
pass omits.

### Reflection trace

With **Reflection Trace**, `DdgiVolume::Apply` first runs `DDGIReflectionTrace.slang` at half resolution. Each texel
traces for the top-left pixel of its 2x2 block. When that pixel is no rougher than **Reflection Trace Roughness**:

1. It marches the voxel scene from a voxel and a half above the surface along the reflection. The march is a cone as
   wide as GGX's lobe at that roughness, never under 3% of the distance, for at most 64 steps.
2. It records how much the scene blocks the reflection, and the radiance of what blocks it:
   - the voxels' radiance, plus the probes' light reflected at the hit (as DDGI's voxel rays with **Multiple
     Bounces**);
   - where the surface cache holds the hit's surface, the cache's lit radiance instead, with the same probe light.
3. Pixels it skips (sky, too rough, outside the voxel scene) are marked untraced.

`DDGIApply.slang` reads the four traces around each pixel, weighted like its probe gathers (same plane within 2% of the
view distance, normals within about 20 degrees). Where they ran, `Reflection Occlusion x sky share x blocked` of the
reflection is replaced by the traced radiance times the split-sum response, in place of the probes' estimate. The
replacement fades out over the last quarter of the roughness range. SSR still replaces both wherever it finds its hit
on screen.

- **Not with hardware rays**: the trace marches voxels, and with the Hardware ray source there is no voxel scene that
  frame. Ray Traced Reflections is the hardware answer. The Profiler names why a requested trace was skipped
  ("DDGI reflection trace: skipped, ...").
- **Detail** is the voxel scene's, sharpened to card texels where the surface cache answers. A mirror's reflection of
  a small object is still SSR's job.
- **Cost** (Vega 8, Basin, 640 x 360, DDGI preset with the surface cache, 2026-12-16): 0.15 ms for the trace, and
  0.10 ms more in Apply. Few Basin surfaces are glossy enough to trace, and the image differs from the untraced one by
  no more than two untraced runs differ from each other.

`PlutoGEVulkanDdgiReflectionTraceTests` (`PlutoGEVulkanRhiTests --ddgi-reflection-trace`) checks a metal floor under a
red emissive wall that hangs above the screen. With the trace, the floor's middle reflects the wall red (76, 0, 0),
while its near edge, whose reflection passes over the wall, keeps the sky. The reflected edge's steepest step is 22
levels traced against 5 from the probes. A floor rougher than the limit renders within DDGI's run-to-run noise of the
untraced image (3 levels).

### Replacing the ray source

`DdgiVolume` depends only on `IDdgiRaySource`; `BasicRenderer::RenderDdgi` picks the source each frame. A source
implements `Trace` with the bindings and output of `DDGIVoxelTrace.slang`: negative distances for rays that start
inside geometry, `PLUTO_DDGI_MISS_DISTANCE` (`DdgiConfig.h`) for rays that see the sky, which reflection occlusion
counts, and a finite distance for rays that leave the scene below the horizon. It also implements `TraceVisibility`,
writing each listed probe's visibility from the sub-cells around it into the probe occlusion volume
(`DdgiVisibilityInputs` documents the layout). `SurfaceTolerance` is how finely it places surfaces, and
`SurfaceToleranceRegions` where that coarsens (the voxel source's outer cascades); lookups offset by one and a half
times the tolerance where they are. The voxel and hardware sources (above) are the two implementations;
scheduling, blending, relocation, classification, sampling and the editor are shared.

The scene each source traces is also what traced shadows for local lights test against the next frame
([Light occlusion](LIGHT_OCCLUSION.md#world-representations)). Its sampling is shared: `VoxelSceneSampling.slang` with
`VoxelSceneBinding` for the voxel scene, and `RayTracedScene.slang` with `RayTracedSceneBinding` for the triangle scene.

## Hardware ray tracing

`RayQueryDdgiRaySource` traces probe rays against triangles with inline ray queries (`DDGIRayQueryTrace.slang`),
in place of the voxel march. Geometry is exact: no voxel leaks through thin walls, no sky through roof junctions, and
probe visibility for leak reduction is an exact segment test. `SurfaceTolerance` is a centimetre instead of a voxel.

- **Scene** (`raytracing/RayTracingScene`): one bottom-level acceleration structure per mesh range and geometry
  revision, built when first seen (at most 64 per frame) and released after 240 top-level builds unused; a top-level
  structure over the GI draw list, rebuilt only when that list changes. Retained draw packets
  (`BasicDraw::preparationRevision`) identify unchanged draws, so a static scene builds it once; a draw without one,
  or a bottom level deferred by the budget, rebuilds it the next frame. Each draw has one hit record, which its
  instances share through their custom index. GPU-skinned and transparent geometry is left out, as from voxel GI, and
  so are draws whose largest instance's bounding radius (`BasicDraw::maxInstanceRadius`) is below
  **Project Settings > Rendering > Performance > Smallest ray-traced instance** (`RAY_TRACED_MIN_INSTANCE_RADIUS`,
  default 0.5 m): grass and debris add top-level instances far out of proportion to the light they bounce. Instanced
  draws with a LOD chain (foliage, scattered rocks) trace their chain's coarsest LOD
  (**Project Settings > Rendering > Performance > Ray-traced geometry**, `RAY_TRACED_GEOMETRY_DETAIL`, `CoarsestLod` by
  default; `AsDrawn` traces what the camera draws; `RayTracingScene::TracedRange`): diffuse GI needs a model's mass and
  coverage, and a canopy's full-detail alpha-tested needles made every crossing ray test many more candidates. On
  LakeDistrict (2026-11-16, RTX 4070 SUPER, 1080p, about 111k traced pine instances) the trace went from 0.69-0.81 ms to
  0.26-0.41 ms, and DDGI as a whole from about 1.5 ms to about 1.0 ms. Draws
  wholly beyond the probe volume's reach (the widest cascade's half diagonal, times 1.25) are left out too, around a
  centre snapped to twice that cascade's probe spacing, so the traced set changes only every few dozen metres of
  travel (`RayTracedSceneSettings` in `BasicRenderer.cpp`). The Vulkan backend reads each bottom level's device
  address once at creation, not per top-level instance.
- **Static geometry**: once a scene marks any rigid mesh **Static**, DDGI's scene (the voxel scene and the ray-traced
  scene) holds only Static meshes, so moving objects never force it to rebuild (`SelectVctScene`,
  `VctSceneSelection.h`); a scene with no Static mesh keeps every rigid mesh. Rays pass through what is left out, so
  walls and roofs that are not Static let the sky light the rooms inside. The editor viewport warns "N large meshes not
  in GI" when meshes 8 m or more across are left out (`RhiSceneTimingStats::giExcludedLargeMeshes`), and the Profiler
  lists every mesh left out.
- **Stable scene**: the GI draw list does not follow the camera. Static commands are submitted whether or not the
  camera sees them (`RenderSceneFrontend::IsRenderCommandAcceptedForSubmission`), and GI packets draw a camera-independent LOD
  (`SelectGiSceneLod`: the producer's caster floor) rather than the view's, so walking neither changes the list nor
  rebuilds its packets. The preparation cache compares each list's own LOD (`RhiDrawPreparationCache::Entry::lod`);
  shadow lists use the caster LOD, so they too keep packets while the view LOD changes beneath their floor.
- **Hits** sample their material's base colour and emission textures where the device supports **textured hits**
  (below), and otherwise use the material's mean diffuse reflectance and emission. The means are each material's
  textures averaged once when they are first read (base colour times the albedo texture's mean, less the metallic
  share from the metallic texture's mean; emission times the emission texture's mean). Imported metal/roughness
  materials keep a metallic factor of 1 with the real metalness in the texture, so the factors alone made every such
  surface black and no light bounced off it. Without the textures' pixels the factors are used. Hits
  receive the directional light, shadowed by a second ray and by the clouds over the hit (the cloud shadow map, or the
  deck estimate beyond it; [CLOUD_SHADOWS.md](CLOUD_SHADOWS.md)), local lights (unshadowed; a rectangle as a
  cosine emitter at its centre) and, with **Multiple Bounces**, the volume's own irradiance. Normals come from the hit
  triangle's positions. A probe whose ray first meets a back face is inside geometry (negative distance), so meshes
  need consistent winding for relocation and classification to see that.
- **Surface cache at hits**: with DDGI's **Surface Cache** on, the cache runs with hardware rays too, and a solid hit
  the cache holds takes its lit radiance by coverage, in place of the direct light and emission above. The cache
  shadows local lights per texel, so walls stop them, which unshadowed hit lighting cannot. The depth tolerance
  follows the ray's footprint, at least 5 cm, in front of the card's surface only: a hit behind it (a floor under
  the same mesh's sunlit roof) never takes its light. Without the cache the trace binds an empty lookup and shades
  hits as before. `PlutoGEVulkanDdgiSurfaceCacheLeakTests` checks a sealed room with both ray sources.
- **Misses** see the physical sky, or report the distance travelled below the horizon, exactly as the voxel source.
- **Textured hits** (`DDGIRayQueryTraceTextured`, the trace built with `PLUTO_RT_TEXTURED_HITS`). Each traced draw's
  record (`RayTracedInstance`, `raytracing/RayTracedSurface.h`, 128 bytes) also holds its vertex and index buffers'
  device addresses, its first index, and bindless indices of its base colour and emission textures with the factors
  that scale them. A hit reads its triangle's three indices and texture coordinates through the addresses
  (`uv`, or `uv2` for emission set to it, times the draw's UV scale), and samples at the mip level of the ray's
  footprint: a cone as wide as the probe's ray spacing (`sqrt(4 pi / rays)` times the distance, widened by the
  grazing angle down to a cosine of 0.1), against the triangle's texel density. The sampled base colour is scaled by
  the base colour factor times one minus the mean metalness (`BasicDraw::meanMetalness`), so it averages to the same
  albedo the mean path uses. A draw keeps its means for a texture when it has none, when its emission reads a channel
  mask, when the metalness of a metallic texture is not yet known, or when the bindless table refuses the texture
  (still uploading, or full; the scene asks again after 120 updates). Foliage alpha is not sampled: leaves still stop
  rays by their mean coverage. `RayTracedTextureTable` registers each texture once with its own trilinear sampler
  and releases those the next top-level build no longer names. Textured hits need the bindless table and 64-bit
  shader integers (`rhi::RayTracingSupport::texturedHits`); the source falls back to the plain trace without them.
  Frame stats report `rayTracedTexturedRecords` and `rayTracedHitTextures`. Not yet run on ray tracing hardware: the
  development GPU has no ray queries. `PlutoGERayTracedSurfaceTests` checks the records and
  `PlutoGEVulkanRhiTests` checks bindless compute pipelines (`CheckBindlessCompute`).

It needs Vulkan with `VK_KHR_acceleration_structure`, `VK_KHR_ray_query` and `VK_KHR_ray_tracing_position_fetch`
(`IRenderDevice::GetRayTracingSupport` names what is missing; `PLUTO_VULKAN_RAY_TRACING=0` turns it off). Frame stats
report `ddgiHardwareRays`, `rayTracedInstances`, `rayTracedSkippedInstances` and `rayTracedSceneRebuilt`; the
profiler shows **RHI DDGI / Acceleration structures** and an **RHI ray-traced GI scene** line.

## Cost

Memory is listed in the inspector: about 68 MiB for Medium's four cascades (atlases, probe states, ray buffer; 52 MiB
with three), the probe occlusion volume (256 bytes per probe, about 7 MiB at Medium), plus
the voxel scene. Screen-sized targets come on top: Apply's three outputs and,
when SSR does not already request it, the geometry pass's environment specular target (8 bytes per pixel each, about
16 MiB at 1920 x 1080). The [profiler](PROFILER.md) shows the GPU stages as **RHI DDGI / Probe
update** (reset, trace, relocate and classify, probe visibility, blend), **RHI DDGI / Apply** and **RHI Voxel
Scene**.
`BasicRendererFrameStats` counts probes traced and reset, rays scheduled and frames per sweep.

See [the measurements](#measurements) below.

### Half-resolution gather

`DdgiSettings::applyResolutionDivisor` (default 2) splits Apply in two. **RHI DDGI / Gather** looks the probes up for
the top-left pixel of each 2x2 block, at half resolution: irradiance and coverage, the reflection lookup and its sky
visibility, and a translucent surface's far-side irradiance (three RGBA16F targets, 2 bytes per full-resolution pixel
each). **RHI DDGI / Apply** then interpolates the four nearest gathers for each pixel, weighted by distance, by how
close the gather's surface lies to the pixel's plane (2% of the view distance) and by normal similarity, and falls
back to the most similar gather where none resembles the pixel. Gathers are premultiplied by coverage, so a cascade's
fading edge interpolates by how much each gather the probes supply; uncovered gathers store zero. The replacement itself is unchanged
(`composeApply`). Probe light is low frequency in space and direction, so this changes little: on Verdant the capture
differs from the full-resolution apply by 76 dB with no pixel off by more than 48 levels, while Apply went from
5.9 ms to 1.4 + 1.4 ms (Vega 8, 1280x720; scene GPU 74.4 to 71.1 ms). 1 gathers every pixel, as before;
`PLUTO_DDGI_FULL_RESOLUTION_APPLY=1` forces it for comparisons, and the Probes debug view always does. The setting travels in the
render packet as the sign of lane 5.x (every lane is taken). The cascade-extent check pins the per-pixel apply, and a
separate check holds the gather within 3% of it on the roofed floor.

## Limitations

- Reflections only lose sky the probes cannot see; their sharp detail still comes from SSR and reflection captures.
  What replaces the sky is the hit radiance along the reflection, in a lobe of about 23 degrees whatever the
  surface's roughness, at a probe's 14 x 14 texels of detail. A mirror floor indoors shows the room's colours by
  direction where SSR misses, not a sharp image. Ray-traced radiance would sharpen it (`DDGIReflection.slang` lists
  the approximations). Where captures and sky blend, occlusion scales the whole reflection rather than its sky part
  alone.
- With Reflection Occlusion on, interior reflections where SSR misses carry the probes' update noise at specular
  gain instead of the noise-free sky term. Under TAA it is not visible (the project stack below flickers less with
  occlusion on); without TAA it shows as grain of about half an 8-bit level.
- Detail is bounded by the voxel size (0.75 units for Medium's 48-unit, 64-voxel finest cascade). Walls thinner than
  a voxel fill one voxel layer, which filtered steps of a voxel would sample as half opaque at best; near the probe,
  where a ray's footprint is one voxel, the trace doubles opacity so such a layer stops it. Some sky light still
  reaches rooms along wall and roof junctions; a **Voxel Resolution** of 128 (High) halves the voxel and removes most
  of it. Small emitters contribute through the voxels' coverage.
- Rooms narrower than about two probe spacings have no probes of their own. Leak reduction keeps the outside light
  out of them, so they are lit only by what reaches probes outside through their openings; inside corners of rooms
  whose walls sit within a voxel of each other read slightly dark, as the occlusion volume cannot tell which side of
  a wall's voxels such a point is on. A finer **Probe Spacing** gives such rooms their own probes. Multiple bounces
  still carry a few percent of outside light into them (2.4-unit rooms received 0-17%, 5% on average).
- Leak reduction adds a little flicker where its visibility changes as probes update (Basin's indirect light: 0.031
  to 0.035 at the pipe racks).
- Coverage is the widest cascade around the camera (about 1,250 units at the defaults, fading from about 370 units
  out); beyond it, surfaces keep the geometry pass's ambient light, darkened in valleys by terrain sky occlusion. That
  is still lighter than the probes' result (about 0.85 of open sky on Highlands valley walls against DDGI's 0.6 to
  0.7), so a fade remains visible on close inspection. Detail drops with each cascade's spacing, so distant bounce
  light is coarse: the fourth cascade's probes are 54 units apart at Medium.
- Fallback probes are stride cells apart, so open-air light is that coarse, and lookups switch between the lattice
  and ordinary cells where a cell's corner probes become active: a small step in light at the edge of covered space.
- Transparent surfaces read neither the occlusion volume nor reflection occlusion, so thin-walled rooms can leak a
  little more light onto glass inside them than onto opaque surfaces.
- Changes reach a probe at its next update, so a light switched on takes a sweep (six to eight frames by default) plus
  hysteresis to settle.

## Trace cost

Tracing dominates DDGI's cost, and most of a voxel ray's steps used to cross empty space: rays that escape to the
sky march through the outer cascades until they leave them (up to 96 steps), and in open levels most probes are
classified inactive yet still traced their 16 fixed rays all the way out. Two changes keep the result and remove
that work:

- **Fixed rays stop at the classification reach.** Fixed rays only feed relocation and classification, which read no
  distance beyond `PLUTO_DDGI_CLASSIFICATION_REACH` (2 probe spacings, or the minimum frontface distance if larger),
  so both sources stop them there (`ddgiFixedRayReach`): one sample past it, so a hit straddling it is placed as
  before, and without the sky lookup their radiance never needed. Output is bit-identical.
- **Empty-space skipping** (`DDGIVoxelTrace.slang`): where a sample is empty and the voxels four footprints coarse
  around the next stretch are empty too (their trilinear sample covers the stretch; opacity below 10^-5), the march
  leaps over it. Empty voxels add nothing, so only where later samples fall changes; the step before the landing
  point stands in for the previous sample, so hits are placed as before. Two and eight footprints were slower (more
  short leaps, and more failed tests near geometry).

On a Vega 8 iGPU (Vulkan): the GITest courtyard at Medium went from 40.5 ms to 14.0 ms of trace (23.2 ms with the
fixed-ray reach alone), with every captured view within one 8-bit level of before and identical flicker; the
`--gi-performance` room's trace from 14.9 / 29.3 / 102.7 ms to 2.6 / 4.4 / 13.4 ms at Low / Medium / High. Apply,
which runs at render resolution, is now the larger cost at 1080p on that GPU (about 6.6 ms).

## Measurements

`PlutoGEVulkanRhiTests --gi-performance`, 1920 x 1080, RTX 4070 SUPER. The scene is a static lit room with an
emissive panel; figures are the mean of 192 frames after 96 warm-up frames:

| Effect | Total | Trace | Relocate, classify and blend | Apply |
| --- | --- | --- | --- | --- |
| DDGI Low | 0.71-0.80 ms | 0.40-0.47 ms | 0.02 ms | 0.30-0.31 ms |
| DDGI Medium | 1.06 ms | 0.73-0.74 ms | 0.02 ms | 0.30 ms |
| DDGI High | 2.33 ms | 1.99-2.00 ms | 0.03 ms | 0.31 ms |
| SSGI defaults | 0.61-0.63 ms | 0.43-0.44 ms | 0.09 ms denoise | 0.07 ms composite |

Two runs, three cascades, multiple bounces and reflection occlusion, before leak reduction. With it (0.3), a later
session measured Medium at 1.14 ms: 0.04 ms for probe visibility and 0.03 ms more Apply (0.33 ms). Reflection
occlusion costs about 0.1 ms of
Apply: the same session measured 0.19-0.20 ms without it, and no change to Trace. The GPU's clocks varied by about
1.5x between sessions, so compare the rows with each other rather than with other measurements.

The fourth cascade (2026-12-08) keeps Probes Per Frame, so trace cost is unchanged; the extra probes add classification
and blend work and a larger atlas. In FlyingDemo's Highlands at Medium (RTX 4070 SUPER, 1080p) DDGI went from about
0.70 ms with three cascades to about 0.83 ms with four.

In the Testing project's Sponza arcade (`--ddgi-scene ... preset=project://Managed/main.plutopostprocess full=1`, with
SSR, TAA and auto exposure), the mean second temporal difference of the final image was 0.32 with Reflection
Occlusion at 0 and 0.24 at 1: occlusion removes the sky sheen indoors without adding visible flicker.

The voxel scene costs nothing measurable here because nothing in the room changes. Moving geometry or lights adds
the voxel scene's progressive voxelization and relighting work. Tracing dominates, so
**Probes Per Frame** and **Rays Per Probe** are the main cost controls; Apply depends only on resolution.

## Validation

- `PlutoGEDdgiProbeGridTests`: storage addressing, scrolling, scheduling, settings sanitising, quality levels,
  packet round trips (each switch in the flags lane on its own, and the fallback stride), the radiance atlas' memory, the effect's parameter
  handling, and that DDGI requests the environment reflection.
- `PlutoGEVulkanDdgiTests`, `PlutoGEOpenGLDdgiTests`: bounce light from an emitter, open-ground brightness (0.85 to
  1.05 of flat ambient), sky occlusion under a roof (below 0.9), and every debug view. Reflection occlusion under the
  physical sky: a glossy metal floor under a roof must lose its sky reflection (below 0.85 of the image without
  occlusion; 0.74 measured) and on open ground keep it (above 0.93; 0.99 measured). Glossy reflections: under a roof
  whose underside glows red, the floor must be over 5% redder with the radiance atlas than with irradiance, which
  also holds the sky beyond the roof's edge. It also checks identical
  bounce light with the grid straddling the world origin and wholly on its positive side, with partial updates. An
  integer `%` on negative cell indices once made surfaces left of or below the origin read other probes' data.
  Switching the emitter off must fade its light as fast with Stable Hysteresis 0.99 as without it (seven frames).
  Fallback probes and transparent surfaces: a quad left out of the ray source and a translucent pane, both high above
  a red-glowing floor where no cascade's probes are active, must turn red with fallback probes (and, for the pane,
  Light Transparent Surfaces) and stay white without; the bounce scene must light the same with and without the
  lattice.
  Probe reactivation: probes that traced a red floor once and went inactive must not light a wall that appears beside
  them red after the floor goes dark (blending their stale ray slots peaked at 0.09 of the light; now 0).
  Leakage: sealed rooms with 0.3-thick walls at five placements against the grid. An 8-unit room must stay below 0.5%
  of the outside light in every placement, a 2.4-unit room below 12% on average (5% measured), and the same narrow
  room must still leak over 15% with Leak Reduction off (above its 12% bound; 49% when written, 24% on the Vega 8 voxel ray source), so the check keeps measuring leaks. `--ddgi-leakage`
  prints every placement.
- `PlutoGEEngineGraphicsApiTests --ddgi-scene <project> <scene> <output> <frames> [eye target]` captures a project scene
  with DDGI off, on and in each debug view, for checking real content, and prints each DDGI stage's GPU time (averaged
  over 64 frames); `timeonly=1` stops after the timing.
