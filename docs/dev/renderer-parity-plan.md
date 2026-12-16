# Renderer parity programme (2026-12-16)

Branch `renderer-parity`, one commit per step. The gaps come from a review that compared PlutoGE's renderer with
UE5, Unity HDRP, Frostbite, Flax and Godot 4 (2026-12-16). The target GPU is still the Vega 8 iGPU.

The user asked for editor UX to come first. Editor-facing features therefore come before internal performance work, and
each step has to meet the editor rules below before it counts as done.

## Editor rules (every step)

- **Inspector first.** A new property has a readable label, a tooltip that names its unit and cost, and a default
  that looks right without tuning. Advanced properties sit under the component's existing advanced fold-out.
- **No silent limits.** When a budget drops work (lights past the cap, shadows past the atlas, decals past the
  list), the inspector and the viewport stats say so and name what was dropped.
- **Quality settings own cost.** Each new cost gets a row in `GraphicsQualitySettings.h` that can only lower what is
  authored. The Project Settings quality page lists it.
- **Old scenes load unchanged.** Properties are appended and default to the previous behaviour when they are absent
  from the file. A removed feature migrates on load and logs one line.

## Steps

| # | Step | Group | State |
| --- | --- | --- | --- |
| 1 | Local light cap lifted to 256 (storage-buffer lights, clustered index words) + "lights dropped" warnings | Lights | Done |
| 2 | Light channels and light cookies (spot/rect) | Lights | Planned |
| 3 | Shared local-light shadow atlas (more shadowed spots/points, non-VSM spots) | Lights | Planned |
| 4 | Decals before lighting (albedo/normal/roughness/metallic/emissive channels, batched) | Materials | Planned |
| 5 | Anisotropic GGX; shader-graph AO / clear coat / anisotropy outputs | Materials | Planned |
| 6 | Histogram auto exposure (percentile clip, centre weighting) | Post | Planned |
| 7 | Hillaire LUT sky (transmittance, multi-scatter, sky-view, aerial perspective) | Sky | Planned |
| 8 | HDR10 / scRGB display output | Output | Planned |
| 9 | RG16F motion vectors | Bandwidth | Planned |
| 10 | Back-face culled shadow casters for closed meshes (auto-detected at import) | Bandwidth | Planned |
| 11 | Quantised vertex format + position-only stream | Bandwidth | Planned |
| 12 | Fused post passes (exposure apply, bloom composite, CA, vignette/grain, sharpen) | Bandwidth | Planned |
| 13 | Compute TAA with LDS tile + Low tier; Low renders at 0.75 scale with TAA upsampling | Temporal | Planned |
| 14 | Merged SSAO/SSGI visibility-bitmask pass (AO, bent normals, short-range bounce) | GI | Planned |
| 15 | Indirect-count draws with compacted commands | Geometry | Planned |
| 16 | Compute cluster culling (import-time clusters, two-phase HiZ, shadows) | Geometry | Planned |
| 17 | Retire standalone VCT GI (voxel scene stays as DDGI's ray source) | GI | Planned |
| 18 | Surface cache steps 3-6 (shadowed hit lighting, software reflection trace) | GI | Planned |

Each step's section below records what changed, what was measured and what remains unproven.

## Step 1: 256 local lights

Before: 32 local lights per view (16 points, 16 spots, rectangles in what was left), packed into the frame constant
buffer. Lights past the cap went dark with no message.

- **Records.** Surfaces read lights from a storage buffer of up to `PLUTO_MAX_LOCAL_LIGHTS` (256) 128-byte records
  (`LocalLightRecords.slang`, owned by `LightClusterGrid`, storage slot 40, set 0 binding 51). Cluster masks grow to
  8 words. The records upload from a scene-graph pass on the frame's own context, ahead of the geometry chains.
- **Frame subset.** Fog, glass fog and particles loop over lights without clusters, so they keep 32 lights in the frame
  parameters: the brightest at the camera, lights whose range holds the camera first (`SelectFrameLocalLights`).
- **Light visibility.** Each record carries its contact/traced shadow slot, so the per-id table now holds only the
  directional light and the first 32 ids.
- **Budget across types.** `LocalLightSelector` gives each type the share of its lights among the 256 most important
  (it used to fill points first), and the renderer packs exactly the selected counts
  (`BasicLighting::shadedLocalLights`).
- **Editor.** The viewport status bar shows "N lights over budget" in amber, with a tooltip on what to do; the profiler
  report lists shaded and dropped lights.

Tests: `PlutoGEVulkanRhiTests` gains a 200-light check (clustered equals unculled; removing light 199 darkens its patch;
270 lights report 14 dropped). `PlutoGELightVisibilityTests` covers the cross-type budget, packing counts and the frame
subset. Glass SPIR-V was already over its size budget at dbb90e91 (1,029,992 of 921,600 bytes); this step adds 1 KB and
the budget was raised with a dated note.

Not measured: shading cost with hundreds of lights on the Vega 8 (clusters cull per tile, but a dense cluster now walks
up to 256 bits). Shadowed local lights are unchanged (4 point cubes, 4 VSM spots) until step 3.
