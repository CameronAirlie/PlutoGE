# Texture streaming

Block-compressed material textures keep only the mip levels their draws need, within a memory budget. A texture seen
up close gets its full resolution. One far away, or off screen when memory is short, keeps its smaller levels only.
It is **off by default**.

## Turning it on

- **Editor:** Project Settings > Rendering > **Texture streaming**. **Streaming budget** sets the video memory it may
  use; Auto sizes it from what the device reports free.
- **Manifest:** `TEXTURE_STREAMING <0|1> <budget MB>` in the `.plutoproject` (`RenderingSettings::textureStreaming`
  and `textureStreamingBudgetMB`). Exported games use the project's choice.
- **Environment, for testing:** `PLUTO_TEXTURE_STREAMING=0` or `1` and `PLUTO_TEXTURE_STREAMING_BUDGET_MB` override the
  project in the editor and the runtime.
- **Code:** `RhiSceneRenderer::SetTextureStreaming` sets every field (bias, minimum size, timings). Renderers that
  receive `SetRenderingSettings` take the project's on/off state and budget from it.

Background: [assessment](dev/texture-streaming-assessment.md). It builds on [texture compression](TEXTURE_COMPRESSION.md),
whose stored chains (the `%TEMP%` cache, or a game's cooked pack) are what streaming reloads levels from.

## What streams

A material texture streams when its upload came from a stored compressed chain, through the source index or a
finished encode. RGBA8 uploads do not stream. Those are textures waiting for their encode, exact uses (shader graphs,
impostor atlases, painted weight maps), terrain layer arrays, and render textures.

## How it works

The policy is in `TextureStreaming.h` (pure functions, `PlutoGETextureStreamingTests`) and the state is in
`RhiTextureStreaming`, one per device like the texture caches.

1. **Demand.** Each `RhiSceneRenderer::Prepare` measures what every visible draw wants. The wanted texels on the
   longer side are the angular diameter of the draw's bounds in output pixels, divided by how much of the texture
   spans the mesh (its UV extent times the material's UV scale), times `demandBias`. A texture tiled four times needs
   a quarter of the texels; a mesh using an eighth of an atlas needs eight times as many. A camera inside the
   bounds, or a draw without bounds, wants everything. Every material texture of the draw takes the largest demand of
   the last half second.
2. **Selection.** Every `updateSeconds` (0.25 s), `SelectStreamingLevels` picks each texture's dropped levels:
   - A texture wanted within `unseenSeconds` (5 s) follows its demand. It gains levels as soon as a draw needs them,
     and gives levels back only when it has two spare, keeping one, so a camera moving to and fro does not swap it.
   - A texture not wanted recently keeps what it has.
   - Over budget, levels are dropped first from the longest-unseen textures, then where one level frees the most
     bytes, down to `minimumSize` (128 texels).
   - The quality setting's texture detail (`TextureResolutionPolicy`) stays a cap: streaming never exceeds it.
3. **Swap.** Each change reloads the stored chain on a worker (`RhiTextureCompression::LoadStored`), at most
   `maxChangesPerUpdate` (16) at a time. Detail additions go first, the most wanted first. When a reload finishes, the
   renderer uploads it without the dropped levels and retires the old upload through the usual residency path
   (`TextureCache::retired`). Finished reloads are handed over together: when every pending one is done, or at most
   every 0.25 s while some still load. Each swap re-prepares the materials sampling it, and with them GI's scene packets
   and the ray-traced scene, so a trickle of single swaps would rebuild those on most frames.

## Budget

`budgetBytes` sets it directly (`PLUTO_TEXTURE_STREAMING_BUDGET_MB`). At 0, the default, it comes from the device:
`IRenderDevice::GetMemoryBudget()` reports the device-local budget and usage (VMA heap budgets, live with
`VK_EXT_memory_budget`, which the Vulkan device now enables when available). Streamed textures may then use what the
device can still allocate plus what they already hold, less `headroomBytes` (256 MB), and never less than
`minimumBudgetBytes` (128 MB).

## Stats

`RhiSceneTimingStats` reports:

- `streamedTextures`
- `streamedTextureBytes` against `textureStreamingBudgetBytes`
- `streamedTextureChanges` (swaps this frame)
- `pendingTextureStreams` (reloads running)

## Not done yet

- **Uploads start at full resolution.** They start at the resolution policy's levels and stream down. Starting small
  and streaming up would cut the load-time peak too.
- **Reloads read whole chains.** Each reload reads a texture's whole stored chain from disk, then drops levels on the
  CPU. Per-level reads from content packs (`Pack::Read` byte ranges) would read only what is kept.
- **Demand is coarse.** It uses each draw's bounds and the mesh's UV extent, not per-triangle UV density. Instanced
  commands use their whole cell's bounds, so they lean towards more detail.
- **Swaps recreate the image.** Each swap is a full new upload. Sparse residency or a min-LOD clamp would avoid that.
  Revisit only if swaps show up in profiles.

## Changing settings

`RhiSceneRenderer::SetTextureStreaming` switching streaming on or off re-uploads material textures. Any other change
(budget, bias, minimum size, timings) applies at the next selection and keeps every registered texture and the loads
in flight.

## Tests

- `PlutoGETextureStreamingTests` (CPU) covers the policy: chain sizes, demand levels, hysteresis, the budget order and
  the projected-size demand (tiling lowers it, atlases raise it).
- `PlutoGEVulkanTextureStreamingTests` (`PlutoGEVulkanRhiTests --texture-streaming`) runs it end to end on the
  device:
  1. A magnified, block-compressed 512x512 texel checker shows its texels.
  2. With a tiny demand bias (a far draw) streaming drops it to a few levels: the pixels turn to the levels' purple
     average and resident bytes fall more than 16 times.
  3. Back near, the levels reload from the compressed store and every byte returns.
