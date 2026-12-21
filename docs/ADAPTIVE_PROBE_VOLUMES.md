# Adaptive probe volumes

An **Adaptive Probe Volume** gives a whole level baked ambient light from one component. Its probes are dense near
static geometry and sparse in open air, so it covers terrain, buildings and the space between them without hand-placed
[ambient probe grids](ambient-probe-grids.md). Moving objects, foliage and surfaces without lightmaps take their
ambient light from it, as they do from grids. Everything in
[baked environment lighting](BAKED_ENVIRONMENT_LIGHTING.md) works with it too: the live sky, sky reflection occlusion,
capture relighting, and baked sun visibility for shadowmask. Volumetric fog inside it takes the share of the sky its
probes see, so fog in a cave or a closed hall does not glow with daylight (as in grids baked with sky visibility).

## Automatic probes (no volume needed)

A scene does not need a volume at all. With no Adaptive Probe Volume placed, every bake fits adaptive probes to the
static geometry by itself (Unity's global probe volume and Unreal's volumetric lightmap work the same way), and the
scene's **Baked Lighting** object keeps them. There is no box to place, size or keep up to date: the bake refits it
each time.

- **The box** (`FitAutomaticProbeBounds`). Percentiles of the static triangles' centroids, 0.1% cut from each end of
  each axis (from 1000 triangles up), grown to the whole of every triangle centred within a quarter of that core's
  size, then a margin of 5% of the widest side (at least 2 m) for moving objects beside and above the geometry.
  Triangles wider than twice the core's diagonal and 500 m (a ground plane kilometres wide) do not stretch the box;
  they still refine bricks where they cross it. Bistro: 132 x 44 x 127 m and 1.33 m finest spacing (231,085 probes,
  49 MB, 0.2 s on the GPU), where the old fit to every mesh's bounds took in its 10 km floor and gave 73 m. RocketLeg
  with its stadium: 302 x 67 x 274 m at 3.1 m.
- **Settings** (Baked Lighting object, and the Lighting panel's **Probes and reflections**): **Automatic Probes** (on)
  and **Automatic Probe Spacing** (1 m, the spacing next to geometry; 3 levels, so open air gets 9 m). The budget is the
  component default (262,144); over it every level widens, and the panel says the spacing was widened.
- **Placed volumes override them.** While an Adaptive Probe Volume is enabled in the scene, the bake bakes it instead
  and drops the automatic probes. Ambient Light Volumes (grids) still take precedence inside their boxes, over either.
- They light only while the scene's Lighting is Baked (`BakedLightingComponent::HasUsableAutomaticProbes`); renderer
  and editor read whichever probes are drawn through `Scene::GetActiveAdaptiveProbes`.
- Saved by the editor beside the lightmaps as `Lightmaps/<scene>_AutoProbes.plutoprobes`, named by the Baked Lighting
  object's **Automatic Probes Data**; Auto Bake writes them when the scene is saved. Headless bakes write
  `<output>_auto.plutoprobes`.
- Automatic reflection captures are placed from them (`SceneBaker::GenerateReflectionProbeLayout` over at most 4096 of
  the valid probes), as from grids and placed adaptive volumes.
- Before this, a scene without volumes got a uniform grid over the bounds of all its static geometry, stored in an
  Ambient Light Volume object the bake created. `SceneBakeSettings::AutomaticProbes::Grid` still bakes that, for tests
  that read grid probes.

## Placing a volume

Place one only to choose the box or density yourself, for example a finer spacing over the play space of a large
level.

1. **Create > Light > Adaptive Probe Volume** (or add the component to any entity; **Add Adaptive Probe Volume**
   sizes it to the automatic probes' box when they are baked, otherwise to the static meshes' bounds). The box is axis-aligned and centred
   on the entity; set **Size** to cover the playable space. Rotation and scale are ignored.
2. Click **Bake This Volume** in its inspector, or bake the scene with **Scene > Lighting > Bake Lighting**. The bake is
   saved to `Lightmaps/<scene>_Probes.plutoprobes` in the project and the scene names it in **Baked Data**.
3. The inspector shows the probe count, the levels, the finest and coarsest spacing and the GPU memory.

Ambient Light Volumes inside the box take precedence: place one where a room needs finer probes or a priority of its
own, and the adaptive volume fills everything else. One adaptive volume is drawn per scene (the first one with a
usable bake). Moving or resizing the box invalidates the bake; the inspector says `bounds changed; rebake`, and the
box in the viewport turns orange.

Settings:

- **Probe Spacing** (default 1 m): the spacing next to geometry.
- **Detail Levels** (1–4, default 3): each level up triples the spacing. With 3 levels and 1 m, open air gets 9 m.
- **Probe Budget** (default 262144): the most probes the bake keeps. Over the budget it widens every level's spacing,
  keeping the levels, just enough to fit, and says so in the bake report and inspector. A spacing far too fine for
  the box (a box around a 10 km ground plane at 0.5 m) is recognised before any memory is spent on it: the largest
  triangle inside the box, or one worker's marked bricks, already proves it over the budget. A very wide finest
  spacing in the report means the box is too big for the budget: shrink it to the play space.
- **Direction Count**, **Surface Clearance**: as for Ambient Light Volumes.
- **Blend Distance** (default 2 m): the fade at the box's faces.
- **Sky Lighting**, **Reflection Occlusion**: as for Ambient Light Volumes
  ([baked environment lighting](BAKED_ENVIRONMENT_LIGHTING.md#using-it)).

### Choosing spacing and budget

Probes go where static triangles are, so a level's ground decides the count. A large terrain fills the bricks along
its whole surface. Each brick holds 4 x 4 x 4 probes and keeps a layer at least three cells thick around the ground. A
544 x 542 m outdoor map (ThirdPersonProject's Basin) fits the default budget at 4.2 m next to the ground (205,000
probes, 43 MB). For finer probes there, raise the budget (about 220 bytes a probe) or cover the important area with a
smaller box and a finer spacing. Interiors are cheap: an eight-room corridor at 0.5 m uses 38,000 probes and 8 MB.

## How it works

- **Layout** (`PlanAdaptiveProbeVolume`). The box is cut into top cells, each one brick of the coarsest level. A brick
  spans 3 x 3 x 3 cells with probes on its corners and edges (4 x 4 x 4). A node is refined into 27 bricks of the next
  level wherever a static triangle passes within one finest cell of it. Every probe sits on the finest lattice, so
  bricks share their border probes and each is baked once. The triangle pass runs on all cores, and shared probes are
  found with a flat hash table (a 200,000-triangle, 2-million-probe plan: about 160 ms, down from about 750 ms).
- **Bake** (`SceneBaker`). The same per-probe bake the grids use (`BakeProbe`): relocation out of geometry, L2 SH
  irradiance, sky and sun visibility, and an 8 x 8 octahedral map of ray distances. Probes that cannot leave geometry
  are invalid. Border probes next to a coarser brick then take the coarser brick's interpolated lighting
  (`StitchAdaptiveProbeVolume`), so light is continuous across a change of level.
- **Data** (about 220 bytes a probe). Each probe is 25 RGBA16F texels: nine SH coefficients, with sky and sun
  visibility, the relocation offset and validity in their alpha, then the 64 distances. The `.plutoprobes` file
  (version 2) holds the bricks, each brick's 64 probe indices, the texels, and the streamed-section groups below.
  Version 1 files still load, with every brick resident.
- **Lookup** (`AdaptiveProbeSampling.slang`). An R32Uint index: one word per top cell points at a block of entries,
  3^depth per axis, each the brick index with its level in the top two bits. Bricks are aligned to their own size, so
  the level places the brick without reading its record. Then the brick's eight probes around the receiver are
  sampled as grid probes are: probes behind the receiver and occluded probes are rejected (distance-only visibility,
  the grids' path without hit normals), and the rest are weighted trilinearly and by facing. Where that rejects all
  eight, a relaxed pass runs: a probe is occluded only if the receiver lies beyond all four ray hits of its octahedral
  cell. Beside an edge (a cornice, a window frame) the strict test's triangle between one near and three far hits
  passes in front of a wall the probe does see, and open facades went black in hard-edged triangles. A wall all four
  rays hit still hides what is behind it, and a receiver no probe sees is still dark.
- **Composition.** `sampleDiffuseGrid` composites the grid volumes first, most specific first; the adaptive volume
  fills the coverage they leave, faded over its blend distance at the box's faces. `selectDiffuseVolume` reports it as
  volume `PLUTO_AMBIENT_PROBE_VOLUMES`, so every path that tests for a volume (the deferred probe resolve, reflection
  occlusion, capture relighting, shadowmask sun visibility) includes it.
- **Streamed sections.** The bake plans the layout around every triangle, the scene's own and its Streamed Sections'.
  A node refined only for sections' geometry becomes a *fallback brick* of those sections' group. The bricks refining
  it belong to the group. The group's probes are drawn while one of its sections is loaded, the fallback brick while
  none is. A node with the scene's own geometry in it stays resident, even if sections add geometry there too. Probes
  shared with resident or fallback bricks are resident; the rest page with the group (`BuildAdaptiveProbePaging`).
- **Residency** (`AdaptiveProbeTextures`). Resident probes fill the first pages of the data texture. A page is
  `dataWidth` probes, one band of 25 rows; with groups the width is the narrowest that fits every probe at once,
  256 to 4096. When a section streams in, its group's probes take free pages, its bricks' records get their slots, and
  its index entries switch from the fallback brick to its bricks. All of it is written in place
  (`WriteTextureRows`), after the frames in flight. Unloading frees the pages and puts the fallback entries back. The
  data texture keeps room for the largest group, or a quarter of all groups, beyond the loaded ones; when the free
  pages still run out, both textures are created again with the loaded groups packed. Loaded sections are tracked by
  `BakedLightingComponent::NoteSectionLoaded` and `DetachSection`, which `SceneStreaming` calls. The CPU copy of the
  volume stays whole.

## Performance

Vega 8 at 1080p, `PlutoGEVulkanRhiTests --adaptive-probe-bench` (the eight-room corridor; every probe valid and
unoccluded, so every receiver runs the whole loop):

| Path | Uniform grid, 0.5 m (12,348 probes) | Adaptive, 0.5 m, 3 levels (38,134 probes) |
| --- | --- | --- |
| Deferred probe resolve, trace | 1.76 ms | 1.95 ms |
| Forward (no resolve), opaque pass | 13.7 ms | 13.3 ms |

Bake: the layout and probes of Basin's 205,000 probes took about 18 s on 16 threads (128 directions), after the scene's
geometry collection and BVH (38 s), which any bake pays.

## Limits

- One adaptive volume is drawn per scene. Several components can exist, but only the first usable one is drawn.
- 2,097,152 probes at most. The renderer's textures take up to about 2.7 million probes and 67 million index words.
- No hit normals: visibility uses the distance-only path, which is softer at wall edges than grids baked with normals.
- While a section is unloaded, its fallback brick is not stitched to its neighbours, so a change of level there can
  show a faint seam. The fallback brick's probes were baked with the section's geometry present.
- Paging saves GPU memory only. The CPU keeps every probe of the level.
- The probe debug view skips probes of unloaded sections, but they still count toward its sphere limit.

## Code map

| Piece | Where |
| --- | --- |
| Layout, automatic box, index, lookup, stitching, file | `engine/scene/include/PlutoGE/scene/AdaptiveProbeVolume.h`, `engine/scene/src/AdaptiveProbeVolume.cpp` |
| Automatic probes | `BakedLightingComponent` (settings, data, file), `SceneBaker.cpp` (the request with entity 0), `Scene::GetActiveAdaptiveProbes` |
| Component | `engine/scene/.../components/AdaptiveProbeVolumeComponent.h/.cpp` |
| Bake | `engine/scene/src/SceneBaker.cpp` (`BuildAdaptiveProbeVolume`, `BakeProbe`) |
| Upload and section paging | `engine/render/.../AdaptiveProbeTextures.h/.cpp`, `RhiSceneRenderer::RefreshAdaptiveProbeVolume` |
| Frame lanes, bindings 28 (index) and 29 (data) | `BasicLighting::adaptiveProbe*`, `BasicRenderer.cpp`, `DeferredProbeIrradiance.cpp` |
| Shaders | `engine/render/shaders/AdaptiveProbeSampling.slang`, included by `AmbientProbeSampling.slang` |
| Editor | Inspector (`InspectorPanel.cpp`), `EditorShell::SaveAdaptiveProbes`, viewport box (`ViewportPanel.cpp`) |
| Headless bake | `PlutoGERenderSceneShot <project> <scene> --bake-ambient <out.plutoscene> [--fit-adaptive spacing [levels]]` |

## Tests

- `PlutoGEAdaptiveProbeVolumeTests`: layout around a floor, the lookup against brick bounds at 20,000 points, the
  budget (widened just enough), packing, stitching, the file round trip, and a component loading its file back
  (and keeping it in memory when re-deserialized with the same file). `CheckSections` covers section groups: fallback
  levels, group bricks inside their fallback, matching index entries, probe paging classes, plans without sections,
  and the version 2 file. `CheckAutomaticBounds`: a town of small blocks covered with a margin while a 10 km ground
  plane through it and a stray prop 3 km away stay out; a 200 m floor of two triangles covered whole.
- `PlutoGEBakedLightingTests` (`CheckAutomaticProbes`): a scene without volumes gets automatic probes on its Baked
  Lighting object (no volume object created) with sun and sky visibility, drawn only while Lighting is Baked; the
  settings persist, unsaved probes survive re-reading the properties, a saved file loads back; a placed volume replaces
  them; Automatic Probes off with no volume bakes none and says why. `CheckShadowmaskBake` also checks that automatic
  probes satisfy shadowmask for moving objects.
- `PlutoGEBakedLightingTests` (`CheckAdaptiveProbeBake`): a bake over a floor and a box under a Mixed sun: refined
  levels, invalid probes inside the box, sun and sky visibility under it, and no grid fitted beside it.
  `CheckAdaptiveProbeSectionBake` bakes with a streamed section and streams it in and out.
- `PlutoGEVulkanRhiTests --adaptive-probes` (also in `--ibl-only`): forward and deferred lighting against a CPU mirror
  of the shader across a change of level, walls, invalid probes, grid precedence and disabling. Then section paging:
  with a curved light field, the image before, during and after a section load must match the shader's interpolation
  over that state's bricks. The textures must not be re-created, and pages must be freed on unload.
- `PlutoGEVulkanRhiTests --adaptive-probe-bench`: the GPU cost above.
