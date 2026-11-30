#include "PlutoGE/platform/ContentCipher.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace PlutoGE::content
{
    namespace
    {
        constexpr std::uint32_t Rotate(std::uint32_t value, int bits) { return (value << bits) | (value >> (32 - bits)); }

        void QuarterRound(std::array<std::uint32_t, 16> &s, int a, int b, int c, int d)
        {
            s[a] += s[b]; s[d] ^= s[a]; s[d] = Rotate(s[d], 16);
            s[c] += s[d]; s[b] ^= s[c]; s[b] = Rotate(s[b], 12);
            s[a] += s[b]; s[d] ^= s[a]; s[d] = Rotate(s[d], 8);
            s[c] += s[d]; s[b] ^= s[c]; s[b] = Rotate(s[b], 7);
        }

        std::uint32_t Load32(const std::uint8_t *bytes)
        {
            return std::uint32_t(bytes[0]) | (std::uint32_t(bytes[1]) << 8) | (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
        }

        // One 64-byte key stream block (RFC 8439 section 2.3).
        std::array<std::uint8_t, 64> Block(const PackKey &key, const std::array<std::uint8_t, 12> &nonce, std::uint32_t counter)
        {
            std::array<std::uint32_t, 16> state{0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u};
            for (int i = 0; i < 8; ++i) state[4 + i] = Load32(key.data() + 4 * i);
            state[12] = counter;
            for (int i = 0; i < 3; ++i) state[13 + i] = Load32(nonce.data() + 4 * i);
            auto working = state;
            for (int round = 0; round < 10; ++round)
            {
                QuarterRound(working, 0, 4, 8, 12); QuarterRound(working, 1, 5, 9, 13);
                QuarterRound(working, 2, 6, 10, 14); QuarterRound(working, 3, 7, 11, 15);
                QuarterRound(working, 0, 5, 10, 15); QuarterRound(working, 1, 6, 11, 12);
                QuarterRound(working, 2, 7, 8, 13); QuarterRound(working, 3, 4, 9, 14);
            }
            std::array<std::uint8_t, 64> out{};
            for (int i = 0; i < 16; ++i)
            {
                const auto word = working[i] + state[i];
                for (int b = 0; b < 4; ++b) out[4 * i + b] = static_cast<std::uint8_t>(word >> (8 * b));
            }
            return out;
        }

        std::mutex KeysMutex;
        std::vector<PackKey> Keys;

        // The key slot: a marker, a guard pattern, then the key masked with the marker (all zeros: no key). Export finds
        // the marker and guard in a game's copy of the runtime and writes the masked key after them.
        constexpr std::size_t MarkerSize = 24, GuardSize = 8;
        constexpr std::uint8_t GuardByte = 0xa5;

        // The marker and guard as export searches for them, assembled here so that no other copy of the whole pattern
        // sits in the executable beside the slot.
        std::string SlotPattern()
        {
            std::string pattern = "PLUTOGE_";
            pattern += "PACK_KEY_";
            pattern += "SLOT_V1";
            pattern.resize(MarkerSize, '\0');
            pattern.append(GuardSize, static_cast<char>(GuardByte));
            return pattern;
        }

        std::uint8_t Mask(std::size_t index) { return static_cast<std::uint8_t>(0x5a ^ (index * 0x9d) ^ (index >> 1)); }
    }

    // volatile: the compiler must read the slot from the image, where export wrote the key.
    extern "C" volatile unsigned char PlutoGEPackKeySlot[MarkerSize + GuardSize + 32] = {
        'P', 'L', 'U', 'T', 'O', 'G', 'E', '_', 'P', 'A', 'C', 'K', '_', 'K', 'E', 'Y', '_', 'S', 'L', 'O', 'T', '_', 'V', '1',
        0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};

    void ChaCha20Xor(const PackKey &key, const std::array<std::uint8_t, 12> &nonce, std::uint32_t counter, std::span<char> bytes)
    {
        for (std::size_t at = 0; at < bytes.size(); at += 64, ++counter)
        {
            const auto stream = Block(key, nonce, counter);
            const auto count = std::min<std::size_t>(64, bytes.size() - at);
            for (std::size_t i = 0; i < count; ++i) bytes[at + i] = static_cast<char>(static_cast<std::uint8_t>(bytes[at + i]) ^ stream[i]);
        }
    }

    std::string PackKeyToHex(const PackKey &key)
    {
        static constexpr char Digits[] = "0123456789abcdef";
        std::string hex;
        for (const auto byte : key)
        {
            hex.push_back(Digits[byte >> 4]);
            hex.push_back(Digits[byte & 15]);
        }
        return hex;
    }

    std::optional<PackKey> PackKeyFromHex(std::string_view hex)
    {
        if (hex.size() != 64) return std::nullopt;
        const auto digit = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        PackKey key{};
        for (std::size_t i = 0; i < key.size(); ++i)
        {
            const int high = digit(hex[2 * i]), low = digit(hex[2 * i + 1]);
            if (high < 0 || low < 0) return std::nullopt;
            key[i] = static_cast<std::uint8_t>(high * 16 + low);
        }
        return key;
    }

    PackKey GeneratePackKey()
    {
        PackKey key{};
#ifdef _WIN32
        if (BCryptGenRandom(nullptr, key.data(), static_cast<ULONG>(key.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
            return key;
#endif
        std::random_device device;
        for (auto &byte : key) byte = static_cast<std::uint8_t>(device());
        return key;
    }

    void RegisterPackKey(const PackKey &key)
    {
        std::lock_guard lock(KeysMutex);
        if (std::find(Keys.begin(), Keys.end(), key) == Keys.end()) Keys.push_back(key);
    }
    void ClearPackKeys()
    {
        std::lock_guard lock(KeysMutex);
        Keys.clear();
    }
    std::vector<PackKey> RegisteredPackKeys()
    {
        std::lock_guard lock(KeysMutex);
        return Keys;
    }
    void RegisterPackKeyFromEnvironment()
    {
        if (const char *hex = std::getenv("PLUTOGE_PACK_KEY"))
            if (const auto key = PackKeyFromHex(hex)) RegisterPackKey(*key);
    }

    std::optional<PackKey> EmbeddedPackKey()
    {
        PackKey key{};
        bool present = false;
        for (std::size_t i = 0; i < key.size(); ++i)
        {
            const auto stored = PlutoGEPackKeySlot[MarkerSize + GuardSize + i];
            present = present || stored != 0;
            key[i] = static_cast<std::uint8_t>(stored ^ Mask(i));
        }
        return present ? std::optional<PackKey>(key) : std::nullopt;
    }

    bool EmbedPackKey(const std::filesystem::path &executable, const PackKey &key, std::string *error)
    {
        std::string bytes;
        {
            std::ifstream input(executable, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(input), {});
            if (!input && !input.eof())
            {
                if (error) *error = "Cannot read " + executable.string();
                return false;
            }
        }
        const auto pattern = SlotPattern();
        const auto at = bytes.find(pattern);
        if (at == std::string::npos || bytes.find(pattern, at + 1) != std::string::npos || at + pattern.size() + key.size() > bytes.size())
        {
            if (error) *error = executable.filename().string() + " has no single content key slot; rebuild the runtime.";
            return false;
        }
        for (std::size_t i = 0; i < key.size(); ++i)
            bytes[at + pattern.size() + i] = static_cast<char>(key[i] ^ Mask(i));
        std::ofstream output(executable, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output)
        {
            if (error) *error = "Cannot write " + executable.string();
            return false;
        }
        return true;
    }

    void RegisterAvailablePackKeys()
    {
        if (const auto key = EmbeddedPackKey()) RegisterPackKey(*key);
        RegisterPackKeyFromEnvironment();
    }
}
