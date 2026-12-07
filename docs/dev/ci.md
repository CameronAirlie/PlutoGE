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

## Known failures

None. `PLUTO_KNOWN_FAILING_TESTS` is empty: the label stays so that a newly broken test can be parked with a row here
while it is fixed, rather than turning every CI run red.

### Fixed on 2026-12-07

| Test | Cause | Fix |
| --- | --- | --- |
| `PlutoGERhiPostProcessAdapterTests` | Test expected the old haze lanes; 969c67bf converts legacy haze on purpose | Test compares against `ConvertLegacyHaze` |
| `PlutoGEShaderSizeBudgets` | `glassAtmosphere` inlined twice in `Glass.fragment` (895,640 bytes) | One call site in `BasicLit.slang` (727,532 bytes) |
| `PlutoGEWindowClientApiTests`, `PlutoGEWindowResizeTests` | Locked cursors read motion through `RelativeMouseInput`, so GLFW raw motion is off by design | Test expects raw motion only without a relative mouse source |
| `PlutoGEMaterialReloadTests` | An emissive map on UV set 1 chose the primary UV set | `SelectGltfPrimaryUvSet` ignores set-1 emission |
| `PlutoGEFoliageEditingTests` | Collision shape properties are written only for Box types | Test uses a Box type |
| `PlutoGESceneEditHistoryTests` | `HoleMask` sits between `HeightSamples` and `MaterialAsset` since 24372344 | Test expects the new order |
| `PlutoGEBakedLightingTests` (sphere UVs) | `Mesh::Sphere` emitted zero-area pole triangles | Pole triangles skipped. Existing bakes of lightmapped built-in spheres need a rebake. |
| `PlutoGEBakedLightingTests` (sky under a box) | Expected < 0.35, but the L1 sky visibility under a 2 m box 1 m up is 0.556, and the bake's denoiser blurs it to 0.77 | Denoised value must sit 0.15 below open floor; an undenoised rebake must match 0.556 |
| `PlutoGEBakedLightingTests` (turned sun) | The test rotated the sun without `LightComponent::Update`, so the light's cached direction never changed | Test updates the light after rotating it |
| `PlutoGEVulkanDdgiTests` | The cascade check measured a whole-image mean that the roof barely affected, so it passed only on voxel rays; the leak guard could never fire on hardware rays | Check masks the floor under a roof in the second cascade; the leak check uses voxel rays |

## Self-hosted GPU runner

1. On a Windows machine with a Vulkan GPU, install Visual Studio 2022 (C++ workload), the .NET 8 SDK and Slang (with
   `slangc` on `PATH`).
2. Add a runner (repository Settings > Actions > Runners > New self-hosted runner) and give it the labels `windows` and
   `gpu`. Run it as a normal user, not as a service: Windows services have no desktop, so tests that open windows fail.
3. Set the repository variable `PLUTO_GPU_RUNNER` to `true` (Settings > Secrets and variables > Actions > Variables).

Without the variable the GPU job is skipped, so forks and clones without a runner still get a green hosted job.

A full GPU run takes about 4 minutes of tests on an RTX-class desktop, plus the build.
