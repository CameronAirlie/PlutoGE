#include "ContentPackFormat.h"

#include <algorithm>
#include <sstream>
#include <zlib.h>
#include <zstd.h>

namespace PlutoGE::content::detail
{
    std::uint64_t PathHash(std::string_view path)
    {
        std::uint64_t hash = 1469598103934665603ull;
        for (unsigned char c : path)
        {
            if (c == '\\') c = '/';
            if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
            hash ^= c;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    std::string Fold(std::string value)
    {
#ifdef _WIN32
        for (auto &c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
#endif
        return value;
    }

    bool SafePath(const std::string &path)
    {
        if (path.empty() || path.size() > 4096 || path.front() == '/' || path.back() == '/') return false;
        if (path.find_first_of("\\:\0", 0, 3) != std::string::npos) return false;
        std::istringstream parts(path);
        std::string part;
        while (std::getline(parts, part, '/'))
        {
            if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
            for (unsigned char c : part) if (c < 32 || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') return false;
            auto stem = part.substr(0, part.find('.'));
            for (auto &c : stem) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
                (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9')) return false;
        }
        return true;
    }

    std::uint32_t Crc(std::span<const char> bytes)
    {
        return static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef *>(bytes.data()), static_cast<uInt>(bytes.size())));
    }

    std::optional<std::string> Compress(PackCodec codec, int level, std::span<const char> raw)
    {
        std::string stored;
        switch (codec)
        {
        case PackCodec::Zlib:
        {
            uLongf size = compressBound(static_cast<uLong>(raw.size()));
            stored.resize(size);
            if (compress2(reinterpret_cast<Bytef *>(stored.data()), &size, reinterpret_cast<const Bytef *>(raw.data()),
                          static_cast<uLong>(raw.size()), std::clamp(level, 1, 9)) != Z_OK)
                return std::nullopt;
            stored.resize(size);
            break;
        }
        case PackCodec::Zstd:
        {
            stored.resize(ZSTD_compressBound(raw.size()));
            const auto size = ZSTD_compress(stored.data(), stored.size(), raw.data(), raw.size(),
                                            std::clamp(level, 1, ZSTD_maxCLevel()));
            if (ZSTD_isError(size)) return std::nullopt;
            stored.resize(size);
            break;
        }
        default:
            return std::nullopt;
        }
        if (stored.size() >= raw.size()) return std::nullopt;
        return stored;
    }

    void Decompress(Codec codec, std::span<const char> stored, std::span<char> raw)
    {
        switch (codec)
        {
        case Codec::Raw:
            if (stored.size() != raw.size()) Fail("Raw pack block size mismatch.");
            std::copy(stored.begin(), stored.end(), raw.begin());
            return;
        case Codec::LegacyXor:
            if (stored.size() != raw.size()) Fail("Legacy pack block size mismatch.");
            std::transform(stored.begin(), stored.end(), raw.begin(), [](char c) { return static_cast<char>(static_cast<unsigned char>(c) ^ 0xA7); });
            return;
        case Codec::Zlib:
        {
            uLongf size = static_cast<uLongf>(raw.size());
            if (uncompress(reinterpret_cast<Bytef *>(raw.data()), &size, reinterpret_cast<const Bytef *>(stored.data()),
                           static_cast<uLong>(stored.size())) != Z_OK || size != raw.size())
                Fail("Pack decompression failed.");
            return;
        }
        case Codec::Zstd:
        {
            const auto size = ZSTD_decompress(raw.data(), raw.size(), stored.data(), stored.size());
            if (ZSTD_isError(size) || size != raw.size()) Fail("Pack decompression failed.");
            return;
        }
        }
        Fail("Unsupported pack block codec.");
    }

    void Crypt(const PackKey &key, bool index, std::uint64_t offset, std::span<char> bytes)
    {
        std::array<std::uint8_t, 12> nonce{};
        nonce[0] = index ? 2 : 1;
        for (int i = 0; i < 8; ++i) nonce[4 + i] = static_cast<std::uint8_t>(offset >> (8 * i));
        ChaCha20Xor(key, nonce, 0, bytes);
    }

    std::string CompressIndex(std::string_view index)
    {
        std::string stored(ZSTD_compressBound(index.size()), '\0');
        const auto size = ZSTD_compress(stored.data(), stored.size(), index.data(), index.size(), 19);
        if (ZSTD_isError(size)) Fail("Cannot compress the pack index.");
        stored.resize(size);
        return stored;
    }

    std::string DecompressIndex(std::string_view stored, std::size_t maxSize)
    {
        const auto size = ZSTD_getFrameContentSize(stored.data(), stored.size());
        if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || size > maxSize) Fail("Invalid pack index.");
        std::string index(static_cast<std::size_t>(size), '\0');
        const auto decoded = ZSTD_decompress(index.data(), index.size(), stored.data(), stored.size());
        if (ZSTD_isError(decoded) || decoded != index.size()) Fail("Invalid pack index.");
        return index;
    }
}
