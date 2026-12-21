# Baked lighting: lightmaps, light modes and the scene lighting mode

Static geometry can take its shadows and bounce light from lightmaps baked on the CPU, while characters and other moving
objects keep realtime lighting and cast realtime shadows. Three settings decide what is baked and what stays realtime:

| Setting | Where | Values |
| --- | --- | --- |
| **Lighting Mode** (per scene) | The **Lighting** panel (Scene > Lighting > Lighting Panel...) | **Realtime**: lightmaps are ignored and every light is realtime. **Baked**: static meshes use their lightmaps and each light follows its Mode. |
| **Mode** (per light) | Light inspector | **Realtime**, **Mixed** or **Baked** (below) |
| **Mixed Shadows** (per scene) | The **Lighting** panel's "Realtime shadows from Mixed lights" | **Moving Objects Only (Shadowmask)** (new scenes) or **All Realtime** ([below](#mixed-shadows)) |
| **Static** (per mesh) | Mesh inspector | Static meshes with lightmap UVs are lightmapped; every static mesh occludes and bounces light in the bake. |
| **Lightmap Scale** (per static mesh) | Mesh inspector | Texel density relative to the scene's Texels Per Unit (default 1). Lower it on large or distant scenery so the play space keeps its resolution. **0** leaves the mesh out of the lightmap: it still occludes and bounces light in the bake and takes its baked light from the probes, like a moving object. With Mixed Shadows: Moving Objects Only, such a mesh outside the probes' box has no static shadows: realtime ones appear only on screen tiles near moving objects, as flickering patches. Use 0 only for scenery that is never in shadow or inside the probes' box. |

## Light modes

| Mode | Static (lightmapped) surfaces | Moving objects | Shadows from moving objects |
| --- | --- | --- | --- |
| **Realtime** | Realtime light and shadows; nothing baked | Realtime | Yes |
| **Mixed** | Realtime direct light; static shadows baked (Mixed Shadows decides whether static objects also cast realtime ones); bounce light baked | Realtime direct light and shadows; bounce from the probes | Yes |
| **Baked** | Direct and bounce light from the lightmap, at no realtime cost | Direct and bounce light from the probes | No |

- Use **Mixed** for the sun and any light that must cast character shadows. Static geometry still gets soft baked
  shadows beyond the realtime shadow distance, and keeps its static shadows when a graphics preset turns realtime
  shadows off. Specular highlights and normal maps stay realtime.
- Use **Baked** for fill and decorative lights. They cost nothing at runtime, but moving objects receive them only through
  the baked probes (automatic, see below), and they cast no realtime shadows.
- Modes only matter while the scene's Lighting Mode is **Baked** and a bake is loaded. Otherwise every light renders in
  realtime, so an unbaked scene is never dark.
- Scenes from before light modes load their lights' old **Static** flag as Mixed (a static light baked its bounce and
  stayed realtime) and non-static lights as Realtime.

The baked static shadow mask belongs to the scene's first directional light when it is Mixed and casts shadows. It is
used only while that light shines from the direction it was baked from (within about a degree): turning the sun, or a
physical sky's moon at night, switches it off until the next bake. Mixed point, spot and rect lights bake their bounce
and keep realtime shadows only.

## Mixed shadows

A Mixed sun shadows static geometry in one of two ways:

| Mixed Shadows | Static objects' shadows | Moving objects' shadows | Cost |
| --- | --- | --- | --- |
| **Moving Objects Only (Shadowmask)** | Baked: the lightmap's shadow mask on lightmapped surfaces, the probes' sun visibility on everything else (moving objects, terrain, foliage) | Realtime, onto everything | The realtime shadow is filtered only where a moving object's shadow can fall, and static objects stay out of the shadow maps |
| **All Realtime** | Realtime, sharpened by the bake beyond the realtime shadow distance | Realtime | Every pixel filters the realtime shadow every frame |

New scenes use **Moving Objects Only**. Scenes saved before the setting existed load as **All Realtime**, so they look
as they did. The Lighting panel lists it as an issue when shadowmask is not working, and says what it is
waiting for: a bake, a Mixed sun that casts shadows, or a rebake after the sun turned.

Trade-offs of **Moving Objects Only**:

- Static shadows are as sharp as the lightmap. Raise **Texels Per Unit** for crisper edges.
- Static objects' shadows on moving objects and unlightmapped surfaces come from the probes, so they are soft and
  coarse (the probe spacing). Lower **Automatic Probe Spacing** (or place an Adaptive Probe Volume) for finer ones.
- The sun's realtime contact shadows are off; moving objects keep their shadow maps.
- Static objects stay in the realtime shadow maps while something else reads them there: a shadowed spot light with
  virtual shadow maps, volumetric fog, or water. The profiler's "RHI shadowmask" line says when this happens.
- Like the shadow mask, it applies only while the sun shines from where it was baked.

## Baking

The Lighting panel's **Setup guide** walks through these steps for the open scene, ticking each off as the scene meets
it, with a button for each fix (below).

1. Mark level geometry **Static**.
2. Give static meshes lightmap UVs (below).
3. Set each light's Mode. Add a **Physical Sky** for sky light. Moving objects need nothing placed: the bake fits
   [automatic probes](ADAPTIVE_PROBE_VOLUMES.md#automatic-probes-no-volume-needed) to the static geometry.
4. Click **Bake Lighting** in the **Lighting** panel (Window > Tools > Lighting, or Scene > Lighting > Lighting
   Panel...), or press **Ctrl+Alt+B**. The first change or bake adds a **Baked Lighting** object holding the settings.
   The panel shows the step, a progress bar and the time taken, with **Cancel Bake**; the scene saves when done.

The atlas is saved to `Assets/Lightmaps/<scene>.plutolightmap`. The scene references it and builds always include it.

### The Lighting panel

One place for everything a bake needs, top to bottom:

- **Status**: *Not baked yet*, *Up to date*, or *Out of date* when a static mesh or a Mixed or Baked light moved or
  changed since the last full bake, or a probe volume moved. While the scene's Lighting is Realtime it says that
  first (*Baked lighting is off*), since nothing baked shows. Each state has an icon and words, not colour alone.
  The bake button sits beside the **quality** choice: **Draft** (fast, noisy: for checking light placement),
  **Standard**, or **High** (about four times longer). **Bake probes only** re-bakes the probe volumes and reflection
  captures and keeps the lightmaps.
- **Setup guide** (folds away; open while a step is left): the path from an unlit scene to baked shadows and bounce
  light, each step ticked off from the scene's state (`LightingPanel::DescribeSetup`), with what to do and a button:
  1. *Use baked lighting*: Lighting Baked (**Use Baked Lighting**).
  2. *Mark level geometry Static*: static meshes, all with lightmap UVs (**Select N Objects**, **Show Model**).
  3. *Bake the sun's shadows*: the sun (first directional light) Mixed with Casts Shadows
     (**Make Sun Mixed**, **Turn On Sun Shadows**, **Select Sun**). A Baked sun counts as optional: its light and
     shadows come only from the lightmap (no sharper than a texel, no sun highlights on static surfaces, no sun shadows
     from moving objects), so the step offers **Make Sun Mixed**, the usual choice for looks (Unity's Mixed sun,
     Unreal's Stationary one). No sun is fine: advice only.
  4. *Choose the other lights' Mode*: advice, not counted: Realtime lights add nothing to the bake
     (**Select Them**, **Make Them Mixed**).
  5. *Bounce light (GI)*: a sky or a Mixed or Baked light to bake from, and the bounce count.
  6. *Light moving objects with probes*: done by the automatic probes, or by a placed Adaptive Probe Volume; to do only
     when Automatic Probes is off and no volume is placed (**Turn On Automatic Probes**). Advice when an Ambient Light
     Volume is left over from an older bake (one over the whole level hides the automatic probes; **Select Them**).
  7. *Bake*: baked and up to date (or turn on Auto Bake).
  The light buttons are undoable edits.
- **Issues** the last bake reported, each with **Select** and a fix (undoable, then bake again):
  - lightmap UVs the bake cannot use (overlapping, outside 0..1, no area), and lightmapped meshes with cut-out
    (alpha-tested) materials: **Light With Probes** sets their Lightmap Scale to 0, as engines light foliage;
  - draws too large for a page: **Use Lower Lightmap Scale** sets each to the scale it fitted at (the light does not
    change, the warning goes; `SceneBakeIssue::fittingLightmapScales`);
  - the atlas out of room: **Allow One More Page**;
  - what keeps shadowmask from working once the sun is Mixed.
  Not from the bake: more than one Baked Lighting object (**Keep First**, **Keep Second**, ...:
  `EditorShell::KeepOnlyBakedLighting` removes the others and, as they all wrote the scene's one lightmap file, marks
  the kept bake out of date). What the guide covers is not repeated.
- A switched-off Baked Lighting (object inactive or component disabled) shows realtime lighting, said in the status
  line with **Switch On**. Baking or changing a lighting setting switches it back on (`Scene::EnsureBakedLighting`)
  rather than adding a second object: a second one used to appear that way, and switching the first back on then put
  the wrong lightmap layout in use (garbled light).
- **Scene**: Lighting Baked or Realtime; realtime shadows from Mixed lights for **moving objects only** (faster) or
  **every object** (sharper); **smooth lightmap filtering** (bicubic, on by default); whether realtime GI stays on with
  the bake. All but the first are disabled while Lighting is Realtime, where they do nothing.
- **Probes and reflections**: **Automatic probes** and their spacing, with what the last bake made of them (count,
  spacing, whether the budget widened it), disabled while a placed Adaptive Probe Volume replaces them; placed probe
  volumes (click one to select it); automatic reflection captures, placed from whichever probes are drawn, and how
  many; streamed sections.
- **Lightmaps**: the resolution in texels per metre, with atlas size, pages, bounces and samples under **Advanced**.
- **Baked data**: what the bake holds and costs, and **Clear Baked Lighting...** (asks first).

Scene > Lighting keeps the shortcuts: **Bake Lighting**, **Bake Probes Only**, **Cancel Bake** and the panel. A probe
volume's inspector has **Bake This Volume** to re-bake just that volume.

### Auto Bake

**Auto Bake** (a checkbox under the panel's status, and a setting of the Baked Lighting object, saved with the scene)
rebakes the lighting by itself, like Unity's Auto Generate:

- It starts a second after edits settle (and no mouse button is held, so not in the middle of a gizmo drag) when a
  static mesh, a Mixed or Baked light, a bake setting or a probe volume's box changed since the scene's lighting was
  baked. A scene opened with Auto Bake on bakes at once if its saved bake no longer matches it.
- The editor stays editable during an Auto Bake (a bake started by hand locks the scene until it finishes): the bake
  works on its own copy of the geometry and lights. A change during one cancels it and drops its results, even one
  made in its last moments; the next starts once edits settle again. **Cancel Bake** stops it until the next change,
  and so does a bake that fails. Pressing Play cancels it too, and it bakes again after Stop.
- Its results are not an undo step: undo takes back the edit, and Auto Bake rebakes for the scene as it is then. An
  undo that brings back older lighting (a whole-scene step from before the bake) counts as needing a bake.
- It bakes everything at the panel's quality, as **Bake Lighting** does, but keeps the result in memory: the
  viewport shows it at once and the scene is marked changed. **Saving the scene** writes the atlas and adaptive probe
  files and then the scene, so scene and files always match; closing without saving keeps the last saved bake. It
  leaves automatic reflection captures where they are (placing them saves the scene): **Bake Lighting** places them.
- It is off by default and per scene, so scenes without baked lighting never bake by themselves. Sky changes are not
  watched (as the Out of date status does not watch them): bake by hand after changing the sky.

Headless (CI or tools): `PlutoGERenderSceneShot <project> <scene> --bake-lighting <output.plutoscene> [--cpu-bake]`
bakes lightmaps and ambient volumes and writes the atlas beside the output scene (each streamed section's as
`<output>_<section>.plutolightmap`). It prints the wall time and whether the GPU integrated the lightmaps.

### GPU baking

On a GPU with ray queries, the editor and RenderSceneShot integrate lightmap texels and bake probe volumes on the GPU.
On an RTX 4070 SUPER against 16 CPU threads, Bistro's lightmaps take 2.7 s against 50 s (the whole bake 5.5 s against
53 s) and RocketLeg's 1.1 s against 58 s; an Adaptive Probe Volume over Bistro (210,310 probes) bakes its probes in
0.19 s against 1.9 s. Nothing needs setting up. The result is the CPU bake's: the GPU runs the same integrator, with
the same sample sequences, on the same texels and probes, so the two agree to rounding (the paths of a few texels part
ways after a bounce; a probe that starts exactly on a surface may be judged valid by one and not the other).

- Only the per-texel and per-probe work moves: for texels direct light, shadow mask, sky visibility, gather rays with
  their bounces, and directionality; for probes relocation and validity, the distance map, the light arriving from
  every direction, sky and sun visibility and Baked lights. Rasterising texels, the denoiser, dilation, the adaptive
  volume's layout and stitching stay on the CPU, and so do reflection captures. GPU probes do not wait for the CPU's
  BVH, which builds meanwhile.
- Materials are read as on the CPU: base colour, alpha-tested cutouts, emission, and shader graphs, which the GPU
  evaluates at each hit with the renderer's graph interpreter.
- The CPU bakes instead when the device has no ray queries (the Console says why), with **--cpu-bake** (for
  `--bake-lighting` and `--bake-ambient`), when probe diagnostics are logged, when the scene does not fit on the GPU (out of memory, or more than 2 GiB of triangles or textures: some 20 million
  triangles), and when the GPU fails partway (the Console says so; the bake still finishes).
- The editor keeps working while the GPU bakes, at about 30 frames per second: each frame it gives the GPU as much
  work as fits in the rest of the frame, in slices of a fraction of a texel's samples. A High-quality RocketLeg bake
  takes 6.9 s that way. Cancel Bake stops it at once.
- Opening a scene with baked lighting prepares the GPU baker in the background (its shader takes a few seconds to
  compile the first time), so the first bake does not wait for it.

### Streamed sections

A level split into scenes that scripts stream in and out (`SceneManager.LoadAdditive`) bakes from its persistent scene:

1. In the persistent scene's **Baked Lighting** object, add each section scene to **Streamed Sections**.
2. **Bake Lighting** loads the sections for the bake. Their static meshes, lights and the scene's sky light each other
   across section borders: a section's building shadows the street next to it, and a section's Mixed lamp lights its
   neighbours' walls.
3. The scene's own draws go into its atlas as before. Each section's draws go into an atlas of its own,
   `Assets/Lightmaps/<scene>_<section>.plutolightmap`. The persistent scene stores them; the section scenes are not
   changed.
4. Ambient Light Volumes inside a section are baked with the level too (by Bake Lighting and by a bake of the ambient
   volumes alone), and stored the same way: in the persistent scene, by the section file's entity IDs. The persistent
   scene's own volumes see the sections' geometry and lights in both bakes.

At runtime a section's atlas is read on the streaming worker with the section's scene. The section then waits, in the
Ready state, while the renderer uploads its pages into free slots of the lightmap texture array, a band of rows per
frame (about 16 MB) without waiting for the GPU. Its entities load once every slot is complete, so its static meshes
never draw a frame without their lightmaps or with half-written pages. A renderer that stops drawing the scene does not
hold streaming up: after 120 frames the section loads anyway and its meshes take their lightmaps when the upload
finishes. With nothing rendering the scene (a server), nothing waits. Its slots are freed when it unloads. The scene's
pages and other sections' pages never move, so nothing else re-uploads. Its volumes take their probes from the
persistent scene's bake as it loads.

A section loaded without a bake (not listed, or listed after the last bake) is lit by the ambient volumes, like moving
objects. The console says why when a section with static meshes gets no lightmaps: not covered by the scene's bake, the
atlas missing, or larger than the bake's pages.

A section baked with one persistent scene has that scene's lighting. Loaded into a scene that did not list it, it has no
lightmaps. Section scenes may contain a Baked Lighting object of their own (for baking them standalone). It is ignored while they
are streamed in: only the persistent scene's object counts.

### Lightmap UVs

A lightmapped mesh needs a secondary UV set (`uv2`) in which every triangle has its own texels, inside 0..1, with no
overlaps. Each submesh is lightmapped as its own draw and gets its own layout. A draw whose UVs leave 0..1, have no
area or overlap is lit by probes instead and reported. Overlap is measured: the draw's UVs rasterised on a 128 x 128
grid over their bounds, overlapping when more than 10% of the covered cells lie under two triangles
(`kMaxLightmapUvOverlap`; foliage cards sharing a leaf's UVs, mirrored halves), or at once when the triangles' UV area
exceeds their bounds by 5%.

Cut-out (alpha-tested) meshes are lightmapped but reported: a 25 cm texel spans leaves and gaps, some inside the bush
and some seeing the sky, so hedges bake as black and white blotches. Lighting them from probes (Lightmap Scale 0) is
what engines do for foliage; in Bistro the box hedges then match their realtime look.

- **Authored**: a second UV set (glTF `TEXCOORD_1`, FBX/OBJ channel 1) is used as it is.
- **Generated, model pipeline**: Content Browser > model > Import Settings > **Generate lightmap UVs**, then Apply and
  Reimport.
- **Generated, model files referenced directly** (older scenes, `project://Models/x.glb` on a mesh): the mesh
  inspector's **Generate Lightmap UVs** appears on static meshes without lightmap UVs.
- **Built-in shapes**: the cube has a hand-made layout; quad, plane, sphere and cylinder get generated ones. A static
  built-in shape stretched unevenly (a cube scaled into a floor or wall) draws and bakes with its own copy, unwrapped
  at its world scale, so every face gets the requested texel density
  (`MeshComponent::GetLightmapMesh`, `Mesh::CreateScaleFittedLightmapUvs`). Only scenes with a Baked Lighting object
  use copies; a copy is refitted when the stretch changes by about 2%, which needs a rebake.

Generated layouts come from a planar chart unwrapper (`render/LightmapUvs.h`): triangles whose normals stay within 50°
of each other form a chart, each chart is projected onto its mean plane in world units, turned to its smallest
bounding box and packed with gutters. Hard-surface and architectural meshes unwrap well; dense organic meshes produce
many small charts.

## Debugging

The viewport's debug view menu (Post Process, Quadrants, ... ) has two baked lighting views:

| View | Shows |
| --- | --- |
| **Lightmap** | The lightmap's baked light alone, untextured and through a simple tone curve. Surfaces without lightmap texels are dark grey. Look here for noise, light leaking under walls, dark seams between charts and blocky low-resolution shadows. |
| **Lightmap Coverage** | **Green**: lightmapped. **Yellow**: has lightmap texels but the scene's Lighting Mode is Realtime. **Red**: a static mesh the bake left out (no lightmap UVs, unusable UVs, or not baked since it became static). **Grey**: lit without lightmaps (moving objects, terrain, scattered foliage), which take baked light from the probes. |

What the Lightmap view holds depends on the lights' modes: with a Mixed sun it is the bounce and sky light (the sun's
direct light stays realtime); with a Baked sun it includes the sun's direct light and shadows. To see the baked
lighting as players will, set the sun to Baked temporarily: moving objects then lose their realtime sun shadows.

Pixels are written by `BasicLit.slang` into the albedo target (`LightmapSampling.slang` `lightmapDebugColor`, chosen by
`geometryParameters.y`) and shown by `DisplayOutput.slang`. Static meshes mark their draws with
`LightmapRect::staticReceiver`, which reaches the shader as z = -1 in the draw's lightmap constant.

## Settings (Baked Lighting object)

| Setting | Default | Meaning |
| --- | --- | --- |
| Texels Per Unit | 4 | Lightmap texels per metre, multiplied by each mesh's Lightmap Scale. The bake lowers it only when the draws do not fit Max Atlas Pages pages of Max Atlas Size; the status bar reports what it used. |
| Max Atlas Size | 2048 | Width and height of an atlas page, in texels. |
| Max Atlas Pages | 4 | Pages the bake may fill before it lowers the density. Each page costs Max Atlas Size² × 8 bytes per layer on the GPU (32 MB per layer at 2048), so 2 pages with the three default layers is 192 MB. Scenes saved before the setting load as 1, the single page they were baked into. |
| Chart Padding | 2 | Empty texels around each draw's charts, filled by dilation so filtered reads never pick up a neighbour. Bicubic filtering reaches 2 texels past a chart's edge: keep at least 2. |
| Lightmap Filter | Bicubic | How surfaces read the atlas between texel centres. **Bicubic** is a cubic B-spline over 4 x 4 texels in four bilinear reads, the filter Unity and Unreal use for lightmaps: texels and the steps along baked shadow edges do not show, at a slight blur. **Bilinear** is one hardware read: cheaper, with diamonds and stair-steps at low density. Applies without a rebake; every scene, older ones included, starts Bicubic. |
| Direct Shadow Samples | 16 | Shadow rays per texel for soft (Shadow Softness) directional shadows. |
| Indirect Samples | 128 | Gather rays per texel. More samples, less noise. |
| Sky Visibility Samples | 64 | Rays per texel for the sky visibility layer, which occludes lightmapped surfaces' sky reflections and relights reflection captures without the ambient volumes. 0 bakes no layer: lightmapped surfaces then take those terms from the volumes, at a cost. |
| Reflection Occlusion | 1 | How strongly the sky visibility layer occludes sky reflections (0 to 1), as an ambient volume's setting does. Applies without a rebake. |
| Realtime GI | Off While Baked | **Off While Baked** leaves the camera's DDGI and SSGI out while baked lighting is active: lightmaps light static geometry, and ambient volumes light moving and unlightmapped surfaces, fog and glass. **Alongside Bake** keeps them running, lighting what the bake leaves out. Scenes saved before the setting load as Alongside Bake. See [Realtime GI](#realtime-gi). |
| Bounces | 2 | Diffuse bounces. 1 is light reflected once off a surface. |
| Bounce Strength | 1 | Scales every bounce. 1 is physically based. |
| Denoise | on | Edge-stopping filtering of the gathered light and sky visibility within each draw: removes sampling noise and fireflies, keeps contact occlusion (see below). |
| Streamed Sections | none | Section scenes the bake lightmaps with this one, each into pages that load and unload with it (see [Streamed sections](#streamed-sections)). |
| Auto Bake | off | Whether the editor rebakes the scene's lighting by itself after edits (see [Auto Bake](#auto-bake)). The runtime ignores it. |
| Directional Lightmaps | Dominant Direction | Keeps where each texel's light comes from, so normal maps and detail normals on lightmapped surfaces pick up the baked sun and bounce (see "Directional lightmaps" below). None bakes one value per texel. Scenes saved before the setting existed load as None. Costs a layer (8 bytes per texel) and one texture read per lightmapped pixel. |

## Realtime GI

Lightmapped surfaces ignore DDGI and SSGI (they write indirect alpha 0.375, below), but both effects still update
and trace every frame. On Bistro at 1080p Ultra (RTX 4070 SUPER, docs/dev/static-lighting-plan.md) a baked scene with
both running took 8.7 ms a frame and 5.9 ms with them off. SSGI alone cost about 2 ms and changed 0.1% of the
pixels. With **Realtime GI: Off While Baked** (`BakedLightingComponent::SetRealtimeGi`), the scene renderer drops
both effects from every view after the quality tier's own filter (`RhiSceneRenderer`). The profiler and
RenderSceneShot then report "Realtime GI: off while baked". Use Alongside Bake when static meshes without lightmap
UVs, or moving objects, need more than an ambient volume's coarse light.

## How it works

**Bake** (background thread, texel integration on the GPU when it can; `engine/scene/src`):

- Draws that fit one page get a page shrunk to what they hold, as before pages existed. Otherwise the bake fills
  pages of Max Atlas Size, largest draws first (`SkylinePacker::PackWhatFits`), and lowers the density only when Max
  Atlas Pages are full. Every page shares one height, so they stack into one texture array. The bake rasterises,
  dilates and denoises the pages as one tall image; dilation and the denoiser only mix texels of the same draw, so
  nothing crosses a page. Bistro bakes at 4 texels/m on 2 pages of 2048 (2.9 on one page).
  When the density still drops, the bake report says so and names the setting that buys it back (Max Atlas Pages,
  with a page's GPU cost). The editor logs every bake report to the Console, as a warning when it has something to
  act on (meshes left out, capped draws, lowered density); the status bar shows only its start. The Baked Lighting inspector shows that cost and warns when the last bake used every
  allowed page.
- A draw wider than a quarter of Max Atlas Size at the requested density (`kMaxTargetAtlasFraction`, for example a
  ground plane kilometres wide) is capped to that width and loses density alone. The bake report names it. Before
  this, one such draw lowered every draw's density until it fit: Bistro's 10 km static floor took the scene from 4 to
  0.19 texels per metre.
- With Max Atlas Pages above 1, a draw may instead fill a whole page of its own (`kMaxTargetPageFraction`), as Unity
  lets an object fill a lightmap, when that keeps at least half its density (`kMinPageDrawDensity`). RocketLeg's
  arena floor, about 100 m across, went from 1.57 texels/m (64 cm texels, visibly blocky) to the requested 4 on its
  own page; a 10 km ground plane, blurry either way, keeps the quarter-page cap instead of taking a page. With one
  page the report suggests raising Max Atlas Pages.
- `bake/BakeKernel` is the ray kernel the probe and lightmap bakes share. It holds the static triangles with their
  materials, a BVH, readable albedo textures, the Mixed and Baked lights, and the sky (`BakeEnvironment`).
- `lightmap/LightmapBake` groups static mesh triangles by draw (entity and submesh). It sizes each draw from its world
  area, packs the draws with a skyline packer, and rasterises their uv2 triangles into texels, including texels a
  triangle only grazes.
- Texel samples sit at least a ray epsilon inside their triangle. A texel snapped to a chart's edge would otherwise
  lie in the plane of the surface the triangle meets there (a wall's bottom row in the floor), where whether its rays
  hit that surface depends on rounding.
- Each texel integrates three things (on the GPU when it can: `render::GpuLightmapBaker`, a ray-query compute port of
  the CPU `Integrator` over per-bucket BLASes of the static triangles, opaque and alpha-tested, casting and not;
  `bake/GpuBakeScene` packs the triangles, materials, textures, graphs, lights and a tabulated sky for it):
  - the Baked lights' direct light, with soft shadow rays;
  - the Mixed sun's visibility, for the mask;
  - both over the texel's footprint (`TraceBakeTexelLightVisibility`): Direct Shadow Samples rays start from points
    spread over a disc of the texel's area in the surface's plane (its size measured per triangle when rasterising),
    so a texel a shadow edge crosses holds the share in light and the edge is anti-aliased instead of stepped at the
    texel grid. Points the centre cannot reach along the surface (under a wall standing on it) are skipped. In
    Bistro 14% of the mask's texels hold such partial values; the bake took about 40% longer (17 to 23 s);
  - with Sky Visibility Samples above 0, which directions reach the sky: rays spread evenly over the sphere (the probe
    bake's set, turned per texel), those below the surface blocked, reduced by `SkyVisibilityAccumulator` to the same
    L1 form the probes store;
  - cosine-weighted, stratified gather rays that read sky radiance when they escape. At surfaces they hit, they add that
    surface's emission and the direct light of every Mixed and Baked light, then bounce on;
  - with Directional Lightmaps, where that light comes from: each gather ray and each Baked light's direct light adds its
    direction weighted by its luminance.
- The gathered (indirect) light and the sky visibility layer are denoised within each draw, then each draw is dilated
  into its padding. Direct light and the shadow mask are not filtered. The gathered light is despeckled first: a texel
  more than 3 times brighter than every neighbour on its surface (`kSpeckleRatio`, at least 3 such neighbours) is a
  firefly, a few gather rays that found a small bright emitter, and is scaled down to that bound. The value stop below
  would otherwise keep it apart from its neighbours and the wider passes would spread it into a blotch: Bistro's
  coloured bulbs left texel-sized red and cyan squares on the facades, which this removes while the frame's mean
  brightness moves by under 0.3%. The denoiser is an edge-stopping à-trous filter
  in the manner of SVGF: three passes of a 5 x 5 B3-spline kernel at steps of 1, 2 and 4 texels, where a neighbour
  counts only when it is
  - the same surface: same draw, normals within a few degrees (`facing^8`), on the texel's plane (a Gaussian of the
    plane distance in texels), and no farther in the world than its atlas distance allows, so charts that sit side by
    side in the atlas but apart in the world never mix;
  - within the texel's sampling noise: each texel records the variance of its estimate (the per-sample spread of the
    gathered luminance, or of each sky ray's share of the visibility along the normal, over the sample count), and a
    neighbour's weight falls off as `exp(-|difference| / (sigma * stddev))` with the variance blurred over 3 x 3
    texels. The filtered variance is carried into the next pass, so each pass is stricter than the last.

  Noise on flat, open surfaces averages away, while gradients the samples resolve (the occlusion under a table, a
  bounce-lit corner) survive: a 2 m box held 1 m over a floor keeps its sky occlusion (0.59 against the converged
  0.56; the earlier geometry-only filter gave 0.77). The variance is the independent-sample one, which overstates the
  noise of the stratified sequences, so the stop's sigma is 1. The passes run in parallel over atlas rows.
- Probes (`BuildProbeVolume`) add the Baked lights' direct light, so moving objects receive it, and record how much of
  the Mixed sun reaches each probe (`BakedProbeVolume::sunVisibility`, soft shadow rays), for shadowmask. The sun is the
  one whose static shadow the lightmap's mask holds (`FindShadowMaskLight`).

**Storage**:

- `BakedLightingComponent` owns the lighting mode, settings and bake output: the atlas, each draw's rect and the mask's
  light direction.
- The atlas is a `.plutolightmap` file (`LightmapFile.h`): versioned, one or more half-float RGBA layers sharing the
  charts (`LightmapAtlas::layers`): `IrradianceShadowMask`, then optionally `SkyVisibility` and `Directionality`.
  Version 2 lists the layers; version 3 adds a page count, and every layer then holds its pages one after another
  (`LightmapAtlas::pages`). One-page atlases are still written as version 2. Version 1 files load as one layer. New layer kinds append a `LightmapEncoding` and a slot in `LightmapLayerOrder`.
- Rects are stored in the scene as compact text. Version 3 adds each rect's page (`LightmapRect::page`) and is
  written only when a rect is past page 0.
- Section bakes are stored as "Lightmap Sections" text (version 2): the page size, then per section its scene and
  atlas references, its rects and its volumes' probes (`EncodeProbeVolume`, the volume component's own text). Rects and
  volumes are keyed by the entity IDs in the section's scene file. Version 1 (no volumes) still loads. A streamed
  section's entities get fresh IDs (`Scene::AdoptSectionEntities` returns the remap);
  `BakedLightingComponent::AttachSection` re-keys the rects to them and `ApplySectionVolumes` gives the loaded volumes
  their probes. A bake whose scene has no static draws of its own
  writes only the rect text's header (the shadow mask) and no atlas.
- Ambient volumes store their probes as versioned text; version 4 adds the sun's visibility and its direction. Older
  versions still load, without it.
- Meshes look their rect up when they rebuild render commands, and a new bake marks them dirty.

**Rendering**:

- Each draw carries its rect (`RenderCommand::lightmap`, then `BasicDraw::lightmap`), which reaches the shader in its
  object constants: bound, streamed, or the bindless instance record.
- The atlas is one RGBA16F texture array bound per pass (set 0 binding 42), one slice per page and layer
  (slice = slot × layers + layer). `BakedLightingComponent::GetResidency` lists the slots: the scene's own pages first,
  then each loaded section's (`LightmapResidency`). Every slot has the bake's page size (`LightmapBakeOutput::pageSize`,
  the largest page of any of its atlases). A smaller page sits in a slot's top-left corner, and its rects are scaled to
  match (`LightmapRectInSlot`), so texel centres stay put. Layers an atlas lacks read as neutral (`StackLightmapSlot`).
  `RhiSceneRenderer::WriteLightmapSlots` rewrites a slot in place when its serial changes
  (`IRenderDevice::WriteTextureLayerRows`, which does not wait for the GPU): the scene's own slots (`ownSlots`) and
  slots already in use whole in one frame, a streamed section's new slots a band of about 16 MB per frame. It records
  each finished slot in the residency's `LightmapUploadLedger`, which the scene reads
  (`BakedLightingComponent::IsSectionUploaded`) to load the section's entities, or publish their rects, only then. It
  re-creates the texture only when the page size or layers change, or when the slots no longer fit (or fill under half
  of it). The new texture is created empty with room to spare (a power of two of slots) and filled by the same writes. A rect's page travels in the integer part of its packed U
  offset (`LightmapRect::Packed`), so draw records do not grow; the shader splits it off with `floor`. `BuildSceneLighting` decides whether baked
  lighting is active, the sun's mode and whether the mask applies.
- `BasicLit.slang` (`LightmapSampling.slang`) uses the lightmap in place of the ambient grid and sky diffuse light,
  takes the darker of the realtime shadow and the mask, and leaves out a Baked sun.
- Lightmapped pixels write indirect alpha 0.375, so DDGI and SSGI keep the baked light; SSAO still applies.
- Baked local lights are not submitted.
- A Baked sun costs no realtime shadow work: `ResolveBakedLighting` clears `BasicLighting::shadowsEnabled`, which skips its
  virtual shadow maps or cascades, the directional shadow mask pass and its contact shadow (local lights keep theirs).
  Realtime GI (VCT injection, ray-traced DDGI) leaves it out too (`BakedLightingFrame::DirectionalBaked`), since its
  bounce is already in the lightmaps and probes.
- The renderer stacks the layers in one texture (`StackLightmapLayers`, `LightmapSampling.slang`
  `lightmapLayerCoordinate`, which keeps reads half a texel inside their layer), so a new layer needs no binding.
- With the sky visibility layer, lightmapped surfaces take sky reflection occlusion and capture relighting from their
  texels (BasicLit `lightmapEnvironment`), everywhere rather than only inside ambient volumes, and read nothing from the
  volumes: their pipelines compile the probe grid out (`SurfaceFeatures.h` `DrawSurfaceFeatures`). Without it they
  defer the grid's reflection terms to the screen-space resolve when it applies them (BAKED_ENVIRONMENT_LIGHTING.md,
  "Cost"); a forward grid sample per lightmapped pixel would cost more than the rest of their shading. Otherwise the
  resolve (`DeferredProbeIrradiance`) runs only over 32-pixel tiles
  touched by unlightmapped opaque draws (`DeferredProbePixelRegion`, per instance through
  `BasicDraw::localBoundingSphere`), and not at all when there are none. Wind-animated draws, detail grass and draws
  without bounds fall back to the whole view. The profiler shows the covered pixels as "RHI deferred probe resolve".
- Shadowmask (`render/src/Shadowmask.h`): `ResolveBakedLighting` turns it on when the setting asks for it and the mask
  applies. Then:
  - `RealtimeShadowRegion` sweeps each moving caster's bounds along the light until they leave the receivers' bounds,
    and marks the screen tiles that sweep covers (`ScreenTileGrid`). The directional shadow mask pass filters only
    those tiles and clears the rest to lit (Vulkan; OpenGL filters in the surface shader, as always).
  - `PlanShadowmask` decides whether static casters (`BasicDraw::staticGeometry`, from the Static flag) leave the
    cascades and virtual shadow maps (`CastsRealtimeDirectionalShadow`).
  - `BasicLit.slang` takes the darker of the realtime shadow and the static one: the lightmap's mask, or
    `probeSunVisibility` (`AmbientProbeSampling.slang`, the probes' sun visibility in SH row 6's .w).
  - `SelectLightVisibilitySlots` leaves out the sun's contact slot.
  - `DescribeMixedShadows` gives the editor the same decision with the reason it is off.
  - Once static casters have left the realtime maps, a static receiver cannot shadow itself in them. So the directional
    shadow mask is its exact realtime shadow, terminators included (`DirectionalShadowMaskExact`). Its prepassed
    pipelines read the mask alone and compile the in-shader filter out (`kSurfaceShadowMaskOnly`, Vulkan). Surfaces
    that transmit light keep that filter for their far side. `PLUTO_SHADOW_MASK_ONLY=0` or
    `BasicRenderer::SetDirectionalShadowMaskOnly` keeps it, for comparisons. Together with deferred capture
    reflections (BAKED_ENVIRONMENT_LIGHTING.md) this takes lightmapped surfaces' shaders under 128 VGPRs on GCN.

**Directional lightmaps** (`LightmapEncoding::Directionality`, `LightmapDirectionality::DominantDirection`). A lightmap
texel holds light for the normal it was baked with, so a normal map on a lightmapped wall would otherwise see flat
light. The directionality layer stores, per texel:

- rgb: `v`, the luminance-weighted mean direction of the light the irradiance layer holds. Its length is at most 1:
  close to 1 when light comes from one side (a sunlit floor), short when it arrives from everywhere (an overcast sky).
- a: `f(n_bake) = 0.5 + 0.5 dot(n_bake, v)`, the response at the baked normal.

`LightmapSampling.slang` scales the stored radiance by `f(n) / f(n_bake)` for the shading normal `n` (the rebalanced
half-Lambert form, `LightmapDirectionalResponse`). A surface whose normal is the baked one renders exactly as it did
without the layer; normals turned towards the dominant light brighten, normals turned away darken. The gathered light's
direction is denoised together with that light (one filter weight for both), so their ratio stays consistent. One
direction serves all three colour channels: light of two colours from opposite sides averages to a direction between
them. Per-channel L1 spherical harmonics (three layers) would separate them; they would be a further
`LightmapDirectionality` mode with its own encodings.

**Performance.** What baking saves depends on the lights' modes and Mixed Shadows. With **All Realtime**, a Mixed sun
keeps all of its realtime cost (shadow maps, shadow mask, contact shadows, direct shading): only the ambient term
changes source. **Moving Objects Only** filters the realtime shadow over the screen near moving objects only and skips
the sun's contact shadows; in RocketLeg's chase view that is 23% of the pixels. A Baked sun saves the most, at the
cost of moving objects' realtime sun shadows.

## Limits and next steps

- **Pages stream with sections only.** The persistent scene's own pages stay resident while it is loaded. Put level
  geometry in streamed sections to page it ([Streamed sections](#streamed-sections)). A section's pages take about
  6 frames per 2048 page with three layers to upload, which delays its activation by that much. Two renderers drawing
  one scene (an editor viewport and a game view) share the ledger: the first to finish a slot marks it, and the other
  may read it a few frames early.
- **Section bakes belong to one persistent scene** and to the section files as they were baked: editing a section's
  static meshes needs a rebake of the persistent scene.
- **Ambient volumes stream as whole volumes.** A section's volumes count towards the eight the renderer composites,
  and their probes, like the persistent scene's own, stay in memory with the persistent scene. Sparse bricks that page
  with sections are the plan's Phase 4.
- **Non-uniformly scaled imported meshes.** Built-in shapes refit their layout to their scale (above); imported meshes
  keep the layout unwrapped at import, so a stretched instance gets uneven texel density. Model them at size, or let
  their layout opt in through `MeshConfig::lightmapUvsFollowScale` (meshes without LODs or a skeleton).
- **Terrain, foliage and instanced models** are not lightmapped. They occlude and bounce light in the bake and receive
  light from ambient volumes. Terrain's uv2 holds layer weights, so it needs a mapping of its own.
- **One shadow-mask channel** (the sun). Mixed local lights keep realtime shadows only; Mixed Shadows applies to the sun.
- **Shadowmask and scattering particles**: particles lit by the sun read the realtime shadow maps, which may hold moving
  objects only, so static objects do not shade them.
- **One direction per texel.** Directional lightmaps keep one dominant direction for all colours (above); specular
  highlights from baked light still come from the reflection captures, not the lightmap.
- **Chart seams** are not stitched, so a seam between charts can show a small discontinuity.
- **Time of day.** Lightmaps bake the sky and sun as they are. With a moving sun, use Realtime lighting mode, or Mixed
  lights with a Live ambient volume.
- **Sun colour under a physical sky**: bakes use a light's own colour and intensity. Realtime shading takes the sun's colour
  through the physical sky's atmosphere, so a Baked sun can differ slightly in colour from the realtime one (the probe
  bake has always worked this way).
- DDGI and SSGI leave lightmapped surfaces alone.
- **Auto Bake rebakes everything.** Each one gathers the scene on the editor's thread first (about a second on
  Bistro, a moment on small scenes) and then bakes every draw and volume; it does not yet rebake only what changed.

## Tests

- `PlutoGEBakedLightingTests` (CPU) covers:
  - generated lightmap UVs: inside 0..1, no overlaps, reasonable use of the layout;
  - scale-fitted layouts for stretched built-in shapes (face area follows world area; only static meshes in scenes
    with baked lighting), and a stretched floor baking at the requested texel density;
  - skyline packing, and `PackWhatFits` filling a bin with some sizes and leaving the rest;
  - the lightmap file round trip (paged atlases as version 3, one page still as version 2), page-major layer stacking
    and rejection of truncated files;
  - light mode migration;
  - Baked Lighting persistence;
  - a Mixed sun's static shadow in the mask, and its anti-aliased edge (a box off the texel grid leaves partial texels
    along its shadow's edge, rising from shadow to light);
  - a switched-off Baked Lighting reused by `Scene::EnsureBakedLighting` and by a bake, never duplicated;
  - a Baked sun's direct light (3/π on open ground);
  - directional lightmaps: a tilted Baked sun's direction on open floor, the stored response, the setting's persistence
    and older scenes loading without it;
  - reports of meshes without lightmap UVs;
  - an oversized ground plane capped alone, with the floor beside it keeping its density, and the capped draw reported;
  - a 100 m floor keeping its density on a page of its own when there may be more pages, capped on one page, and a
    10 km plane keeping the quarter-page cap;
  - the Lightmap Filter's persistence, with older scenes loading as Bicubic;
  - paged layouts: draws that overflow a page keep their density on more pages, no overlaps, the page in the packed
    rect; with Max Atlas Pages 1 the density drops instead;
  - a paged bake: blocks on every page lit from above and dark underneath, rects and Max Atlas Pages persisting, older
    scenes loading as one page;
  - the lightmap residency: pages in slots' top-left corners, neutral missing layers, rects moved to slots reading the
    same texel centres;
  - a streamed section bake: the section's block shadowing the scene's floor, its rects keyed by its file's entity
    IDs in an atlas of its own, Streamed Sections and the section bake persisting, the atlas loading only with the
    section, the loaded block's rect in the section's slots, and the slots freed on unload and reused on reload; with a
    renderer present (simulated through the upload ledger), the section waiting in Ready until its slots are uploaded,
    and rects attached before the upload applying only once it finishes;
  - streamed section volumes: a probes-only bake and a full bake keeping a section's volume by its file's entity ID
    (without making the scene's lighting baked), the volume persisting, and the streamed-in volume taking its probes;
  - the Realtime GI setting: its default, persistence, older scenes loading as Alongside Bake, and when the renderer
    turns realtime GI off;
  - shadowmask: the probes' sun visibility under and beside a box, the renderer's decision and the editor's status
    (including after the sun turns), and Mixed Shadows persistence with older scenes loading as All Realtime.
- `PlutoGEVulkanGpuLightmapBakeTests` bakes a Mixed sun's shadow mask, and a Baked sun, point light and emissive box,
  on the CPU and on the GPU, and requires every layer to agree (mean difference under 2%, under 1% of texels more
  than 10% off); bakes a grid and an Adaptive Probe Volume both ways and requires the same valid probes and
  relocations, and SH, distances, sky and sun visibility within the same limits; and cancels a GPU bake mid-way,
  which must end without pumping and leave the baker idle. It skips without ray queries.
- `PlutoGEShadowmaskRenderTests` (CPU) covers the screen tile grid (disjoint rectangles, eye-plane and off-screen
  cases), the realtime shadow region of moving casters, when static casters leave the shadow maps, and the sun's
  contact slot.
- `PlutoGEDeferredCaptureTests` (CPU) covers which receivers the exact shadow mask speaks for;
  `PlutoGEVulkanDeferredCaptureTests` renders a static sphere's terminator and a moving caster's shadow with the mask
  alone and with the in-shader fallback, which must match.
- `PlutoGESceneEditHistoryTests` round-trips ambient volume bakes, including version 4's sun visibility.
- `PlutoGEEditorLightingPanelTests` draws the panel for an out-of-date and an unbaked scene (wide and narrow), and
  checks the setup guide's steps: a mesh without lightmap UVs, a Realtime or shadowless sun, a Realtime lamp (advice
  only), Lighting Realtime and the bake's state, each with its button.
- `PlutoGEVulkanRhiTests` checks that streamed and bound recording still match, with the new object constants.
- `PlutoGEVulkanRhiTests` (`--lightmap-debug-views` runs only this check) renders a lightmapped, a missing and a
  moving quad through both debug views (`tests/LightmapDebugViewChecks.h`). It is also the only render check that
  samples a lightmap atlas, so it covers the atlas binding. It then renders three quads over a directional atlas: the
  one facing the way it was baked must match the plain lightmap, and the ones turned towards and away from the baked
  light must brighten and darken. Then three quads on a two-page atlas must each read their own page. Last, a
  streamed section's page written into slot 1 in place, in two bands of rows, must reach the quads whose rects were
  moved there, and leave slot 0 unchanged.
- `PlutoGEVulkanStreamedLightmapUploadTests` (`PlutoGEVulkanRhiTests --streamed-lightmap-upload`) renders frames of a
  baked scene through `RhiSceneRenderer`: the scene's page must be in slot 0 after the first frame and after the texture
  grows, and a section's reserved 32 MB slot must take two frames to count as uploaded, and be written again when the
  section is reserved again.
- `PlutoGELightmapLayerTests` (CPU) covers atlas validity, layer stacking (directionality and pages included), the
  packed rect's page and the directional response.
- `PlutoGERenderSceneShot --bake-lighting`, then a render of the saved scene, checks lightmaps end to end.
