# Volumetric fog froxels

Volumetric fog used to evaluate its lighting at every step of every pixel's march. Each step filtered the directional shadow (the virtual shadow maps or cascades), took two noise-volume octaves for the density variation, and read the cloud shadow map. At the default 16 steps on a half-resolution trace, that is about 8 million shadow and noise evaluations a frame at 1080p.

The froxel volume evaluates that lighting once per froxel instead, and every pixel's march reads it back:

- A froxel is a cell of a grid over the view (16-pixel tiles) and over distance along each tile's ray (64 slices).
- At 1080p the grid is 120 x 68 x 64, about half a million evaluations.
- Temporal reuse converges each froxel to its average and removes the jitter's noise.

On Verdant (1280 x 720, frozen view), the fog went from 6.9 ms to 2.0 ms, of which 0.57 ms is the injection. The scene's GPU time fell from 74.0 to 67.4 ms. The captures differ by 50.4 dB PSNR, with no pixel off by more than 48 levels.

With the camera travelling at 30 m/s, the fog went from 6.5 to 1.9 ms and the scene from 82.6 to 77.8 ms, with no recording failures.

## What the volume holds

Each froxel stores what the march would evaluate at a cell there (`evaluateFogCell` in `VolumetricFog.slang`):

- **rgb:** the light the medium scatters toward the camera: sun times shadow visibility times phase, plus ambient and sky, under the cloud occlusion.
- **alpha:** the density variation (the noise), faded toward the mean with shadow detail.

The march keeps its exact analytic transmittance per step (`heightFogOpticalDepth`), its analytic tail beyond the detail distance, the horizon haze, ocean depth and Max Opacity. Only the per-step lighting and density lookups change. Extinction does not depend on the froxel resolution, so every existing fog check (extinction, haze, sky, cascade coverage, cloud occlusion and shafts, reduced-resolution reconstruction) passes unchanged through the froxel path.

## Local medium

A second atlas with the same layout holds the local medium ([FOG.md](../FOG.md)): fog volumes and the glow of local
lights. It is written by the same injection as a second render target (`FogFroxelTexels`):

- **rgb:** light the local medium adds per metre: volumes' scattering times the light reaching them (sky, sun with its
  shadows, local lights), their emission, and the height fog's own glow around local lights.
- **alpha:** the volumes' extinction per metre.

Multiply volumes scale the height fog's density scale in the first atlas, and the volumes' medium in the second.

The march adds the medium's optical depth to the height fog's exact segment depth, and spreads both sources over the
segment's opacity. Each segment adds `T * (R * τh + S * L) * (1 - exp(-τ)) / τ`, where `τ = τh + σ L`, `R` is the
height fog's radiance per unit opacity, `S` is the medium's light per metre and `L` is the step length. Without a local
medium (`S = σ = 0`) this reduces to the height fog's segment, `T * R * (1 - exp(-τh))`. The per-step march evaluates
the same cell (`evaluateFogCell`), so it remains the reference.

`FogMediaParameters` (`src/atmosphere/FogMedia.h`, slot 18) carries the view's selected volumes (`SelectFogVolumes`:
in view, within `FogVolumeDrawDistance`, nearest 16 first), the Local Light Contribution and each local light's
volumetric scattering by packed light id, the span of distances the media cover within the Volumetric Distance (the
march reads the medium atlas only there), how far they reach at all, and the media that moved.

**Variants.** Every fog entry point has a media twin (`fragmentMediaMain`, `traceMediaMain`, `froxelMediaMain`,
`fragmentFroxelMediaMain`, `traceFroxelMediaMain`). A compile-time `media` flag threads through `integrateFog`,
`evaluateFogCell`, `sampleFogFroxels` and `injectFogFroxel`, so the plain entry points compile the media away and views
without media pay nothing for them (1080p, Vega 8: 4.2 ms with or without the feature). BasicRenderer picks the media
pipelines, compiled on first use, only when the view has media.

**Shadows.** The injection shadows each glowing light at the froxel (`FogLightShadows.slang`): a point light's cube
map, read as a distance along the face axis and compared once; a spot light's virtual shadow map through
`filterVirtualShadow`. The froxel averaging filters them.

**Beyond the Volumetric Distance.** The march's tail adds the media analytically (`FogMedia.slang`: `fogSegmentVolumes`,
`fogSegmentClearing`, `fogSegmentLightGlow`): each volume's span along the ray and its density at three points across
it, the height fog depth that Multiply volumes remove, and the closed-form glow of an inverse-square light in an even
medium. Volumes therefore no longer fade out at the froxels' end. The tail runs only for rays whose march ends short of
the media's reach.

**Glass and particles** use the same analytic segments over their whole camera-to-surface ray, so they see volumes,
glow and clearings without a texture binding (glass already uses 32 samplers, OpenGL's limit on this driver).

**History.** The medium keeps a shorter history (`FogFroxelSettings::mediumHistoryWeight`, 0.6). Media that moved,
appeared or went away since the volume's last frame (`CompareFogMediaFootprints`: a footprint per volume and glowing
light) are sent as bounding spheres. Froxels inside them are lit afresh at their centre, both atlases, without history,
so nothing trails and the rest of the volume keeps its history. More than `PLUTO_FOG_MAX_MOTION` changes at once discard
the whole history. The medium atlases are kept once made, and their history counts only when last frame wrote them.

## Layout

- **Slices:** spaced quadratically over the fog's Shadow Detail Distance D. Slice k covers ray distances D (k/N)² to D ((k+1)/N)², so slices are finer near the camera.
- **Atlas:** the volume is a 2D atlas with the slices side by side. An ordinary fragment pass writes it, and the march samples it with explicit-LOD fetches: bilinear within a slice, linear between the two nearest slices, with columns clamped so filtering never crosses into a neighbouring slice. A compute pass writing a 3D image was not used, because the shared fog lighting code samples shadow maps with implicit derivatives, which compute shaders lack.
- **Bindings:** fog has only a depth input, so the froxel pipelines use the free slots 3 (this frame's volume), 4 (last frame's), 5 and 6 (the local medium's).

## Temporal reuse

Each frame lights every froxel at one jittered point: Halton (2, 3, 5) over the froxel, on a 16-frame cycle. It then blends that sample 1:9 with the previous frame's volume, reprojected to the froxel centre's position in the previous view.

History is discarded, and that frame lights the froxel centres instead, when any of these holds (`FogFroxelHistory`):

- the grid changes;
- a fog parameter steps by more than 2% (`FogFroxelHistory::kAppearanceTolerance`). Smaller steps, such as a script
  easing the density, converge through the history, as does the noise's wind drift;
- a frame is skipped;
- the lighting steps by more than 5%, or the sun turns by more than 2°.

Gradual lighting changes, such as a moving sun or drifting clouds, converge through the history with a lag of about ten frames.

## Code

| Piece | Role |
| --- | --- |
| `include/PlutoGE/render/FogFroxels.h` | Pure policy: settings, grid, slice spacing, jitter, history validity. CPU-tested (`PlutoGEFogFroxelTests`). |
| `src/atmosphere/FogFroxelVolume.*` | The two alternating atlases and frame-to-frame state; plans each frame's volume. |
| `shaders/FogFroxels.slang` | Grid mapping, atlas sampling, reprojection and the injection. |
| `shaders/VolumetricFog.slang` | `fogRayLighting` and `evaluateFogCell`, shared by the injection and the per-step march. Entry points `froxelMain` (injection), `traceFroxelMain` and `fragmentFroxelMain` (marches reading the volume). |
| `shaders/FogMedia.slang` | Fog volumes' material at a point (`sampleFogLocalMaterial`), local light in-scattering, and the analytic segments, shared by fog, glass and particles. |
| `shaders/FogLightShadows.slang` | Local lights' shadows at a point of fog (the fog pass's FOG_MEDIA_LIGHT_SHADOW hook). |
| `include/PlutoGE/render/FogVolume.h`, `HeightFog.h` | Pure policy: volume shapes and selection; height fog settings, packing and which fog a view draws (`ResolveFogEffects`). CPU-tested (`PlutoGEFogMediaTests`). |
| `src/atmosphere/FogMedia.*` | Packs the view's fog media block and finds the media that moved. |
| `BasicRenderer` | Plans the volume, packs the fog media, records the injection with the fog's lighting bindings, and selects the froxel march. `SetFogFroxels` replaces the settings. |

`PLUTO_FOG_FROXELS=0`, or `SetFogFroxels({.enabled = false})`, restores the per-step march. Without the froxel shaders, the renderer uses it too.

## Limits

- **Lateral resolution:** a shadow edge across the view softens over about half a tile, roughly 0.5° at 1080p. Shafts narrower than a tile lose contrast. `CheckFogFroxels` matches the per-step reference at the angular density 16-pixel tiles have at 1080p. Smaller tiles sharpen shafts at about the square of the cost.
- **One volume per frame:** a second fog effect, or a second camera, in the same frame marches per step, so it does not disturb the first's history.
- **Dynamic resolution:** the grid follows the view size, so a resolution change starts the volume afresh for one frame.

## Terrain sun occlusion

Shadow maps reach only nearby casters, and past the Shadow Detail Distance the fog's analytic tail is unshadowed, so on its own a low sun behind a distant ridge would still light the fog in front of it. `FogTerrainShadow` (`include/PlutoGE/render/FogTerrainShadow.h`) covers that: a square world-space grid (at most 256² texels) over the scene's enabled terrains stores, per texel, the world height below which terrain hides the sun. `fogTerrainSunVisibility` (VolumetricFog.slang, texture slot 17, grid placement in lanes 4.w/5.w/7.w) multiplies the sun in every march cell, froxel and the analytic tail.

- `FogTerrainShadowBuilder` (`src/RhiFogTerrainShadow.*`) resamples the terrains when one changes (heights, holes, transform, enabled) and sweeps the shadow heights again when the sun turns by more than about 0.1°. The sweep is O(texels) (`ComputeFogTerrainShadowHeights`, CPU-tested in `PlutoGEFogFroxelTests`).
- Turning it on or off discards the froxel history (`FogFroxelLighting::terrainShadow`); its gradual changes with the sun converge through it.
- Only terrain occludes this way; meshes past the shadow maps' reach still do not.
