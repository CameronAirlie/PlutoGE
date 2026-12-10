# Screen-space global illumination (SSGI)

**Screen Space Global Illumination** adds diffuse light bounced from what is on screen: coloured walls tint the floor
beside them, emissive panels light their surroundings, and corners pick up the colour of nearby surfaces. It relights
only the part of the hemisphere its rays find blocked. Rays that miss, or leave the screen, keep the ambient light
already there (sky, reflection captures, baked probes or [DDGI](DDGI.md)), so it layers on any of them. That is
also why it adds nothing under an open sky.

## Using it

Cameras created with default effects already carry a disabled SSGI. Enable it, or add **SSGI** in the camera's
post-processing stack.

| Control | RHI meaning |
| --- | --- |
| Intensity | Strength of the replacement: 1 swaps the occluded share of ambient light for the gathered bounce light |
| Ray Distance | World distance a ray marches (default 4) |
| Thickness | Depth below a surface still counted as a hit, in world units |
| Samples | Rays per pixel, 1 to 4 (default 2) |
| Steps | Depth samples per ray (default 16) |
| Blur Radius | Edge-aware denoise passes, 0 to 3 (default 2) |
| Temporal Blend | Sets the longest history: up to 1 / (1 - blend) frames are averaged (default 0.97: about 33 frames; at most 0.98) |
| History Depth / Normal Threshold | Disocclusion tests for reusing history |
| Half Resolution | Trace at half resolution in each axis (default) |
| Indirect Only | Shows the diffuse indirect light instead of the scene |

## How it works

`ScreenSpaceGlobalIllumination` runs at the surface guide's resolution (`SSGI.slang`):

1. **Trace** (compute). Each pixel sends cosine-weighted rays and marches them against the depth buffer with SSR's
   quadratic stepping and three refinement steps. Directions are stratified over 4 x 4 pixel tiles: each frame the
   tile's 16 pixels take the 16 cells of a grid over the hemisphere, and every 2 x 2 block covers all four quadrants.
   The assignment moves on each frame, so a pixel visits every cell in 16 frames. A hit must lie within **Thickness**
   of the surface and face the ray; it gathers the lit scene colour, faded towards the screen edges. A ray's radiance
   is capped at 12 times the mean scene luminance, metered over a 16 x 16 grid of the frame. The output is the mean
   gathered radiance over all rays and the fraction of rays that hit.
2. **Denoise.** One edge-aware 3 x 3 a-trous pass before accumulation, so the temporal stage sees signal rather than
   single-ray noise. Further passes at strides 2 and 4 follow it.
3. **Temporal.** History is reprojected along surface motion and rejected where the previous guide disagrees in depth
   or normal. Each texel keeps how many frames its history holds and blends by 1 / that length, up to the
   **Temporal Blend** limit, so revealed surfaces converge in a few frames. History is not clamped to this frame's
   neighbourhood colour. Instead it loses length (so it adapts within a few frames) when:
   - its luminance is further from a per-texel *fast history* (about 4 frames) than that history's own temporal noise
     explains (a light changed), or
   - its hit fraction is outside the range of this frame's 5 x 5 neighbourhood (an occluder arrived or left). The hit
     fraction is also clamped to that range, with the gathered light scaled to match.
4. **Composite** (full resolution). A guided bilateral upsample, then

   `indirect' = indirect + intensity * (response * gathered - hitFraction * indirect)`

   where `indirect` is the diffuse ambient term the pixel currently holds (the geometry pass's, or DDGI's) and
   `response` is the surface's diffuse response. Scene colour moves by the same amount, and the new indirect term is
   what SSAO later attenuates. Unlit and glass pixels are untouched.

### Noise

With one or two rays per pixel, a small bright source (a sunlit patch seen from a shaded ceiling, an emissive lamp)
is found by only a few rays each frame. Three measures keep that from showing as blobs that shimmer while the camera
is still, as production SSGI and Lumen's screen probes also do:

- **Stratified rays.** Random per-pixel directions clump, so the filters smear each lucky hit into a blob. Every
  tile now covers the whole hemisphere each frame.
- **Long history, no colour clamp.** At 1 to 2 rays a neighbourhood often has no ray that found the source. A TAA-style
  clamp to it dragged converged light down each frame until a lucky ray pushed it back up. Change is detected the way
  NVIDIA's ReBLUR does it (a fast history and its variance), plus the hit fraction, which is not sparse: stratified
  rays sample every tile's whole hemisphere each frame. The fast history must be per texel. Compared with a
  neighbourhood mean it reads texture and lighting gradients as change, and resets history everywhere.
- **Ray radiance limit.** One ray in hundreds that reaches a tiny, very bright source carries more light than
  averaging can hide. The cap is relative to the frame's mean brightness, not to absolute units, so sunlit surfaces
  keep their full bounce. The mean is arithmetic: black pixels drag a geometric mean (what auto exposure meters) to
  nothing, which would remove all bounce light in a dark room lit by one emitter.

Measured on SSS Sponza (shot camera at (-11, 1.8, 0), 960 x 600, 12 still frames after 96): mean frame-to-frame
deviation fell from 1.51 to 0.39 (/255) at the 0.97 default (0.59 at the old 0.88), and pixels varying by more than
4/255 fell from 8.5% to 0.7%, with the same mean brightness. GPU cost at 1080p on a Vega 8 was unchanged (4.7 ms
before, 4.6 ms after the first round of changes, 2 rays at half resolution).

## Cost and limitations

The [profiler](PROFILER.md) shows **RHI SSGI / Trace**, **Denoise** and **Composite**. See
[the DDGI measurements](DDGI.md#measurements) for timings beside DDGI's.

Only what is on screen can bounce light, so light from off-screen or hidden surfaces is missing, and it appears or
disappears as those surfaces enter or leave the view. DDGI covers that; SSGI adds the contact-scale detail probes are
too coarse for.

## Validation

`PlutoGEVulkanSsgiTests` and `PlutoGEOpenGLSsgiTests` check bounce light from an emitter onto the floor beside it, an
unchanged image when every ray misses (open ground under uniform ambient light), and both debug views.
`PlutoGEVulkanSsaoTests`/`PlutoGEOpenGLSsaoTests` check that SSAO attenuates SSGI's light but not direct light or
emission.
