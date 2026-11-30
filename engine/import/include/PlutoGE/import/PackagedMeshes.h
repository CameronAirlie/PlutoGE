#pragma once

#include "PlutoGE/import/MeshImportOptions.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Imported source models stored inside an exported game's content (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 2).
//
// A scene can reference a source model (.glb, .gltf, .fbx) directly; the editor imports it on load and keeps the
// result in a per-machine cache keyed by the file's absolute path and modification time, which never matches inside a
// content pack. Export therefore cooks each source model's imports into the content, keyed by the model's path below
// the content root and the import options, and the game loads those instead of importing (MeshImporter checks them
// first for mounted files). A source left out of the content (export decides) is served by its cooked imports alone.
namespace PlutoGE::assetimport
{
    // Where the cooked import of `relativeSource` (the model's '/'-separated path below `contentRoot`) with `options`
    // lives. Options that only change the import through developer environment variables are not part of the key.
    [[nodiscard]] std::filesystem::path PackagedMeshPath(const std::filesystem::path &contentRoot, std::string_view relativeSource,
                                                         const MeshImportOptions &options);

    // Imports `source` with `options` and stores the result for the game: PackagedMeshPath(contentRoot, relativeSource).
    bool CookPackagedMesh(const std::filesystem::path &source, const std::filesystem::path &contentRoot,
                          std::string_view relativeSource, const MeshImportOptions &options, std::string *error = nullptr);

    // The import options this machine's editor cache shows `source` was loaded with (one per cached variant whose
    // file names it). Hints for which variants a game needs; empty when the editor never loaded the model.
    [[nodiscard]] std::vector<MeshImportOptions> CachedMeshImportVariants(const std::filesystem::path &source);
}
