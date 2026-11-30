# Content packs

How an exported game stores its content: what export ships, the pack format, patches and optional content, and
encryption. The reasoning and measurements behind the design are in
[dev/CONTENT_PACKAGING_PLAN.md](dev/CONTENT_PACKAGING_PLAN.md).

## What export ships

`ExportStandaloneProject` (`engine/assets/src/Project.cpp`) builds a game folder:

| File | Contents |
| --- | --- |
| `Game.exe` | The runtime, with the content key written into it when the project encrypts its content |
| `Game.plutopack` | The game's content |
| `Game-<group>.plutopack` | One per content group (see [Content groups](#content-groups)) |
| `Shaders/` | SPIR-V for Vulkan projects, GLSL for OpenGL ones (and shader sources only when shader graphs are not precompiled) |
| `DotnetRuntime/` | The one .NET shared framework the game's scripts run on, and the host resolver |
| DLLs | The runtime's libraries; NVIDIA DLSS and Streamline only with *Include NVIDIA DLSS*; Slang only when shader graphs compile at run time |

`ExportTarget` (`assets/ExportPolicy.h`) decides which runtime files ship, from the project's graphics API, packaging
settings and build profile. The .NET framework is the version the host would choose for
`PlutoGE.ScriptCore.runtimeconfig.json` under its roll-forward policy (`SelectDotnetFramework`); only that framework and
the newest `hostfxr` are copied.

### Cooking

`CookProjectContent` copies the project's assets into a staging folder; the export's cook steps (`ExportCookSteps.h`)
then turn that into what ships, in order:

1. **Material textures** are block compressed into `Cooked/TextureCompression` ([Texture compression: Cooking](TEXTURE_COMPRESSION.md#cooking)).
2. **Source models** (`.glb`, `.gltf`, `.fbx`) are imported into `Cooked/Meshes` (`import/PackagedMeshes.h`): the
   variants a mesh component asks for by its own settings (generated LODs, generated lightmap UVs), and every variant
   the editor's import cache shows the project uses. The game loads these instead of importing at run time. A
   self-contained source the editor has loaded is then left out.
3. **Cooked-only textures.** A cooked texture that only materials (and model packages listing them) reference has its
   source image left out. The game loads it from its cooked record (`TextureFileVersion::Cooked`), and CPU readers get
   pixels decoded from the compressed form (`TextureBlockDecoding.h`): lossy, close to the source. Textures referenced
   by scenes, prefabs, terrain, particle systems or UI keep their sources, because those readers may need exact texels.
4. **Shader graphs.** For Vulkan games (`PACKAGING_PRECOMPILE_SHADER_GRAPHS`, on by default), the specialised shaders
   of every shipped shader graph and the built-in graphs are compiled into `Cooked/ShaderGraphVariants`
   (`PrecompileShaderGraphVariants`), so the game ships neither the Slang compiler (about 40 MB) nor the shader sources.
   The game reads them through its content (`ShaderGraphVariantCache::AddPrecompiledRoot`); a graph without a
   precompiled variant (a material override that changes a graph's structure, a compile failure, which the export
   reports) is drawn by the graph interpreter.
5. **Binary text.** Scenes, prefabs, materials, particle systems, shader graphs and post-process presets are stored as
   binary text (`platform/ContentText.h`, below).

Further steps go in `ExportOptions::additionalCookSteps`. Shipping builds leave out script debug symbols; script XML
documentation and the editor's per-machine import caches never ship.

## Runtime behaviour

The game mounts its packs at a virtual project root (`RuntimeContent::MountProject`, `content::MountGameContent`). Asset
references resolve below that root as in the editor, but `content::InputFile`, `content::ReadFile` and the other content
functions read from the packs. Nothing is extracted, except files .NET must find on disk: `PlutoGE.ScriptCore` and the
runtime configuration and dependency manifests, written to `%TEMP%/PlutoGE/Content/<pack>-<stamp>/` and removed at exit,
plus input mappings, which managed code reads from disk. The game's own script assemblies load from memory
(`RegisterScriptAssemblyImage`, `LoadRegisteredScriptAssembly`); a ScriptCore without those exports falls back to
extracting them.

Code that reads game files must go through the content layer: a `std::ifstream` cannot see inside a pack. Game assets
read through custom C# `System.IO` calls are not virtualized either; use the engine's asset APIs.

## Format version 3

Packs are written in format 3; formats 1 and 2 still read. All integers are unsigned little-endian.

Header (40 bytes): `PLUTOPK3`, version 3, block size (262144), index offset (8), stored index size (8), stored index
CRC32, flags (1: the index is a zstd frame; 2: encrypted).

Payload blocks follow the header; the index is at the end. Each **payload** is one distinct file content (identical
files share it), split into 256 KiB blocks compressed independently, so a read decodes only the blocks it touches. The
index, zstd compressed, holds:

- Metadata: content version, base version (what a patch applies to), content group, the writer's codec and level,
  whether paths are stored.
- Payloads: the first 16 bytes of the content's SHA-256, its size, and each block's offset, stored size, CRC32 of the
  decoded bytes and codec (raw, zlib or zstd).
- Entries: each path's 64-bit hash (FNV-1a of the case-folded, `/`-separated path) and its payload, or a tombstone
  deleting the path from packs mounted before this one. With a name table (the default), each entry's path too.

Readers reject unsafe paths (traversal, absolute or drive paths, device names), duplicate paths, path hashes that do not
match their names, overlapping or out-of-bounds blocks, unknown codecs and bad checksums. CRCs detect damage; they do not
authenticate a publisher.

### Writing

`content::WritePack(directory, output, PackOptions)` packs a folder. Writers verify the result and atomically replace the
destination; a failed write leaves the previous pack. Compressed blocks of the previous pack at the output path are
reused when their decoded bytes match and the codec and level are the same, and blocks compress in parallel batches, so
rebuilding unchanged content is quick and byte-identical.

- **Stable layout** (`stableLayout`, which export uses): payloads whose content the previous pack holds keep their
  offsets, new payloads are appended, and removed ones leave zeroed gaps until gaps exceed `compactionThreshold` (25%)
  of the payload bytes. A store that patches by chunks of the file (Steam) then sends what changed, not everything after
  it. Export also aligns payloads to 4 KiB.
- **Compression:** zstd at level 3 for Development builds and 19 for Shipping (`PACKAGING_COMPRESSION_LEVEL` overrides).
- **Without a name table** (`PACKAGING_NAME_TABLE 0`) a pack answers lookups by path but cannot list its files, which
  scripts that enumerate content and mods need.

## Binary text

Text assets in a game's pack are binary text (`PACKAGING_BINARY_TEXT`, on by default): the text split into tokens at tab,
newline, space, comma, equals, colon and semicolon, each distinct token stored once (most frequent first), and the text as
a sequence of variable-length codes. It decodes to the exact original bytes, and `content::ReadFile`, `content::InputFile`
and `content::FileSize` return the text, so every parser reads it unchanged. An extracted file is not readable text; loose
text files (mods) still read as they are. Model packages and manifests stay text: their bytes are checked against
recorded digests.

## Patches, mods and content groups

`content::DiscoverGameContent` finds a game's packs beside its base pack and `MountGameContent` mounts them in order:

1. `Game.plutopack`
2. Content groups, `Game-<group>.plutopack`, by name
3. Patches, `Game_P<n>.plutopack`, in order of n
4. Mods, one sibling `.plutopack` per line of `Game.plutomounts` (blank lines and `#` comments ignored)

Later packs override earlier ones and their tombstones delete earlier files; listing applies both. A missing or invalid
listed mod fails startup.

### Patches

`content::WritePatchPack(base, updated, output)`, `PlutoGERuntime --make-patch <base> <updated> <output>` or
**Build > Create Patch...** in the editor writes the pack that turns one build's content into another's: changed and new
files, and tombstones for removed ones. A patch records the content version it applies to (the base pack's) and the one
it produces; mounting fails, naming both, when a patch's base version is not the content version reached so far (0
applies to any). Set the version with `PACKAGING_CONTENT_VERSION` before each release build. Store-distributed games
(Steam) can instead ship the full new pack: its stable layout keeps the download to what changed.

### Content groups

`PACKAGING_GROUP <name> <folder>` (Project Settings > Build > Content groups) ships a project folder in its own pack,
`Game-<name>.plutopack`, mounted when present: downloadable content and optional downloads. Names are letters, digits and
underscores. The cooked forms of a group's textures and models stay in the base pack.

## Encryption

`PACKAGING_ENCRYPT 1` (Project Settings > Build > Encrypt content; off by default) encrypts the index and every block of
the game's packs with ChaCha20 (RFC 8439, `platform/ContentCipher.h`). The key is the project's
(`PACKAGING_ENCRYPTION_KEY`, created by the editor when encryption is first turned on, kept between builds so patches and
store updates still apply). Each block's nonce comes from its offset, so an unchanged block in a stable layout encrypts
to the same bytes.

Export writes the key, masked, into a reserved slot in the game's copy of the runtime (`EmbedPackKey`); the pack never
contains it. The game registers it before mounting (`RegisterAvailablePackKeys`), and tools take it from
`PLUTOGE_PACK_KEY` (64 hex digits). Running a game's own executable with `--pack-info` reads its packs.

This keeps players from browsing or extracting assets with ordinary tools. Because the key ships with the game, it does
not stop someone who reverse-engineers the executable, as in every engine that encrypts with a key it ships. Script code
is .NET: it loads from memory, but obfuscating it is a separate concern.

## Tools

| Command | |
| --- | --- |
| `PlutoGERuntime --pack <folder> <output.plutopack>` | Pack a folder |
| `PlutoGERuntime --verify-pack <pack>` | Decode every block and check it |
| `PlutoGERuntime --pack-info <pack>` | Sizes by extension and folder, largest files, duplicates, metadata |
| `PlutoGERuntime --pack-diff <before> <after>` | Added, changed and removed files, and the stored size of what changed |
| `PlutoGERuntime --make-patch <base> <updated> <output>` | Write a patch |
| `PlutoGERuntime --pack-version` | The pack format and asset pipeline the runtime reads; the editor pairs only matching runtimes with a project |

## Validation

- `PlutoGEContentPackTests`: round trips, random access, damage, legacy formats 1 and 2, overlays, deduplication, packs
  without names, stable layouts and compaction, binary text (including sizes), patches, discovery and version checks,
  ChaCha20 against RFC 8439, encrypted packs (without, with, and after changing the key).
- `PlutoGEPackagedMeshTests`: cooked imports load without their source, fallback to another variant, editor cache hints.
- `PlutoGETextureResidencyTests`: cooked-only textures load and decode; every built-in block format decodes.
- `PlutoGEShaderGraphPrecompileTests`: export-compiled variants serve a cache without Slang; others fall back quietly.
- `PlutoGEHeadlessServerTests`: mounting extracts ScriptCore but not game assemblies.
- `PlutoGEExportPolicyTests`: what ships per target, .NET roll-forward selection, `runtimeconfig.json` parsing, settings.
- `PlutoGEAssetReferenceCookingTests`: pruned dependency closure, explicit roots, mounted project lookup, stable IDs.
