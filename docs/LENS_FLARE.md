# Lens flare

**Lens Flare** is a post-process effect (Camera Optics stage) that imitates light scattering between the elements of
a camera lens. It is image-based, the approach Unreal Engine and most current games use: every pixel bright enough
flares, so the sun, lamps, headlights and glinting highlights all produce flares with no per-light setup, and anything
in front of a light hides its flare.

It draws:

- **Ghosts**: copies of the bright lights in the shape of the lens's aperture (the **cookie**), strung along the line
  from each light through the centre of the screen, in different sizes and colours.
- **Halo**: a ring around the centre of the screen that lights up where a bright light crosses it.
- **Streaks**: long anamorphic lines of light through bright sources, as seen with cinema lenses.

Add it to a post-process preset (it is off in a new camera's default stack), then use its settings in the
Post Process editor.

## Cookie

The cookie is the aperture's shape, and every ghost takes it. Choose a texture asset for **Cookie** in the Post
Process editor, or drag one from the Content Browser:

- White lets light through and black blocks it. Colours tint the ghosts, so a rainbow ring gives rainbow ghosts.
- The image is read as sRGB colour and fills a square sprite. Keep the shape inside the image, with a black border:
  anything at the edges is cut off.
- **Cookie Size** sets the shape's size for a small light, as a share of the screen's height. Each ghost scales it, so
  ghosts further out are bigger. **Cookie Rotation** turns it.
- A small image (64-256 pixels) is enough, because the sprites are drawn at a quarter of the screen's resolution.

With **Cookie** empty, the flare uses its **default aperture**: a polygon of **Aperture Blades** iris blades (3-16,
default 6), with edges rounded toward a circle by **Blade Roundness**. Its rim is slightly brighter than its middle, as
real bokeh is. A cookie that cannot be loaded also falls back to the default aperture, and the log says so.

## Settings

| Group | Setting | What it does |
| --- | --- | --- |
| General | Intensity | Overall strength. |
| | Threshold | Scene brightness, before exposure, that a pixel must pass to flare. Raise it so only the sun and strong lamps flare. |
| | Soft Knee | Share of the threshold over which pixels fade in. |
| | Tint | Colour applied to the whole flare. |
| Ghosts | Ghost Intensity | Strength of the ghosts. |
| | Ghost Spacing | Spreads the ghosts further from the centre (above 1) or closer to it (below 1). Larger spacing also makes them bigger. |
| | Ghost Chromatic Shift | Red and blue fringing of the ghosts. |
| | Edge Fade | Share of the screen at each edge over which lights fade out of the flare, so it does not pop as a light leaves the view. |
| Halo | Halo Intensity, Radius, Width | Strength of the ring, and its radius and thickness as shares of the screen's height. |
| | Halo Chromatic Shift | Rainbow fringing across the ring. |
| Streaks | Streak Intensity | Strength. 0 turns streaks off and skips their four passes. |
| | Streak Length | Length as a share of the screen's width. |
| | Streak Angle | Direction in degrees (0 is horizontal). |
| | Streak Tint | Colour; the default is the blue of anamorphic lenses. |
| Cookie | Cookie, Cookie Size, Cookie Rotation | The aperture shape (see above). |
| | Aperture Blades, Blade Roundness | Shape of the default aperture. They do nothing when a cookie is set. |

Graphics quality tiers that turn **Bloom and lens flare** off also turn the flare off.

Presets saved before this version kept a different set of settings. Their **Intensity** and **Threshold** carry over,
and an image in the old **Texture Path** setting becomes the cookie. The rest take the new defaults.

## How it works

`BasicRenderer::RenderLensFlare` runs these passes from `LensFlare.slang`:

1. **Prefilter**: the bright parts of the image at a quarter of the view's resolution. Karis-weighted, so a lone
   sub-pixel glint does not become a flickering ghost, with a soft threshold.
2. **Downsample** to an eighth of the resolution: one sprite per texel.
3. **Sprites**: one quad per eighth-resolution texel, with six vertices each and no vertex buffer. Dark texels
   collapse to nothing in the vertex shader. Each sprite draws the cookie (or the default aperture), tinted by its
   texel's light, and the sprites add up at a quarter of the resolution. The sprite image is the bright image drawn
   through the aperture.
4. **Streaks**: four passes of a Kawase streak filter, seven taps each, with steps of 1, 4, 16 and 64 texels. Skipped
   when Streak Intensity is 0.
5. **Ghosts**: eight mirrored, scaled copies of the sprite image, each sampled per colour channel for the chromatic
   shift. Then the halo (Chapman's pseudo-halo, aspect-corrected) and the streaks, all at a quarter of the resolution.
6. **Composite**: the flare added to the scene at full resolution through a 3x3 tent filter.

The flare uses its own `PostProcessResourcePool`, because Bloom's pool would hand Bloom's output, which is the flare's
input, back out as the flare's output. Settings travel in the effect's lanes as `LensFlare.slang` lists them. The
cookie is a CPU texture that `LensFlareEffect::GetCookieTexture` loads through the asset manager;
`RhiSceneRenderer` uploads it to `BasicPostProcessEffect::texture`. For render-only use, set `texture`
directly. `PlutoGEVulkanRhiTests --lens-flare` checks that ghosts appear across the centre and follow the cookie.
