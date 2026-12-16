# Auto exposure

The **Auto Exposure** post-process effect meters the scene's brightness each frame and scales the image towards a
target (**Key Value**). Exposure then eases towards that target at **Adapt Up** and **Adapt Down**. **Min Exposure** and
**Max Exposure** clamp it. Scenes darker than **Low Light EV** can be held back by **Low Light Darkening**, which keeps
night and interiors dark (see [NIGHT_SKY.md](NIGHT_SKY.md)).

## Metering

| Metering | What it reads | Use |
| --- | --- | --- |
| **Histogram** (default for new effects) | The whole image: a fixed 128 x 72 grid of cells, four taps each, binned into a 128-bin log-luminance histogram (a quarter stop per bin, EV range about -11 to +21) | Most scenes. A bright window, the sun or a dark corner no longer swings exposure. |
| **Average** | The geometric mean of 256 points | Scenes saved before histogram metering, which load with it so they look exactly as before. |

Histogram settings:

- **Ignore Darkest %** (default 10) and **Ignore Brightest %** (default 10): the share of the image, by weight, left out
  at each end before the mean is taken. Raise the brightest share for scenes with large skies or lamps the player is
  not meant to adapt to. The two together leave at least a tenth of the image.
- **Centre Weight** (0 to 1, default 0.5): 0 meters the image evenly; 1 counts the centre four times as much as the
  edges, so what the player looks at sets the exposure.

Every setting has a tooltip in the post-process stack. Presets saved before these settings existed show them too;
changing one adds it to the preset.

## How it renders

`AutoExposureHistogram.slang` runs two compute passes before the meter: one clears the bins, the other builds them
with shared-memory atomics (`AutoExposureConfig.h` holds the grid and bins). The meter (`AutoExposure.slang meterMain`,
one pixel) walks the 128 bins and averages log luminance between the two cut-offs; a bin straddling a cut counts in
part. Its cost is fixed whatever the resolution: 36,864 taps. Without the compute shaders, Histogram falls back to the
average. The profiler lists the pass as "RHI Auto Exposure Histogram".

Not changed: adaptation is still a share per frame, so it is faster at high frame rates than at low ones.
