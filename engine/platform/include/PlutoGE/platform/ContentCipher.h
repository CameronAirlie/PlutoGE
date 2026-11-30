#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Content pack encryption (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 6).
//
// An encrypted pack hides its index and payloads from anyone without the key. The game must be able to read its own
// content, so the key ships inside the game's executable: this keeps casual extraction and asset browsing out, as
// encrypted packs do in other engines, but cannot stop someone who reverse-engineers the executable. ChaCha20
// (RFC 8439) keeps it fast in portable code; the packs' per-block CRCs still detect damage.
namespace PlutoGE::content
{
    using PackKey = std::array<std::uint8_t, 32>;

    // XORs `bytes` with the ChaCha20 key stream for `key`, `nonce` and the starting block `counter`. Encrypts and
    // decrypts alike.
    void ChaCha20Xor(const PackKey &key, const std::array<std::uint8_t, 12> &nonce, std::uint32_t counter, std::span<char> bytes);

    // A key as 64 hex digits, and back (nothing for any other text).
    [[nodiscard]] std::string PackKeyToHex(const PackKey &key);
    [[nodiscard]] std::optional<PackKey> PackKeyFromHex(std::string_view hex);
    // 32 bytes from the operating system's random source.
    [[nodiscard]] PackKey GeneratePackKey();

    // Keys Pack::Open tries on encrypted packs, in order. A game registers its own before mounting content.
    void RegisterPackKey(const PackKey &key);
    void ClearPackKeys();
    [[nodiscard]] std::vector<PackKey> RegisteredPackKeys();
    // Registers PLUTOGE_PACK_KEY (64 hex digits) when it is set, for tools reading a game's encrypted packs.
    void RegisterPackKeyFromEnvironment();

    // The key this executable carries: export writes it into a game's copy of the runtime (EmbedPackKey). Nothing for
    // an executable without one (the engine's own runtime, the editor, tests).
    [[nodiscard]] std::optional<PackKey> EmbeddedPackKey();
    // Writes `key`, masked, into the key slot of the executable at `executable`. False when it has no slot, or more than
    // one place looks like one.
    bool EmbedPackKey(const std::filesystem::path &executable, const PackKey &key, std::string *error = nullptr);
    // Registers EmbeddedPackKey and PLUTOGE_PACK_KEY: what a game or a tool does before opening its packs.
    void RegisterAvailablePackKeys();
}
