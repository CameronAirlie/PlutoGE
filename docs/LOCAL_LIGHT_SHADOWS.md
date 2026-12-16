# Local light shadows

Point and spot lights with **Casts Shadows** on get shadow maps so their light stops at walls and objects. This page
explains which lights get one, at what resolution, and what happens to the rest.

## Who gets a shadow map

- **Spot lights:** the first four (most important first) get a virtual shadow map (`docs/virtual-shadow-maps.md`):
  sharp, paged and cached. Further spots get a face in the local shadow atlas.
- **Point lights:** a cube of six faces in the local shadow atlas.

The renderer ranks lights by their brightness at the camera, favouring lights in view (`LocalLightSelector`), and a
light that had a shadow map keeps it until another is clearly more important. Points come before atlas spots when the
atlas is full.

## The local shadow atlas

One shared atlas holds every point cube and atlas spot face (`LocalShadowConfig.h`). It is 6 x 4 faces of **Point light
shadows** resolution (512 texels by default, 256 on Low): the same memory the old fixed four point cubes used.

- Up to four point lights (or a mix of fewer points and some spots) keep full-resolution faces.
- When more lights compete, the least important drop to half-resolution faces first, so the atlas holds up to 16
  point cubes, or a mix of points and up to 16 spots.
- Lights that still do not fit, or that pass the **Shadowed local lights** quality cap, go without a shadow map. The
  viewport status bar then shows "N shadows over budget", with a tooltip, and the profiler report lists the count.
  Those lights still stop at walls when traced shadows are available (Traced Shadows on the light).

Faces are cached: a face redraws only when its light moves, its casters change, or it moves within the atlas. Moving
casters redraw over a cached copy of the still ones (`PointShadowLayers`).

## Quality settings

| Setting | Low | Medium | High | Ultra | Effect |
| --- | --- | --- | --- | --- | --- |
| Point light shadows | 256 | 512 | 512 | 512 | Face size in the atlas. |
| Shadowed local lights | 4 | 8 | 16 | 32 | Most lights given atlas shadow maps. |

## Fog

Volumetric fog samples the same shadow maps, for the 32 local lights it lights (one comparison per froxel sample).

## Code

`PlanLocalShadowTiles` (`render/src/lighting/LocalShadowAtlasLayout.h`) places the requests. A light record's
`settings.x` holds the tile code: the first cell, plus `PLUTO_LOCAL_SHADOW_FULL_TILE` for full-size faces, or -1 for
none. `BasicLit.slang` `localShadowTile` decodes the code; `evaluatePointShadow` and `evaluateSpotAtlasShadow` then
sample the tile. The shaders compute the faces' projected depth themselves, so the frame constants no longer carry
the cube matrices. `BasicLighting::localShadowMapLimit` caps the requests, and `FrameStats::localShadowMaps` and
`droppedLocalShadows` report the outcome.
