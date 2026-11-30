#pragma once

// The content pack's on-disk records, shared by the reader (ContentPack.cpp), the writer (ContentPackWriter.cpp) and
// the codecs (ContentPackCodec.cpp). docs/CONTENT_PACKS.md describes the layout.
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentCipher.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace PlutoGE::content::detail
{
    constexpr std::uint32_t BlockSize = 256 * 1024;
    constexpr std::uint64_t HeaderSize = 40;
    constexpr std::uint64_t MaxIndexSize = 256 * 1024 * 1024;
    constexpr std::uint32_t TombstonePayload = 0xffffffffu;
    // Format 3 header flags.
    constexpr std::uint32_t IndexZstd = 1u; // the stored index is one zstd frame
    constexpr std::uint32_t Encrypted = 2u; // the index and every block are encrypted (ContentCipher.h)

    // Block codecs as stored. LegacyXor is format 1's obfuscation, read only.
    enum class Codec : std::uint32_t
    {
        Raw = 0,
        Zlib = 1,
        LegacyXor = 2,
        Zstd = 3,
    };

    [[noreturn]] inline void Fail(const std::string &message) { throw std::runtime_error(message); }

    struct Block
    {
        std::uint64_t offset = 0;
        std::uint32_t stored = 0, raw = 0, crc = 0;
        Codec codec = Codec::Raw;
    };

    // One stored file's bytes (several paths may share it).
    struct Payload
    {
        std::array<std::uint8_t, 16> hash{}; // the first 16 bytes of the content's SHA-256 (format 3)
        std::uint64_t size = 0;
        std::vector<Block> blocks;
    };

    struct Entry
    {
        std::string name;                         // empty when the pack has no name table
        std::uint32_t payload = TombstonePayload; // TombstonePayload: deleted by this pack
    };

    // The pack index in memory, whatever the format version.
    struct Index
    {
        PackMetadata metadata;
        PackCodec codec = PackCodec::Raw; // what the writer used for compressed blocks
        int level = 0;
        std::vector<Payload> payloads;
        std::unordered_map<std::uint64_t, Entry> entries; // by path hash
    };

    // The reproducible key of a path: case-folded ASCII, '/'-separated, FNV-1a 64.
    std::uint64_t PathHash(std::string_view path);
    // Case folding for lookups on case-insensitive platforms (identity elsewhere).
    std::string Fold(std::string value);
    // Whether a path may name a pack file: relative, normalized, no traversal or device names.
    bool SafePath(const std::string &path);

    std::uint32_t Crc(std::span<const char> bytes);
    // Compresses one block; nullopt when the result is not smaller (the block is then stored raw).
    std::optional<std::string> Compress(PackCodec codec, int level, std::span<const char> raw);
    // Decodes one stored block into `raw` (raw.size() decoded bytes); throws on damage.
    void Decompress(Codec codec, std::span<const char> stored, std::span<char> raw);
    // The index's own compression (format 3).
    std::string CompressIndex(std::string_view index);
    std::string DecompressIndex(std::string_view stored, std::size_t maxSize);
    // Encrypts or decrypts stored bytes at `offset` in the pack. The nonce comes from the offset (and whether the bytes
    // are the index), so a block that stays where it was encrypts to the same bytes: chunked store updates still skip it.
    void Crypt(const PackKey &key, bool index, std::uint64_t offset, std::span<char> bytes);
}

namespace PlutoGE::content
{
    struct Pack::Impl
    {
        std::filesystem::path path;
        detail::Index index;
        std::optional<PackKey> key; // set when the pack is encrypted
        // Sizes readers see for binary text payloads (ContentText.h), by payload: probed once.
        mutable std::mutex sizesMutex;
        mutable std::unordered_map<std::uint32_t, std::uint64_t> readableSizes;
    };

    // The writer's view of a previous pack's records.
    struct PackAccess
    {
        static const detail::Index &IndexOf(const Pack &pack) { return pack.m_impl->index; }
        static const Pack::Impl *ImplOf(const Pack &pack) { return pack.m_impl.get(); }
    };
}
