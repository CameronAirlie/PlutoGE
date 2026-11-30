#include "PlutoGE/assets/PackagingSettings.h"

#include <cctype>
#include <charconv>
#include <ostream>
#include <string_view>

namespace PlutoGE::assets
{
    namespace
    {
        template <class T>
        bool ParseNumber(std::string_view text, T &value)
        {
            const auto [at, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            return error == std::errc{} && at == text.data() + text.size();
        }

        bool ParseFlag(std::string_view text, bool &value)
        {
            if (text == "1") { value = true; return true; }
            if (text == "0") { value = false; return true; }
            return false;
        }
    }

    bool IsValidContentGroupName(std::string_view name) noexcept
    {
        if (name.empty() || name.size() > 64) return false;
        for (const unsigned char c : name)
            if (!(std::isalnum(c) || c == '_')) return false;
        return true;
    }

    bool ParsePackagingSetting(std::span<const std::string> tokens, ProjectPackagingSettings &settings)
    {
        if (tokens.size() < 2) return false;
        const std::string_view key = tokens[0];
        if (key == "PACKAGING_DLSS") return ParseFlag(tokens[1], settings.includeDlss);
        if (key == "PACKAGING_NAME_TABLE") return ParseFlag(tokens[1], settings.nameTable);
        if (key == "PACKAGING_COMPRESSION_LEVEL") return ParseNumber(tokens[1], settings.compressionLevel) &&
                                                         settings.compressionLevel >= 0 && settings.compressionLevel <= 22;
        if (key == "PACKAGING_CONTENT_VERSION") return ParseNumber(tokens[1], settings.contentVersion);
        if (key == "PACKAGING_BINARY_TEXT") return ParseFlag(tokens[1], settings.binaryText);
        if (key == "PACKAGING_ENCRYPT") return ParseFlag(tokens[1], settings.encrypt);
        if (key == "PACKAGING_PRECOMPILE_SHADER_GRAPHS") return ParseFlag(tokens[1], settings.precompileShaderGraphs);
        if (key == "PACKAGING_ENCRYPTION_KEY")
        {
            settings.encryptionKey = tokens[1];
            return true;
        }
        if (key == "PACKAGING_GROUP")
        {
            if (tokens.size() < 3 || !IsValidContentGroupName(tokens[1]) || tokens[2].empty()) return false;
            settings.groups.push_back({tokens[1], tokens[2]});
            return true;
        }
        return false;
    }

    void WritePackagingSettings(std::ostream &output, const ProjectPackagingSettings &settings)
    {
        const ProjectPackagingSettings defaults;
        if (settings.includeDlss != defaults.includeDlss)
            output << "PACKAGING_DLSS\t" << (settings.includeDlss ? 1 : 0) << '\n';
        if (settings.nameTable != defaults.nameTable)
            output << "PACKAGING_NAME_TABLE\t" << (settings.nameTable ? 1 : 0) << '\n';
        if (settings.compressionLevel != defaults.compressionLevel)
            output << "PACKAGING_COMPRESSION_LEVEL\t" << settings.compressionLevel << '\n';
        if (settings.binaryText != defaults.binaryText)
            output << "PACKAGING_BINARY_TEXT\t" << (settings.binaryText ? 1 : 0) << '\n';
        for (const auto &group : settings.groups)
            output << "PACKAGING_GROUP\t" << group.name << '\t' << group.folder << '\n';
        if (settings.precompileShaderGraphs != defaults.precompileShaderGraphs)
            output << "PACKAGING_PRECOMPILE_SHADER_GRAPHS\t" << (settings.precompileShaderGraphs ? 1 : 0) << '\n';
        if (settings.encrypt != defaults.encrypt)
            output << "PACKAGING_ENCRYPT\t" << (settings.encrypt ? 1 : 0) << '\n';
        if (!settings.encryptionKey.empty())
            output << "PACKAGING_ENCRYPTION_KEY\t" << settings.encryptionKey << '\n';
        if (settings.contentVersion != defaults.contentVersion)
            output << "PACKAGING_CONTENT_VERSION\t" << settings.contentVersion << '\n';
    }
}
