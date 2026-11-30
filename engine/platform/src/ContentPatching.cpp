#include "PlutoGE/platform/ContentPatching.h"
#include "ContentPackFormat.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <map>

namespace PlutoGE::content
{
    using namespace detail;

    bool WritePatchPack(const std::filesystem::path &basePack, const std::filesystem::path &updatedPack,
                        const std::filesystem::path &output, PackOptions options, std::string *error, PatchStatistics *statistics)
    {
        if (statistics) *statistics = {};
        std::filesystem::path staging;
        try
        {
            std::string openError;
            const auto base = Pack::Open(basePack, &openError);
            if (!base) Fail("Cannot open the base pack: " + openError);
            const auto updated = Pack::Open(updatedPack, &openError);
            if (!updated) Fail("Cannot open the updated pack: " + openError);
            if (!base->Metadata().hasNameTable || !updated->Metadata().hasNameTable) Fail("Patches need packs with a name table.");
            const auto &oldIndex = PackAccess::IndexOf(*base);
            const auto &newIndex = PackAccess::IndexOf(*updated);
            const bool hashes = base->Metadata().formatVersion >= 3 && updated->Metadata().formatVersion >= 3;

            staging = std::filesystem::absolute(output).parent_path() /
                      (output.filename().string() + ".patch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            std::filesystem::create_directories(staging);
            std::string bytes, oldBytes;
            for (const auto &[hash, entry] : newIndex.entries)
            {
                if (entry.payload == TombstonePayload) continue;
                const auto &payload = newIndex.payloads[entry.payload];
                const auto old = oldIndex.entries.find(hash);
                bool same = false;
                if (old != oldIndex.entries.end() && old->second.payload != TombstonePayload)
                {
                    const auto &oldPayload = oldIndex.payloads[old->second.payload];
                    if (oldPayload.size == payload.size)
                    {
                        if (hashes) same = oldPayload.hash == payload.hash;
                        else
                        {
                            // Older formats keep no content hashes: compare the bytes.
                            bytes.resize(static_cast<std::size_t>(payload.size));
                            oldBytes.resize(static_cast<std::size_t>(payload.size));
                            same = updated->Read(entry.name, 0, bytes) && base->Read(old->second.name, 0, oldBytes) && bytes == oldBytes;
                        }
                    }
                }
                if (same)
                {
                    if (statistics) ++statistics->unchanged;
                    continue;
                }
                if (statistics) ++(old == oldIndex.entries.end() || old->second.payload == TombstonePayload ? statistics->added : statistics->changed);
                bytes.resize(static_cast<std::size_t>(payload.size));
                if (!updated->Read(entry.name, 0, bytes, &openError)) Fail(openError);
                const auto target = staging / std::filesystem::u8path(entry.name);
                std::filesystem::create_directories(target.parent_path());
                std::ofstream file(target, std::ios::binary | std::ios::trunc);
                file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                if (!file) Fail("Cannot stage patch file: " + entry.name);
            }
            options.deletedPaths.clear();
            for (const auto &[hash, entry] : oldIndex.entries)
                if (entry.payload != TombstonePayload)
                    if (const auto now = newIndex.entries.find(hash); now == newIndex.entries.end() || now->second.payload == TombstonePayload)
                    {
                        options.deletedPaths.push_back(entry.name);
                        if (statistics) ++statistics->removed;
                    }
            options.baseVersion = base->Metadata().contentVersion;
            options.contentVersion = updated->Metadata().contentVersion;
            if (options.group.empty()) options.group = updated->Metadata().group;
            // A patch is a new file each time: nothing to keep in place.
            options.stableLayout = false;
            const bool written = WritePack(staging, output, options, error);
            std::error_code ignored;
            std::filesystem::remove_all(staging, ignored);
            return written;
        }
        catch (const std::exception &e)
        {
            if (!staging.empty()) { std::error_code ignored; std::filesystem::remove_all(staging, ignored); }
            if (error) *error = e.what();
            return false;
        }
    }

    bool DiscoverGameContent(const std::filesystem::path &basePack, GameContentPacks &packs, std::string *error)
    {
        packs = {};
        packs.base = std::filesystem::absolute(basePack).lexically_normal();
        const auto directory = packs.base.parent_path();
        const auto stem = packs.base.stem().string();
        std::map<std::uint64_t, std::filesystem::path> patches;
        std::error_code iterationError;
        for (std::filesystem::directory_iterator it(directory, iterationError), end; !iterationError && it != end; it.increment(iterationError))
        {
            const auto &path = it->path();
            if (!it->is_regular_file() || path.extension() != ".plutopack" || path == packs.base) continue;
            const auto name = path.stem().string();
            if (name.size() > stem.size() + 2 && name.starts_with(stem + "_P"))
            {
                std::uint64_t number = 0;
                const auto digits = std::string_view(name).substr(stem.size() + 2);
                const auto [at, parseError] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
                if (parseError == std::errc{} && at == digits.data() + digits.size()) patches.emplace(number, path);
            }
            else if (name.size() > stem.size() + 1 && name.starts_with(stem + "-"))
                packs.groups.push_back(path);
        }
        std::sort(packs.groups.begin(), packs.groups.end());
        for (auto &[number, path] : patches) packs.patches.push_back(path);

        auto mountsPath = packs.base;
        mountsPath.replace_extension(".plutomounts");
        std::ifstream mounts(mountsPath);
        std::string line;
        while (std::getline(mounts, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line.front() == '#') continue;
            const auto relative = std::filesystem::u8path(line);
            if (relative.has_parent_path() || relative.is_absolute() || relative.extension() != ".plutopack" ||
                !std::filesystem::is_regular_file(directory / relative))
            {
                if (error) *error = "Cannot mount pack " + line + " listed in " + mountsPath.filename().string();
                return false;
            }
            packs.mods.push_back(directory / relative);
        }
        if (error) error->clear();
        return true;
    }

    bool MountGameContent(const GameContentPacks &packs, const std::filesystem::path &root, std::string *error)
    {
        std::string mountError;
        if (!Mount(packs.base, root, &mountError))
        {
            if (error) *error = "Cannot mount " + packs.base.filename().string() + ": " + mountError;
            return false;
        }
        const auto base = Pack::Open(packs.base);
        std::uint64_t version = base ? base->Metadata().contentVersion : 0;
        for (const auto &group : packs.groups)
            if (!Mount(group, root, &mountError))
            {
                if (error) *error = "Cannot mount content group " + group.filename().string() + ": " + mountError;
                return false;
            }
        for (const auto &patch : packs.patches)
        {
            const auto opened = Pack::Open(patch, &mountError);
            if (!opened)
            {
                if (error) *error = "Cannot mount patch " + patch.filename().string() + ": " + mountError;
                return false;
            }
            const auto &metadata = opened->Metadata();
            if (metadata.baseVersion != 0 && metadata.baseVersion != version)
            {
                if (error)
                    *error = "Patch " + patch.filename().string() + " applies to content version " + std::to_string(metadata.baseVersion) +
                             ", but the game's content is version " + std::to_string(version) + ".";
                return false;
            }
            if (!Mount(patch, root, &mountError))
            {
                if (error) *error = "Cannot mount patch " + patch.filename().string() + ": " + mountError;
                return false;
            }
            version = metadata.contentVersion;
        }
        for (const auto &mod : packs.mods)
            if (!Mount(mod, root, &mountError))
            {
                if (error) *error = "Cannot mount patch pack " + mod.filename().string() + ": " + mountError;
                return false;
            }
        if (error) error->clear();
        return true;
    }
}
