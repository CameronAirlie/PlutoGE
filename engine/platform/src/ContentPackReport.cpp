#include "PlutoGE/platform/ContentPackReport.h"
#include "ContentPackFormat.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace PlutoGE::content
{
    using namespace detail;

    namespace
    {
        struct FileRow
        {
            std::string name;
            std::uint64_t size = 0, stored = 0;
            std::uint32_t payload = 0;
        };

        std::uint64_t StoredBytes(const Payload &payload)
        {
            std::uint64_t stored = 0;
            for (const auto &block : payload.blocks) stored += block.stored;
            return stored;
        }

        std::vector<FileRow> Rows(const Pack &pack)
        {
            const auto &index = PackAccess::IndexOf(pack);
            std::vector<FileRow> rows;
            for (const auto &[hash, entry] : index.entries)
                if (entry.payload != TombstonePayload)
                    rows.push_back({entry.name.empty() ? "#" + std::to_string(hash) : entry.name, index.payloads[entry.payload].size,
                                    StoredBytes(index.payloads[entry.payload]), entry.payload});
            std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
            return rows;
        }

        std::string Megabytes(std::uint64_t bytes)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%9.2f MB", double(bytes) / 1e6);
            return text;
        }

        void Table(std::ostringstream &out, const char *title, const std::map<std::string, FileRow> &groups, std::size_t top)
        {
            std::vector<FileRow> sorted;
            for (const auto &[name, row] : groups) sorted.push_back(row);
            std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.stored > b.stored; });
            out << title << "\n";
            for (std::size_t i = 0; i < sorted.size() && i < top; ++i)
                out << "  " << Megabytes(sorted[i].stored) << " stored " << Megabytes(sorted[i].size) << " raw " << sorted[i].payload
                    << " files  " << sorted[i].name << "\n";
        }
    }

    std::string DescribePack(const Pack &pack, const PackReportOptions &options)
    {
        const auto &index = PackAccess::IndexOf(pack);
        const auto rows = Rows(pack);
        std::uint64_t raw = 0, stored = 0;
        for (const auto &payload : index.payloads)
        {
            raw += payload.size;
            stored += StoredBytes(payload);
        }
        std::uint64_t deletions = 0;
        for (const auto &[hash, entry] : index.entries) deletions += entry.payload == TombstonePayload;

        std::ostringstream out;
        const auto &metadata = pack.Metadata();
        out << "Format " << metadata.formatVersion << ", content version " << metadata.contentVersion;
        if (metadata.baseVersion) out << " (patch of " << metadata.baseVersion << ")";
        if (!metadata.group.empty()) out << ", group " << metadata.group;
        out << (metadata.hasNameTable ? "" : ", no name table") << "\n";
        out << rows.size() << " files in " << index.payloads.size() << " payloads (" << rows.size() - index.payloads.size()
            << " duplicates)" << (deletions ? ", " + std::to_string(deletions) + " deletions" : std::string()) << "\n";
        out << "Decoded " << Megabytes(raw) << ", stored " << Megabytes(stored) << "\n";

        // Each payload counted once, under its first file.
        std::set<std::uint32_t> counted;
        std::map<std::string, FileRow> byExtension, byDirectory;
        for (const auto &row : rows)
        {
            if (!counted.insert(row.payload).second) continue;
            const auto leaf = row.name.substr(row.name.rfind('/') + 1);
            const auto dot = leaf.rfind('.');
            auto extension = dot == std::string::npos ? std::string("(none)") : leaf.substr(dot + 1);
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            const auto slash = row.name.find('/', row.name.find('/') + 1);
            const auto directory = row.name.substr(0, slash);
            for (auto *group : {&byExtension[extension], &byDirectory[directory]})
            {
                group->name = group == &byExtension[extension] ? extension : directory;
                group->size += row.size;
                group->stored += row.stored;
                ++group->payload;
            }
        }
        Table(out, "By extension:", byExtension, options.top);
        Table(out, "By directory:", byDirectory, options.top);
        auto largest = rows;
        std::sort(largest.begin(), largest.end(), [](const auto &a, const auto &b) { return a.stored > b.stored; });
        out << "Largest files:\n";
        for (std::size_t i = 0; i < largest.size() && i < options.top; ++i)
            out << "  " << Megabytes(largest[i].stored) << " stored " << Megabytes(largest[i].size) << " raw  " << largest[i].name << "\n";
        return out.str();
    }

    PackDifference ComparePacks(const Pack &before, const Pack &after)
    {
        const auto &oldIndex = PackAccess::IndexOf(before);
        const auto &newIndex = PackAccess::IndexOf(after);
        PackDifference difference;
        std::set<std::uint32_t> sentPayloads;
        for (const auto &[hash, entry] : newIndex.entries)
        {
            if (entry.payload == TombstonePayload) continue;
            const auto &payload = newIndex.payloads[entry.payload];
            const auto old = oldIndex.entries.find(hash);
            const bool existed = old != oldIndex.entries.end() && old->second.payload != TombstonePayload;
            // Formats 1 and 2 store no content hashes: compare by size only.
            const bool same = existed && oldIndex.payloads[old->second.payload].size == payload.size &&
                              (before.Metadata().formatVersion < 3 || oldIndex.payloads[old->second.payload].hash == payload.hash);
            if (same) { ++difference.unchangedFiles; continue; }
            (existed ? difference.changed : difference.added).push_back(entry.name.empty() ? "#" + std::to_string(hash) : entry.name);
            if (sentPayloads.insert(entry.payload).second) difference.changedStoredBytes += StoredBytes(payload);
        }
        for (const auto &[hash, entry] : oldIndex.entries)
            if (entry.payload != TombstonePayload)
                if (const auto now = newIndex.entries.find(hash); now == newIndex.entries.end() || now->second.payload == TombstonePayload)
                    difference.removed.push_back(entry.name.empty() ? "#" + std::to_string(hash) : entry.name);
        for (auto *list : {&difference.added, &difference.removed, &difference.changed}) std::sort(list->begin(), list->end());
        return difference;
    }

    std::string DescribeDifference(const PackDifference &difference, const PackReportOptions &options)
    {
        std::ostringstream out;
        out << difference.added.size() << " added, " << difference.changed.size() << " changed, " << difference.removed.size()
            << " removed, " << difference.unchangedFiles << " unchanged\n";
        out << "Changed content, stored: " << Megabytes(difference.changedStoredBytes) << "\n";
        const auto list = [&](const char *title, const std::vector<std::string> &names) {
            if (names.empty()) return;
            out << title << "\n";
            for (std::size_t i = 0; i < names.size() && i < options.top; ++i) out << "  " << names[i] << "\n";
            if (names.size() > options.top) out << "  ... " << names.size() - options.top << " more\n";
        };
        list("Added:", difference.added);
        list("Changed:", difference.changed);
        list("Removed:", difference.removed);
        return out.str();
    }
}
