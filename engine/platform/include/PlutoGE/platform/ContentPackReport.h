#pragma once

#include "PlutoGE/platform/ContentPack.h"

#include <cstdint>
#include <string>
#include <vector>

// What a content pack holds and what changed between two of them, for tools (PlutoGERuntime --pack-info, --pack-diff)
// and the editor. Needs packs with a name table.
namespace PlutoGE::content
{
    struct PackReportOptions
    {
        std::size_t top = 15; // rows in each table
    };
    // Sizes by extension and top-level directories, the largest files, deduplication and metadata.
    [[nodiscard]] std::string DescribePack(const Pack &pack, const PackReportOptions &options = {});

    struct PackDifference
    {
        std::vector<std::string> added, removed, changed;
        std::uint64_t unchangedFiles = 0;
        // Stored bytes of the new pack's added and changed payloads: about what an update that sends changed content
        // downloads (a store's chunking adds its own overhead).
        std::uint64_t changedStoredBytes = 0;
    };
    [[nodiscard]] PackDifference ComparePacks(const Pack &before, const Pack &after);
    [[nodiscard]] std::string DescribeDifference(const PackDifference &difference, const PackReportOptions &options = {});
}
