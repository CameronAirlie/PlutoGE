# Contact-hardening shadows

The sun is not a point. It covers about half a degree of sky, so a shadow is sharp where the caster meets the ground and
blurs with distance from it: a pole's shadow is crisp at its foot and soft at its tip. Without contact hardening, a
shadow map's softness is one fixed filter width everywhere. That is either too soft at contact or too sharp far away.

Contact hardening (percentage-closer soft shadows, PCSS) estimates the penumbra per pixel. It searches the shadow map
around the receiver for blockers and takes their mean distance above the receiver. It then sizes the shadow filter to
the penumbra the sun's disc would cast across that distance. Unreal (PCSS and the virtual shadow map's source angle) and
Flax (its shadows' contact-hardening filter) do the same.

## Settings

**Source Angle** is a property of a **Directional Light**, in the inspector under its shadow settings. In C++ it is
`DirectionalShadowSettings::sourceAngle` (`scene/components/LightComponent.h`), and the renderer receives it as
`BasicLighting::shadowSourceAngle`.

| Property | Default | Effect |
| --- | --- | --- |
| Source Angle | 0.53 degrees (the sun) | The light's angular diameter (0–10 degrees). 0 keeps the fixed filter of earlier versions. |
| Softness | 1 | Still the minimum filter width, so contact shadows never get sharper than they were before. |

New lights get 0.53 degrees. A scene saved before Source Angle existed keeps fixed softness: a directional light whose
file has shadow settings but no Source Angle loads with 0, so its shadows look exactly as they did.

A larger angle suits a hazy or low sun, or a stylised look. Several degrees gives a strongly blurred, overcast feel.

### Quality

`GraphicsQualitySettings` **Contact-hardening shadows** (`contactHardeningShadows`) is the ceiling. It is off on Low
and Medium and on for High and Epic. Off, every light behaves as if its Source Angle were 0 and the search is compiled
out of the pipelines ([GraphicsPresets.md](GraphicsPresets.md)).

## How it works

The code lives in `engine/render/shaders/ShadowPenumbra.slang`. It has no bindings, so both shadow methods share it:

1. **Blocker search.** Each shadow method gathers depths across the widest filter footprint
   (`PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT`, 5 texels, in `render/VirtualShadowConfig.h`) and accumulates those nearer the
   light than the receiver plane (`addShadowBlockers`). No blockers means the receiver is lit and the filter keeps its
   fixed width.
2. **Penumbra.** `penumbraHalfWidth` turns the mean blocker distance into the penumbra's world half-width:
   `distance * tan(angle / 2)`. The CPU precomputes `tan(angle / 2)` as `shadowPenumbra.x` in the frame parameters.
3. **Filter width.** `penumbraSupport` turns that half-width into the existing tent filter's half-width in texels. It
   is clamped between the softness width and the maximum, so it is one filter of variable width rather than a second
   filter.

### Virtual shadow maps

VSM texels near the camera are a few millimetres wide. A 5-texel search there reaches only a centimetre or two outside a
shadow's edge, and the sun's penumbra 1.5 m above the ground is about 14 cm wide. So the clipmap search runs on coarser
levels (`evaluateVirtualShadowLevels` in `BasicLit.slang`):

- Blockers are searched for `PLUTO_SHADOW_PENUMBRA_COARSER_LEVELS` (2) levels coarser than the receiver's first
  resident level. Its texels are four times as wide, so the search covers 16 times the area.
- The filter then runs on the finest level, from the receiver's own level up, whose 5-texel tent holds the penumbra.
  Contact shadows therefore keep the full resolution, and wide penumbrae are filtered on coarser pages. A penumbra
  wider than the search level's tent clamps to it.
- Page marking (`VirtualShadowCompute.slang`) requests those coarser levels around every receiver. It also reserves
  the widest tent's guard (`VirtualShadowParameters::receiverFilter`), so the search never reads a missing page. A
  level that is still missing falls back towards coarser ones, as the fixed filter does.

### Cascaded shadow maps

A 3x3 grid of 2x2 gathers spaced 4 texels apart covers the widest tent (`cascadePenumbraSupport` in
`BasicLit.slang`). The result is clamped to 5 texels of the receiver's cascade.

### Shadow mask

When the directional shadow mask is on, the mask pass resolves contact hardening once per pixel, and lit materials read
the mask. Its pipelines get the same `kSurfaceContactHardening` specialisation (`DirectionalShadowMask.cpp`).

## Cost

Without contact hardening a receiver does no extra work: `kSurfaceContactHardening`
(`SurfaceFeatures.h`, constant id 15) compiles the search out of a frame's pipelines when no light has a source angle,
when shadows are off, or when the quality ceiling disables it.

With it, a VSM receiver reads up to three levels' page tables and does 9–16 extra gathers. A CSM receiver does 9 extra
gathers. Page marking also requests two coarser levels around receivers. Those levels' pages are a sixteenth and a
256th of the receiver level's area, and are usually already resident for distant receivers.

## Limits

- Directional lights only. Spot and point lights keep their fixed filters for now.
- The penumbra is capped at 5 texels of the coarsest level searched. That is about 4 times the receiver level's texel
  width for VSM, and one cascade's texels for CSM. Very tall casters under a wide source angle stop softening past it.
- Like every PCSS, the blocker estimate averages overlapping casters at different heights. A receiver under a low and a
  high caster gets a penumbra between theirs.

## Tests

`PlutoGEVulkanContactHardeningShadowTests` (`tests/ContactHardeningShadowChecks.h`) renders a quad leaning from 8 cm
to 1.6 m above a floor, lit from straight above. It runs with both VSM and CSM. With Source Angle 0 the shadow edge is
equally sharp at both ends. At 6 degrees the near end stays sharp and the far end widens to roughly the light's
geometric penumbra. The gathered filter must also match the scalar reference mode within one level. The same file
checks the settings: defaults, the legacy file fallback, and the quality ceiling.
