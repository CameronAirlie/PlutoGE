# Continuous integration

`.github/workflows/ci.yml` builds the engine and runs the tests on every push to `main`, every pull request, and on
demand (Actions > CI > Run workflow).

| Job | Runner | Tests |
| --- | --- | --- |
| `windows` | GitHub-hosted `windows-2022`, no GPU | Every test not labelled `gpu` or `known-failure` |
| `windows-gpu` | Self-hosted, labels `self-hosted, windows, gpu` | Every test not labelled `known-failure` |

The hosted job installs Slang (`SLANG_VERSION` in the workflow, the same release as local builds) and the .NET 8 SDK.
It builds with FSR 2 but without Streamline, because the Streamline SDK is a large download and only NVIDIA GPUs use
it. FetchContent sources are cached between runs.

## Labels

Labels are set at the end of `tests/CMakeLists.txt`:

- **`gpu`** (`PLUTO_GPU_TESTS`): the test needs a Vulkan device and fails without one. The list was measured on
  2026-12-07 by running the suite with `VK_DRIVER_FILES` and `VK_ICD_FILENAMES` pointing at a missing file. Label any new
  test that creates a device. Tests that return 77 when they find no device are reported as skipped and need no label.
- **`known-failure`** (`PLUTO_KNOWN_FAILING_TESTS`): tests that already failed when CI was added. Skipping them keeps a
  red run meaningful. Remove a test from the list once it is fixed. Run them with
  `ctest -C Release -L known-failure --output-on-failure`.

To check a change the way the hosted job does, on a machine with a GPU:

```powershell
$env:VK_DRIVER_FILES = 'C:\none.json'; $env:VK_ICD_FILENAMES = 'C:\none.json'
ctest --test-dir out/build/msvc17 -C Release -LE "gpu|known-failure" -j 4
```

## Known failures (2026-12-07)

None of these involve the removed OpenGL backend. Each failed in a full run on this date.

| Test | Failure | Likely source |
| --- | --- | --- |
| `PlutoGERhiPostProcessAdapterTests` | exit 12: a legacy height-fog packet's volumetric distance | fog moved to scene components on the `volumetric-fog-components` branch |
| `PlutoGEShaderSizeBudgets` | `Glass.fragment.spv` 895,640 bytes against a 798,720 budget (12% over) | transparent fog scattering volume work |
| `PlutoGEWindowClientApiTests`, `PlutoGEWindowResizeTests` | exit 26: raw mouse motion is off while the cursor is locked | the relative-mouse input change in 16d5956d; the test still expects raw motion |
| `PlutoGEMaterialReloadTests` | "Importer/cache lost emissive texture or UV set" | glTF import (texCoord UV sets, material identity) |
| `PlutoGEFoliageEditingTests` | "Not a serialized property: CollisionShape" | foliage collision serialization |
| `PlutoGESceneEditHistoryTests` | "HeightSamples moved in the property order" | terrain property order |
| `PlutoGEBakedLightingTests` | "sphere lightmap UVs leave 0..1 or collapse" | lightmap UV generation |
| `PlutoGEVulkanDdgiTests` | "cascades did not extend the volume" | long-standing; listed since 2026-11-03 |

## Self-hosted GPU runner

1. On a Windows machine with a Vulkan GPU, install Visual Studio 2022 (C++ workload), the .NET 8 SDK and Slang (with
   `slangc` on `PATH`).
2. Add a runner (repository Settings > Actions > Runners > New self-hosted runner) and give it the labels `windows` and
   `gpu`. Run it as a normal user, not as a service: Windows services have no desktop, so tests that open windows fail.
3. Set the repository variable `PLUTO_GPU_RUNNER` to `true` (Settings > Secrets and variables > Actions > Variables).

Without the variable the GPU job is skipped, so forks and clones without a runner still get a green hosted job.

A full GPU run takes about 4 minutes of tests on an RTX-class desktop, plus the build.
