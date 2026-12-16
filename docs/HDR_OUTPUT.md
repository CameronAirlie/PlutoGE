# HDR output

A built game can present in HDR10 or scRGB on an HDR display. Highlights then reach the display's peak
brightness instead of being squeezed under white.

## Turning it on

- **Project Settings > Display > HDR Output** sets the mode, **Paper White** and **Peak Brightness**. Each row has a
  tooltip. Below the mode the page says whether the editor's display offers it now. The project manifest stores
  the setting as an `HDR_OUTPUT` line, written only when it is not the default.
- **Scripts** can change it at run time, for a settings menu or a brightness calibration screen:
  - `GraphicsSettings.HdrOutput`, `IsHdrOutputSupported(mode)` and `TrySetHdrOutput(mode)`, with an
    `HdrOutputMode` of `Off`, `Hdr10` or `ScRgb`;
  - `HdrPaperWhiteNits`, `HdrPeakNits` and `TrySetHdrBrightness(paperWhite, peak)`.
- **For testing**, `PLUTO_HDR=hdr10|scrgb|off` overrides the project when the runtime starts.

The editor always presents in SDR: it draws its own interface into the swapchain in 8 bits.

## When the display cannot show it

HDR needs a display, driver and OS that offer the mode. On Windows, **Use HDR** must be on in Display settings.
Where the mode is not offered, the game presents in SDR and logs one line saying why. `GraphicsSettings.HdrOutput`
then reads `Off`, and `TrySetHdrOutput` returns false.

| Mode | Surface format | Encoding |
| --- | --- | --- |
| HDR10 | A2B10G10R10 (or A2R10G10B10, RGBA16F) in `HDR10_ST2084` | Rec. 2020 primaries, ST 2084 (PQ) curve |
| scRGB | RGBA16F in `EXTENDED_SRGB_LINEAR` | linear Rec. 709, 1.0 = 80 nits |
| Off | 8-bit UNORM (or sRGB) in `SRGB_NONLINEAR` | display gamma, as before |

## How a frame is made

1. **Tone mapping** gets a headroom, peak / paper white (5 at the default 200 and 1000 nits). Through
   `ColorOperations.slang expandToneMapHeadroom`:
   - the SDR image stays exactly as it was below half of paper white;
   - above that, the curve's shoulder is undone and compressed again toward the headroom.

   Both the Tone Mapping pass and the fused colour pass apply it. Without HDR the headroom is 0 and nothing changes.
2. **The display pass** (`DisplayOutput.slang hdrMain`) writes two targets:
   - the usual 8-bit display target, which the UI and outlines draw over;
   - a 16-bit float twin with the highlights (`BasicRenderer::GetDisplayHdrTexture`).

   This pipeline compiles when the device is idle. Until it is ready, frames render as SDR at paper white, never
   brighter.
3. **The encoder** (`DisplayOutputEncoder`, `DisplayEncode.slang`) runs before present:
   - where the 8-bit target still holds the twin's value, it uses the twin and keeps the highlights;
   - where something drew over it (the UI, outlines), it shows the 8-bit target at paper white.

   It then converts to nits, clamps to the peak and writes PQ Rec. 2020 or scRGB. The loading screen goes through
   the same encoder with no twin, so it shows at paper white.

## Limits

- Effects after tone mapping that clamp to 1 also clamp highlights. Color grading through a LUT does this.
- Pixels where translucent UI blends over the scene count as UI and show at paper white.
- Debug views show at paper white.
- Editor viewports and the Game view stay SDR.
- Cost: one fullscreen pass at the output resolution, plus the second display target. It is not measured on an HDR
  display: the Vega 8 test machine has none.

Tests: `PlutoGEVulkanHdrOutputTests` (`--hdr-output`) covers:
- surface format choice and SDR fallback for HDR and SDR format lists;
- the encoder's paper white, peak clamp, UI pixels and PQ values;
- tone mapping headroom: unchanged below the knee, spread above it.

`PlutoGEModelAssetTests` covers the manifest round trip.
