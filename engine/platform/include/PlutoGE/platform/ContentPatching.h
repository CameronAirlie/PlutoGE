#pragma once

#include "PlutoGE/platform/ContentPack.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Updates and optional content for exported games (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 5).
//
// A game's content is a base pack beside its executable (<Game>.plutopack), optional content groups
// (<Game>-<group>.plutopack, such as a DLC), patches (<Game>_P<n>.plutopack, applied in order of n) and mods
// (.plutomounts). Patches are generated from two builds' packs: they hold what changed and delete what was removed, and
// name the content version they apply to, so a patch for another build fails clearly instead of mixing content.
namespace PlutoGE::content
{
    struct PatchStatistics
    {
        std::uint64_t added = 0, changed = 0, removed = 0, unchanged = 0;
    };

    // Writes the patch that turns `basePack`'s content into `updatedPack`'s: files whose content differs or that are
    // new, and deletions of files `updatedPack` no longer has. The patch applies to basePack's content version and
    // produces updatedPack's (options.baseVersion and contentVersion are set from them; the rest of `options` is used
    // as given). Both packs need a name table.
    bool WritePatchPack(const std::filesystem::path &basePack, const std::filesystem::path &updatedPack,
                        const std::filesystem::path &output, PackOptions options = {}, std::string *error = nullptr,
                        PatchStatistics *statistics = nullptr);

    // The packs that make up a game's content, in mount order.
    struct GameContentPacks
    {
        std::filesystem::path base;
        std::vector<std::filesystem::path> groups;  // <stem>-<group>.plutopack, by name
        std::vector<std::filesystem::path> patches; // <stem>_P<n>.plutopack, by n
        std::vector<std::filesystem::path> mods;    // listed in <stem>.plutomounts, in its order
    };
    // The packs beside `basePack`. False, with `error`, when .plutomounts names an unsafe or missing pack.
    bool DiscoverGameContent(const std::filesystem::path &basePack, GameContentPacks &packs, std::string *error = nullptr);
    // Mounts them at `root` in order. Each patch must apply to the content version reached so far (its base version,
    // or 0 for any); a mismatch fails naming both versions.
    bool MountGameContent(const GameContentPacks &packs, const std::filesystem::path &root, std::string *error = nullptr);
}
