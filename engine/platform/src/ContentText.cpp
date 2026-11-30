#include "PlutoGE/platform/ContentText.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace PlutoGE::content
{
    namespace
    {
        constexpr std::string_view Signature = "PLUTOTX1";
        // Separator codes are 0..N-1; token i is code N + i.
        constexpr std::array<char, 8> Separators{'\t', '\n', '\r', ' ', ',', '=', ':', ';'};
        constexpr std::size_t MaxDecodedSize = std::size_t(1) << 31;

        int SeparatorCode(char c)
        {
            const auto found = std::find(Separators.begin(), Separators.end(), c);
            return found == Separators.end() ? -1 : static_cast<int>(found - Separators.begin());
        }

        void PutVarint(std::string &out, std::uint64_t value)
        {
            while (value >= 0x80)
            {
                out.push_back(static_cast<char>((value & 0x7f) | 0x80));
                value >>= 7;
            }
            out.push_back(static_cast<char>(value));
        }

        bool GetVarint(std::string_view bytes, std::size_t &at, std::uint64_t &value)
        {
            value = 0;
            for (int shift = 0; shift < 64; shift += 7)
            {
                if (at >= bytes.size()) return false;
                const auto byte = static_cast<unsigned char>(bytes[at++]);
                value |= std::uint64_t(byte & 0x7f) << shift;
                if (!(byte & 0x80)) return true;
            }
            return false;
        }
    }

    bool IsBinaryText(std::string_view bytes) noexcept { return bytes.starts_with(Signature); }

    std::optional<std::uint64_t> BinaryTextSize(std::string_view prefix)
    {
        if (!IsBinaryText(prefix)) return std::nullopt;
        std::size_t at = Signature.size();
        std::uint64_t size = 0;
        if (!GetVarint(prefix, at, size) || size > MaxDecodedSize) return std::nullopt;
        return size;
    }

    std::string EncodeBinaryText(std::string_view text)
    {
        // Tokens in order, then the dictionary ordered by frequency (frequent tokens get one-byte codes).
        std::vector<std::string_view> sequence;
        std::unordered_map<std::string_view, std::uint64_t> counts;
        for (std::size_t at = 0; at < text.size();)
        {
            if (SeparatorCode(text[at]) >= 0)
            {
                sequence.push_back(text.substr(at, 1));
                ++at;
                continue;
            }
            auto end = at;
            while (end < text.size() && SeparatorCode(text[end]) < 0) ++end;
            const auto token = text.substr(at, end - at);
            sequence.push_back(token);
            ++counts[token];
            at = end;
        }
        std::vector<std::pair<std::string_view, std::uint64_t>> dictionary(counts.begin(), counts.end());
        std::sort(dictionary.begin(), dictionary.end(), [](const auto &a, const auto &b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
        std::unordered_map<std::string_view, std::uint64_t> codes;
        for (std::size_t i = 0; i < dictionary.size(); ++i) codes.emplace(dictionary[i].first, Separators.size() + i);

        std::string out(Signature);
        PutVarint(out, text.size());
        PutVarint(out, dictionary.size());
        for (const auto &[token, count] : dictionary)
        {
            PutVarint(out, token.size());
            out.append(token);
        }
        PutVarint(out, sequence.size());
        for (const auto &item : sequence)
        {
            const int separator = item.size() == 1 ? SeparatorCode(item[0]) : -1;
            PutVarint(out, separator >= 0 ? static_cast<std::uint64_t>(separator) : codes.at(item));
        }
        return out;
    }

    std::optional<std::string> DecodeBinaryText(std::string_view bytes)
    {
        if (!IsBinaryText(bytes)) return std::nullopt;
        std::size_t at = Signature.size();
        std::uint64_t size = 0, tokenCount = 0, sequenceLength = 0;
        if (!GetVarint(bytes, at, size) || size > MaxDecodedSize || !GetVarint(bytes, at, tokenCount) || tokenCount > bytes.size())
            return std::nullopt;
        std::vector<std::string_view> tokens;
        tokens.reserve(static_cast<std::size_t>(tokenCount));
        for (std::uint64_t i = 0; i < tokenCount; ++i)
        {
            std::uint64_t length = 0;
            if (!GetVarint(bytes, at, length) || length > bytes.size() - at) return std::nullopt;
            tokens.push_back(bytes.substr(at, static_cast<std::size_t>(length)));
            at += static_cast<std::size_t>(length);
        }
        if (!GetVarint(bytes, at, sequenceLength) || sequenceLength > bytes.size() - at) return std::nullopt;
        std::string text;
        text.reserve(static_cast<std::size_t>(size));
        for (std::uint64_t i = 0; i < sequenceLength; ++i)
        {
            std::uint64_t code = 0;
            if (!GetVarint(bytes, at, code)) return std::nullopt;
            if (code < Separators.size()) text.push_back(Separators[static_cast<std::size_t>(code)]);
            else if (code - Separators.size() < tokens.size()) text.append(tokens[static_cast<std::size_t>(code - Separators.size())]);
            else return std::nullopt;
            if (text.size() > size) return std::nullopt;
        }
        if (at != bytes.size() || text.size() != size) return std::nullopt;
        return text;
    }
}
