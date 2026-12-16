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
| 2 | Light channels and spot light cookies | Lights | Done |
| 3 | Shared local-light shadow atlas (more shadowed spots/points, non-VSM spots) | Lights | Done |
| 4 | Decals before lighting (albedo/normal/roughness/metallic/emissive channels, batched) | Materials | Done (emissive deferred) |
| 5 | Anisotropic GGX; shader-graph AO / clear coat / anisotropy outputs | Materials | Done (no anisotropy texture/glTF import) |
| 6 | Histogram auto exposure (percentile clip, centre weighting) | Post | Done |
| 7 | Hillaire LUT sky (transmittance, multi-scatter, sky-view, aerial perspective) | Sky | Done (bakes, DDGI, ocean stay analytic) |
| 8 | HDR10 / scRGB display output | Output | Done |
| 9 | RG16F motion vectors | Bandwidth | Done |
| 10 | Back-face culled shadow casters for closed meshes (auto-detected at import) | Bandwidth | Done (cascades; VSM, local lights, skinned stay unculled) |
| 11 | Quantised vertex format + position-only stream | Bandwidth | Partly done (position stream for batched cascade casters; quantised vertices deferred) |
| 12 | Fused post passes (exposure apply, bloom composite, CA, vignette/grain, sharpen) | Bandwidth | Done (bloom composite, exposure apply; CA, FXAA and sharpen stay separate) |
| 13 | Compute TAA with LDS tile + Low tier; Low renders at 0.75 scale with TAA upsampling | Temporal | Done |
| 14 | Merged SSAO/SSGI visibility-bitmask pass (AO, bent normals, short-range bounce) | GI | Partly done (bitmask AO with Thickness; merged SSGI bounce and bent normals deferred) |
| 15 | Indirect-count draws with compacted commands | Geometry | Done (GPU-driven opaque; shadows, grass and instance culling keep their own paths) |
| 16 | Compute cluster culling (import-time clusters, two-phase HiZ, shadows) | Geometry | Partly done (colour-pass clusters against the prepass hierarchy; prepass, cascades and meshlet import deferred) |
| 17 | Retire standalone VCT GI (voxel scene stays as DDGI's ray source) | GI | Done (saved stacks load DDGI; VCT GI's world cache, cones and probe cache removed) |
| 18 | Surface cache steps 3-6 (shadowed hit lighting, software reflection trace) | GI | Done (reflection trace; hardware hits use the cache, not run on RT hardware; lamp-behind-a-wall image test still to do) |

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

## Step 2: light channels and spot cookies

Before: every local light lit every surface, and a light's colour was uniform across its cone.

- **Channels** (`docs/LIGHT_CHANNELS.md`). Lights and meshes carry an 8-bit Light Channels mask (default channel 1).
  The record's `extra.y` holds the light's mask; the draw's sits in the spare `BasicSurfaceParameters.textures.z` lane,
  so bound and bindless materials read it alike. Draws off the default shade forward: they are excluded from the
  deferred local-light pass and the GPU-driven bindless path, and the mask is part of the batching key. The sun, sky,
  baked light, fog and particles ignore channels.
- **Cookies** (`docs/LIGHT_COOKIES.md`). A spot light's Cookie texture is drawn into one of 8 sRGB layers of a
  256 x 2048 atlas (`LightCookieAtlas`, `LightCookieCopy.slang`) when it first takes a layer, from the "Local light
  records" scene-graph pass. The record holds the layer (`extra.z`) and the image's right axis (`shape.yzw`);
  `localLightCookie` projects it over the outer cone. Texture slot 48 / binding 52; `MaxResourceSlots` went from 48 to
  64 to make room.
- **Editor.** The Light inspector shows Cookie as a texture asset picker and Light Channels as eight toggle buttons, with
  tooltips; the Mesh inspector has the same Light Channels row. The viewport warns "N cookies over budget" when more
  than 8 distinct cookies light a frame.
- **Rect light cookies** were left out: a rectangle's LTC integral has no single direction to look the image up by.

Tests: `PlutoGEVulkanRhiTests` gains a cookie and channel check. A spot through a half-black cookie leaves the black
side unlit (0 of 122 pixels) and the white side as bright as without it (96 of 102). A channel-2 floor stays unlit by a
channel-1 spot and is lit once the spot also reaches channel 2.

Not verified by hand: the editor rows, and cookies in a real scene on the Vega 8 (the atlas redraws only when a cookie
takes a new layer, so its steady cost is one texture sample per cookied spot per pixel).

## Step 3: shared local light shadow atlas

Before: at most 4 shadowed point lights, in fixed rows of the point atlas, and 4 shadowed spots, the ones with virtual
shadow maps. Any further caster, and every spot when virtual shadows were unavailable, had no shadow at all, and
nothing said so.

- **One atlas, tiles** (`docs/LOCAL_LIGHT_SHADOWS.md`). The point atlas (6 x 4 faces, same memory) is now a grid of
  half-face cells. `PlanLocalShadowTiles` places point cubes (six faces in a row) and spot faces, most important at full
  size; when lights compete the least important go to half size, then without. Up to 16 points and 16 atlas spots.
- **Spots past the virtual shadow maps' four** take one atlas face: a perspective over the outer cone, 3 x 3 PCF with
  a texel-scaled normal offset (`evaluateSpotAtlasShadow`). Fog samples it too.
- **Analytic cube depth.** The shaders compute a face's projected depth from the light's range, so the 24 cube matrices
  (1.5 KB) left the frame constants. The fog prefix shrank with them.
- **Editor and quality.** A "Shadowed local lights" quality row (4 / 8 / 16 / 32). The viewport shows
  "N shadows over budget" when casters go without; the profiler report lists atlas and dropped counts.

Tests: `PlutoGELightVisibilityTests` covers the layout: no overlaps, 4 full cubes as before, 8 as 2 full + 6 half, 20
keeping 16 and counting 4, and the tile code. `PlutoGEVulkanRhiTests` covers:
- a fifth shadowed spot shadows from the atlas, with no acne on six tilted self-casting receivers;
- an off-centre caster's atlas shadow matches the same spot's virtual shadow map exactly (0 of 2,819 shadowed pixels
  differ);
- eight shadowed points include a half-size cube that still shadows;
- a light past the quality limit goes unshadowed and is counted.

Not measured: the cost of many atlas lights on the Vega 8. Each face redraws its casters when invalidated, so eight
moving shadowed point lights cost far more than four did.

## Step 4: decals before lighting

Before: decals were composited over the lit image after the frame shaded. They changed colour only, so lights,
shadows and reflections never saw them: a red decal under a white spot light came out as flat red paint, unlit, and
normal maps on decal materials did nothing.

- **Decal buffer** (`DecalBufferConfig.h`, `docs/decals.md`). After the depth prepass, each decal draws into three
  render-size targets (albedo, normal, roughness/metallic), premultiplied by coverage. Every opaque lit shader blends
  them in before wetness and lighting. The old composite remains as the fallback for frames without a depth prepass.
- **Channels.** Affects Albedo (on), Affects Normal (on; it needs the material's normal texture, otherwise nothing
  changes), Normal Strength, and Affects Roughness/Metallic (off), saved only when changed.
- **Receive Decals** per mesh (`MeshComponent`, `BasicDraw::receivesDecals`), part of the batching key.
- **Editor.** Decal inspector rows with tooltips; a note when Affects Normal is on and the material has no normal
  texture; a Receive Decals checkbox beside Cast Shadows.

Tests: `PlutoGEVulkanDecalTests`, under a local light:
- a red decal is lit red with no green leaking in;
- Receive Decals off leaves the surface unchanged;
- a roughness/metallic-only decal darkens the diffuse without changing the colour;
- a sideways normal map darkens the surface (62 to 13), and Normal Strength 0 restores it;
- the existing projector, fade, mask and jitter checks pass on the new path.

`PlutoGEComponentRegistryTests` checks that default decals write no new keys and that the options round-trip. The
BasicLit Standard, Bindless, Grass and Impostor variants grew 2 KB (budgets raised).

Not done: emissive decals (the buffer has no free channel; it needs a fourth target or packing). Not measured: the cost
on the Vega 8 of many large overlapping decals (each is a scissored fullscreen draw).

## Step 5: anisotropy and shader-graph layer outputs

Before: highlights were always round, so brushed and spun metal could not be authored. Shader graphs could not drive
ambient occlusion or clear coat, because the graph's output registers were full.

- **Anisotropic GGX** (`SurfaceBrdf.slang`, `docs/SURFACE_LIGHTING.md` "Anisotropy"), using the KHR model. Analytic
  lights use the anisotropic distribution; environment light uses a bent reflection normal. Material rows
  **Anisotropy > Strength / Rotation** (degrees), with tooltips. The values reuse the free `clearCoatParameters.zw`, so
  the material constants did not grow. Anisotropic materials take the layer pipelines.
- **Graph outputs** Ambient Occlusion, Clear Coat, Clear Coat Roughness and Anisotropy (Float or Vec2), in a new
  `ShaderGraphProgramData::outputs2` (+16 bytes). The interpreter, generated variants (codegen version 2) and the CPU
  evaluator all apply them. The Output node's inspector explains them.
- Materials and inline mesh materials write the new keys only when set.

Tests: `PlutoGEVulkanRhiTests --anisotropy`:
- a round 23 x 23 highlight becomes 82 x 10 along U and 10 x 82 at 90 degrees;
- a rotation without strength changes nothing;
- the graph's Vec2 Anisotropy matches the material exactly;
- the graph's Clear Coat matches the material's coat (609 vs 609);
- graph AO 0.2 darkens ambient (612 to 282);
- the compiler rejects a Vec3 anisotropy, a Vec2 coat and layer outputs on unlit graphs.

Not done: anisotropy textures and glTF `KHR_materials_anisotropy` import. Not measured: the cost of anisotropic
materials on the Vega 8 (one extra branch in the distribution and two tangent normalisations per pixel).

## Step 6: histogram auto exposure

Before: the meter took the geometric mean of 256 points, so a bright strip of sky or a lamp pulled the whole image
dark, and the editor gave no explanation of any exposure setting.

- **Histogram metering** (`docs/AUTO_EXPOSURE.md`): two compute passes build a 128-bin log-luminance histogram from a
  fixed 128 x 72 grid; the one-pixel meter averages between **Ignore Darkest %** and **Ignore Brightest %**, with
  **Centre Weight**. New effects default to it; a full parameter list saved without "Metering" keeps **Average**, so
  old scenes and presets meter as before.
- **Editor.** Tooltips and Target / Adaptation / Low Light / Metering headings for every exposure setting (the first
  effect to use `GetParameterInfo`). The post-process stack now shows settings that an old preset lacks, and edits
  address settings by name.
- The Vulkan test package gained the auto exposure shaders; `RenderScaleChecks` now uses the effect's own defaults.

Tests: `PlutoGEVulkanAutoExposureTests` covers a grey scene with an emissive strip on a fifth of the image:
- the average meter drops the grey from 102 to 36;
- the histogram ignoring the brightest quarter keeps it at 94, as without the strip;
- with no clipping, Centre Weight 1 gives 43 against 32 for weight 0;
- the frame stats count the histogram pass.

Not measured: the histogram passes' cost on the Vega 8 (36,864 taps and one 128-bin walk). Not changed: per-frame
adaptation rates are still frame-rate dependent.

## Step 7: Physically Based atmosphere (Hillaire LUT sky)

Before, the sky was closed-form single scattering:
- sunsets used an authored afterglow;
- the sky ignored camera altitude;
- nothing hazed distant geometry except Height Fog.

- **Atmosphere Model** (`docs/PHYSICAL_SKY_ATMOSPHERE.md`): Analytic or Physically Based. Physically Based draws four
  tables (`AtmosphereLuts.h`):
  - transmittance (256 x 64);
  - multiple scattering (32 x 32);
  - sky view (192 x 108);
  - aerial perspective (32 slices of 32 x 32).

  The first two redraw only when the medium changes. The sky pass (`PhysicalSky.slang atmosphereMain`) and the sky
  lighting atlas read the tables, so surface ambient light, reflections, fog sky light and horizon haze follow them.
  Mirror reflections read the atlas's sharpest level instead of the analytic sky.
- **Aerial Perspective** scale (km of air per km of world, 0 off) hazes opaque surfaces. Its march ignores the
  planet's surface, so geometry below y = 0 still gets haze.
- **Old scenes load unchanged.** A whole saved sky without "Atmosphere Model" loads as Analytic. New skies are
  Physically Based. Single-property loads (timelines, prefab overrides) leave the model alone.
- **Quality.** A "Physically based sky" row (off on Low) draws such skies with the Analytic model.
- **Brightness.** `PLUTO_ATMOSPHERE_LUMINANCE_SCALE` (0.45) matches the analytic zenith, so switching models keeps
  exposure.
- **Editor.** A new Physical Sky inspector section (`SkyInspectors.cpp`) covers Atmosphere Model, Aerial Perspective
  (with its reach), Rayleigh, Mie, Mie Anisotropy, Ozone and Ground Color, each with a tooltip. The model's tooltip
  gives its cost and names the paths that stay analytic.

Tests: `PlutoGEVulkanAtmosphereTests` (`--atmosphere`, 8-bit sums of linear output):
- blue zenith 5/10/22, against the analytic zenith 6/10/19;
- paler horizon 33/53/67;
- sunset horizon 47/14/3;
- zenith at 25 km 0/0/1;
- dark wall 1/1/1, hazing to 2/2/4 at scale 1 and 6/12/23 at scale 10;
- sky-lit panel 18/23/30 at ground level, 2/3/8 at 25 km.

`ComponentRegistryTests` covers the legacy load and the round trip.

Cost on the Vega 8 at 1280 x 720: tables 0.24 ms; sky pass 0.45 ms, against 0.40 ms for the analytic pass. Not done:
the CPU bake mirror, DDGI and ray-traced misses, the ocean and the clouds still evaluate the analytic sky.

## Step 8: HDR10 / scRGB display output

Before, every frame was presented as 8-bit display-gamma SDR, so HDR displays showed it at SDR brightness.

- **Modes** (`docs/HDR_OUTPUT.md`): `rhi::DisplayOutputMode` is Sdr, Hdr10 or ScRgb.
  - The Vulkan swapchain picks the surface format through `SurfaceFormatSelection.h` and enables
    `VK_EXT_swapchain_colorspace`.
  - Where the mode is not offered, it falls back to SDR and logs one line saying why.
- **Tone mapping headroom** (`expandToneMapHeadroom`): peak / paper white. The SDR image is unchanged below half of
  paper white; highlights spread above it. Both the Tone Mapping pass and the fused colour pass apply it.
- **Display pass**: an HDR twin of the display target keeps the highlights. The UI still draws into the 8-bit
  target, so the UI renderers are unchanged.
- **Encoder** (`DisplayOutputEncoder`): runs before present in `RhiRenderService` and for the loading screen.
  - Scene pixels take the twin; pixels the UI drew over show at paper white.
  - It writes PQ Rec. 2020 or scRGB.
- **Editor.** Project Settings > Display has an HDR Output section: mode, Paper White and Peak Brightness. Each row
  has a tooltip, and the page says whether the current display offers the mode. The editor itself stays SDR.
- **Runtime.** The manifest stores an `HDR_OUTPUT` line (only when not the default), and `PLUTO_HDR` overrides it.
  Scripts get `GraphicsSettings.HdrOutput`, `IsHdrOutputSupported`, `TrySetHdrOutput` and `TrySetHdrBrightness`
  through the new bridge `RegisterHdrOutputApi`.
- **Old projects** present in SDR.

Tests: `PlutoGEVulkanHdrOutputTests` (`--hdr-output`):
- surface selection and SDR fallback;
- encoder output: scRGB white 2.5, peak clamp 12.5, UI pixel at paper white, PQ within 0.0004;
- headroom: dim pixels unchanged (86 / 86), highlights above paper white.

`PlutoGEModelAssetTests` covers the manifest round trip.

Not verified: output on a real HDR display (none on the test machine), and the cost of the encoder pass.

## Step 9: RG16F motion vectors

Before, the motion target was RG32F: 8 bytes a pixel, written by every opaque draw and read by TAA, FSR 2/DLSS,
SSAO/SSGI reprojection, VCT history, motion blur and the camera stack.

- **Format.** A new RHI format, `rhi::Format::R16G16Float`, has Vulkan mapping and readback.
  `BasicRenderer::MotionVectorFormat` names it, and every pass that writes or reads the motion target declares it:
  - the G-buffer layouts (`GeometryRendering.cpp`);
  - background motion (`TemporalReconstructionPasses.cpp`);
  - the camera stack's temporal composite.

  The camera stack's own reprojection metadata stays RG32F.
- **Precision.** Motion is in UV units. Half precision's relative error is 2^-11, so at 1920 pixels wide a motion of
  100 pixels is off by under 0.05 pixels.
- **Clamping.** Writes go through `BasicLit.slang clipMotion` / `clampMotion`, which clamp motion to 32 screens. A
  vertex at the camera plane (w clamped to 1e-5) therefore cannot overflow to infinity.
- **Bandwidth.** At 1280 x 720 the target drops from 7.4 MB to 3.7 MB, which halves its write and each reader's
  fetches.
- **Editor.** Nothing to set: the change is internal and has no quality row.

Tests:
- the existing motion suites pass unchanged: TemporalMotion, Fsr2, RenderScale, CameraStack, (GPU) Skinning, SSAO,
  SSGI, DdgiMovingCamera, OrthographicUpscaler and UpscalerSmoke;
- `PlutoGEVulkanTemporalMotionTests` now also requires every motion value to be finite;
- `BasicLitBindless` grew 92 bytes (budget raised).

Not measured: the time saved. Expected below 0.1 ms on the Vega 8, under the benchmark's noise.

## Step 10: closed-mesh shadow casters

Before, every shadow caster drew both sides, because the RHI knew nothing about winding or closure.

- **Detection** (`ShadowGeometry.h IsClosedSurface`): it runs automatically when a mesh is first prepared for upload,
  on the upload worker. Each submesh counts as closed when all of its LOD ranges pass:
  - welded by position, so split hard-edge vertices count as one;
  - every edge is used exactly once in each direction.

  Open, non-manifold, inside-out and doubled faces fail. Ranges over 3M indices are skipped. Nothing is authored
  and nothing new is saved: meshes are judged when they load.
- **Culling** (`ShadowCasterCullMode`): a closed, one-sided, opaque, undeformed caster draws only its faces toward
  the light. Its shadow depth is unchanged, because faces turned away never hold the nearest depth.
  - Mirrored transforms cull the other side; mixed mirroring in one instanced draw culls nothing.
  - A light matrix without the right-handed z flip swaps the side (`OrientShadowCull`).
  - Casters whose bounding sphere crosses the cascade's near plane draw every face
    (`ShadowCasterClearOfNearPlane`). Otherwise the near plane would clip their front faces and leave holes.
- **RHI.** Pipelines can opt into a dynamic cull mode (`GraphicsPipelineDescriptor::dynamicCullMode`,
  `ICommandContext::SetCullMode`, Vulkan 1.3 `vkCmdSetCullMode`). The directional shadow pipelines use it, so there
  are no new pipeline variants. Opaque shadow batches key on the cull mode.
- **Editor.** The Profiler's RHI section shows "Closed-mesh casters: N draws drew only faces toward the sun", with a
  tooltip naming what stays unculled. The text profile report has the same line. There is nothing to set, and since
  shadows look the same there is no quality row.
- **Not culled yet:**
  - virtual shadow maps (GPU-built indirect chunks would need splitting by cull mode);
  - point and spot shadow faces (they keep the pipelines' default);
  - VCT injection shadows;
  - skinned meshes.

Tests: `PlutoGEVulkanShadowFaceCullingTests` (`--shadow-face-culling`):
- detection of a split-vertex cube, and rejection of an open box, an inverted face, a doubled face and a quad;
- cascade depth with culling bit-identical to unculled (0 texels differ, depth difference 0), per draw and batched,
  for plain, rotated, mirrored and instanced casters;
- a caster crossing the near plane stays unculled;
- a negative control (an inside-out cube claimed closed) moves the depth by 0.025.

The shadow, VSM, skinning, foliage and DDGI suites pass.

Not measured: the saving. It is about half the rasterised caster triangles in cascades with closed props.

## Step 11: position-only stream

Before, every depth-only draw fetched the whole 72-byte `BasicVertex`, even though it read only the position.

- **Stream** (`GeometryArena`, `positionStream`): each arena page also holds a packed float3 copy of every vertex's
  position, at the same vertex index. That is 12 bytes a vertex, about 17% more geometry memory. It is written with
  the vertices when a mesh is allocated. `BasicMesh::PositionBuffer()` exposes it.
- **Use.** Batched opaque cascade casters (`m_opaqueShadowPositionPipeline`) bind the position stream, with
  attribute 0 at stride 12, instead of the full vertices. That is a sixth of the vertex fetch.
- **Staleness.** `UpdateMeshVertices` rewrites only the full vertices, so it drops the mesh's position stream. A
  CPU-deformed mesh then reads full vertices again.
- **Full vertices stay** for:
  - GPU-skinned meshes and meshes created with the arena off (they never get a stream);
  - per-draw and masked casters (masked ones need UVs);
  - virtual shadow pages (they read UVs for masked casters);
  - the occlusion fallback depth pass.
- **Toggle.** `BasicRenderer::SetPositionStreamEnabled` is on by default; switching it off is for comparisons.
- **Editor.** The Profiler's RHI section shows "Position-only casters: N draws read 12 bytes a vertex", with a
  tooltip naming what still reads full vertices. The text profile report has the same line. Shadows look the same, so
  there is no quality row.
- **Deferred: quantised vertices** (oct-encoded normals and tangents, half UVs, packed previous positions). The
  72-byte layout is shared by:
  - every lit, shadow, VSM and voxel pipeline's vertex input;
  - GPU skinning, which writes `BasicVertex` from compute;
  - the GPU-driven opaque buckets and CPU-deformed uploads.

  Changing it means one coordinated format change across all of them and their shaders, plus a re-baseline of every
  image test. The position stream takes the depth-pass share of the saving without that risk. The lit pass still
  fetches 72 bytes.

Tests: `PlutoGEVulkanShadowPositionStreamTests` (`--shadow-position-stream`):
- a cascade drawn from the position stream is bit-identical to one drawn from full vertices (2 position-only batches,
  5782 caster texels);
- a disabled stream draws nothing from it;
- a mesh with rewritten vertices drops its stream, and its moved shadow matches the full-vertex cascade.

The shadow, VSM, geometry arena, skinning, foliage, terrain, occlusion and DDGI suites pass (24 suites).

Not measured: the saving.

## Step 12: fused post passes

Before:
- tone mapping, gamma and grading already ran as one pass (`FusedColor.slang`);
- vignette and grain are part of grading's operation;
- the Bloom composite and the Auto Exposure application were full-screen passes of their own, each reading and
  writing the whole RGBA16F image.

**Folding.** When Bloom and/or Auto Exposure sit directly ahead of tone and color effects, they fold into the fused
pass:
- bloom's downsample and upsample chain runs as usual, but stops before its composite (`RenderBloom(composite =
  false)` returns the glow);
- the exposure meter runs as usual, but skips its application (`RenderAutoExposure` with `meteredExposure` returns
  the 1x1 exposure);
- the fused pass adds the glow, multiplies by the exposure, then runs the operations. Its `prefix` block carries the
  bloom intensity and the bloom and exposure flags; the glow and exposure are bound at slots 2 and 3.

**Exposure metering of the glow.** With bloom folded, the meter would see the scene before bloom, which changed the
exposure (up to 83 levels in the check). So the meter (`AutoExposure.slang` binding 8) and the histogram build
(`AutoExposureHistogram.slang` binding 3) add the glow they are given (lane 6: x intensity, y present). They then
measure what the separate composite would have produced.

**Stays separate:**
- chromatic aberration, FXAA and upscaler sharpening: they sample neighbours, so folding them would run the whole
  color chain at each tap;
- any effect between Bloom, Auto Exposure and the tone and color effects keeps the passes separate.

**Toggle.** `BasicRenderer::SetPostPassFusionEnabled` is on by default; switching it off is for comparisons.

**Editor and docs:**
- the Profiler's RHI section shows "Fused post passes: N folded into tone and color", with a tooltip giving the
  order that folds;
- the text profile report has the same line;
- `docs/guide/presentation.md` tells authors which order folds.

The image is the same, so there is no quality row.

Tests: `PlutoGEVulkanPostPassFusionTests` (`--post-pass-fusion`). The test shader package loads `FusedColor` only for
this check; the other checks keep separate passes.
- Bloom with tone mapping, and exposure with tone and grading: 1 pass folded each, identical images.
- Bloom, exposure, tone and grading: 2 passes folded, worst channel difference 1, mean 0.03. That is half-float
  intermediates no longer written.
- The same order with histogram metering: worst difference 1, mean 0.03.
- Chromatic aberration in between: nothing folded.
- Control: without bloom and exposure, the mean moves 45 levels.

The auto exposure, bloom, HDR output, post-process, render optimization, upscaler, loading screen and native UI
suites pass. `PlutoGECameraStackTests` was not run, because antivirus locked its exe (LNK1104).

Not measured: the saving. At 1080p each folded pass reads and writes a 16.6 MB RGBA16F image, so both together
save about 66 MB of traffic a frame.

## Step 13: compute TAA and native TAA upsampling

**Compute resolve** (`TAA.slang computeMain`, `m_taaComputePipeline`):
- The resolve is now one function, `resolveTemporal`, generic over where the 3x3 neighbourhood comes from
  (`ITaaNeighbourhood`). The fragment entry samples the textures, as before. The compute entry's 8x8 groups load a
  10x10 tile of colour, depth and decoded normal into shared memory once, instead of each pixel fetching 27 texels.
- The TAA history targets are now storage images too, written by the compute pass and followed by a compute image
  barrier.
- `BasicRenderer::SetComputeTaaEnabled` is on by default. Upsampling uses the fragment resolve, because the tile maps
  texels 1:1.

**Native TAA upsampling.** Without an SDK upscaler, a render smaller than the output now resolves into
output-sized history:
- TAA histories are sized to the output whenever no SDK upscaler is active;
- the TAA draw covers the output;
- lane 3.zw carries the output texel size;
- later passes run at the output size, as after an SDK upscale.

Each output pixel weights the nearest 3x3 render samples by their jittered distance to its centre. It leans on
history by how far the closest sample fell, and widens the history clip (variance gamma 2 instead of 1.25), because
its neighbourhood is bilinear between render samples. Dynamic resolution without an SDK upscaler upsamples this way
too, instead of stretching.

**Render Scale quality row** (`renderScale`, Post-processing):
- views with native TAA render at this share of the output: Low 75%, the other tiers 100%, range 50–100%;
- views without TAA, linear-output (camera stack) views and views using DLSS or FSR2 render at full resolution, as
  the row's tooltip says;
- `GraphicsQuality::RenderScale()` is applied in `RhiSceneRenderer` when it sizes the render;
- the C# `GraphicsQuality.RenderScale` property mirrors it, and ScriptCore was rebuilt with the hosts;
- `docs/GraphicsPresets.md` lists the row.

**Editor.** The Profiler's RHI section shows "TAA: upsampling W x H to W x H" or "TAA: compute resolve at W x H",
with a tooltip pointing to the Quality Settings panel. The text profile report has a TAA line.

Tests: `PlutoGEVulkanComputeTaaTests` (`--compute-taa`), at 125x93 (not a multiple of the group), over moving
geometry and a moving camera:
- after one history step, compute and fragment resolves are bit-identical;
- after 24 frames, 1 of 11625 pixels differs by more than 2 levels (a saturated emissive edge where sub-ulp sampling
  differences tip a rejection threshold), mean 0.003;
- upsampling 96x72 to 128x96 over 32 still, jittered frames: the mean error against TAA at 128x96 falls from 13.6
  (the first frame, a stretched render) to 9.5.

The temporal, upscaler, render scale, camera-stack render texture, graphics quality (native and managed) and shader
size budget suites pass.

Not measured:
- the compute resolve's saving;
- ghosting while upsampling moving content (the wider clip may hold history longer).

Upsampled TAA is a simple TAAU, not FSR2-grade reconstruction: no reactive mask and no lock of thin features.

## Step 14: visibility bitmask ambient occlusion

Before, the GTAO horizon search kept one maximum horizon per slice side, which treats every occluder as infinitely
thick. A thin post darkened the wall behind it as a solid block would.

**Bitmask** (`SSAOHorizonSampling.slang`, pass lane 3.w). With a thickness above zero, each slice keeps a 32-sector
mask over the half circle about the projected normal. Each sample marks the sectors between its front surface and the
point Thickness behind it along the view ray. A slice's visibility is the share of sectors left clear, with uniform
weights across the half circle (not cosine weighted). Thickness 0 runs the previous horizon search unchanged. The
sample pattern and budget are shared, so the cost is the same.

**Setting.** SSAO and LSAO have a **Thickness** parameter, with a tooltip:
- SSAO defaults to 0.5 m and LSAO to 1.5 m;
- a full parameter list saved without it loads with 0, the previous look (the step 6 legacy pattern);
- the adapter carries it in effect lane 3.z.

There is no quality row, because it costs nothing.

**Deferred.** The plan's merged SSAO/SSGI pass, with bent normals and short-range bounce from the same bitmask:
- SSGI keeps its own march (`SSGI.slang`);
- merging needs the bitmask pass to sample lit colour and write irradiance and a bent normal;
- SSGI's denoise and history would then take those outputs.

That is a rework of both effects' pipelines and their tests, left for a follow-up.

Tests: `PlutoGEVulkanSsaoTests` (`--ssao-only`) adds `CheckSsaoThickness`. A 6 cm post stands 40 cm in front of a wall
and floor corner:

| Thickness | Wall beside the post | Corner crease |
| --- | --- | --- |
| 0 (horizon search) | 0.923 | 0.797 |
| 50 m | 0.908 | 0.820 |
| 0.05 m | 0.977 | 0.911 |

`PlutoGERhiPostProcessAdapterTests` checks the defaults (0.5, LSAO 1.5), the legacy load (0), the round trip and the
clamp. The existing SSAO estimator, motion and resolution checks pass. So do SSGI, post-process, render optimization and
shader size budgets. `PlutoGEVulkanDdgiTests` fails with its known pre-existing "leaked light into a sealed room".

## Step 15: indirect-count draws with compacted commands

Before, GPU occlusion culling set a culled GPU-driven command's instance count to zero. The command stayed in its
multi-draw, so the GPU's command processor still fetched and skipped it.

**Compaction** (`GpuDrivenVisibility.slang`, `GpuDrivenOpaque`). The visibility pass already wrote each command's
instance count. With compaction on, it also appends each visible command to its bucket's range of a second buffer. The
slot comes from an atomic per-bucket counter, cleared by a buffer update each frame. Each bucket then draws with
`DrawIndexedIndirectCount`: the commands from the compacted range, the count from the GPU.

Order within a bucket is no longer the draw order. Opaque depth-tested draws give the same image in any order.

**RHI.** `ICommandContext::SupportsIndirectCount` and `DrawIndexedIndirectCount`. Vulkan enables `drawIndirectCount`
(core 1.2) with multi-draw indirect. The deferred command list forwards both.

**When it runs.** Only with GPU occlusion culling (Occlusion culling: Cull), since without it nothing is culled. A
bucket larger than `MaxIndexedIndirectBatchSize` keeps the uncompacted path. A device without the feature keeps it too.

**Editor.**
- The Profiler shows "GPU-driven opaque: N draws in M calls; V of C commands visible after compaction (delayed)", or
  "not compacted", with a tooltip saying when compaction applies.
- The profiler report has the same line.
- `BasicRenderer::SetIndirectCountCompactionEnabled` turns it off for comparisons.

There is no quality row, because it does not change the image and removes work.

**Not covered.**
- Shadow submissions, detail grass and GPU instance culling have their own indirect paths and keep them.
- Cluster culling (step 16) is the larger geometry change.

**Not measured:** the saving. The test scene has 50 draws. The cost of a zero-instance command is a few hundred
nanoseconds of command-processor time, so the saving only shows in scenes with thousands of culled draws.

Tests: `CheckGpuDrivenOpaque` (`PlutoGEVulkanRhiTests --gpu-driven`) renders the occlusion scene with compaction off
and on. The images are byte-identical, and all three multi-draws use count buffers. The read-back count is 34 of 50
commands visible, and the 16 occlusion rejected make up the total. The existing bound-path comparisons, which now run
compacted under occlusion, still match.

## Step 16: compute cluster culling

Before, GPU occlusion culling tested whole draws. A large mesh with one visible corner shaded every vertex.

**Draw clusters** (`ShadowGeometry.h`, `BasicMesh::GetDrawClusters`). Meshes of more than 256 triangles get clusters
when they are created: ranges of 256 triangles (`DrawClusterTriangleCount`) with object-space boxes.
- Shadow clusters (1024 triangles) are runs of four draw clusters. When the caller supplies none, they are merged
  from the draw clusters' corners. The result is bit-identical, and the indices are read once (`GeometryClusterBox`).
- Skinned meshes have none. A vertex rewrite clears them, so deforming meshes draw whole.

**Culling** (`GpuDrivenOpaque`, `GpuDrivenVisibility.slang`). With occlusion culling on Cull, a GPU-driven draw over
several clusters becomes one command per cluster, clipped to the draw's index range. The visibility pass:
1. reads the draw's occlusion result;
2. transforms the cluster box by the instance's model (from the bindless instance records);
3. rejects the box when all eight corners lie beyond one side plane, or when its nearest depth lies behind the
   farthest depth of this frame's hierarchy over its rectangle (the same test as `InstanceCulling.slang`);
4. compacts the survivors (step 15).

Boxes crossing the near plane or not finite stay visible.

**Two phases.** The hierarchy is this frame's: OcclusionCulling builds it from the depth prepass before the colour
pass. The prepass is the first phase and the cluster test the second, so nothing seen this frame is missed. Without
a prepass it is the simplified occluder depth, which is just as conservative.

**Editor.**
- The Profiler adds "Cluster culling: N draws split into C commands, tested against this frame's depth", with a
  tooltip naming what draws whole.
- The report line counts commands and split draws.
- `BasicRenderer::SetClusterCullingEnabled` turns it off for comparisons.

There is no quality row, because the image does not change.

**Deferred.**
- *Import-time meshlets.* Clusters are fixed index ranges of the imported order. MeshImporter's
  `meshopt_optimizeVertexCache` and `meshopt_optimizeOverdraw` keep that order spatially local, but no meshlet
  builder runs. Reordering at import would change every cooked mesh, which is a content migration.
- *Culling the prepass.* The prepass still draws whole meshes through the bound path. Culling it would need bindless
  depth-only pipelines with a previous-frame first phase (as GpuInstanceCulling does for instances).
- *Shadows.* Virtual shadow maps already cull 1024-triangle shadow clusters (`virtualShadowClusterCulling`). Cascades
  do not; their batched casters (steps 10-11) would need a per-cascade cluster pass.
- *Cone culling.* Back-facing clusters are not rejected.

**Not measured:** the saving on a real scene. More commands cost the GPU, and hidden vertex work is saved. On the Vega
8 that balance needs a scene with large, partly hidden meshes.

Tests: `CheckGpuClusterCulling` (`PlutoGEVulkanRhiTests --gpu-driven`). The scene is a wall of 24 column clusters,
its ends outside the view and its middle behind a box. The image is byte-identical across:
- the bound path;
- whole GPU-driven draws;
- clusters with compaction;
- clusters without compaction.

25 commands (24 clusters and the box) leave 11 visible. `VirtualShadowClipmapTests` covers the shadow cluster ranges.

## Step 17: retire Voxel Cone Traced GI

VCT GI and DDGI both added diffuse bounce from the same voxel scene, and the docs told users to pick one. DDGI also
occludes the sky. The cone-traced effect is gone; the voxel scene stays as the source DDGI's rays march.

**Removed.** `VoxelConeTracingEffect`, the stationary probe cache (`VctProbeCache.h`), the world-cache cascade and the
cone, temporal, history, probe-update and probe-sampling shaders. The quality rows **Voxel GI cones** and **Voxel GI
trace resolution** went with them. `GraphicsQuality.VctCones` and `VctTraceResolution` stay in ScriptCore as
`[Obsolete]` properties that do nothing, so game scripts still compile. `PostProcessEffectType::VCTGI` keeps its slot
(marked retired), so the effect types after it keep their values.

**Kept.** Voxelization, the resolve and directional mips, relighting and the secondary bounce
(`BasicRendererShaderPackage::vctCompute` is now resolve, directional mip, bounce, relight). DDGI alone configures the
voxel scene.

**Old projects** (`MigrateRetiredPostProcessEffects`, `PostProcessPresetAsset.h`). Presets and camera stacks are
migrated on load:
- the first VCTGI entry becomes DDGI with the same enabled state;
- its voxel settings carry over under DDGI's names (Resolution to Voxel Resolution, Cascade Count to Voxel Cascades,
  Volume Size to Voxel Volume Size, Update Speed to Voxel Update Speed, Voxelization Command Budget to Voxelization
  Budget; Intensity, Secondary Bounce, Inject Local Lights and Local Light Bounce keep their names);
- when the stack already has DDGI, the VCTGI entry is dropped;
- one `[PostProcess] Voxel Cone Traced GI was retired: ...` line names the preset or camera.

The files on disk are not rewritten until they are saved. The VisualFidelityLab presets were converted by hand.

**Docs.** `vct-world-cache.md` was removed. `vct-secondary-bounce.md` notes that DDGI now uses the bounce volume.
DDGI, RENDERING, README, BAKED_LIGHTING, LIGHT_PROFILES, GraphicsPresets and the presentation guide no longer offer
VCT GI.

Tests:
- `RhiPostProcessAdapterTests`: migration (rename, enabled state, drop beside DDGI, extra entries).
- `PlutoGEVulkanRhiTests`: a retired packet renders nothing and does not fail.
- `VoxelSceneChecks.h` (`PlutoGEVulkanVctPublicationTests`, `PlutoGEVctRemovedCharacterTests`): the publication and
  removed-character checks now read the voxel scene through DDGI. DDGI differs by up to 7 between identical runs, so
  the publication check compares against measured run-to-run noise.
- Removed with the effect: `PlutoGEVctWorldCacheRenderingTests`, `PlutoGEVctProbeCacheTests`.
- Ported to DDGI:
  - FSR2's GI-history check now runs DDGI at full intensity and compares contrast relative to brightness. At intensity
    0, DDGI removes the scene's only (ambient) light.
  - The engine API's indirect-only preview check uses DDGI's Indirect Lighting view with 0.1-unit probes and 64
    frames to converge. It reads 16 = 16.
- All 91 gpu suites pass. Bitdefender quarantined 23 scene-linked test executables on this build (LNK1104), so those
  suites did not run.

## Step 18: surface cache hit lighting and the reflection trace

Surface cache steps 1-4 were built on the lighting-parity branch, which this branch includes. This step adds steps 5
and 6 of `docs/dev/surface-cache-plan.md`.

**Reflection trace** (DDGI's **Reflection Trace**, off by default; **Reflection Trace Roughness** 0.5).
- *Before:* where SSR missed, reflection occlusion replaced the blocked sky with the probes' radiance atlas, a
  23-degree lobe at probe spacing, so a floor reflected a blur of the room.
- *Now:* `DDGIReflectionTrace.slang` traces one voxel ray per glossy pixel at half resolution, shaded from the surface
  cache where it covers the hit. `DDGIApply.slang` uses it where it ran.
- `DDGIVoxelHits.slang` now holds the voxel hit shading that `DDGIVoxelTrace.slang` and the trace share.
- *Settings:* the switch and the roughness (in hundredths) ride in the flags lane, because all eight lanes are used.
- *Quality:* the new row `giReflectionTrace` (Off at Low and Medium) clears the switch.
- *Editor:*
  - The inspector summary says what the trace does and when it is skipped.
  - The Profiler shows "DDGI reflection trace: N texels", or "skipped, <reason>" (hardware rays, Reflection
    Occlusion 0, voxel scene not ready, no environment reflection), with a tooltip. The report has the same line.
  - The GPU pass is **RHI DDGI / Reflection trace**.
- *Measured* (Vega 8, Basin, 640 x 360): 0.15 ms trace plus 0.10 ms in Apply.
  - Basin has few glossy surfaces, so its image changes no more than DDGI's own run-to-run noise.
  - The test scene shows the intended difference.

**Hardware hits from the cache** (surface cache step 5).
- The cache now runs with either ray source.
- The ray-query trace binds its lookup, or an empty one (`SurfaceCacheEmptyLookup`, shared with the reflection
  trace).
- A solid hit the cache covers takes its lit radiance. Local lights are then shadowed per texel instead of
  unshadowed.
- *Not run:* the development GPU has no ray queries. It compiles to SPIR-V and its pipeline layout matches.

**Not done.** Surface cache step 3's lamp-behind-a-wall image test. The cache's GPU test harness has no voxel scene to
occlude with.

Tests:
- `PlutoGEVulkanDdgiReflectionTraceTests` (above).
- `PlutoGEDdgiProbeGridTests`: the trace's switch and roughness round-trip the packet.
- `PlutoGEGraphicsQualityTests`: Low clears only the trace's switch; High keeps it.
- The DDGI, surface cache, voxel publication, FSR2 and engine API suites still pass.
- `PlutoGEVulkanDdgiTests` fails as at the branch base ("leaked light into a sealed room", wide room worst 0.0416066).
