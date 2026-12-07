# Dense woodland plan

Goal: woods that read as dense without many more trees. The look comes from what lies between the trees, how trees
group, and the light and air under the canopy, not from the tree count. Target scene: FlyingDemo Highlands (conifers,
seen mostly from the air), with every engine piece scene-agnostic.

## What already exists

| Need | Existing system |
| --- | --- |
| Plant placement | Procedural Terrain biomes: rule stacks (height, slope, noise, mask, distance, water) on world-aligned jittered grids, larger plants first, footprint exclusion ([TERRAIN_WORLDS.md](../TERRAIN_WORLDS.md#biomes-procedural-terrain)). |
| Distant woods | Impostor cards, Bake Overview canopy estimate. |
| Canopy as a medium | `CanopySunOcclusion` (render/SunOcclusion.h): per texel the canopy top and extinction, built from foliage by `SunOcclusionBuilder`. Dims sun and sky only past the trees' own shadow reach ([DISTANT_SHADOWS.md](../DISTANT_SHADOWS.md)). |
| Fog | Height Fog + Fog Volumes (boxes, ellipsoids) ([FOG.md](../FOG.md)). |

## Gaps and the features that close them

Each feature extends an existing system at its extension point. None adds a parallel system.

### 1. Clumps and clearings: `NoiseType::Clumps` (scene/procedural)

Even jittered grids look planted. A new noise type gives soft blobs on a jittered lattice, so any rule stack (tree
density, layer coverage, biome weight) can group plants into stands with gaps between them.
- Scale is the spacing between clump centres and Gain is the clump radius as a fraction of it. Each clump has its own
  random strength and size. Octaves above 1 break up the edges.
- It is a noise type, not a new input, so encoding, the UI and the overview bake take it with no other change.

### 2. Plants relative to plants: `RuleInput::Cover` (scene/procedural)

Understory and forest floor belong under and around the canopy, but rules can only read terrain. Cover reads how
much of a point is under the crowns of plants already placed (larger plants are placed first), out to a reach in
metres (`TerrainRule::radius`), optionally only one foliage type (`source`).
- `IRuleInputs::Cover` is a new virtual with a 0 default. Scatter provides it from its placed instances
  (`CoverRuleInputs` decorating the inputs). The overview bake provides the expected canopy of the rules placed
  before it, so far terrain agrees with near terrain.
- Layer rules can read Cover. `Generate` then scatters before painting, so the forest floor follows the actual trees
  and the woods' noise no longer has to be copied between the layer and every tree rule.
- When any rule reads Cover, candidates are evaluated over a margin past the tile's edge, so plants near a seam see the
  neighbour's trees. Terrains without Cover keep their exact previous output.

### 3. Age structure: scale rules (scene/procedural)

Real stands mix a few large trees with many young ones. `ProceduralScatterRule::scale` is an optional rule stack
(empty keeps today's uniform roll) whose value picks where in the Scale range an instance falls, varied by
`scaleJitter`. With a Clumps or Cover rule this gives big trees in the middle of stands and saplings at their edges.

### 4. Dark under the canopy everywhere: canopy sky occlusion (render)

The canopy layer already dims sky light, but only past the trees' shadow reach, where it also stands in for their
shadows. Near the camera the forest floor gets full sky light unless GI resolves it. A new
`DistantShadowSettings::canopySkyOcclusion` (0..1, default 0.5) applies the layer's sky term at every distance. The sun
term keeps its fade, because realtime shadows already cover the sun near the camera. One lane, one shader term, and
one light property. It can be turned down in scenes whose GI already darkens woods.

### 5. Haze inside woods: Height Fog forest haze (render)

Under a canopy the air reads thicker: trunks fade in steps and gaps stop reading as see-through. `HeightFogSettings`
gains Forest Haze (a share of the canopy's extinction per metre) and Forest Haze Fade (how far below the canopy's top it
thins out). The fog pass reads the canopy layer, already built for distant shadows, at a new slot. Within the
volumetric distance the haze takes the fog's lighting, shadows and history. It is not drawn beyond that distance;
that is documented as a limit.

### 6. Distant woods

Highlands already draws all trees to 3 km with impostors, and the overview carries the canopy beyond. Features 1-3
feed the overview through the rule stacks and the expected Cover, so stands and clearings continue into the distance.

### 7. Content: Highlands

- Tree density: the woods' noise multiplied by Clumps (stands about 60-90 m apart, with clearings).
- Forest Floor layer: the woods' noise times Cover of the trees planted. Cover alone also laid floor under the lone
  young firs out on the moor, which read as brown speckles from the air.
- Young firs: Cover-driven, at stand edges and in canopy gaps, smaller at the edges (scale rules).
- Canopy sky occlusion on the sun (0.6); a light forest haze (0.06, fade 20 m) with the fog's Volumetric Distance
  raised to 1200 m so the haze reaches the woods from the air; re-bake the overview.
- Found while tuning: haze lit by full sun frosted the canopy and ended in a line at the volumetric distance, so the
  haze takes the canopy's shade for the sun as well as the sky, and thins out over the last 30% of its reach.

### Not engine work (and why)

- Sightline blocking, paths and interactive foliage: level design for walking scenes. Highlands is flown.
- Ambient particles and sound in woods: existing systems (airborne particles, ambience emitters) cover them, and
  they don't matter at flight altitude.

## Order and checks

1. Procedural features 1-3, with encode/decode, inspector UI, `PlutoGEProceduralTerrainTests` and the
   TERRAIN_WORLDS.md guide.
2. Canopy sky occlusion, with the light inspector, lanes, `PlutoGESunOcclusionTests` and DISTANT_SHADOWS.md.
3. Forest haze, with the Height Fog component, inspector, C#, `PlutoGEFogMediaTests`, the `--fog-media` GPU check and FOG.md.
4. Highlands content, overview bake, and benchmark captures before and after.
