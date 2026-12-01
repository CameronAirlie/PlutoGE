# Fog

Fog is made of two scene components. A Height Fog gives the whole world its fog, and Fog Volumes shape it in places.
Both are lit by the sun, the sky and local lights, cast shafts through shadows, and darken inside baked ambient
volumes such as caves.

| Component | What it does |
| --- | --- |
| `HeightFogComponent` | The scene's global fog: thick at its base, thinning with height, out to the horizon. One per scene. |
| `FogVolumeComponent` | A box or ellipsoid that adds fog (a bank on a lake, smoke in a room, a glowing swamp) or clears it. As many as you like. |

Lights glow in either one: each point, spot and rect light has a **Volumetric Scattering** setting.

## Height Fog

Add it from **Create > Height Fog** or **Environment > Height Fog**. The first enabled Height Fog on an active entity
draws. **The entity's height is the fog's base**: the fog has its full Density at and below it, so move the entity to
raise or lower the fog. Its other transform is ignored. A selected Height Fog shows a ring at its base height.

The inspector has presets (Clear Air, Valley Mist, Thick Fog, Smoke) and these sections:

- **Medium.** Density is fog per metre at the base height. The inspector shows how far away a surface is when the fog
  hides 95% of it. Height Falloff sets how fast the fog thins above the base (0 is even fog). Max Opacity scales how much
  the fog hides the scene.
- **Lighting.** Color tints the light the fog scatters, and Scattering is its brightness: low is smoke, high is mist.
  Anisotropy makes the fog glow when looking toward lights. The three contributions scale the sky, the sun and local
  lights. Local Light Contribution at 0 turns light glow off. Fog volumes use these contributions too.
- **Horizon Haze.** Distant aerial haze, independent of Density.
- **Density Noise.** Drifting patchiness that keeps the average density.
- **Quality.** Volumetric Distance is how far from the camera shadows, noise, fog volumes and light glow shape the fog.
  Beyond it the height fog continues smoothly to the horizon. Step Count, Shadow Step Stride and Half Resolution trade
  quality for speed.

C#: `HeightFogComponent` exposes these settings. Move the entity to change the base height. Ease `Density` from a day
cycle or weather script to roll fog in. Small changes from frame to frame keep the fog's temporal smoothing.

### Camera fog (legacy)

The **Volumetric Fog** post-process effect on a camera's preset still works, and draws exactly as before. A scene's
Height Fog overrides it, so a view only ever draws one height fog. When a camera preset has fog, the Height Fog
inspector says so and offers **Copy Its Settings**: it takes the effect's look and quality and moves the entity to the
effect's Height Offset. Remove the effect from the preset afterwards. Camera fog has no light glow.

## Fog Volumes

Add one from **Create > Fog Volume** or **Environment > Fog Volume**. Every enabled volume on an active entity draws.
The entity places, turns and scales the volume, and **Size** is its unscaled size in metres. Drag the face handles in
the viewport to resize it. Add volumes are drawn blue in the viewport, Multiply volumes amber.

- **Shape.** A box, or the ellipsoid that fills it.
- **Blend.**
  - **Add** puts fog in. Density is its fog per metre at the core. Albedo is the colour of the light it scatters (dark
    for smoke), Anisotropy its forward glow, and Emission the light it gives off by itself. Height Falloff thins it
    toward its top, and noise makes it patchy.
  - **Multiply** scales the density of every fog inside it, the height fog and other volumes alike. A multiplier of 0
    clears it: put one on a torch to carve a clearing in the murk, or in a hut to keep its interior dry. Above 1
    thickens the fog.
- **Edge Fade** fades the volume in from its surface. 0 is a hard edge, and 1 fades all the way to the centre.

Presets: Fog Bank, Smoke, Swamp Glow, Clearing.

Volumes draw only within the Height Fog's Volumetric Distance (80 m by default), and fade out over the last fifth of
it. A scene without a Height Fog still draws its volumes, lit with the default contributions. At most 16 volumes draw
in one view: the nearest ones in view.

C#: `FogVolumeComponent` (`Shape`, `Blend`, `Size`, `Density`, `Albedo`, `Anisotropy`, `Emission`, `EdgeFade`,
`HeightFalloff`, `NoiseStrength`, `NoiseScale`).

## Light glow

Point, spot and rect lights scatter light in the fog around them, in both height fog and fog volumes, scaled by the
fog's **Local Light Contribution** and each light's **Volumetric Scattering** (0 to 16, default 1). Spots glow in
their cone, and rect lights in front of them. C#: `LightComponent.VolumetricScattering`.

## Limits

- **Light glow is not shadowed.** A lamp behind a wall still glows in the fog on this side of the wall, within the
  lamp's range. Sunlight in the fog is shadowed.
- **Transparent surfaces and particles see only the height fog.** Glass and particles take the height fog between
  them and the camera, but not fog volumes, light glow or Multiply clearings.
- **Within the Volumetric Distance only.** Fog volumes and light glow live in the fog's froxel volume, which covers
  that distance. A longer distance spreads the same detail more thinly.
- **Moving lights and volumes lag slightly.** Fog volumes and light glow keep a short temporal history, enough to smooth
  their sampling noise but not enough to trail.

How it works: [dev/fog-froxels.md](dev/fog-froxels.md).
