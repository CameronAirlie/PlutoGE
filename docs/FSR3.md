# Vulkan AMD FidelityFX Super Resolution 3.1

PlutoGE integrates AMD FidelityFX Super Resolution 3.1 (FSR 3.1.6, from AMD FSR
SDK 2.4.0) as a vendor-neutral Vulkan temporal upscaler. Like [FSR 2](FSR2.md),
it runs on AMD, NVIDIA and Intel Vulkan hardware. Compared with FSR 2.2 it
reconstructs thin and moving detail with less ghosting and shimmer.

FSR 3.1 is only the upscaler. AMD's frame generation is not integrated.

## Build setup

FSR 3.1 is enabled by default on Windows (`PLUTO_ENABLE_FSR3=ON`). It works
independently of `PLUTO_ENABLE_FSR2` and DLSS, so a build can offer all three.

AMD ships FSR 3.1 only as signed DLLs behind its FidelityFX API (`ffx_api`), so
nothing is compiled or linked from the SDK. At configure time, CMake downloads
these files from the pinned SDK commit into `_deps/fsr_sdk-src`, checking each
file's SHA-256:

- four C headers (`ffx_api.h`, `ffx_api_types.h`, `vk/ffx_api_vk.h`, `ffx_upscale.h`),
- `amd_fidelityfx_loader_vk.dll` (39 KB) and `amd_fidelityfx_upscaler_vk.dll` (36 MB),
- AMD's license.

The full SDK repository is over 500 MB, which is why the files are fetched one by
one. To build offline, set `PLUTO_FSR3_SDK_ROOT` to a local AMD FSR SDK 2.x tree.
To build without FSR 3.1, configure with `-DPLUTO_ENABLE_FSR3=OFF`.

The editor, runtime and Vulkan test executables copy both DLLs beside themselves
after each build. A project export copies them beside the game executable with
the runtime's other DLLs, which adds about 36 MB to a game build. `cmake --install`
also places AMD's license at `Licenses/ThirdParty/FSR3-LICENSE.md`; include it when
you redistribute a game.

## Project configuration

In **File > Project Settings > Rendering**, choose **FSR 3.1** as the upscaler
and select a quality mode. The project file stores it as:

```text
RUNTIME_UPSCALER	FSR3
RUNTIME_UPSCALER_QUALITY	Quality
```

Games can offer it from a settings menu as `TemporalUpscaler.Fsr3`; see
[UPSCALER_SETTINGS.md](UPSCALER_SETTINGS.md). Benchmarks and the scene capture
tool accept `--upscaler=fsr3` and `--upscaler fsr3`.

Quality modes use AMD's ratios, the same as FSR 2: Quality 1.5x, Balanced 1.7x,
Performance 2x and Ultra Performance 3x per axis. **DLAA** runs FSR 3.1 at native
resolution as anti-aliasing only. The advice in [FSR2.md](FSR2.md) about choosing
a mode from the output height applies equally.

## Runtime loading and version selection

The first time a view asks for FSR 3.1, the Vulkan device:

1. Checks that both DLLs sit beside the executable and carry a valid Authenticode
   signature from Advanced Micro Devices (revocation is not checked, so this never
   waits on the network).
2. Loads `amd_fidelityfx_loader_vk.dll` by full path, never from the working
   directory or `PATH`. The loader then loads the upscaler DLL from the same folder.
3. Asks the runtime which upscaler versions this adapter offers, and pins every
   context to the newest **3.1.x** version. The log records the choice, for example
   `AMD FSR: using 3.1.6 (available: 3.1.6, 2.3.4)`.

Pinning matters because the same upscaler DLL also contains FSR 4. Without a
version override, AMD's runtime picks the newest version it can run, which on
RDNA 2 and newer GPUs would replace the technology the project chose. If AMD's
driver offers a newer 3.1.x version, PlutoGE uses that one.

Projects that never select FSR 3.1 never load the DLLs. If anything fails, the
upscaler reports a reason and the view falls back to native rendering with the
renderer's TAA, as with any unsupported upscaler. The viewport **Quality** popup
shows the reason. Possible reasons include a missing DLL, a failed signature
check, or a runtime that offers no 3.1 version for the adapter.

Diagnostic environment variables:

| Variable | Effect |
| --- | --- |
| `PLUTOGE_DISABLE_FSR3=1` | Never loads AMD's runtime; FSR 3.1 reports itself unavailable. |
| `PLUTOGE_FSR3_DEBUG=1` | Enables AMD's input checker; its warnings are written to stderr as `AMD FSR 3.1 warning: ...`. |

## Frame contract

FSR 3.1 consumes exactly what FSR 2 does (see [FSR2.md](FSR2.md#frame-contract)):
jittered HDR colour, inverted D32 depth, normalised unjittered motion vectors,
pre-exposure, reset state, and a full-resolution RGBA16F storage output. It
applies the same motion-vector sign and scale conversion. Points specific to
FSR 3.1:

- **Layouts.** All inputs, including depth, are transitioned to
  `SHADER_READ_ONLY_OPTIMAL` before dispatch, as AMD's Vulkan backend expects.
- **Sharpening** is the renderer's `UpscalerSharpening` pass, as for every
  technology. FSR 3.1's own RCAS is disabled for the reasons given in FSR2.md.
- **Reactive mask.** When translucency is composited before the upscale, the
  adapter generates a reactive mask with AMD's recommended settings, as the
  FSR 2 adapter does.
- **Dynamic resolution.** Each viewport's context is created for the frame's
  maximum render size, and survives render sizes below it.
- **Device features.** AMD's Vulkan backends choose FP16 and wave64 shader
  variants from what the adapter supports. The device therefore enables
  `shaderFloat16`, `shaderInt16`, `subgroupSizeControl` and
  `computeFullSubgroups` where available, whenever FSR 2 or FSR 3.1 is built in.

## Orthographic cameras

FSR 3.1's API has no way to describe an orthographic camera, and AMD's signed
DLLs cannot be patched the way PlutoGE's FSR 2 build is. `RhiSceneRenderer`
therefore declines FSR 3.1 for orthographic views: they render at native
resolution, with native TAA if the view's post-processing has it. Status reason:
"FSR 3.1 does not support orthographic cameras; rendering at native resolution".
When the camera returns to perspective, FSR 3.1 resumes with fresh history.
Projects with orthographic gameplay cameras should use FSR 2.

## Tests

`PlutoGEVulkanFsr3Tests` (`PlutoGEVulkanRhiTests --fsr3-only`, label `gpu`)
runs the FSR 2 accumulation, motion and reactive-mask regressions through
FSR 3.1:

- stationary detail with GI history,
- moving and reordered edges,
- a translucent object leaving no trail,
- the orthographic fallback and perspective resume.

`PlutoGETemporalUpscalerChoiceTests`, `PlutoGERhiTypesTests` and
`PlutoGEModelAssetTests` cover the enum, its fallback on non-Vulkan devices and
the project round trip.
