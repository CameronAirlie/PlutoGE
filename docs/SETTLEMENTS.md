# Settlements

A **Settlement** component lays out a town or city around its entity: streets, blocks, squares and parks from a few
settings, with buildings placed as instances of a **Foliage** component on the same entity (one foliage type per
building model). The terrain reads the same layout through the **Settlement** rule input: it paints the streets and
paving and keeps trees out of town. The terrain world's overview bake paints the roofs, so the town looks the same from
far away as from close up.

The layout is generated, never saved. The same settings, position and ground give the same town on every load and on
every machine.

## Setting one up

1. Create an entity at the middle of the town (**Rendering > Settlement**) and add a **Foliage** component to it.
2. Add a foliage type for each building model (drag the models onto the type list). Give each a large *Max Draw
   Distance* and *Render Cluster Size* (a town is seen from kilometres away), and **Box** collision sized to the
   building, so vehicles and raycasts hit it.
3. In the Settlement inspector's **Buildings** table, add a row per type: its role, its footprint, the density range it
   is used at and its weight.
4. Press **Generate**. With **Generate On Load** on (the default), the town is laid out again when the scene loads.

Building models follow these rules:

- The pivot is at ground level, in the middle of the footprint.
- The street front faces **+Z**. The layout turns each building to face its street.
- The walls reach a few metres below ground (a plinth), so the building stands on gently sloping ground without
  floating.
- Use instanced-friendly meshes: few materials (one atlas is best), and LODs or an impostor for distance.

## Building roles

| Role | Where the layout puts it |
| --- | --- |
| Terrace | Rows of joined houses or apartments lining each block's streets, end to end: the dense fabric of the core |
| House | Detached houses with gaps between them, set back from the street: the outskirts |
| Tower | Free-standing slabs inside a block: post-war estates in the middle band |
| Industrial | Halls filling a block at the edge of town |
| Landmark | Churches and halls standing on squares |

A type's **Footprint** is its width along the street (the model's x) and its depth (its z), at scale 1. The layout
varies each lot's width by about 12% and stretches or squeezes the last lot on a side (0.6 to 1.45 times) to reach
the corner, so terraces close up without gaps. Only the width scales; height and depth stay as modelled.
**Density** is the range of urban density where the type is used: 1 in the old core, falling to 0 at the edge.
**Weight** is its chance among the types that fit. When a role has no type, terraces stand in for it.

## Settings

| Setting | Meaning |
| --- | --- |
| Seed | Varies everything below without changing its character |
| Radius | Metres from the centre to the edge of the built-up area |
| Core | Share of the radius that is the dense old town |
| Block Size / Outer Block Size | Metres between neighbouring blocks' middles in the core and at the edge |
| Street Width / Outer Street Width | Between blocks in the core and at the edge |
| Avenue Width, Avenues | The radial boulevards running out from the old town, and how many |
| Ring Radius | Share of the radius where a ring boulevard runs (where the old walls stood); 0 for none |
| Irregularity | 0 even blocks, 1 an organic tangle. The core is always the most irregular |
| Edge Breakup | How ragged the edge of town is, as a share of the radius |
| Plaza / Park / Industry / Tower Chance | Share of blocks left as squares (core), parks (outside the ring), industry (outskirts) and slabs (middle band) |
| Max Slope | Degrees: buildings need ground flatter than this |
| Water Level | Ground less than a metre above this stays open: harbours and lakeshores follow the water |
| Roof Colour | sRGB: the roofs as the overview bake shows them from far away |

## How the layout works

Block seeds are scattered with Poisson-disc spacing that grows from the core outward. Each seed's Voronoi cell becomes
a block, inset by half the street width, so the streets are the gaps between blocks. Lloyd relaxation evens the blocks
out where *Irregularity* is low. Radial avenues and the ring cut through the blocks. Cells on water, on steep ground
or past the ragged edge stay open; the street around the edge of town still runs along them.

Terraces are placed along each block's edges, facing the street, end to end. Each side stops a building's depth
short of its end, where the next side's first building takes the corner. Towers and halls
line up with the block's longest edge. Landmarks stand in the middle of squares. Houses stand with gaps between them,
set back 3 m from the street. Every building's four corners must be on dry ground inside its block, and the ground must
be flat enough. A building stands between the mean and the lowest of its corners' heights, sunk 15 cm into the ground.

The ground comes from the scene's terrain: a terrain world's tile files (read once for the town's area, without
loading tiles), or plain terrains. Without a terrain the town is laid out flat at the entity's height, with a warning.

## The Settlement rule input

Biome rules read a settlement through the **Settlement** input ([Terrain worlds](TERRAIN_WORLDS.md)). Its source is
a part, or one settlement's part (`Name:Part`, where *Name* is the settlement entity's name):

| Part | 0..1 where |
| --- | --- |
| Urban | The built-up area: blocks, squares, parks and the streets between them |
| Streets | Streets, boulevards and the ring |
| Blocks | The ground of built blocks: courtyards, yards, pavements in front of houses |
| Plazas | Open squares |
| Parks | Parks |
| Roofs | Under a building's footprint |
| Density | How urban the built-up area is: 1 in the old core, falling to 0 at the edge of town |

Each part eases over about a metre at its edges. A typical town biome:

- A **Street** layer with the rule `Settlement Streets` (Linear 0..1).
- A **Paving** layer with `Settlement Blocks` times `Settlement Density` (Linear 0.4..0.8: paved yards in the core,
  gardens outside it), then `Settlement Plazas` (Max).
- Every tree and shrub scatter rule multiplied by an inverted `Settlement Urban`, so nothing grows in town.
  Multiplying by `Settlement Parks` instead puts trees back in the parks.

Generation reads the settlements in the scene when it starts. After moving a settlement or changing its settings,
Generate it again: the terrain world's loaded tiles then repaint themselves.

## Limits

- Settlements are not saved and cannot be edited building by building. Hand-placed instances in the same Foliage
  component are kept, so you can add buildings by hand.
- Streets are flat paint on the terrain: there is no kerb, road mesh or street furniture.
- Buildings follow the ground only through their plinths. Very steep towns need deeper plinths.
- The layout is not a road network: traffic and navigation cannot follow it.
