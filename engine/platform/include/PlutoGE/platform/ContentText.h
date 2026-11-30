#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// Binary text: a reversible encoding of the engine's text asset formats (scenes, materials, particle systems...) for
// exported games (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 4).
//
// The text is split into tokens (runs between tab, newline, space, comma, equals, colon and semicolon), each distinct
// token is stored once in a dictionary ordered by frequency, and the text becomes a sequence of variable-length token
// and separator codes. Decoding gives back the exact bytes, so every text parser reads an encoded file unchanged: the
// content layer (ReadFile, InputFile) decodes it on read. An extracted file is not readable text, repeated tokens are
// stored once, and loose text files (mods) still read as they are.
namespace PlutoGE::content
{
    // Whether `bytes` starts with the binary text signature.
    [[nodiscard]] bool IsBinaryText(std::string_view bytes) noexcept;
    [[nodiscard]] std::string EncodeBinaryText(std::string_view text);
    // The original text, or nothing when `bytes` is not complete, valid binary text.
    [[nodiscard]] std::optional<std::string> DecodeBinaryText(std::string_view bytes);
    // The decoded size, from the start of binary text (BinaryTextHeaderBytes are enough); nothing for other bytes.
    inline constexpr std::size_t BinaryTextHeaderBytes = 18;
    [[nodiscard]] std::optional<std::uint64_t> BinaryTextSize(std::string_view prefix);
}
