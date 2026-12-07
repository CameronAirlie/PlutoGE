# OpenGL backend removal

Done 2026-12-07. Vulkan is now the only graphics backend. This note records what
went and what is left to clean up. The earlier
[legacy OpenGL removal plan](legacy-opengl-removal-plan.md) covered the older
render-pass pipeline; this change removes the OpenGL RHI backend itself.

## What changed

- **RHI**:
  - `OpenGLDevice` and `NormalizeOpenGLShader.cmake` are deleted.
  - `GraphicsApi` has one value, `Vulkan`, which keeps its stored value of 1.
  - `GraphicsPipelineDescriptor::ShaderCode` holds SPIR-V only.
  - `CreateRenderDevice` no longer falls back to OpenGL.
- **Shaders**: `PlutoGERhiShaders` compiles Slang to SPIR-V only. Exports never ship
  `.glsl`, `.glsl.raw` or `.stamp` files.
- **Projects**: any `GRAPHICS_API` value in a manifest loads as Vulkan, and saving
  writes `Vulkan`. The editor's Graphics API setting and its host restart are gone.
- **Platform**:
  - `WindowClientApi`, `EnsureOpenGLContextCurrent` and the glad library are gone.
  - Every window is created with `GLFW_NO_API`.
- **Editor**:
  - The OpenGL compositor is gone.
  - The editor UI tests (profiler, foliage, input mapping, mesh, post-process,
    theme, outfit and detail grass inspectors) draw through a CPU ImGui backend,
    `tests/ImGuiSoftwareRenderer.h`, so they need no GPU.
- **Runtime profiler**: `RuntimeProfiler` presents its window through the game's
  `VulkanDevice` on its own swapchain. Its submissions and presents take
  `VulkanDevice::LockQueue`. It does not create a second device, because each
  `VulkanDevice` loads volk's global function pointers for itself.
- **Tests**:
  - The OpenGL test executable and its `--opengl` CTest variants are removed. Every
    mode they ran still runs on Vulkan, except two:
    - `--ssr-project-snapshots`, a diagnostic.
    - `--vct-secondary`, which `--vct-world-cache` covers.
  - Added `PlutoGEVulkanPreparedNormalMipsTests`.

## Retired checks

- The VCT probe-update, stationary-lighting and emission-coverage checks drove
  the shaders through raw OpenGL (`VctProbeCacheChecks.h`,
  `VctEmissionCoverageChecks.h`). `PlutoGEVctShaderTests` now checks only the CPU
  probe schedule.
  - **Follow-up:** port these checks to `VulkanDevice`. `ReadTextureRgbaFloat`
    covers the readbacks. Both headers were deleted in c6bf1e75; restore them
    with `git show 68e56424:tests/VctProbeCacheChecks.h` (and
    `VctEmissionCoverageChecks.h`) as the starting point.
- The editor loading-screen pixel checks only ran on OpenGL.

## Follow-ups

These are workarounds for OpenGL limits that can now be removed:

- **`flipY`.** Every present and shadow path now passes `true`. Remove the
  parameter, and the `shadowFlipY` and shader flip terms it feeds. Assessed
  2026-12-07: about 190 uses in 76 files, most of them `flipY` and
  `zeroToOneDepth` lanes in the parameter blocks of about 50 shaders. Removing
  them changes those blocks' layouts and the C++ structs that fill them. The
  constant uniforms cost nothing measurable, so this is cleanup only. Do it as one
  pass on its own, with the full Vulkan render test set, and combine it with the
  clip-depth item below because both touch the same blocks.
- **32-sampler budget.** Lit fragment shaders keep to 32 samplers. Because of that:
  - The distant sun-occlusion layers are read per vertex (`SurfaceSunOcclusion.slang`).
  - The cloud shadow map shares the sky atlas.
  - Terrain layers flatten their textures.

  Vulkan's limits are far higher, so these can move back to per-pixel or to
  separate textures where that improves quality.
- **Slot equals binding.** Set-0 texture slots equal their bindings
  (`BasicRenderer.h`: lightmap atlas 42, fog scattering 43, sun occlusion 46/47)
  because OpenGL mapped set-0 bindings to texture units. Nothing requires this now.
- **Float-only vertex attributes.** Native UI `DrawVertex` keeps float-only
  attributes; packed colours would halve its size.
- **Non-zero-to-one clip depth.** `UsesZeroToOneClipDepth` is always true. The
  branches that handle the other convention (point light depth range, projection
  remap in `RhiSceneRenderer`) are dead code.
- **Historical docs.** Dated validation notes in `docs/` still mention OpenGL runs;
  they are records and were left alone.
