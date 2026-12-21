# Rendering support

This page describes the current source, rather than earlier migration plans.
Vulkan is the only graphics backend. The OpenGL backend was removed on
2026-12-07 (see [OpenGL removal](dev/opengl-removal.md)); project manifests
that still name OpenGL load as Vulkan.

## Backends and shaders

For automated local ambient lighting and sparse reflection captures, see
[ambient probe grids](ambient-probe-grids.md).
For the sky at night (moon phases, moonlight handoff and stars), see
[night sky rendering](NIGHT_SKY.md).
For cloud shadows on the ground and overcast lighting from cloud cover, see
[cloud shadows](CLOUD_SHADOWS.md).
For terrain and forest shadows past the shadow maps' reach, see
[distant shadows](DISTANT_SHADOWS.md).

For clustered local lights, scoped Vulkan synchronisation, bindless GPU-driven
opaque draws and the frame graph with async compute, and their switches, see
[renderer modernisation](dev/renderer-modernisation.md).
SSR and SSAO run as screen-space passes over a shared surface guide; their stages,
costs and rejected alternatives are in
[screen-space effects optimisation](dev/screen-space-effects-optimisation.md). The
reference SSR technique's **Adaptive Rays** setting is described in
[SSR adaptive rays and filtering](dev/ssr-adaptive-rays-and-filter.md).

The render hardware interface (RHI) has one implementation, Vulkan. Scenes
render through `RhiSceneRenderer`/`BasicRenderer`, in the editor and the
standalone runtime.

CMake finds `slangc` and builds `PlutoGERhiShaders`, generating SPIR-V from
Slang sources. Without the compiler, configure warns and skips
artifact generation; that is not a complete fresh RHI build. Vulkan headers,
Volk and Vulkan Memory Allocator come through the dependency build. A compatible
graphics driver is still required at runtime.

| Area | Current implementation and scope |
| --- | --- |
| Scene rendering | Meshes/instances, LODs, indirect submissions, frustum and occlusion culling, transparent/glass materials, shader graphs, decals, particles, sky/clouds and oceans |
| Animation | Skeletal deformation, including the [Vulkan GPU skinning path](dev/vulkan-skinning.md) |
| Directional shadows | VSM by default in RHI lighting; explicit Cascaded mode remains available |
| Local lights | Point/spot lighting and shadow paths; see [physical local lights](physical-local-lights.md) and [point filtering](point-shadow-filtering.md) |
| RHI post-processing | Tone mapping, gamma, FXAA, color grading, chromatic aberration, bloom, [lens flare](LENS_FLARE.md), motion blur, depth of field, TAA, auto exposure, SSAO (including the LSAO alias), [SSGI](SSGI.md), SSR, volumetric fog, scene composite and [DDGI](DDGI.md) |
| Dynamic GI | [DDGI probes](DDGI.md) traced through the voxel scene, and [screen-space GI](SSGI.md); both replace the occluded share of the ambient diffuse light |
| Baked lighting | [Lightmaps](BAKED_LIGHTING.md) for static geometry (shadows and GI), Realtime/Mixed/Baked light modes and a per-scene Realtime/Baked lighting mode; [ambient volumes](ambient-probe-grids.md) for moving objects |
| Voxel scene | Voxelized scene DDGI rays march, with an optional [secondary bounce](vct-secondary-bounce.md); Voxel Cone Traced GI was retired and saved stacks load DDGI |
| Water | [Procedural wave model and water effects](OCEAN_WATER_EFFECTS.md), including foam, ripples and caustics; not a fluid simulation |
| Stylized materials | [Toon shaders](ToonShaders.md) and [outlines](OutlineShaders.md) |
| Upscaling | Optional Vulkan [FSR 2](FSR2.md), [FSR 3.1](FSR3.md) and [DLSS Super Resolution](DLSS.md), subject to build flags, SDKs and hardware. The Spatial setting scales the Game Viewport's render resolution with a bilinear stretch; the standalone runtime renders at native resolution |
| UI | Native runtime UI and RmlUi, rendered through the RHI |

## Environmental lighting and reflection composition

RHI SSAO attenuates diffuse indirect lighting, including light DDGI and SSGI
substitute for it. Direct lighting, emission and environmental
specular remain unchanged. A scene without diffuse indirect lighting can show
occlusion in **AO only** while its lit scene remains unchanged.

The RHI standard and shader-graph surface paths use the same split-sum GGX
response for physical sky and captured reflection lighting. Nonmetals retain
dielectric specular reflections. Diffuse probe grids replace diffuse irradiance
without discarding sky specular; local captures blend diffuse and specular
separately, retaining normalized overlap weights and box-projected reflections.

Physical sky specular uses a packed 64-pixel cubemap with seven GGX roughness
levels and 64 convolution samples. The existing diffuse quadrature occupies the
last atlas row. The atlas regenerates when sky parameters change; unchanged
skies reuse it. Near-mirror surfaces use the analytic sky directly. The reference
sky diagnostic evaluates convolution directly instead of using the atlas.
Sky atlas filtering crosses cube-face edges explicitly. Finite atlas resolution
and convolution samples remain approximations, particularly around narrow
atmospheric features.

SSR retains environmental specular in a separate HDR surface attachment, allocated
when SSR or surface diagnostics require it. Its trace stores a signed lighting
correction, using per-channel hit coverage and the shared integrated material
response. Both the full-resolution path and bilateral reduced-resolution resolve
replace the covered fraction of sky/probe specular. Misses and screen-edge
fades retain the fallback; diffuse light, emission and direct highlights remain.
The trace samples the view-visible GGX normal distribution, keeping ray weights
bounded at grazing angles. The default **Stochastic** technique traces one ray
per half-resolution pixel, re-weights neighbouring rays by each pixel's BRDF (ray
reuse) and accumulates the result in its own reflection history, reprojected
along surface motion or reflection parallax and clipped to the current
neighbourhood; a static view settles within about 16 frames. The **Reference**
technique traces up to 16 rays per pixel and filters the signed correction
horizontally at trace resolution, then vertically while upsampling and
compositing. Its Gaussian footprint grows with roughness (up to 16 trace pixels
per axis); depth-plane, normal and material weights protect surface edges.
Smooth receivers retain bilinear reconstruction. The reference is spatial
filtering with stable samples, independent of TAA, with no reflection history or
motion ghosting. The internal full-resolution comparison path always uses the
reference technique, unfiltered.
SSR strength is bounded to [0,1] and retains the existing roughness fade. Diffuse
AO excludes environmental specular, so AO cannot invalidate the replaceable
fallback. Directional specular occlusion is not supplied by diffuse AO.

These changes apply to RHI rendering. SSR still cannot discover
occluded or off-screen geometry: local reflection captures, SSR's **Ray Traced**
option and realtime captures cover those cases ([Reflections](REFLECTIONS.md)). Glass keeps its separate refraction/reflection compositor and uses
the same filtered sky fallback.

## Material texture gradients

Surface fragment entry points compute UV and world-position derivatives before
material branches, alpha discard or lighting. Base colour, normal, metallic,
roughness and emission textures use explicit gradients; depth coverage and glass
boundaries use the same sampling convention. This avoids undefined helper-lane
texture LOD at primitive edges, which can otherwise reveal triangulation as
speckled diagonal lines. Mipmapping and minification filtering remain enabled.

## Per-mesh draw limits

Every Mesh component has three limits, for scenes with many small props:

- **Cast Shadows** turns the mesh's shadow off in every shadow pass.
- **Draw Distance** is the furthest distance, in metres, at which the mesh is drawn.
- **Shadow Distance** is the furthest distance at which it casts a shadow. Its default and that of Draw Distance is 0,
  which means no limit.

Set them on the prefab so that every instance shares them. A small object's shadow stops being visible long before the
object does, so a short Shadow Distance usually saves the most.

## Directional shadow behavior

New lights and lights without an explicit saved method use VSM. Saved Cascaded
selections remain Cascaded. Active VSM allocates and samples no cascade maps;
missing fine pages use resident coarser VSM coverage. The fixed page pool and
update budgets can produce coarse or delayed shadows while pages warm up.

Unsupported VSM capabilities, missing shaders and shadow-casting vertex-deforming or masked shader graphs report
unavailable directional shadows; such graphs can still receive shadows (turn Casts Shadow off) while the coverage
depth prepass holds every receiver. Excessive caster draw chunks first cull rigid casters out of shadow reach, then fall back to
cascaded shadow maps for that frame (see virtual-shadow-maps.md).
They do not automatically select cascades. Opaque fragment-only graphs and
standard texture-masked materials are supported. Select Cascaded explicitly for
scenes requiring that compatibility path. See [VSM defaults](VSM_DEFAULT.md) and
[virtual shadow maps](virtual-shadow-maps.md).

## Validation and diagnostics

Use the [Profiler](PROFILER.md), [geometry diagnostics](GEOMETRY_PROFILING.md)
and effect-specific references to inspect the active path and unavailable-feature
reasons. Editor hosts retain rendering diagnostics; standalone hosts disable
Vulkan timestamp/scope profiling automatically.
GPU parent scopes include their child scopes and should not be summed together.

Test the intended backend, optimized configuration and exported build. Existing
regression tests and historical performance captures describe specific workloads;
they do not establish feature parity or performance on every GPU.

A new post-process effect needs one entry in the
[effect registry](../engine/render/src/postprocess/PostProcessEffectFactory.cpp): its type
name, pipeline stage and a one-line description. The Post Process Editor, presets and the
camera inspector pick it up from there. The stage must match `StageFor` in `BasicRenderer.h`;
`PlutoGERhiPostProcessAdapterTests` checks this.

Implementation entry points: [render build](../engine/render/CMakeLists.txt),
[post-process adapters](../engine/render/src/RhiPostProcessAdapter.cpp),
[RHI scene renderer](../engine/render/src/RhiSceneRenderer.cpp),
[renderer](../engine/render/src/BasicRenderer.cpp), and
[test registration](../tests/CMakeLists.txt).
