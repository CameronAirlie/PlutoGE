# Content packaging plan: smaller builds, patchable content, obscured assets

Status: implemented (2026-11-30). The proposal below is as written; this section records the decisions, what was built
and where it differs. [CONTENT_PACKS.md](../CONTENT_PACKS.md) documents the result.

## Implementation status

Decisions: encryption off by default; mods supported (name tables and `.plutomounts` stay in Shipping, no signing);
shader-graph variants compiled at export; distribution both through Steam (stable layouts) and directly (patch packs).

| Phase | Built | Notes |
| --- | --- | --- |
| 1. Build folder | `ExportTarget` (`assets/ExportPolicy.h`), `PackagingSettings.h`; one .NET framework by roll-forward rules; Vulkan builds ship SPIR-V only; DLSS optional (`PACKAGING_DLSS`); no `.glsl.raw`, managed XML or Shipping PDBs | Pruned export is still a project choice, not the Shipping default: scripts can load assets by path |
| 2. Cooked-only content | Cooked-only textures (`TextureFileVersion::Cooked`, `TextureBlockDecoding.h`), packaged model imports (`import/PackagedMeshes.h`), export cook steps (`ExportCookSteps.h`) | Fixed on the way: lightmaps never loaded from packs (`std::ifstream`), and the shipped `.pmesh` caches were never used (path and time keyed) |
| 3. Format 3 | zstd, deduplication, hashed index with name table, stable layout instead of a separate layout file (the previous pack is the layout), parallel compression, `--pack-info`, `--pack-diff` | |
| 4. Binary formats | `platform/ContentText.h`: one reversible tokenised encoding for every engine text format, decoded by the content layer | Not per-type binary schemas: parsers are unchanged, so loading speed is the same as text |
| 5. Patches and groups | `platform/ContentPatching.h`, `--make-patch`, Build > Create Patch, `PACKAGING_GROUP`, version-checked mounting | Cooked forms of a group's assets stay in the base pack |
| 6. Obscurity | ChaCha20 encryption of index and blocks, key embedded in the game's executable, game scripts loaded from memory, shader graphs precompiled (no Slang or shader sources ship) | ChaCha20 (RFC 8439) instead of AES-GCM: portable and fast without OS or hardware crypto, no new dependency; integrity stays with CRCs. Signing not built (mods) |

RocketLeg after all phases (Development profile, DLSS kept): build folder 650 MB to 203 MB; content pack 53 MB to 27 MB
(zlib to zstd 19, without the 67 MB source texture and source models); arena load 1 s faster (no run-time model import);
an unchanged rebuild is byte-identical; a patch between two real builds was 3.2 MB.
Related: [CONTENT_PACKS.md](../CONTENT_PACKS.md) (format v2), [TEXTURE_COMPRESSION.md](../TEXTURE_COMPRESSION.md)
(cooking, source index), [ASSET_IDENTITY_AND_OWNERSHIP.md](ASSET_IDENTITY_AND_OWNERSHIP.md).

## Goals

1. **Space.** Ship what the runtime reads, once, compressed well.
2. **Updates.** A content change downloads in proportion to what changed, through Steam or our own patch packs, and
   patches can add, replace and remove assets.
3. **Obscurity.** A player who opens the game folder sees no asset names, project layout, source files or readable
   text formats. This is a deterrent, as in every engine that ships its key with the game; it is not DRM.

## What a build holds today

RocketLeg, 650 MB on disk:

| Item | Size | Read by the game? |
| --- | ---: | --- |
| `DotnetRuntime/` | 445 MB | One runtime of the six copied: export copies every installed `Microsoft.NETCore.App` (8.0.28, 8.0.34, 9.0.17, 9.0.23, 10.0.9, 10.0.15) |
| `Shaders/` | 78 MB | `.spv` (49 MB) yes. `.glsl.raw` (14 MB) never; `.glsl` (14 MB) only by OpenGL projects; `source/` (1.4 MB) for runtime shader-graph variants |
| `nvngx_dlss.dll` + Streamline | 59 MB | Only when the game offers DLSS (RocketLeg's upscaler is None) |
| Slang compiler DLLs | 39 MB | Only to compile shader-graph variants at run time |
| `RocketLeg.exe` | 15 MB | Yes |
| `RocketLeg.plutopack` | 53 MB | See below |

Inside the pack, 180 files, 217 MB decoded:

| Content | Decoded | Stored | Notes |
| --- | ---: | ---: | --- |
| Source textures (`.tga`) | 134 MB | 28.8 MB | Two byte-identical 67 MB copies of one texture, both shipped beside its cooked BC copy (11 MB) |
| Lightmap | 27 MB | 9.2 MB | |
| Scenes (text) | 15 MB | 4.5 MB | Human-readable `PROPERTY` lines |
| Cooked meshes (`.pmesh`, `.plutomesh`) | 23 MB | 4.5 MB | Shipped beside their source `.glb` files (4.7 MB) |
| Managed code | 1.2 MB | 0.5 MB | Includes `.pdb` and the ScriptCore `.xml` documentation |
| Materials, project, manifests | small | small | Plain text; the index names every file: `Assets/SourceModels/...`, `.plutoge-cache/...` |

## Findings

**Space**
- Export bundles every installed .NET runtime (`CopyBundledDotnetRuntime` copies the whole `shared/Microsoft.NETCore.App`
  directory): 370 MB of the 445 MB is runtimes the game never loads.
- The cooker copies sources unchanged and the runtime still treats them as authoritative: textures fall back to decoding
  the source (`Texture::SetPixelSource`, unindexed samplings, other compression policies), so sources and cooked copies
  both ship.
- No deduplication: identical payloads are stored once per path.
- zlib at its fastest level. Measured on this pack's content (per 256 KiB block, as the format compresses):

  | Codec | All content | + dedup | + dedup, no source images/models/PDB/XML |
  | --- | ---: | ---: | ---: |
  | zlib-1 (today) | 67.2 MB | 49.4 MB | 29.8 MB |
  | zstd-3 | 46.1 MB | 34.5 MB | 21.8 MB |
  | zstd-19 | 36.4 MB | 27.4 MB | **17.6 MB** |

  zstd-19 decoded at 869 MB/s against zlib's 795 MB/s here (single thread, Python bindings): smaller and no slower to
  load. Its cost is cook time (171 s for this pack at level 19 on one thread; parallel per block it is seconds).
- Shaders, DLSS and the Slang compiler are copied whether the project uses them or not.

**Updates**
- `.plutomounts` layering exists (replace/add, ordered), but there is no patch generator, no deletion, no version
  check between a patch and the content it patches, and patches are listed by hand.
- Every export rewrites the pack in sorted path order. Block reuse avoids recompressing unchanged blocks, but an added
  or resized asset shifts every later offset. Steam's delta works on roughly 1 MB chunks and recommends per-asset
  compression and stable layouts for exactly this reason.

**Obscurity**
- The index stores every path in plain UTF-8, and `--pack`/`ExtractTo` plus the documented format make extraction trivial.
- Scenes, materials, the project manifest and the asset ID manifest are readable text.
- Source files ship, so a player gets the original art, not just the runtime form.
- Managed DLLs, PDBs and XML docs are written to `%TEMP%/PlutoGE/Content/<pack>-<stamp>/` at every launch (and left
  there after a crash), where they decompile to near-source C#.

## How other engines do it

| | Unreal (IoStore) | Unity (Player / Addressables) | Godot (PCK) | PlutoGE today |
| --- | --- | --- | --- | --- |
| Content shipped | Cooked, platform-specific binary only | Serialized binary objects; sources never ship | Imported resources (`.ctex`, binary `.scn`/`.res`); text can be converted to binary | Sources plus cooked copies, text formats |
| Container | `.utoc` (index) + `.ucas` (chunks); `.pak` for loose files | Archives (`.assets`, `.resS`, bundles) | `.pck` | `.plutopack` |
| Addressing | Chunk IDs from package IDs; path directory index optional | Object IDs, catalog maps addresses | Paths | Plain paths |
| Compression | Per block (Oodle or zlib), per chunk choice | LZ4/LZ4HC per chunk | Per file (zstd option) | zlib-1 per 256 KiB block |
| Encryption | AES-256 per container, key in the executable | None built in (custom providers) | AES-256, key compiled into custom export templates | None (v1 XOR was dropped) |
| Integrity / tamper | Optional RSA-signed `.sig` per pak | Hashes per bundle | MD5 check of encrypted data | CRC32 per block (damage only) |
| Patching | `_P` patch paks mounted with higher priority; chunked installs and DLC | Addressables content update: catalog + changed bundles | `load_resource_pack` overlays | `.plutomounts`, hand-made, no deletes |
| Code | Native | IL2CPP (native) or Mono DLLs | GDScript bytecode in PCK (encryptable) | .NET DLLs extracted to `%TEMP%` |

Common to all three: **only the cooked runtime form ships**, content is **addressed by ID or hash** rather than a
readable path, **compression is per block or chunk** (good for streaming and for store deltas), **encryption is optional
and the key ships with the game**, and **patches are separate containers mounted over the base** with a priority order.

## Target design

The pack keeps its strengths (random-access blocks, verification, atomic writes, overlays) and gains:

1. **Cooked-only content.** The cook writes runtime formats: compressed texture mip chains (BC, plus an RGBA8 chain only
   for textures sampled exactly), cooked meshes, binary scenes, materials and prefabs, and the lightmap. Sources stay in
   the project. The runtime loads cooked records by asset ID and never needs the source.
2. **Container format v3.**
   - **Index keyed by 64-bit path hashes** (case-folded, normalized). An optional name table maps hashes back to paths
     for development builds and tools; Shipping builds omit it.
   - **Content-addressed payloads**: entries point at a payload by its hash, so identical files are stored once.
   - **Per-payload codec**: zstd (level chosen by build profile) for most data, raw for already-compressed data
     (audio, BC blocks where zstd gains nothing). Keep zlib decode for v2 packs.
   - **Stable, delta-friendly layout**: payloads are ordered by a layout file the cook keeps between builds. Unchanged
     payloads keep their order, new ones are appended, removed ones leave holes until a compaction. Each payload starts
     on a 4 KiB boundary, so a change does not shift its neighbours' chunks.
   - **Optional encryption** of the index and payload blocks with AES-256-GCM (one nonce per block derived from its
     payload hash and index, so an unchanged block encrypts identically and Steam deltas still work). The key is
     embedded in the executable and obfuscated: a deterrent, like Unreal's and Godot's.
   - **Header metadata**: content version, the base version a patch applies to, content group, and a hash of the index.
3. **Patches.**
   - `--make-patch <old cook manifest> <new cook>` writes a pack holding new and changed payloads plus tombstones for
     removed paths.
   - Packs are discovered by name (`Game.plutopack`, `Game_P1.plutopack`, `Game_P2.plutopack`, ...). Each patch checks
     its base version, so a patch for another build fails clearly instead of loading mismatched content.
   - `.plutomounts` stays for explicit ordering and mods.
4. **Content groups.** Assets can be tagged with a group (base, a DLC, optional high-resolution textures), cooked into
   separate packs, and mounted when present. This is the Addressables/chunk model, and it is also how optional
   downloads and DLC ship.
5. **Code.** Load the game assembly from memory (`AssemblyLoadContext.LoadFromStream`) instead of writing it to
   `%TEMP%`; ship PDBs and XML only in Development builds. IL obfuscation is a separate, optional build step.
6. **Build folder.** Copy one .NET runtime (the version the game's `runtimeconfig.json` resolves to), only the shader
   formats the project's graphics API reads, and the DLSS and Slang binaries only when they are used.

## Plan

Each phase ships on its own and is measured before the next starts.

### Phase 1: build-folder trimming (no format change)

- Bundle one .NET runtime: resolve the version from the script assembly's `runtimeconfig.json` roll-forward rules and
  copy that `Microsoft.NETCore.App` directory and its `hostfxr` only. Fail the export if no compatible runtime is installed.
- Shaders: never copy `.glsl.raw`; copy `.glsl` only for OpenGL projects (or when an OpenGL fallback is enabled).
- Copy DLSS/Streamline only when the project's upscaler options include DLSS.
- Shipping profile: leave out `.pdb`, `.xml` and the script SDK.
- Tests: an export test asserting the file list per profile and graphics API; a launch smoke test of the trimmed build.
- Expected: RocketLeg 650 MB to about 195 MB (about 250 MB if the game offers DLSS).

### Phase 2: cooked-only textures and models

- Cook every material texture into a self-sufficient record (all mips, format, colour means, sampling policy), keyed by
  asset ID; an RGBA8 mip chain for textures sampled exactly (terrain layers, impostor atlases, shader-graph data).
  Cook one record per supported compression family (BC now; ASTC later for other platforms).
- Runtime: load textures from cooked records; the source fallback becomes a development-only path behind a flag.
- Leave source images and source models out of the pack when every reference resolves to a cooked form; the cook fails
  if a runtime path still asks for a source.
- Make pruned export (`BUILD_USED_ASSETS_ONLY`) the default for Shipping.
- Tests: a packed RocketLeg and SurvivalGame run with source files absent; image comparisons against the source path.
- Expected: RocketLeg's pack about 53 MB to about 25 MB with zlib.

### Phase 3: pack format v3

- Hashed index with optional name table, content-addressed payloads, per-payload codec, zstd, 4 KiB payload alignment,
  header metadata. Readers keep v2 support; `--pack-version` advertises v3 so the editor never pairs a v3 pack with an
  older runtime.
- Persistent layout file per build output so unchanged payloads keep their positions; compaction when holes pass a
  threshold (and on a clean Shipping build).
- Parallel per-block compression in the cook (zstd level per profile: fast for Development, high for Shipping).
- Tools: `--pack-info` (sizes by group and extension, as used for this plan) and `--pack-diff` (what changed between two
  packs, and the expected download size).
- Tests: extend `PlutoGEContentPackTests` (hash lookup, dedup, codecs, alignment, layout stability across rebuilds,
  v2 compatibility) and a delta test that changes one asset and measures changed 1 MB chunks.
- Expected: RocketLeg's pack about 25 MB to about 15-18 MB; a one-asset change touches a few chunks, not the rest of
  the file.

### Phase 4: binary cooked formats

- Binary forms for scenes, prefabs, materials, particle systems and the project/catalog manifests, written by the cook
  and read through the same deserializers (the editor keeps text).
- Strip editor-only data (tags such as `generated`, editor state, names that runtime code never queries).
- Tests: round-trip each asset type through text and binary; load-time comparison (binary scenes should parse faster).

### Phase 5: patches and content groups

- `--make-patch`, tombstones, base-version checks, `_P<n>` discovery, priority rules shared with `.plutomounts`.
- Content groups in the asset inspector and project settings; one pack per group; optional groups mount when present.
- Editor: "Build Patch" against a previous build's cook manifest, which the export keeps beside the build.
- Tests: apply, stack and remove patches; a mismatched base fails with a clear message; groups mount independently.

### Phase 6: obscurity

- AES-256-GCM encryption of the index and payload blocks, enabled per build profile, key generated per project and
  embedded in the exported executable (obfuscated), never stored in the pack.
- Managed assemblies loaded from memory; nothing written to `%TEMP%`.
- Optional: pack signing (Ed25519 over the index hash) for tamper detection and mod policy.
- Tests: encrypted packs round-trip; a wrong key or modified block fails verification; no files appear in `%TEMP%`.

## Expected result for RocketLeg

| | Today | After phase 1 | After phases 2-3 |
| --- | ---: | ---: | ---: |
| Build folder | 650 MB | about 195 MB | about 160 MB |
| Content pack | 53 MB | 53 MB | about 15-18 MB |
| Readable names and text in the pack | yes | yes | names hashed (phase 3), binary formats (phase 4), encrypted (phase 6) |

The remaining build is mostly the .NET runtime (about 75 MB), SPIR-V (49 MB, which could also move into a pack and
compress), the Slang compiler (39 MB, removable if shader-graph variants are compiled at cook time) and the executable.

## Decisions to make

1. **Encryption on by default for Shipping?** It costs little (AES-NI decrypts at several GB/s), but it makes support
   and modding harder. Suggested: off by default, one checkbox per profile.
2. **Mod support.** If players should mod the game, keep the name table and `.plutomounts` in Shipping and skip
   signing; otherwise strip both.
3. **Precompiled shader-graph variants.** Compiling every graph variant at cook time removes 39 MB of Slang DLLs and the
   shipped shader sources, but every variant a material can reach must be known at cook time.
4. **Distribution channel.** If Steam is the main channel, its own chunking handles updates and phase 5 matters most
   for DLC and optional content. If builds are distributed outside Steam, the patch generator is the update mechanism.

Sources for the engine comparison: [Steamworks: Uploading](https://partner.steamgames.com/doc/sdk/uploading),
[Unreal: Zen Loader](https://dev.epicgames.com/documentation/en-us/unreal-engine/zen-loader-in-unreal-engine),
[Godot: Compiling with PCK encryption key](https://docs.godotengine.org/en/4.4/contributing/development/compiling/compiling_with_script_encryption_key.html).
Unity's archive compression (LZ4/LZ4HC) and Addressables content updates are from its manual and were not re-checked here.
