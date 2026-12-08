# Lighting parity programme (2026-12-08)

Status: complete on branch `lighting-parity`, one commit per step.

| Step | State |
| --- | --- |
| 1 Glossy GI reflections | Done |
| 2 Directional lightmaps | Done |
| 3 GI outside the probes' reach | Done |
| 4a Contact-hardening shadows | Done (directional; spot/point follow-up) |
| 4b IES light profiles | Done (surfaces; GI by mean; fog follow-up) |
| 5 Textured ray-traced GI hits | Done (unverified on RT hardware) |

Five steps close the gaps found when comparing PlutoGE's lighting with Flax Engine's (Flax master `ef78cc6`):
glossy GI reflections, directional lightmaps, GI for surfaces outside the probes' reach, contact-hardening shadows
with IES profiles, and texture-accurate hardware-ray-traced GI hits. A plan for a Flax-style surface cache, the larger
follow-up, is in [surface-cache-plan.md](surface-cache-plan.md).

## Design principles

The renderer's existing rules (see [surface-lighting-extensions-plan.md](surface-lighting-extensions-plan.md)) hold:

- **Optional data is a layer, not a flag on everything.** New atlases, lightmap layers and light profiles are
  allocated or sampled only when they exist. An asset without them renders exactly as before.
- **Shared quantities live in one module.** Each new estimator (probe radiance, penumbra width, profile lookup) is a
  small Slang include that every consumer (BasicLit, deferred local lights, fog, DDGI hits) calls, never a copy.
- **Extension points stay explicit.** Enumerations name the current choice and leave room for the next: lightmap
  directionality has a mode, ray sources keep `IDdgiRaySource`, shadow filtering gains a penumbra model rather than a
  second filter.
- **Serialized by value, appended only.** New properties default to off when a file does not have them. New objects
  may default to the better setting, as Mixed Shadows already does.
- **Quality tiers are ceilings.** Each new cost has a GraphicsQualitySettings row that can only lower what is authored.

## Step 1: glossy GI reflections (DDGI probe radiance)

Problem: where SSR misses, DDGI replaces the sky that probes cannot see with the probes' *irradiance* along the
reflection. That is a cosine lobe, so it is very blurred, and it includes the sky it was meant to remove
(`DDGIReflection.slang` lists both as approximations).

- **Radiance atlas.** Each probe gets a 14 x 14 octahedral tile (`PLUTO_DDGI_RADIANCE_INTERIOR`) holding the mean
  radiance of the rays that *hit* geometry, in a narrow lobe (cosine to `ddgiReflection.w`, default 8). Rays that
  reached the sky are left out: sky visibility already measures that share. It uses the same tile size as the
  visibility atlas, so it is blended by a new `blendRadianceMain` dispatched beside `blendDistanceMain`. It uses the
  noise-aware hysteresis the irradiance blend has, moved into one shared function.
- **Format.** RGBA16F. The atlas is allocated only when **Glossy Reflections** is on (`DdgiSettings::glossyReflections`,
  default on), so the setting costs nothing when off.
- **Sampling.** `ddgiProbeReflectionRadiance` reads the radiance atlas when it exists and falls back to irradiance
  otherwise. `DdgiSample::radiance` carries it, so the gather, upsample and reflection code stay unchanged.
- **Result.** Glossy floors indoors reflect the room's colours by direction, not a grey average, and sky light no
  longer leaks back into occluded reflections.
- **Tests.** Probe grid tests cover settings and memory. A Vulkan DDGI check uses a mirror floor under a roof with a
  red wall on one side: the reflection lookup towards the wall must be redder with radiance than with irradiance.

## Step 2: directional lightmaps

Problem: lightmaps store one value per texel. Normal maps on lightmapped surfaces see flat baked light.

- **New layer** `LightmapEncoding::Directionality` (3).
  - rgb: the luminance-weighted mean direction of the light arriving at the texel (|v| <= 1).
  - a: the layer's response at the baked normal.
  - Indirect gather rays contribute `luminance x direction`. Baked lights' direct light contributes towards the light.
- **Shading.** `radiance(n) = stored x f(n) / f(n_bake)` with `f(n) = 0.5 + 0.5 dot(n, v)`, the rebalanced
  half-Lambert Unity uses. A surface whose normal map is flat renders exactly as with the non-directional lightmap;
  detail normals gain the baked light's direction.
- **Bake.** The direction field is denoised with the same SVGF filter as indirect light, then dilated like every layer.
  The setting is **Directional** (`LightmapBakeSettings::directional`): on for new Baked Lighting objects, off for files
  without the property.
- **Extensibility.** `LightmapDirectionality { None, DominantDirection }` names the mode. Per-channel L1 SH (Flax's
  three textures) would be a further encoding and mode.
- **Tests.** Layer stacking and file round trips (`LightmapLayerTests`). A bake check that a texel lit from one side
  gets v pointing at the light. A render check that a normal-mapped lightmapped quad brightens towards the baked light
  and is unchanged with a flat normal.

## Step 3: GI outside the probes' reach

Problem: probes with no surface within two spacings are classified inactive and never blended. A moving object in
open air (a character jumping, a bird, a vehicle) then has no probe data around it, so it falls back to unoccluded
geometry-pass ambient and pops as it moves. Transparent surfaces never read DDGI at all.

- **Fallback probes.** Probes on a sparse lattice (every `fallbackProbeStride` cells per axis in absolute cell
  coordinates, default 4, 0 off) stay active when nothing is near them, unless they are inside geometry. They trace and
  blend like any other probe, costing about 1/64 of the inactive probes' full rays.
- **Fallback lookup.** `ddgiIrradiance` / `ddgiSample` keep their cascade walk. Coverage the cascades leave
  (`remaining > 0`) is filled from the finest cascade whose lattice cell holds the point. The lookup uses the eight
  lattice probes, with trilinear, backface and Chebyshev weights. Lookups that already had coverage are unchanged.
- **Transparent surfaces.** The transparent BasicLit pipeline reads the DDGI volume through a forward-sampling module
  (`DDGIForward.slang`): binding block, parameters and `ddgiForwardIrradiance`. It replaces the ambient those surfaces
  computed, using the irradiance-only lookup with fallbacks. It is enabled per frame by a translucency feature
  constant, so frames without DDGI compile it out.
- **Tests.** A Vulkan DDGI check puts a sphere in open air 6 spacings above lit ground with a red floor. With fallbacks
  its underside must receive red bounce light and coverage. Without them it must not. A check that coverage near
  surfaces is unchanged.

## Step 4a: contact-hardening (PCSS) shadows

Problem: shadow softness is a fixed filter width, so a pole's shadow is as soft at its foot as at its tip.

- **Penumbra module** (`ShadowPenumbra.slang`): a blocker search over a fixed disc of gathered depths returns the mean
  blocker depth. `penumbraSupport(receiver, blocker, lightSize, texelWorldSize)` turns it into a tent half-width in
  texels, clamped to the filter's maximum (CSM tent loop: 4.5; VSM: the two-page footprint). The existing tent filters
  take that support, so there is one filter and a variable width.
- **Directional:** `DirectionalShadowSettings::sourceAngle` (degrees; 0.53 for new lights, 0 for files without it,
  which keeps fixed softness). Light size in texels is `depth distance x tan(angle / 2) / texel size`. Used by the
  VSM clipmaps and CSM. The softness setting remains the minimum width.
- **Spot:** the light's `sourceRadius` drives the spot VSM filter the same way. Point cube shadows keep their fixed
  9-tap filter for now (documented).
- **Cost control.** A surface feature constant `kSurfaceContactHardening` compiles the search out of pipelines and
  frames without it. GraphicsQualitySettings `contactHardeningShadows` (off on Low and Medium) is the ceiling. The
  directional shadow mask pass runs the search once per pixel, outside the material shaders.
- **Tests.** Shadow tests with a tall thin caster: penumbra width near the caster's foot must be narrower than at its
  tip with a source angle, and equal with 0.

As built ([CONTACT_HARDENING_SHADOWS.md](../CONTACT_HARDENING_SHADOWS.md)): directional lights only. Spot lights are
not done; they keep their fixed filter, as point lights do, and are a follow-up. VSM texels near the camera are too
fine for a 5-texel search to see a sun-sized penumbra, so the clipmap path searches two levels coarser and filters on
the finest level whose tent holds the penumbra. Page marking requests those levels.

## Step 4b: IES light profiles

- **Data.** `render/IesProfile.h`: an LM-63 (1995/2002) parser into a `PhotometricProfile` (vertical and horizontal
  angles, candela table). Resampled to a 128 x 32 normalised table (vertical 0-180 degrees x horizontal 0-360 degrees,
  peak 1), using the file's symmetry (full, quadrant, bilateral or axial).
- **Asset.** `.ies` files are imported as project assets. LightComponent gets an **IES Profile** path and **Use
  Profile Intensity** (candela from the file instead of the light's intensity). Point and spot lights only.
- **Renderer.** `IesProfileAtlas` keeps up to 16 profiles stacked in one RG16F texture, with the same half-texel layer
  clamp as lightmaps. Two appended frame-parameter arrays (`localLightProfile[32]`: layer and orientation) leave the
  packed light lanes untouched. `LightProfiles.slang` `localLightProfileScale(light, toLight)` is called wherever local
  lights are evaluated: BasicLit, deferred local lights, fog media, and DDGI and VCT hits.
- **Tests.** Parser tests (symmetry kinds, malformed files), resampling, atlas slot reuse. A render check that a
  downward-only profile lights the floor under a point light and not the ceiling.

As built ([LIGHT_PROFILES.md](../LIGHT_PROFILES.md)): `render/LightProfile.h` (not `IesProfile.h`), a 128 x 33 table and
`LightProfileAtlas` with 16 layers in RGBA16F, because the RHI has no filterable single-channel half format. The frame
arrays are `pointProfileAxis` and `pointProfileRight`. Profiles shade BasicLit's local-light loop, so forward,
deferred and transparent surfaces. DDGI, VCT, smoke particles and bakes use the profile's solid-angle mean.
Volumetric fog reads only a fixed prefix of the frame parameters and ignores profiles (follow-up). The render check
uses a wall beside a point light (above versus below, and horizontal orientation) instead of floor and ceiling.

## Step 5: texture-accurate hardware-ray-traced GI hits

Problem: hardware ray-query hits (`DDGIRayQueryTrace.slang`) shade with each material's *mean* albedo and emission,
so a textured floor bounces one flat colour.

- **Hit attributes.** The ray-traced scene's per-draw hit record gains UV vertex-stream addresses and the material's
  bindless albedo and emission texture indices. Records are built where they are today (`RayTracingScene`).
- **Shading.** At a hit, UVs are interpolated from the triangle's barycentrics. Albedo and emission textures are
  sampled at a mip chosen from the ray's footprint (hit distance x ray cone spread / texel density), through the
  bindless texture table. Draws without bindless indices keep the averaged factors, so the fallback is today's
  behaviour.
- **Verification limit.** The development GPU (Vega 8) has no ray queries. The change compiles, the CPU record-building
  tests cover the records, and the fallback path is exercised. The traced path needs a run on RT hardware
  (`PlutoGEVulkanDdgiTests` with Ray Source Hardware).

As built ([DDGI.md](../DDGI.md), "Textured hits"): `RayTracedInstance` grew from 48 to 128 bytes and moved to
`raytracing/RayTracedSurface.h`, with a pure `MakeRayTracedInstance` that the CPU tests call. Hits read indices and
UVs through buffer device addresses (`IRenderDevice::GetBufferDeviceAddress`, Slang pointers), not vertex-stream
bindings. The textured trace is a second build of the same shader, chosen when `rhi::RayTracingSupport::texturedHits`
holds (bindless table and `shaderInt64`). For it, compute pipelines gained `bindlessTextures`. The base colour is
scaled by `BasicDraw::meanMetalness`, a new mean beside `meanDiffuse`, so textured and mean albedo agree on average.
Not done: foliage alpha at hits (leaves keep stopping rays by mean coverage) and channel-masked emission. Verified
here: the records (`PlutoGERayTracedSurfaceTests`), bindless compute pipelines on the Vega 8 (`CheckBindlessCompute`
in `PlutoGEVulkanRhiTests`), and the textured shader's compilation. The traced path itself is unverified.

## Order and validation

The steps run in order 1, 2, 3, 4a, 4b, 5, each committed when its tests pass. Shader changes are built with
`PlutoGERhiShaders` and copied into `runtime/Release/Shaders`. Suites that fail at the baseline are listed in the
step's commit message and not counted as regressions.
