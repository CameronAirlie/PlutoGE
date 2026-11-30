#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <istream>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// Content packs: a game's files in one archive, read in place (docs/CONTENT_PACKS.md).
//
// Format version 3 (the writer's): each file is a payload of independently compressed 256 KiB blocks, so any range
// reads without decoding the rest; identical files share one payload; a compressed index at the end maps 64-bit path
// hashes to payloads, with an optional table of the paths themselves (enumeration and tools; mods need it). Packs
// carry a content version and the version a patch applies to, and patches can delete paths of the packs beneath them.
// Versions 1 and 2 still read.
namespace PlutoGE::content
{
    // How blocks are compressed. Each block records its own codec, so readers accept any mix.
    enum class PackCodec : std::uint8_t
    {
        Raw = 0,
        Zlib = 1, // format 2's codec
        Zstd = 3,
    };

    struct PackOptions
    {
        // False stores every block raw (codec and level are then ignored).
        bool compress = true;
        PackCodec codec = PackCodec::Zstd;
        // Codec level: zstd 1-22 (higher is smaller and slower to write; reading speed barely changes), zlib 1-9.
        int level = 9;
        // Reuse only compressed blocks whose decoded bytes match the source, written with the same codec and level.
        bool reuseExistingBlocks = true;
        // Keeps payloads that did not change at the offsets the previous pack at the output path gave them, appends
        // new ones, and leaves removed ones as zeroed gaps until they exceed `compactionThreshold` of the pack. A store
        // that patches by chunks of the file (Steam) then sends what changed, not everything after it. Off, the
        // layout is a pure function of the content: rewriting unchanged content gives the same bytes.
        bool stableLayout = false;
        double compactionThreshold = 0.25;
        // Each payload starts on a multiple of this many bytes (1 packs them tightly; 4096 suits chunked delivery).
        std::uint32_t alignment = 1;
        // Stores every path's name. Without it a pack answers lookups by path but cannot list its files.
        bool nameTable = true;
        // Recorded in the pack (Pack::Metadata).
        std::uint64_t contentVersion = 0;
        std::uint64_t baseVersion = 0; // a patch: the content version it applies to (0: any)
        std::string group;             // a content group (base, a DLC, optional content)
        // Paths this pack deletes from packs mounted before it (patches).
        std::vector<std::string> deletedPaths;
        // Encrypts the index and every block with this key (ContentCipher.h); readers need it registered.
        std::optional<std::array<std::uint8_t, 32>> encryptionKey;
    };
    struct PackWriteStatistics
    {
        std::uint64_t sourceBytes = 0, reusedBlocks = 0, compressedBlocks = 0;
        std::uint64_t storedBytes = 0;    // payload bytes written (after compression and deduplication)
        std::uint64_t duplicateFiles = 0; // files stored as another file's payload
        std::uint64_t keptPayloads = 0;   // payloads a stable layout left in place
        double elapsedMs = 0;
    };
    // Packs every file under `directory`. Files are stored in independently compressed 256 KiB blocks. CRCs detect
    // accidental corruption; they do not authenticate untrusted publishers.
    bool WritePack(const std::filesystem::path &directory, const std::filesystem::path &output,
                   const PackOptions &options = {}, std::string *error = nullptr, PackWriteStatistics *statistics = nullptr);

    struct PackMetadata
    {
        std::uint32_t formatVersion = 0;
        std::uint64_t contentVersion = 0;
        std::uint64_t baseVersion = 0;
        std::string group;
        bool hasNameTable = false;
        bool encrypted = false;
    };

    class Pack
    {
    public:
        static std::shared_ptr<Pack> Open(const std::filesystem::path &path, std::string *error = nullptr);
        // Every stored file's path; empty for a pack written without a name table.
        std::vector<std::string> Files() const;
        bool Contains(const std::string &path) const;
        // Whether this pack deletes `path` from the packs beneath it.
        bool Deletes(const std::string &path) const;
        std::uint64_t Size(const std::string &path) const;
        bool Read(const std::string &path, std::uint64_t offset, std::span<char> bytes, std::string *error = nullptr) const;
        bool Verify(std::string *error = nullptr) const;
        bool ExtractTo(const std::filesystem::path &directory, std::string *error = nullptr) const;
        const PackMetadata &Metadata() const;
        // The hash a version 3 pack knows `path` by (case-insensitive, '/'-separated).
        static std::uint64_t PathHash(std::string_view path);

        struct Impl;
    private:
        friend struct PackAccess;
        std::shared_ptr<Impl> m_impl;
    };

    // Later mounts override earlier mounts at the same virtual root, and their deletions hide earlier mounts' files.
    // Mount and unmount before loading assets; already loaded engine caches are unchanged.
    bool Mount(const std::filesystem::path &pack, const std::filesystem::path &root, std::string *error = nullptr);
    void UnmountAll();
    bool IsMounted(const std::filesystem::path &path);
    // Where `path` lies in mounted content, whether or not a pack holds it: the virtual root of the most recent mount
    // covering it, and its path below that root ('/'-separated, case as given).
    struct MountedLocation
    {
        std::filesystem::path root;
        std::string relative;
    };
    std::optional<MountedLocation> LocateMounted(const std::filesystem::path &path);
    bool Exists(const std::filesystem::path &path);
    bool IsRegularFile(const std::filesystem::path &path, std::error_code &error);
    std::uintmax_t FileSize(const std::filesystem::path &path, std::error_code &error);
    std::filesystem::file_time_type LastWriteTime(const std::filesystem::path &path, std::error_code &error);
    std::vector<std::filesystem::path> Files(const std::filesystem::path &root);
    bool ReadFile(const std::filesystem::path &path, std::string &bytes, std::string *error = nullptr);
    // Compatibility escape hatch for APIs such as hostfxr that need real files.
    bool Materialize(const std::filesystem::path &path, std::string *error = nullptr);

    // Loose files retain ordinary file streaming; packed files decode only the
    // requested asset into memory. Binary mode preserves bytes exactly.
    class InputFile : public std::istream
    {
    public:
        explicit InputFile(const std::filesystem::path &path, std::ios::openmode mode = std::ios::in);
        bool is_open() const { return m_open; }
        void close();
    private:
        std::filebuf m_file;
        std::stringbuf m_memory;
        bool m_open = false;
    };
}
