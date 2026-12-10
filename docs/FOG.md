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
  lights. Local Light Contribution at 0 turns light glow off. Fog volumes use these contributions too. Sky Occlusion
  and Shadow Sky Occlusion keep fog in shade as dark as the place it fills (see [Sky occlusion](#sky-occlusion)).
- **Horizon Haze.** Distant aerial haze, independent of Density (see [Horizon haze](#horizon-haze)).
- **Density Noise.** Drifting patchiness that keeps the average density.
- **Quality.** Volumetric Distance is how far from the camera shadows, noise and shadowed light glow shape the fog.
  Beyond it the height fog, fog volumes and light glow continue smoothly. Step Count, Shadow Step Stride and Half Resolution trade
  quality for speed.

**Graphics quality tiers** never remove the fog. Low and Medium cap its steps, trace resolution and froxel detail
(Low: 8 steps, quarter resolution, half froxel detail; Medium: 12, half, half), which roughly thirds and halves its cost
([GraphicsPresets.md](GraphicsPresets.md)). The Volumetric Distance stays as authored.

C#: `HeightFogComponent` exposes these settings. Move the entity to change the base height. Ease `Density` from a day
cycle or weather script to roll fog in. Small changes from frame to frame keep the fog's temporal smoothing.

### Horizon haze

The haze is a layer of air over the whole world, apart from the fog's Density. It is what fades distant hills and
hides the world's edge. It is lit by the sky's own horizon colour at each azimuth, so hazed ground joins the sky
without a seam, and the fog's Color tints it. Max Opacity does not limit it.

- **Strength** scales it. 0 turns it off.
- **Distance** is how far you see through it at the base height: at Strength 1 it hides 95% of what lies that far
  away. The inspector shows this distance for the current Strength.
- **Height** is how high it reaches. Its density divides by e every Height metres above the base, and it is even
  below the base. The inspector shows how high above the horizon the sky is half hidden, seen from the base.

Because it is a layer and not a band around the camera, it behaves like real haze:

- Low haze (a Height of a few hundred metres) hides the distant ground while the sky and the clouds above stay clear.
- From above the layer, as from an aircraft, it lies below as a pale band over the land, and the sky at eye level is
  clear.
- It ends at a cloud deck. Sky rays that meet a Volumetric Cloud volume take haze and fog only up to the volume, so
  the clouds are not painted over by haze that lies behind them.
- Its sunlight follows how much of the ground around the camera lies in sun, so it dims under a broken deck and
  does not flash when the camera flies through one cloud's shadow.
- Near the camera it is dark where the sky is hidden. Its light is the horizon's, the open air's, which a hall or an
  alley does not see. With Sky Occlusion and a DDGI volume (see [Sky occlusion](#sky-occlusion)), the haze within the
  fog's march takes the share of the open sky's light the probes see there. Without that, a faint haze 20 km deep
  still lit the dark corners of an interior a few metres away, which auto exposure made plain. Beyond the march the
  haze keeps the horizon's light, so hazed land still meets the sky without a seam.

Scenes and scripts saved before the haze was a layer gave it a **Haze Width** in degrees and a **Haze Distance** that
was the distance over which it built up. They load as the layer that looks like their old band from the base height:
the Distance becomes 3/8 of the old one and the Height comes from the width. Saving the scene stores the new values.
The old band followed the camera's altitude and hid everything beyond its distance, so scenes seen from the air look
clearer after the conversion. Lower the Height to bring the distant ground's haze back without hazing the sky.

### Older scenes: camera fog

Fog used to be a **Volumetric Fog** post-process effect on a camera's preset. That effect is gone: it is no longer in
the post-process stack's effect list, and fog is only ever the scene's Height Fog. Content saved with it still works:

- **At runtime**, a scene without a Height Fog draws the fog its main camera's preset (or inline effects) still carry,
  read as that effect read it, without light glow. A scene with a Height Fog ignores it.
- **In the editor**, opening such a scene moves that fog onto a new "Height Fog" entity at the effect's old Height
  Offset (one undo step, logged); save the scene to keep it. A Height Fog added by hand shows **Copy Its Settings**
  while a camera still has old fog.
- **The Post-Process Editor** flags the old effect in a preset and asks for it to be removed.

### Sky occlusion

Fog scatters the light that reaches it. Without anything else it is lit by the open sky's mean light at every point,
so fog under a roof, in an alley or in a building's shadow went on scattering daylight and dark places looked brighter
through fog than without it. Two settings fix that:

- **Sky Occlusion** (0 to 1, default 1) lights the fog with the DDGI probes where a DDGI volume covers it
  ([DDGI.md](DDGI.md)). Each probe records the mean light arriving from every direction where it stands: the sky its
  rays reach, with the clouds' overcast, and the light surfaces bounce. That is exactly what fog scatters, so it
  replaces the open sky's light there. Fog indoors and in caves goes dark, fog in a sunlit courtyard picks up the
  light bounced off the walls, and fog over open ground keeps about the sky's light. At 0 all fog takes the open sky.
  The probes' light fades out toward the volume's reach, where the open sky takes over.
- **Shadow Sky Occlusion** (0 to 1, default 0) is for fog that no probe covers: without DDGI, or beyond its reach.
  It takes that share of the sky light away where the sun's shadow falls on the fog. This is an approximation
  (shadowed places tend to see less sky, but a north-facing slope in open shade sees most of it), so it is off by
  default. It needs a directional light; within the Volumetric Distance it follows every shadow, beyond it only terrain
  shadows.

The horizon haze near the camera takes the same share of the sky's light ([Horizon haze](#horizon-haze)).

Ambient light volumes still darken fog the probes do not cover. Ambient Contribution scales the probes' light as it
scales the sky's, and the DDGI volume's Intensity applies too, so fog and surfaces stay matched.

Cost: the probes' light changes over a probe spacing, which near the camera spans many froxels, so it is looked up
once per cell of a volume at half the froxel grid's resolution on every axis (an eighth of the froxels) and each froxel
reads it with one filtered fetch. Each lookup reads one texel per probe and one occlusion cell, at most nine loads per
cascade. Beyond the Volumetric Distance each pixel looks it up twice, at the tail's start and its middle; fog marched
without froxels looks it up at every shadow step. The haze's share is written with the probes' light and averaged
from the camera along each cell column in a second small pass, so the march reads it with one fetch. At 1080p on a
Vega 8 iGPU with Medium DDGI and default fog (haze on): about 0.33 ms, 0.14 ms of it the haze's share. Sky Occlusion
at 0 skips all of it; the larger shaders still cost about 0.03 ms.

C#: `HeightFogComponent.SkyOcclusion`, `ShadowSkyOcclusion`.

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

Within the Height Fog's Volumetric Distance (80 m by default) volumes take noise and their lights' shadows. Beyond it
they continue smooth, out to 5 km: each ray adds up the volumes it crosses in closed form. A scene without a Height Fog
still draws its volumes, lit with the default contributions. At most 16 volumes draw in one view: the nearest ones in
view.

C#: `FogVolumeComponent` (`Shape`, `Blend`, `Size`, `Density`, `Albedo`, `Anisotropy`, `Emission`, `EdgeFade`,
`HeightFalloff`, `NoiseStrength`, `NoiseScale`).

## Light glow

Point, spot and rect lights scatter light in the fog around them, in both height fog and fog volumes, scaled by the
fog's **Local Light Contribution** and each light's **Volumetric Scattering** (0 to 16, default 1). Spots glow in
their cone, and rect lights in front of them. C#: `LightComponent.VolumetricScattering`.

Lights with a shadow map (points casting shadows, and spots with virtual shadow maps) are shadowed in the fog: a lamp
behind a wall does not glow on this side of it. Beyond the Volumetric Distance their glow continues unshadowed.

## Forest haze

Air under a forest canopy reads thicker than open air: trunks fade in steps and gaps between trees stop reading as
see-through. The Height Fog's **Forest Haze** (0 to 1, default 0 = off) adds fog under the canopy that the distant
shadows already build from foliage ([DISTANT_SHADOWS.md](DISTANT_SHADOWS.md)). The haze's extinction is that share of
the canopy's own, so denser woods hold thicker haze and open ground none. A closed canopy of 20 m trees has an
extinction of about 0.15 per metre, so Forest Haze 0.1 hides 95% of what lies 200 m into it; the inspector shows this
distance. **Forest Haze Fade** (metres, default 8) is how far below the canopy's top the haze thins to nothing, so the
crowns stay crisp from above.

The haze is lit like the rest of the fog (sun shafts, shadows, history), with its sky and sun light dimmed by the
canopy above it, so haze inside the woods lies in their shade. It needs a directional light with shadows and **Distant Canopy Shadows** on, and foliage that builds the canopy
layer. C#: `HeightFogComponent.ForestHaze`, `ForestHazeFade`.

## Glass and particles

Glass and particles take all of it between them and the camera: the height fog, fog volumes, light glow and Multiply
clearings. Glass reads the fog within the Volumetric Distance from the same lighting as opaque surfaces, with its
shafts, noise and light shadows, at the cost of one lookup per pixel. Beyond that distance it takes the closed form,
as particles do over their whole ray, so the media they see there have no noise and their glow has no shadows.

## Moving media

Volumes and lights that move, appear or go away are redrawn where they are and where they were in the very frame they
move, without the fog's temporal smoothing there, so a carried torch's glow and clearing never trail. Elsewhere the
fog keeps its history. When more than 8 move at once, the whole fog starts over for a frame.

## Limits

- **The haze is a flat-world layer.** It has no Earth curvature, so from very high up its horizon stays level with
  the camera.
- **The haze ends at a cloud volume's box, not at the clouds in it.** Seen through a gap in a deck, the sky takes only
  the haze below the deck. A camera inside a cloud volume sees its clouds with the haze of an unbroken sky.
- **The fog beyond the Volumetric Distance is lit at three points along each ray**, so very large cloud or terrain
  shadows soften there.

- **Lights without a shadow map glow through walls**, within their range, as they light surfaces through them.
- **Fog takes the probes' light as an isotropic mean.** Anisotropy shapes the sun and local lights, not the light from
  the probes. The probes sit a probe spacing apart, so the light they give the fog changes over about that distance.
  Froxel fog reads it at two froxels' resolution, so within about two froxels of a wall it blends a little of the far
  side's light (about 1% of the open sky's in a sealed room).
- **The haze's sky share needs Sky Occlusion and a DDGI volume.** Without them, or beyond the fog's march, the haze
  keeps the horizon's light, and ambient light volumes do not darken it. Glass and particles take the open haze.
- **Particles, and glass beyond the Volumetric Distance, take the open sky's light**, not the probes'. Glass within the
  Volumetric Distance reads the froxel volume and takes the probes' light with it.
- **Particles, and glass beyond the Volumetric Distance, see local media without noise or light shadows.**
- **Volumes beyond the Volumetric Distance are smooth and their glow unshadowed.**
- **Forest haze draws only within the Volumetric Distance**, thinning out over its last 30%, and only while the camera
  is within that distance of the canopy layer. Beyond it the woods take the canopy's distant shadows and the overview's
  colour instead. Particles, and glass beyond that distance, see no haze. Scenes seen from the air need a Volumetric
  Distance of a kilometre or more for the haze to reach the woods (a fog of Density 0 spends it only on the haze).
- **Strong haze frosts the canopy from above**: rays from high up skim the sunlit top of the haze. Keep Forest Haze
  low (about 0.05) and the Fade deep (most of the trees' height) for scenes seen from the air.

How it works: [dev/fog-froxels.md](dev/fog-froxels.md).
