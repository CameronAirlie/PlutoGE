# Runtime graphics presets

Graphics quality is a set of player **ceilings** (`render::GraphicsQuality`) in four built-in tiers, Low, Medium, High
and Ultra, which projects may redefine (`GraphicsQualityPresets`) and games may customise per setting. A ceiling never
raises an authored value or enables an effect the scene author disabled, and every setting's default is "no cap", so a
disabled policy (`enabled` false, "Scene settings") renders the scene as authored. Presets survive scene loads without
editing assets. Resolution, VSync and temporal upscaling are separate display controls (`GraphicsSettings`).

## Architecture

One table describes every setting: `GetGraphicsQualitySettings()` in
`engine/render/include/PlutoGE/render/GraphicsQualitySettings.h`. Each entry (`GraphicsQualitySetting`) has:

- a stable **id** ("shadowDistance"), never renamed: manifests and scripts address settings by it;
- a **label**, **description** and **group**;
- a **kind**: Toggle, Count, Resolution (powers of two), Distance or Scale (a share, shown as a percentage);
- the **member** of `GraphicsQuality` it reads and writes, and its **range**;
- its four **tier values**, and which way its cost runs.

Everything else reads the table, so none of it lists settings itself:

| Consumer | Uses the table for |
| --- | --- |
| `GraphicsQuality::IsValid`, `FromPreset` | ranges; tier values |
| `FormatGraphicsQuality` / `ParseGraphicsQuality` | the keyed text form: `enabled=1<tab>shadowResolution=2048<tab>...` |
| Project manifests (`QUALITY_TIER` records) | the keyed text form |
| The scripting bridge | the keyed text form, and `DescribeGraphicsQualitySettings` for settings menus |
| The editor's Quality Settings panel (`ui::GetQualityTierFields`) | rows, controls, formatting, tier-order checks |

The renderer applies the ceilings where each subsystem is prepared, through small typed entry points rather than by
reading `GraphicsQuality` everywhere:

| Entry point | Applied by | Settings |
| --- | --- | --- |
| `Apply(BasicLighting &)` | `RhiSceneRenderer`, per view | shadows, spot shadows, foliage detail, draw distance (instanced), contact shadows, water reflections, foliage sway, anti-tiling |
| `Apply(BasicPostProcessEffect &)` | `RhiSceneRenderer`, per effect packet | AO samples, reflection steps, GI rays, cloud steps and resolution, fog steps and resolution |
| `Allows(effect type)` | `RhiSceneRenderer` | the effect switches |
| `Apply(DetailGrassLayer &)` | detail grass preparation | grass density and distance |
| `GetViewDetail()` → `ViewDetail` | the host's `RenderSceneFrontend::PrepareVisibleRenderCommands` | mesh detail, draw distance |
| `GetMaterialSampling()` → `MaterialSampling` | `BasicRenderer::SetMaterialSampling` | texture detail, anisotropic filtering |
| `FogFroxelDetail()`, `ParticleDensity()`, `DecalDistance()` | `RhiSceneRenderer` | fog froxels, particles, decals |

`ViewDetail` and `MaterialSampling` (`QualityDetail.h`) keep the frontend and `BasicRenderer` independent of
`GraphicsQuality`.

**To add a setting:**
1. Add the member to `GraphicsQuality`, defaulting to "no cap", with its range constants.
2. Add a table entry with its id, label, range and tier values.
3. Apply it in the entry point for its subsystem, or add one.
4. Optionally add a typed C# property tagged `[QualitySetting("id")]`. Without one, scripts still reach it by id.

Manifests, the bridge, validation, the editor and the C# settings descriptions need no change. Older records and
scripts that lack the new id get its tier value or "no cap".

## Settings and tiers

| Group | Setting (id) | Range | Low | Medium | High | Ultra |
| --- | --- | --- | --- | --- | --- | --- |
| Textures | Texture detail (`textureDetail`) | 25–100% | 50% | 100% | 100% | 100% |
| Textures | Anisotropic filtering (`anisotropicFiltering`) | 1–16x | 2x | 4x | 8x | 16x |
| Geometry | Mesh detail (`meshDetail`) | 25–100% | 50% | 75% | 100% | 100% |
| Geometry | Draw distance (`drawDistance`) | 25–100% | 60% | 80% | 100% | 100% |
| Geometry | Decal distance (`decalDistance`) | 5–10000 m | 40 m | 80 m | any | any |
| Shadows | Resolution ceiling (`shadowResolution`) | 256–8192 | 512 | 1024 | 2048 | 4096 |
| Shadows | Cascade ceiling (`shadowCascades`) | 1–4 | 1 | 2 | 4 | 4 |
| Shadows | Distance ceiling (`shadowDistance`) | 1–10000 | 40 | 80 | 150 | 300 |
| Shadows | Force cascaded shadows (`cascadedShadows`) | | Forced | Forced | Authored | Authored |
| Shadows | Spot light shadows (`spotShadowResolution`) | 512–2048 | 512 | 1024 | 2048 | 2048 |
| Shadows | Contact / traced shadows, foliage shadow sway | | Off | On | On | On |
| Lighting | Ambient occlusion / samples (`ambientOcclusionSamples`) | 4–32 | Off / 8 | On / 16 | On / 32 | On / 32 |
| Lighting | Global illumination / GI rays per probe (`giRays`) | 32–256 | Off / 64 | Off / 96 | On / 256 | On / 256 |
| Lighting | Screen-space reflections / steps (`reflectionSteps`) | 8–128 | Off / 16 | Off / 32 | On / 128 | On / 128 |
| Lighting | Volumetric clouds / steps (`cloudSteps`) / resolution (`cloudResolution`) | 8–128 / 25–100% | Off / 16 / 25% | Off / 24 / 50% | On / 128 / 100% | On / 128 / 100% |
| Fog | March steps / trace resolution / froxel detail | 4–64 / 25–100% / 25–100% | 8 / 25% / 50% | 12 / 50% / 50% | as authored | as authored |
| Effects | Particle density (`particleDensity`) | 10–100% | 50% | 75% | 100% | 100% |
| Post-processing | Bloom and lens flare / depth of field / motion blur | | Off / Off / Off | On / Off / Off | On / Off / Off | On |
| Vegetation | Terrain anti-tiling | | Off | On | On | On |
| Vegetation | Foliage detail / grass density / grass distance | | 60% / 40% / 50% | 75% / 70% / 75% | 100% | 100% |

A count or resolution ceiling at its maximum caps nothing (128 reflection steps, 256 GI rays), so High and Ultra keep
what the scene authored. Ceilings on effects a tier skips (reflection steps on Low) apply when a game or project turns
the effect back on for that tier.

### What each setting does

**Texture detail** sets the material sampler's minimum mip level (`SamplerDescriptor::minLod`; 50% skips each texture's
full-resolution level, 25% the next too). Textures look softer and read less memory bandwidth. **GPU memory is
unchanged**: every texture keeps its whole mip chain, because the engine has no texture streaming yet. **Anisotropic
filtering** caps the material sampler's filtering ratio. Both rebuild the one material sampler (also used by terrain
layers, decals and particles) when they change, which resets the bindless materials once. Neither is applied every frame.

**Mesh detail** scales every mesh's projected size when the frontend chooses its level of detail, terrain included, on
top of each command's `lodDistanceScale`. Instanced foliage follows Foliage detail instead. **Draw distance** scales
authored draw distances (`RenderCommand::maxDrawDistance`): the frontend's culling of ordinary and instanced commands, and
the renderer's CPU binning and GPU culling of binned instances (`BasicLighting::drawDistanceScale`,
`InstanceView::DrawDistance`). Draws without a draw distance are unaffected; today foliage sets one. **Decal distance**
skips decals whose projector box lies wholly farther away; decals have no authored draw distance, so this is the only
limit.

**Spot light shadows** caps `BasicLighting::virtualShadowSpotResolution`. Point light shadows use a fixed atlas and are
unchanged.

**Ambient occlusion samples**, **reflection steps**, **GI rays per probe** and **cloud steps** cap each effect packet's
sample count (`quality`). For clouds only the primary steps are capped; the light steps packed above them are kept.
**Cloud resolution** raises the cloud trace's resolution divisor, as the fog's does. A change in GI rays rebuilds the
DDGI probe volume, which then converges afresh.

**Particle density** draws a stable subset of each system's particles (`KeepsParticle`: a hash of the pool slot, so the
same particles stay drawn and none flickers; lower densities keep subsets of higher ones). It cuts the fill rate of
overlapping smoke and sparks. The CPU simulation is unchanged.

**Foliage detail** caps `BasicLighting::foliageDetail` ([FOLIAGE.md](FOLIAGE.md)). **Grass** ceilings scale each detail
grass layer's authored density, and its draw, full-density and LOD distances together ([DETAIL_GRASS.md](DETAIL_GRASS.md)).
Contact shadows are skipped for the sun and every local light.

**Foliage shadow sway** (off on Low): swaying foliage holds its rest pose in the sun's virtual shadow maps, so their
pages stay cached. Under a dense canopy, sway within the wind's Shadow Sway Distance redraws most visible pages every
frame: in SurvivalGame's LakeDistrict forest (Vega 8, 853x480) it kept about 216 pages dirty and VSM page rendering at
5.2 ms; frozen, 4 pages and 0.25 ms. Lowering Shadow Sway Distance alone did not help there, because the few pages left
dirty still held the whole per-frame triangle budget. The plants themselves still sway.

**Terrain anti-tiling** (off on Low): terrain layers tile plainly instead of stochastically, so each layer map is
fetched once rather than twice (1.3-1.45 ms of a 24 ms frame in the LakeDistrict forest on a Vega 8; repeats show on
open ground). It is applied per frame (`BasicLighting::terrainAntiTiling`), so switching tiers takes effect at once.

**Volumetric fog** (the scene's Height Fog and Fog Volumes, [FOG.md](FOG.md)) is never skipped: it is the scene's own
medium, and games such as SurvivalGame rely on it for visibility. Tiers make it cheaper instead:

- **March steps** (4-64) cap the Height Fog's Step Count. The froxel volume already carries the lighting, so fewer steps
  follow shafts and volumes more coarsely along the view.
- **Trace resolution** (25-100%) caps the share of the view the fog is traced at, rounded to a whole divisor (50% is
  half, 25% a quarter). A Height Fog already traced at half resolution (the default) keeps it.
- **Froxel detail** (25-100%) scales the froxel lighting grid along each axis (`ScaleFogFroxelDetail`): 50% means
  32-pixel tiles and 32 slices instead of 16 and 64, an eighth of the froxels. Shafts and light glow soften. A change
  starts the volume's history afresh.

The Volumetric Distance is deliberately not capped: a shorter one leaves fog volumes and glowing lights beyond it to the
per-pixel analytic segments, which costs more (6.95 ms against 6.35 ms at 40 m in the benchmark below).

`PlutoGEVulkanRhiTests --fog-media-bench` (1920x1080, Vega 8, height fog with 8 fog volumes and 8 glowing lights):

| Tier | Fog GPU | Froxel injection |
| --- | --- | --- |
| High / Ultra (authored: 16 steps, half resolution) | 6.35 ms | 1.22 ms |
| Medium | 3.56 ms | 0.23 ms |
| Low | 2.18 ms | 0.23 ms |

Low's quarter-resolution trace shows coarser grain and stepped fog edges against thin geometry; shafts, glow and the fog's
density are kept. The `volumetrics` flag (C# `Volumetrics`) gates volumetric clouds only; older Low and Medium
definitions that cleared it no longer remove the fog.

**Water reflections** follow the reflections flag: on tiers without screen-space reflections, water traces
`GraphicsQuality::WaterReflectionStepsWithoutReflections` (16) steps per pixel instead of 48
(`BasicLighting::waterReflectionSteps`), so it keeps reflecting the scene, more coarsely.

Baked ambient volumes and reflection captures are not effects, so every tier keeps them, including their live sky,
sky reflection occlusion and capture relighting. Low therefore still has ambient light, reflections and occlusion
([BAKED_ENVIRONMENT_LIGHTING.md](BAKED_ENVIRONMENT_LIGHTING.md)). Tone mapping, grading, exposure, sky and antialiasing
are never touched.

**Not covered yet:** texture memory (needs mip streaming), point light shadow resolution (a fixed atlas), particle
simulation cost, bloom/depth-of-field/motion-blur quality levels (only on/off), SSGI and VCT GI quality, and render scale
(the upscaler and dynamic resolution handle it). The new texture, geometry and effect ceilings have not been benchmarked
on representative scenes yet.

## Scripting

```csharp
GraphicsSettings.TryApplyPreset(GraphicsPreset.Low);
if (GraphicsSettings.TryGetPreset(GraphicsPreset.Medium, out var quality))
    GraphicsSettings.TryApplyQuality(quality with {
        ShadowResolution = 512, ShadowDistance = 60, Bloom = false, AnisotropicFiltering = 16
    });

// A settings menu built from the engine's own descriptions: every setting, whether or not it has a C# property.
if (GraphicsSettings.TryGetQualitySettings(out var settings) && GraphicsSettings.TryGetQuality(out var current))
    foreach (var setting in settings)            // Id, Label, Group, Kind, Min, Max, TierDefaults, Unit, Description
        if (current.TryGetValue(setting.Id, out var value))
            AddSlider(setting.Label, setting.Min, setting.Max, value,
                changed => GraphicsSettings.TryApplyQuality(current = current.With(setting.Id, changed)));

GraphicsSettings.TryResetQuality(); // Restore authored quality
```

- **Support.** `QualitySupported` checks bridge availability. Unsupported calls return false.
- **Validation.** Values outside the engine's ranges, which the bridge describes, throw
  `ArgumentOutOfRangeException` naming the property before anything crosses the bridge. So do invalid enums and
  non-finite values. The native side validates too and refuses unknown ids.
- **Threading.** Call these on the script/main thread.
- **`With` and `TryGetValue`.** They reach any setting by id. Settings the engine has but `GraphicsQuality` has no
  property for round-trip unchanged.

The bridge passes the keyed text form as UTF-8 (`RegisterGraphicsQualityApi`: describe, get, set). Neither side depends
on the other's setting order or count. Presets originate in the native project definitions and fall back to the engine
defaults.

Native hosts install project definitions with `RhiRenderService::SetGraphicsQualityPresets`, then pass
`GetGraphicsPreset(preset)` to `SetGraphicsQuality` to apply a project tier. `GraphicsQuality::FromPreset` always
returns the built-in defaults, including for the editor reset button. Direct scene renderers can opt in with
`SetGraphicsQuality`. Hosts that prepare their own views pass `GetGraphicsQuality().GetViewDetail()` to
`PrepareVisibleRenderCommands`. The runtime and both editor viewports do.

## Editor

Open **Window > Tools > Quality Settings** to edit the project's Low, Medium, High and Ultra definitions side by side.
Each row is one setting from the table and each column one tier:

- **Apply tier** switches a tier's overrides on or off; an off tier leaves scene settings untouched and its cells are
  disabled.
- Rows are grouped (Textures, Geometry, Shadows, Lighting, Fog, Effects, Post-processing, Vegetation). Hover a setting
  for what it controls, or a cell for the tier's engine default.
- Cells that differ from the engine default are tinted with the accent colour; a `*` marks a modified tier's header.
- **Tier order:** a lower tier should never cost more than the next enabled tier above it (Low allowing GI that Medium
  skips, a longer shadow distance than High). Offending cells are tinted with the warning colour and listed under the
  table. Forcing cascaded shadows counts as the cheaper choice.
- Right-click a cell to reset it to the tier's default, or to apply its value to the higher, lower or all tiers.
  Right-click a tier header to preview it, copy settings from another tier or reset it.
- **Filter** narrows rows by name or group; **Modified only** hides rows every tier leaves at its default.
- **Scene viewport preview** (Off/Low/Medium/High/Ultra) applies a tier to the Scene viewport and follows edits to it
  live. Closing the project or switching it returns the viewport to scene settings.
- Undo/redo (Ctrl+Z, Ctrl+Y or the toolbar arrows) covers every edit; a drag is one step, and resets and copies are
  one step each. **More actions > Reset all tiers** restores the engine defaults.

Edits write through to the project and mark it dirty; save with **File > Save Project** (Ctrl+S). Editing is disabled
during Play (preview still works). An already applied runtime policy is a snapshot: reapply a tier after editing it.
Editing, undo, order checks and preview live in `QualityTierSession`, which reads and writes through a
`QualityTierStorage` (the project's manifest and the runtime's installed definitions); the panel only draws.

Open a viewport's **Quality** popup and select **Graphics preset**: Scene settings, Low, Medium, High or Ultra. Scene
settings restores authored quality; a customised runtime policy displays Custom. This control requires the RHI preview.

Scene and Game viewports retain independent preview selections for the editor session. During Play, the Game viewport
follows runtime quality, and changing its preset updates the runtime policy immediately, including what scripts read.
Stopping Play restores its previous preview selection. The Scene viewport keeps its own selection throughout. Preview
choices do not modify scene assets or the game's saved preferences.

## Project manifests

Projects save four `QUALITY_TIER` records, one per tier: `QUALITY_TIER<tab><index><tab>enabled=1<tab><id>=<value>...`,
with every setting by id and floats at their shortest round-trip form. On load:

- a record takes its tier's engine defaults for the settings it lacks;
- ids since removed are ignored;
- malformed entries, bad values and out-of-range values reject the project with an error naming the entry.

Projects from before the keyed form wrote positional `QUALITY_PRESET` records, of 14, 15, 18, 19, 20, 21 or 24 fields.
They still load, taking the tier's defaults for everything they predate, so an old project's Low tier also gets the new
texture, geometry and effect ceilings. They are rewritten as `QUALITY_TIER` on the next save.

Missing records retain engine defaults. Invalid in-memory tiers reject saving before the manifest is opened for writing.
Exports copy the definitions into the runtime manifest. Editor project switches and standalone startup install the
definitions before scripts run. Player-selected tier persistence remains owned by the game.

## CoD

`GameGraphicsSettings` binds a selector to the title and pause menus. It cycles Low, Medium, High, Ultra and saves successful selections to `%LOCALAPPDATA%/PlutoCombat/settings.json`. The game migrates legacy `graphics.json` preferences. First launch defaults to High. Invalid/unreadable preferences fall back to High. Atomic file replacement keeps saved preferences intact if a write fails; the active selection still applies and a warning is logged. Opening either menu applies saved settings, including direct gameplay launch.

## Tests

| Test | Covers |
| --- | --- |
| `PlutoGEGraphicsQualityTests` | The table (unique ids; ranges holding the defaults and every tier value). Tier values matching the definitions the table replaced. The keyed text form: exact round trip, partial records, unknown ids, malformed entries. The description text. Each ceiling: effect packets, cloud bit packing, spot shadows, view detail, material sampling, the particle subset share and nesting, decals, fog. Effect gates and validation. |
| `PlutoGEGraphicsQualityProjectTests` | `QUALITY_TIER` round trips of every field and float precision. Keyed records with absent and removed ids. Positional records of every length taking tier defaults. Malformed records of both kinds. Runtime manifests and lookup, and invalid-save preservation. |
| `PlutoGELodDistanceScaleTests` | A view's LOD scale and draw-distance share in the frontend. |
| `PlutoGEQualityTierEditorTests` | Editor rows from the table, editing, undo, copies, resets, tier order and preview. |
| `PlutoGEGraphicsQualitySmokeTests` | The managed bridge: text both ways, descriptions, a setting without a C# property, by-id edits, validation and reset. |

Build ScriptCore and the native hosts together: the bridge's registration export changed.
