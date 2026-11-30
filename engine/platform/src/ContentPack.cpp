#include "PlutoGE/platform/ContentPack.h"
#include "ContentPackFormat.h"
#include "PlutoGE/platform/ContentText.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif

namespace PlutoGE::content
{
    using namespace detail;

    namespace
    {
        void Error(std::string *error, const std::exception &e) { if (error) *error = e.what(); }
        template<class T> T Get(std::istream &in)
        {
            T result = 0;
            for (unsigned i = 0; i < sizeof(T); ++i)
            {
                const auto byte = in.get();
                if (byte == EOF) Fail("Truncated content pack.");
                result |= static_cast<T>(static_cast<unsigned char>(byte)) << (8 * i);
            }
            return result;
        }
        std::string GetString(std::istream &in, std::uint32_t maxSize)
        {
            const auto size = Get<std::uint32_t>(in);
            if (size > maxSize) Fail("Invalid content pack string.");
            std::string text(size, '\0');
            in.read(text.data(), size);
            if (!in) Fail("Truncated content pack string.");
            return text;
        }
        std::string Key(const std::filesystem::path &path)
        {
            const auto utf8 = std::filesystem::absolute(path).lexically_normal().generic_u8string();
            return Fold(std::string(reinterpret_cast<const char *>(utf8.data()), utf8.size()));
        }

        // Adds a named entry with its own payload (formats 1 and 2, which store one payload per file).
        void AddNamedEntry(Index &index, std::string name, Payload payload)
        {
            if (!SafePath(name)) Fail("Unsafe content pack path: " + name);
            const auto hash = PathHash(name);
            index.payloads.push_back(std::move(payload));
            if (!index.entries.emplace(hash, Entry{std::move(name), static_cast<std::uint32_t>(index.payloads.size() - 1)}).second)
                Fail("Duplicate content pack path.");
        }

        void ReadLegacy(std::istream &input, std::uint64_t length, Index &index)
        {
            const auto count = Get<std::uint32_t>(input);
            if (count > length / 13) Fail("Invalid legacy pack file count.");
            for (std::uint32_t i = 0; i < count; ++i)
            {
                auto nameSize = Get<std::uint32_t>(input);
                Payload payload;
                payload.size = Get<std::uint64_t>(input);
                if (!nameSize || nameSize > 4096) Fail("Invalid legacy pack path length.");
                std::string name(nameSize, '\0');
                input.read(name.data(), nameSize);
                if (!input) Fail("Truncated legacy pack path.");
                for (char &c : name) c = static_cast<char>(static_cast<unsigned char>(c) ^ 0xA7);
                auto offset = static_cast<std::uint64_t>(input.tellg());
                if (offset > length || payload.size > length - offset) Fail("Truncated legacy pack payload.");
                for (std::uint64_t remaining = payload.size; remaining;)
                {
                    auto size = static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, BlockSize));
                    payload.blocks.push_back({offset, size, size, 0, Codec::LegacyXor});
                    offset += size;
                    remaining -= size;
                }
                input.seekg(static_cast<std::streamoff>(offset));
                AddNamedEntry(index, std::move(name), std::move(payload));
            }
            if (static_cast<std::uint64_t>(input.tellg()) != length) Fail("Unexpected legacy pack trailing bytes.");
        }

        void ReadVersion2(std::istream &input, std::uint64_t length, Index &index)
        {
            if (Get<std::uint32_t>(input) != BlockSize) Fail("Unsupported pack block size.");
            const auto indexOffset = Get<std::uint64_t>(input);
            const auto indexSize = Get<std::uint64_t>(input);
            const auto indexCrc = Get<std::uint32_t>(input);
            const auto count = Get<std::uint32_t>(input);
            if (indexOffset < HeaderSize || indexOffset > length || indexSize != length - indexOffset ||
                indexSize > MaxIndexSize || count > indexSize / 17) Fail("Invalid pack index bounds.");
            std::string bytes(static_cast<std::size_t>(indexSize), '\0');
            input.seekg(static_cast<std::streamoff>(indexOffset));
            input.read(bytes.data(), static_cast<std::streamsize>(indexSize));
            if (!input || Crc(bytes) != indexCrc) Fail("Content pack index checksum mismatch.");
            std::istringstream in(bytes, std::ios::binary);
            std::uint64_t nextOffset = HeaderSize;
            for (std::uint32_t i = 0; i < count; ++i)
            {
                auto nameSize = Get<std::uint32_t>(in);
                if (!nameSize || nameSize > 4096) Fail("Invalid pack path length.");
                std::string name(nameSize, '\0');
                in.read(name.data(), nameSize);
                Payload payload;
                payload.size = Get<std::uint64_t>(in);
                const auto blockCount = Get<std::uint32_t>(in);
                if (blockCount != payload.size / BlockSize + (payload.size % BlockSize != 0) || blockCount > indexSize / 24)
                    Fail("Invalid pack block count.");
                std::uint64_t remaining = payload.size;
                for (std::uint32_t b = 0; b < blockCount; ++b)
                {
                    Block block;
                    block.offset = Get<std::uint64_t>(in);
                    block.stored = Get<std::uint32_t>(in);
                    block.raw = Get<std::uint32_t>(in);
                    block.crc = Get<std::uint32_t>(in);
                    const auto codec = Get<std::uint32_t>(in);
                    if (block.offset != nextOffset || block.offset > indexOffset || block.stored > indexOffset - block.offset ||
                        block.raw != std::min<std::uint64_t>(remaining, BlockSize) || !block.stored || block.stored > BlockSize ||
                        codec > 1 || (codec == 0 && block.stored != block.raw)) Fail("Invalid content pack block bounds.");
                    block.codec = static_cast<Codec>(codec);
                    nextOffset += block.stored;
                    remaining -= block.raw;
                    payload.blocks.push_back(block);
                }
                AddNamedEntry(index, std::move(name), std::move(payload));
            }
            if (nextOffset != indexOffset || in.peek() != EOF) Fail("Unexpected data in content pack index.");
            index.codec = PackCodec::Zlib;
        }

        void ReadVersion3(std::istream &input, std::uint64_t length, Index &index, std::optional<PackKey> &key)
        {
            if (Get<std::uint32_t>(input) != BlockSize) Fail("Unsupported pack block size.");
            const auto indexOffset = Get<std::uint64_t>(input);
            const auto storedSize = Get<std::uint64_t>(input);
            const auto indexCrc = Get<std::uint32_t>(input);
            const auto flags = Get<std::uint32_t>(input);
            if (indexOffset < HeaderSize || indexOffset > length || storedSize != length - indexOffset || storedSize > MaxIndexSize ||
                (flags & ~(IndexZstd | Encrypted)) != 0 || ((flags & Encrypted) && !(flags & IndexZstd))) Fail("Invalid pack index bounds.");
            std::string stored(static_cast<std::size_t>(storedSize), '\0');
            input.seekg(static_cast<std::streamoff>(indexOffset));
            input.read(stored.data(), static_cast<std::streamsize>(storedSize));
            if (!input || Crc(stored) != indexCrc) Fail("Content pack index checksum mismatch.");
            std::string bytes;
            if (flags & Encrypted)
            {
                // The registered key that decrypts it: a wrong key's index is not a valid zstd frame.
                for (const auto &candidate : RegisteredPackKeys())
                {
                    auto plain = stored;
                    Crypt(candidate, true, indexOffset, plain);
                    try { bytes = DecompressIndex(plain, MaxIndexSize); }
                    catch (const std::exception &) { continue; }
                    key = candidate;
                    break;
                }
                if (!key) Fail("Content pack is encrypted and no registered key opens it.");
                index.metadata.encrypted = true;
            }
            else
                bytes = (flags & IndexZstd) ? DecompressIndex(stored, MaxIndexSize) : stored;
            std::istringstream in(bytes, std::ios::binary);
            if (Get<std::uint32_t>(in) != 1) Fail("Unsupported content pack index layout.");
            index.metadata.contentVersion = Get<std::uint64_t>(in);
            index.metadata.baseVersion = Get<std::uint64_t>(in);
            index.metadata.group = GetString(in, 4096);
            const auto codec = Get<std::uint8_t>(in);
            if (codec != 0 && codec != 1 && codec != 3) Fail("Unsupported content pack codec.");
            index.codec = static_cast<PackCodec>(codec);
            index.level = static_cast<int>(Get<std::uint32_t>(in));
            index.metadata.hasNameTable = Get<std::uint8_t>(in) != 0;

            const auto payloadCount = Get<std::uint32_t>(in);
            if (payloadCount > bytes.size() / 28) Fail("Invalid pack payload count.");
            std::vector<std::pair<std::uint64_t, std::uint64_t>> extents; // every block's [start, end)
            index.payloads.resize(payloadCount);
            for (auto &payload : index.payloads)
            {
                in.read(reinterpret_cast<char *>(payload.hash.data()), static_cast<std::streamsize>(payload.hash.size()));
                payload.size = Get<std::uint64_t>(in);
                const auto blockCount = Get<std::uint32_t>(in);
                if (blockCount != payload.size / BlockSize + (payload.size % BlockSize != 0) || blockCount > bytes.size() / 17)
                    Fail("Invalid pack block count.");
                std::uint64_t remaining = payload.size;
                for (std::uint32_t b = 0; b < blockCount; ++b)
                {
                    Block block;
                    block.offset = Get<std::uint64_t>(in);
                    block.stored = Get<std::uint32_t>(in);
                    block.crc = Get<std::uint32_t>(in);
                    const auto blockCodec = Get<std::uint8_t>(in);
                    block.raw = static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, BlockSize));
                    if (block.offset < HeaderSize || block.offset > indexOffset || block.stored > indexOffset - block.offset ||
                        !block.stored || block.stored > block.raw || (blockCodec != 0 && blockCodec != 1 && blockCodec != 3) ||
                        (blockCodec == 0 && block.stored != block.raw)) Fail("Invalid content pack block bounds.");
                    block.codec = static_cast<Codec>(blockCodec);
                    extents.emplace_back(block.offset, block.offset + block.stored);
                    remaining -= block.raw;
                    payload.blocks.push_back(block);
                }
            }
            std::sort(extents.begin(), extents.end());
            for (std::size_t i = 1; i < extents.size(); ++i)
                if (extents[i].first < extents[i - 1].second) Fail("Overlapping content pack blocks.");

            const auto entryCount = Get<std::uint32_t>(in);
            if (entryCount > bytes.size() / 12) Fail("Invalid pack entry count.");
            for (std::uint32_t i = 0; i < entryCount; ++i)
            {
                const auto hash = Get<std::uint64_t>(in);
                Entry entry;
                entry.payload = Get<std::uint32_t>(in);
                if (entry.payload != TombstonePayload && entry.payload >= payloadCount) Fail("Invalid content pack entry.");
                if (index.metadata.hasNameTable)
                {
                    entry.name = GetString(in, 4096);
                    if (!SafePath(entry.name) || PathHash(entry.name) != hash) Fail("Unsafe content pack path: " + entry.name);
                }
                if (!index.entries.emplace(hash, std::move(entry)).second) Fail("Duplicate content pack path.");
            }
            if (in.peek() != EOF) Fail("Unexpected data in content pack index.");
        }
    }

    std::shared_ptr<Pack> Pack::Open(const std::filesystem::path &path, std::string *error)
    {
        try
        {
            auto pack = std::make_shared<Pack>();
            pack->m_impl = std::make_shared<Impl>();
            auto &impl = *pack->m_impl;
            impl.path = std::filesystem::absolute(path);
            const auto length = std::filesystem::file_size(path);
            std::ifstream input(path, std::ios::binary);
            std::string magic(8, '\0');
            input.read(magic.data(), 8);
            const auto version = Get<std::uint32_t>(input);
            if (magic == "PLUTOPK1" && version == 1) ReadLegacy(input, length, impl.index);
            else if (magic == "PLUTOPK2" && version == 2) ReadVersion2(input, length, impl.index);
            else if (magic == "PLUTOPK3" && version == 3) ReadVersion3(input, length, impl.index, impl.key);
            else Fail("Unsupported content pack format.");
            impl.index.metadata.formatVersion = version;
            if (version < 3) impl.index.metadata.hasNameTable = true;
            // Reject file/directory collisions before any compatibility extraction.
            if (impl.index.metadata.hasNameTable)
            {
                std::set<std::string> names;
                for (const auto &[hash, entry] : impl.index.entries) names.insert(Fold(entry.name));
                for (const auto &name : names)
                    for (auto slash = name.find('/'); slash != std::string::npos; slash = name.find('/', slash + 1))
                        if (names.contains(name.substr(0, slash))) Fail("Content pack file/directory collision.");
            }
            return pack;
        }
        catch (const std::exception &e) { Error(error, e); return {}; }
    }

    std::uint64_t Pack::PathHash(std::string_view path) { return detail::PathHash(path); }
    const PackMetadata &Pack::Metadata() const { return m_impl->index.metadata; }

    namespace
    {
        const Entry *FindEntry(const Index &index, std::string_view path)
        {
            const auto found = index.entries.find(PathHash(path));
            return found == index.entries.end() ? nullptr : &found->second;
        }
        const Payload &PayloadOf(const Index &index, const std::string &path)
        {
            const auto *entry = FindEntry(index, path);
            if (!entry || entry->payload == TombstonePayload) Fail("Asset is not in the content pack: " + path);
            return index.payloads[entry->payload];
        }
    }

    std::vector<std::string> Pack::Files() const
    {
        std::vector<std::string> result;
        for (const auto &[hash, entry] : m_impl->index.entries)
            if (entry.payload != TombstonePayload && !entry.name.empty()) result.push_back(entry.name);
        std::sort(result.begin(), result.end());
        return result;
    }
    bool Pack::Contains(const std::string &path) const
    {
        const auto *entry = FindEntry(m_impl->index, path);
        return entry && entry->payload != TombstonePayload;
    }
    bool Pack::Deletes(const std::string &path) const
    {
        const auto *entry = FindEntry(m_impl->index, path);
        return entry && entry->payload == TombstonePayload;
    }
    std::uint64_t Pack::Size(const std::string &path) const { return PayloadOf(m_impl->index, path).size; }

    bool Pack::Read(const std::string &path, std::uint64_t offset, std::span<char> bytes, std::string *error) const
    {
        try
        {
            const auto &payload = PayloadOf(m_impl->index, path);
            if (offset > payload.size || bytes.size() > payload.size - offset) Fail("Content read outside asset bounds: " + path);
            std::ifstream input(m_impl->path, std::ios::binary);
            std::string stored, decoded;
            while (!bytes.empty())
            {
                const auto &block = payload.blocks.at(static_cast<std::size_t>(offset / BlockSize));
                stored.resize(block.stored);
                decoded.resize(block.raw);
                input.seekg(static_cast<std::streamoff>(block.offset));
                input.read(stored.data(), block.stored);
                if (!input) Fail("Truncated pack payload: " + path);
                if (m_impl->key) Crypt(*m_impl->key, false, block.offset, stored);
                try { Decompress(block.codec, stored, decoded); }
                catch (const std::exception &) { Fail("Pack decompression failed: " + path); }
                if (block.codec != Codec::LegacyXor && Crc(decoded) != block.crc) Fail("Pack payload checksum mismatch: " + path);
                const auto start = static_cast<std::size_t>(offset % BlockSize);
                const auto count = std::min(bytes.size(), decoded.size() - start);
                std::copy_n(decoded.data() + start, count, bytes.data());
                bytes = bytes.subspan(count);
                offset += count;
            }
            return true;
        }
        catch (const std::exception &e) { Error(error, e); return false; }
    }

    bool Pack::Verify(std::string *error) const
    {
        try
        {
            std::ifstream input(m_impl->path, std::ios::binary);
            std::string stored, decoded;
            for (const auto &payload : m_impl->index.payloads)
                for (const auto &block : payload.blocks)
                {
                    stored.resize(block.stored);
                    decoded.resize(block.raw);
                    input.seekg(static_cast<std::streamoff>(block.offset));
                    input.read(stored.data(), block.stored);
                    if (!input) Fail("Truncated pack payload.");
                    if (m_impl->key) Crypt(*m_impl->key, false, block.offset, stored);
                    Decompress(block.codec, stored, decoded);
                    if (block.codec != Codec::LegacyXor && Crc(decoded) != block.crc) Fail("Pack payload checksum mismatch.");
                }
            return true;
        }
        catch (const std::exception &e) { Error(error, e); return false; }
    }

    namespace
    {
        struct Mounted { std::string root; std::shared_ptr<Pack> pack; std::filesystem::file_time_type modified; };
        std::mutex MountMutex;
        std::vector<Mounted> Mounts;
        struct Lookup { bool mounted = false; std::shared_ptr<Pack> pack; std::string relative; std::filesystem::file_time_type modified; };
        // The most recent mount that holds `path` or deletes it; a deletion hides earlier mounts' copies.
        Lookup Find(const std::filesystem::path &path)
        {
            if (path.empty()) return {};
            const auto key = Key(path);
            std::lock_guard lock(MountMutex);
            Lookup result;
            for (auto it = Mounts.rbegin(); it != Mounts.rend(); ++it)
            {
                if (key == it->root || key.starts_with(it->root + '/'))
                {
                    result.mounted = true;
                    const auto relative = key == it->root ? std::string{} : key.substr(it->root.size() + 1);
                    if (it->pack->Contains(relative)) return {true, it->pack, relative, it->modified};
                    if (!relative.empty() && it->pack->Deletes(relative)) return result;
                }
            }
            return result;
        }
    }
    bool Mount(const std::filesystem::path &path, const std::filesystem::path &root, std::string *error)
    {
        auto pack = Pack::Open(path, error); if (!pack) return false;
        try
        {
            Mounted mounted{Key(root), pack, std::filesystem::last_write_time(path)};
            std::lock_guard lock(MountMutex); Mounts.push_back(std::move(mounted)); return true;
        }
        catch (const std::exception &e) { Error(error, e); return false; }
    }
    void UnmountAll() { std::lock_guard lock(MountMutex); Mounts.clear(); }
    bool IsMounted(const std::filesystem::path &path) { return Find(path).mounted; }
    std::optional<MountedLocation> LocateMounted(const std::filesystem::path &path)
    {
        if (path.empty()) return std::nullopt;
        const auto key = Key(path);
        std::lock_guard lock(MountMutex);
        for (auto it = Mounts.rbegin(); it != Mounts.rend(); ++it)
            if (key == it->root || key.starts_with(it->root + '/'))
            {
                // The key is case-folded on Windows; the relative part keeps the caller's spelling.
                const auto absolute = std::filesystem::absolute(path).lexically_normal().generic_u8string();
                std::string relative(reinterpret_cast<const char *>(absolute.data()), absolute.size());
                relative = key == it->root ? std::string{} : relative.substr(it->root.size() + 1);
                return MountedLocation{std::filesystem::u8path(it->root), relative};
            }
        return std::nullopt;
    }
    bool Exists(const std::filesystem::path &path)
    {
        const auto found = Find(path);
        if (found.pack) return true;
        if (found.mounted) return !Files(path).empty();
        return std::filesystem::exists(path);
    }
    bool IsRegularFile(const std::filesystem::path &path, std::error_code &error)
    {
        const auto found = Find(path);
        if (!found.mounted) return std::filesystem::is_regular_file(path, error);
        error.clear(); return bool(found.pack);
    }
    namespace
    {
        // What ReadFile returns for a file of `size` stored bytes whose start is `prefix`: binary text reads as its text.
        std::uint64_t ReadableSize(std::uint64_t size, std::string_view prefix)
        {
            const auto text = BinaryTextSize(prefix);
            return text ? *text : size;
        }
    }

    std::uintmax_t FileSize(const std::filesystem::path &path, std::error_code &error)
    {
        const auto found = Find(path);
        if (!found.mounted)
        {
            const auto size = std::filesystem::file_size(path, error);
            if (error || size < 8) return size;
            std::ifstream input(path, std::ios::binary);
            std::string prefix(static_cast<std::size_t>(std::min<std::uintmax_t>(size, BinaryTextHeaderBytes)), '\0');
            input.read(prefix.data(), static_cast<std::streamsize>(prefix.size()));
            return input ? ReadableSize(size, prefix) : size;
        }
        if (!found.pack) { error = std::make_error_code(std::errc::no_such_file_or_directory); return std::uintmax_t(-1); }
        error.clear();
        const auto size = found.pack->Size(found.relative);
        if (size < 8) return size;
        const auto &impl = *PackAccess::ImplOf(*found.pack);
        const auto payload = impl.index.entries.at(PathHash(found.relative)).payload;
        {
            std::lock_guard lock(impl.sizesMutex);
            if (const auto known = impl.readableSizes.find(payload); known != impl.readableSizes.end()) return known->second;
        }
        std::string prefix(static_cast<std::size_t>(std::min<std::uint64_t>(size, BinaryTextHeaderBytes)), '\0');
        const auto readable = found.pack->Read(found.relative, 0, prefix) ? ReadableSize(size, prefix) : size;
        std::lock_guard lock(impl.sizesMutex);
        impl.readableSizes.emplace(payload, readable);
        return readable;
    }
    std::filesystem::file_time_type LastWriteTime(const std::filesystem::path &path, std::error_code &error)
    {
        const auto found = Find(path);
        if (!found.mounted) return std::filesystem::last_write_time(path, error);
        if (!found.pack) { error = std::make_error_code(std::errc::no_such_file_or_directory); return {}; }
        error.clear(); return found.modified;
    }
    std::vector<std::filesystem::path> Files(const std::filesystem::path &root)
    {
        if (root.empty()) return {};
        std::map<std::string, std::filesystem::path> files;
        const auto key = Key(root);
        bool mounted = false;
        {
            std::lock_guard lock(MountMutex);
            // In mount order: later packs add their files and remove what they delete.
            for (const auto &mount : Mounts)
            {
                if (key != mount.root && !key.starts_with(mount.root + '/')) continue;
                mounted = true;
                for (const auto &[hash, entry] : PackAccess::IndexOf(*mount.pack).entries)
                {
                    if (entry.name.empty()) continue;
                    auto path = std::filesystem::u8path(mount.root) / std::filesystem::u8path(entry.name);
                    auto fileKey = Key(path);
                    if (!fileKey.starts_with(key + '/')) continue;
                    if (entry.payload == TombstonePayload) files.erase(fileKey);
                    else files[fileKey] = path;
                }
            }
        }
        if (!mounted)
        {
            std::error_code error;
            for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error))
                if (it->is_regular_file()) files[Key(it->path())] = it->path();
        }
        std::vector<std::filesystem::path> result;
        for (const auto &[key, path] : files) result.push_back(path);
        return result;
    }
    bool ReadFile(const std::filesystem::path &path, std::string &bytes, std::string *error)
    {
        bytes.clear();
        try
        {
            const auto found = Find(path);
            if (found.mounted)
            {
                if (!found.pack) Fail("Asset is absent from mounted content: " + path.string());
                const auto size = found.pack->Size(found.relative);
                if (size > bytes.max_size()) Fail("Asset is too large to load into memory.");
                bytes.resize(static_cast<std::size_t>(size));
                if (!found.pack->Read(found.relative, 0, bytes, error)) { bytes.clear(); return false; }
            }
            else
            {
                std::ifstream in(path, std::ios::binary);
                if (!in) Fail("Cannot open asset: " + path.string());
                bytes.assign(std::istreambuf_iterator<char>(in), {});
                if (in.bad()) Fail("Cannot read asset: " + path.string());
            }
            // Cooked text assets (ContentText.h) read as the text they encode.
            if (IsBinaryText(bytes))
            {
                auto text = DecodeBinaryText(bytes);
                if (!text) Fail("Damaged binary text asset: " + path.string());
                bytes = std::move(*text);
            }
            return true;
        }
        catch (const std::exception &e) { bytes.clear(); Error(error, e); return false; }
    }
    static bool WriteMaterialized(const std::filesystem::path &path, const std::string &bytes, std::string *error)
    {
        try
        {
            // Refuse symlink/reparse redirection in the extraction destination.
            for (auto current = std::filesystem::absolute(path); !current.empty();)
            {
                std::error_code ec;
                if (std::filesystem::is_symlink(std::filesystem::symlink_status(current, ec))) Fail("Symlink in extraction path.");
#ifdef _WIN32
                const auto attributes = GetFileAttributesW(current.c_str());
                if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) Fail("Reparse point in extraction path.");
#endif
                auto parent = current.parent_path(); if (parent == current) break; current = parent;
            }
            std::filesystem::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::trunc); out.write(bytes.data(), bytes.size()); out.close();
            if (!out) Fail("Failed to materialize asset: " + path.string());
            return true;
        }
        catch (const std::exception &e) { Error(error, e); return false; }
    }
    bool Materialize(const std::filesystem::path &path, std::string *error)
    {
        if (!IsMounted(path)) return Exists(path);
        std::string bytes;
        return ReadFile(path, bytes, error) && WriteMaterialized(path, bytes, error);
    }
    bool Pack::ExtractTo(const std::filesystem::path &directory, std::string *error) const
    {
        if (!Verify(error)) return false;
        try
        {
            for (const auto &name : Files())
            {
                std::string bytes;
                if (Size(name) > bytes.max_size()) Fail("Asset too large to extract.");
                bytes.resize(static_cast<std::size_t>(Size(name)));
                if (!Read(name, 0, bytes, error) || !WriteMaterialized(directory / std::filesystem::u8path(name), bytes, error)) return false;
            }
            return true;
        }
        catch (const std::exception &e) { Error(error, e); return false; }
    }
    namespace
    {
        // A loose file holding binary text is read whole and decoded like a packed one.
        bool IsLooseBinaryText(const std::filesystem::path &path)
        {
            std::ifstream probe(path, std::ios::binary);
            char signature[8] = {};
            return probe.read(signature, sizeof(signature)) && IsBinaryText(std::string_view(signature, sizeof(signature)));
        }
    }

    InputFile::InputFile(const std::filesystem::path &path, std::ios::openmode mode) : std::istream(nullptr)
    {
        if (!IsMounted(path) && !IsLooseBinaryText(path))
        {
            m_open = m_file.open(path, mode | std::ios::in) != nullptr;
            rdbuf(&m_file);
        }
        else
        {
            std::string bytes;
            m_open = ReadFile(path, bytes);
#ifdef _WIN32
            if (!(mode & std::ios::binary))
            {
                std::size_t write = 0;
                for (std::size_t read = 0; read < bytes.size(); ++read)
                    if (!(bytes[read] == '\r' && read + 1 < bytes.size() && bytes[read + 1] == '\n')) bytes[write++] = bytes[read];
                bytes.resize(write);
            }
#endif
            m_memory.str(std::move(bytes)); rdbuf(&m_memory);
        }
        if (!m_open) setstate(std::ios::failbit);
        else if (mode & std::ios::ate) seekg(0, std::ios::end);
    }
    void InputFile::close() { if (m_file.is_open()) m_file.close(); m_open = false; }
}
