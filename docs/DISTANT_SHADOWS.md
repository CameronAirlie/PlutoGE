# Distant shadows

The sun's shadow maps cover only the Shadow Distance around the camera. Past it, nothing would be in shadow: a valley
behind a ridge, a forest floor and the trees on a slope turned from the sun would all be lit as if in the open. Distant
shadows fill that range with three cheap approximations that fade in as the shadow maps fade out:

- **Terrain occlusion.** Surfaces behind terrain, as seen from the sun, are in shadow. A dense forest's canopy counts as
  solid ground for this, so a wood on a ridge casts a long shadow at sunset.
- **Forest canopy.** Woods become a slab of leaves over the ground. Under the slab, sunlight and sky light are dimmed by
  how much canopy they cross, so the ground and trunks in a forest are dark from far away as well as up close.
- **Impostor ground shading.** Distant trees drawn as impostor cards tilt their shading toward the slope under them, so a
  wood on a hillside turned from the sun darkens with the hill.

Other engines use the same approaches: heightfield shadows or far shadow cascades for terrain (Unreal's far shadow
cascades and distance-field shadows), and a coarse occlusion or density layer for forests instead of shadow-mapping
every distant tree.

None of these need setup. They follow the scene's terrains and foliage, the directional light and its shadow settings,
and update when terrain is edited or foliage is painted.

## Settings

These are properties of a **Directional Light** with shadows on, in the inspector under its shadow settings, and fields of
`DirectionalShadowSettings::distant` (`render::DistantShadowSettings` in `render/SunOcclusion.h`) in C++.

| Property | Default | Effect |
| --- | --- | --- |
| Distant Terrain Shadows | on | Terrain (and solid canopy) shades surfaces past the shadow distance. |
| Distant Canopy Shadows | on | Woods dim the sun and sky under them past their trees' own shadow distance. |
| Canopy Density | 1 | Scales the canopy's extinction (0–4). Higher values darken the forest floor and make woods cast more solid shadows. |
| Canopy Minimum Height | 3 m | Foliage shorter than this is undergrowth and is not part of the canopy. |
| Canopy Sky Occlusion | 0.5 | How far the canopy dims sky light near the camera, inside the trees' own shadow reach (0–1). See below. |
| Impostor Ground Shading | 0.5 | How far distant impostors tilt their shading toward the ground's normal (0 upright, 1 fully with the slope). |
| Distant Shadow Resolution | 1024 | Upper limit on the layers' texels per side (64–2048). The grid is never finer than the finest terrain cell. |

The **Distant shadows** graphics quality setting (`distantShadows`, on at every tier) turns off all three for players.
Fog keeps its own terrain occlusion either way ([fog froxels](dev/fog-froxels.md#terrain-sun-occlusion)).

A light without shadows, or with no intensity, gets no distant shadows: they continue the light's shadow maps rather
than replacing them.

## How the layers fade in

- The **terrain** layer takes over across the last quarter of the light's Shadow Distance (after quality ceilings). At
  75% of it the layer starts to shade surfaces, and past the full distance it alone shades them.
- The **canopy** layer fades in across the last quarter of the trees' own shadow reach: the largest Max Shadow Distance
  among foliage types that cast shadows, capped by the light's Shadow Distance. Closer than that, the trees' own shadows
  are in the shadow maps.
- The canopy's **sky** term does not wait for the fade. Near the camera, the trees' shadow maps keep the sun off the
  forest floor, but nothing keeps the sky off it unless GI does, so woods read as lit clearings. There the canopy dims
  sky light by **Canopy Sky Occlusion** (0 off, 1 as fully as far away); past the fade it dims it fully. It scales all
  ambient light on the surface, GI's included, so lower it in scenes whose GI already darkens the woods.
- **Impostor ground shading** fades in with the canopy layer, or with the terrain layer when there is no canopy, so
  trees near the camera stay upright like their meshes.

A Shadow Distance of 0 follows the camera's far plane, so nothing lies beyond it and distant shadows stay off.

## How it works

`SunOcclusionBuilder` (`engine/render/src/SunOcclusionBuilder.*`) keeps one square world-space grid over every enabled
terrain, and builds two layers on it (`render/SunOcclusion.h`):

- **`TerrainSunOcclusion`** holds, per texel, the ground height (y) and the height below which something sunward hides
  the sun (x). Terrains are re-rasterised only in the footprint of the terrain that changed. A sweep along the sun's
  direction (`ComputeSunOccluderHeights`, O(texels)) finds the occluder heights. It runs on a worker thread, at most
  every 250 ms, and only after the sun turns by about 0.1° or the ground or canopy changes. The first frame and a new
  grid sweep at once.
- **`CanopySunOcclusion`** holds, per texel, the canopy's top (x) and an extinction per metre (y). It covers only the
  window the woods reach. Each canopy source summarises its trees into a `CanopyCoverage`: crown area, and
  area-weighted base and top heights per texel. Coverage is cached per contributor, keyed by its revision, transform and
  settings, so painting one wood does not re-summarise the others. The sum resolves to a homogeneous slab (Beer–Lambert):
  a texel fully covered by crowns lets through `e^-3` of vertical light (`kCanopyCrownOpticalDepth`). The slab's solid
  height (`CanopyOccluderHeight`) is raised into the terrain occluders, so dense woods cast shadows as terrain does.

The renderer uploads the layers as RG32F textures. Surfaces read them in their vertex stages, at set 0 bindings 46
(terrain) and 47 (canopy). The lit fragment stages are at OpenGL's limit of 32 samplers. Each vertex passes on how far
the terrain occluder rises over it and the canopy's slab moments (`VertexOutput.distantSunLayers`). The fragment
compares those against its own height, so shadow edges and canopy depth are still resolved per pixel.

- The terrain layer is read one texel per vertex: its texels are about a terrain cell, as coarse as the distant
  geometry they shade.
- The canopy layer is blended from four texels (`canopyMomentsFiltered`; moments blend linearly). Its texels can be
  much coarser than a crown (about 24 m on a 24 km world at 1024 texels), and read one texel at a time, the trees and
  the floor under them shaded in squares.
- Impostor cards read the canopy once per tree, at its centre, and take the depth of canopy above the crown's top for
  the whole card (`distantSunLayersForCrown`). A card's corners sit at different heights in the slab, so read per
  vertex its lower half was shaded as if buried in the wood, and impostor bands came out darker than the tree's mesh,
  whose visible outside is near the top. Fog and particles read the terrain layer at
slot 17. The shaders are:

| Shader | Role |
| --- | --- |
| `SunOcclusion.slang` | Layer math shared by surfaces and media: filtered occluder visibility, ground normal, canopy transmittance. |
| `SurfaceSunOcclusion.slang` | `distantSunLayers` (per vertex), `evaluateDistantSunOcclusion` (BasicLit's sun and sky terms) and `impostorShadingUp` (BasicLitImpostor). |
| `DirectionalVolumeShadow.slang` | `terrainSunVisibility` for fog and particles. |

The fades come from `PackDistantShadowLanes` (`engine/render/src/DistantShadowLanes.h`) as three frame lanes
(`distantTerrainShadow`, `distantCanopyShadow`, `distantShadowParameters`). The `SurfaceDistantShadows` surface feature
(specialisation constant 13) compiles the work out of frames that have no layers.

### Adding a canopy source

Foliage is the only canopy source built in (`FoliageCanopySource`). To add one, for example for hand-placed tree
prefabs, implement `ICanopySource` and register it with `SunOcclusionBuilder::AddCanopySource`. Its `Collect` call
appends one `CanopyContributor` per independent group of trees:

- `object`: a stable identity for the group;
- `key`: changes whenever its trees do (the builder re-summarises only then);
- `shadowReach`: how far its trees' own shadows reach in the shadow maps;
- `summarise`: builds the group's `CanopyCoverage` on a grid from `CanopyTree`s (XZ position, base, top, crown radius).

## Limits

- Only terrain and foliage occlude. Buildings, rocks and other meshes past the shadow distance do not cast distant
  shadows.
- The terrain layer's resolution is about the terrain's cell size (capped by Distant Shadow Resolution). Shadow edges
  are soft over a texel and miss features smaller than one.
- The canopy is a slab: it does not show individual trees' shadows, and gaps narrower than a texel are filled in.
- A streaming world's grid covers the terrain tiles currently loaded.
- The layers are built only while the sun is above the horizon, so the canopy dims no sky light at night.
- Near the camera the canopy's sky term is as coarse as the layer: it darkens the ground under a stand, not the shade of
  each crown.
- An impostor takes one canopy depth for the whole tree, at its crown's top (the top of its bounding sphere): a tree
  shorter than its neighbours is dimmed by the canopy above it, but its own lower branches are not.
- The layers are sampled at vertices: a large triangle spanning a shadow edge blurs it across the triangle. A new
  vertex path that builds a `VertexOutput` must call `distantSunLayers`, or its surfaces stay unshadowed. All zeros
  means clear.

## Tests

| Suite | What it checks |
| --- | --- |
| `PlutoGESunOcclusionTests` | The occluder sweep (shadow behind a ridge, lit ground in front, own height excluded). Canopy coverage and slab resolution. Settings sanitising. Lane fades and their caps. The builder end to end over a terrain and a painted wood: layer on the first frame, cached when unchanged, minimum height, clearing. |
| `PlutoGEFogFroxelTests` | Fog under the terrain layer (`tests/FogRenderingChecks.h`). |
| `PlutoGE{Vulkan,OpenGL}DistantShadowRenderTests` | Canopy Sky Occlusion dims a surface under the canopy near the camera, scaled by the setting (`tests/DistantShadowChecks.h`). |
| `PlutoGEGraphicsQualityTests` | The `distantShadows` setting in the table. |
