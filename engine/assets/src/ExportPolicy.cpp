#include "PlutoGE/assets/ExportPolicy.h"

#include "PlutoGE/assets/Project.h"
#include "PlutoGE/platform/ContentCipher.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <memory>
#include <tuple>

namespace PlutoGE::assets
{
    namespace
    {
        std::string Lower(std::string_view text)
        {
            std::string result(text);
            std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return result;
        }

        // Just enough JSON for runtimeconfig.json: objects, arrays, strings (escapes kept verbatim except \" and \\),
        // and scalars read as text.
        struct JsonValue
        {
            enum class Kind { Scalar, String, Object, Array } kind = Kind::Scalar;
            std::string text;
            std::map<std::string, std::shared_ptr<JsonValue>> members;
            std::vector<std::shared_ptr<JsonValue>> items;

            const JsonValue *Member(std::string_view name) const
            {
                const auto found = members.find(std::string(name));
                return found == members.end() ? nullptr : found->second.get();
            }
            std::string_view String(std::string_view name) const
            {
                const auto *value = Member(name);
                return value && value->kind == Kind::String ? std::string_view(value->text) : std::string_view{};
            }
        };

        class JsonReader
        {
        public:
            explicit JsonReader(std::string_view text) : m_text(text) {}

            std::shared_ptr<JsonValue> Document()
            {
                auto value = Value(0);
                Skip();
                if (value && m_at != m_text.size()) return nullptr;
                return value;
            }

        private:
            static constexpr int MaxDepth = 64;

            void Skip()
            {
                while (m_at < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_at]))) ++m_at;
            }
            bool Take(char c)
            {
                Skip();
                if (m_at < m_text.size() && m_text[m_at] == c) { ++m_at; return true; }
                return false;
            }
            std::optional<std::string> String()
            {
                if (!Take('"')) return std::nullopt;
                std::string result;
                while (m_at < m_text.size())
                {
                    const char c = m_text[m_at++];
                    if (c == '"') return result;
                    if (c == '\\')
                    {
                        if (m_at >= m_text.size()) return std::nullopt;
                        const char escaped = m_text[m_at++];
                        if (escaped == '"' || escaped == '\\' || escaped == '/') result.push_back(escaped);
                        else { result.push_back('\\'); result.push_back(escaped); }
                        continue;
                    }
                    result.push_back(c);
                }
                return std::nullopt;
            }
            std::shared_ptr<JsonValue> Value(int depth)
            {
                if (depth > MaxDepth) return nullptr;
                Skip();
                if (m_at >= m_text.size()) return nullptr;
                auto value = std::make_shared<JsonValue>();
                const char c = m_text[m_at];
                if (c == '{')
                {
                    ++m_at;
                    value->kind = JsonValue::Kind::Object;
                    if (Take('}')) return value;
                    do
                    {
                        auto key = String();
                        if (!key || !Take(':')) return nullptr;
                        auto member = Value(depth + 1);
                        if (!member) return nullptr;
                        value->members[*key] = std::move(member);
                    } while (Take(','));
                    return Take('}') ? value : nullptr;
                }
                if (c == '[')
                {
                    ++m_at;
                    value->kind = JsonValue::Kind::Array;
                    if (Take(']')) return value;
                    do
                    {
                        auto item = Value(depth + 1);
                        if (!item) return nullptr;
                        value->items.push_back(std::move(item));
                    } while (Take(','));
                    return Take(']') ? value : nullptr;
                }
                if (c == '"')
                {
                    auto text = String();
                    if (!text) return nullptr;
                    value->kind = JsonValue::Kind::String;
                    value->text = std::move(*text);
                    return value;
                }
                const auto start = m_at;
                while (m_at < m_text.size() && m_text[m_at] != ',' && m_text[m_at] != '}' && m_text[m_at] != ']' &&
                       !std::isspace(static_cast<unsigned char>(m_text[m_at])))
                    ++m_at;
                if (m_at == start) return nullptr;
                value->text = std::string(m_text.substr(start, m_at - start));
                return value;
            }

            std::string_view m_text;
            std::size_t m_at = 0;
        };

        bool ParseNumber(std::string_view text, std::uint32_t &value)
        {
            if (text.empty()) return false;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            return result.ec == std::errc{} && result.ptr == text.data() + text.size();
        }
    }

    ExportTarget ExportTarget::FromManifest(const ProjectManifest &manifest)
    {
        ExportTarget target;
        target.openGl = manifest.graphicsApi == render::rhi::GraphicsApi::OpenGL;
        target.dlss = manifest.packaging.includeDlss;
        target.shipping = manifest.buildShipping;
        target.precompiledShaderGraphs = !target.openGl && manifest.packaging.precompileShaderGraphs;
        // Development rebuilds often; Shipping is written once per release and downloaded by every player.
        target.compressionLevel = manifest.packaging.compressionLevel > 0 ? manifest.packaging.compressionLevel
                                                                         : (manifest.buildShipping ? 19 : 3);
        target.nameTable = manifest.packaging.nameTable;
        target.contentVersion = manifest.packaging.contentVersion;
        target.binaryText = manifest.packaging.binaryText;
        if (manifest.packaging.encrypt)
            target.encryptionKey = content::PackKeyFromHex(manifest.packaging.encryptionKey);
        return target;
    }

    bool ExportTarget::EncodesAsBinaryText(const std::filesystem::path &relativePath) const
    {
        if (!binaryText) return false;
        const auto extension = Lower(relativePath.extension().string());
        for (const auto *text : {".plutoscene", ".plutoprefab", ".plutomaterial", ".plutoparticles", ".plutoshadergraph",
                                 ".plutopostprocess"})
            if (extension == text) return true;
        return false;
    }

    content::PackOptions ExportTarget::PackOptions(bool compress) const
    {
        content::PackOptions options;
        options.compress = compress;
        options.codec = content::PackCodec::Zstd;
        options.level = compressionLevel;
        options.stableLayout = true;
        options.alignment = 4096;
        options.nameTable = nameTable;
        options.contentVersion = contentVersion;
        options.group = "base";
        options.encryptionKey = encryptionKey;
        return options;
    }

    bool ExportTarget::ShipsRuntimeLibrary(const std::filesystem::path &fileName) const
    {
        const auto name = Lower(fileName.filename().string());
        // NVIDIA DLSS and the Streamline plugins that load it (VulkanDevice's Streamline integration).
        const bool dlssLibrary = name.starts_with("nvngx_dlss") || name.starts_with("sl.");
        // The Slang compiler only compiles shader-graph variants at run time.
        const bool slangLibrary = name.starts_with("slang");
        return (!dlssLibrary || dlss) && (!slangLibrary || !precompiledShaderGraphs);
    }

    bool ExportTarget::ShipsShaderFile(const std::filesystem::path &relativePath) const
    {
        const auto name = Lower(relativePath.filename().string());
        // Build intermediates: Slang's GLSL before NormalizeOpenGLShader, and the source-copy stamp.
        if (name.ends_with(".glsl.raw") || name == ".stamp") return false;
        // OpenGL reads GLSL; Vulkan reads SPIR-V. Shader sources (source/) feed runtime shader-graph variants.
        if (name.ends_with(".glsl")) return openGl;
        // Shader sources feed runtime shader-graph compilation only.
        const auto generic = Lower(relativePath.generic_string());
        if (generic.starts_with("source/")) return !precompiledShaderGraphs;
        return true;
    }

    bool ExportTarget::ShipsCookedReference(std::string_view reference) const
    {
        const auto name = Lower(reference);
        // The editor's per-machine import caches, keyed by its own paths: the game uses the export's cooked imports.
        if (name.find("/.plutoge-cache/") != std::string::npos) return false;
        // Compiler documentation for IDEs: the script SDK carries it; the game never reads it.
        if (name.ends_with(".xml") && name.find("/managed/") != std::string::npos) return false;
        // Debug symbols give script stack traces line numbers: Development keeps them.
        if (name.ends_with(".pdb")) return !shipping;
        return true;
    }

    std::optional<DotnetVersion> DotnetVersion::Parse(std::string_view text)
    {
        DotnetVersion version;
        const auto dash = text.find('-');
        if (dash != std::string_view::npos)
        {
            version.prerelease = std::string(text.substr(dash + 1));
            if (version.prerelease.empty()) return std::nullopt;
            text = text.substr(0, dash);
        }
        std::uint32_t *parts[] = {&version.major, &version.minor, &version.patch};
        for (std::size_t index = 0; index < 3; ++index)
        {
            const auto dot = text.find('.');
            const auto part = index < 2 ? text.substr(0, dot) : text;
            if ((index < 2 && dot == std::string_view::npos) || !ParseNumber(part, *parts[index])) return std::nullopt;
            if (index < 2) text = text.substr(dot + 1);
        }
        return version;
    }

    std::string DotnetVersion::ToString() const
    {
        auto text = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
        if (!prerelease.empty()) text += "-" + prerelease;
        return text;
    }

    std::strong_ordering DotnetVersion::operator<=>(const DotnetVersion &other) const
    {
        if (const auto order = std::tie(major, minor, patch) <=> std::tie(other.major, other.minor, other.patch); order != 0)
            return order;
        if (prerelease.empty() || other.prerelease.empty())
            return prerelease.empty() <=> other.prerelease.empty(); // a release is newer than its pre-releases
        return prerelease <=> other.prerelease;
    }

    std::optional<DotnetFrameworkRequest> DotnetFrameworkRequest::ParseRuntimeConfig(std::string_view json, std::string *error)
    {
        const auto fail = [&](std::string message) -> std::optional<DotnetFrameworkRequest>
        {
            if (error) *error = std::move(message);
            return std::nullopt;
        };
        const auto document = JsonReader(json).Document();
        const auto *options = document ? document->Member("runtimeOptions") : nullptr;
        if (!options || options->kind != JsonValue::Kind::Object) return fail("runtimeconfig.json has no runtimeOptions object");

        DotnetFrameworkRequest request;
        const JsonValue *framework = options->Member("framework");
        if (const auto *frameworks = options->Member("frameworks"); !framework && frameworks)
            for (const auto &item : frameworks->items)
                if (item->String("name") == request.name) framework = item.get();
        if (!framework || framework->String("name") != request.name)
            return fail("runtimeconfig.json does not name the Microsoft.NETCore.App framework");
        const auto version = DotnetVersion::Parse(framework->String("version"));
        if (!version) return fail("runtimeconfig.json has an invalid framework version");
        request.version = *version;
        if (const auto rollForward = options->String("rollForward"); !rollForward.empty())
            request.rollForward = std::string(rollForward);
        if (error) error->clear();
        return request;
    }

    std::optional<DotnetVersion> SelectDotnetFramework(const DotnetFrameworkRequest &request,
                                                       std::span<const DotnetVersion> installed)
    {
        const auto &wanted = request.version;
        const auto policy = Lower(request.rollForward);
        // Pre-release frameworks are candidates only for a pre-release request (as DOTNET_ROLL_FORWARD_TO_PRERELEASE
        // is off by default).
        std::vector<DotnetVersion> candidates;
        for (const auto &version : installed)
            if (version >= wanted && (version.prerelease.empty() || !wanted.prerelease.empty()))
                candidates.push_back(version);
        std::sort(candidates.begin(), candidates.end());
        if (candidates.empty()) return std::nullopt;

        const auto latestIn = [&](std::uint32_t major, std::optional<std::uint32_t> minor) -> std::optional<DotnetVersion>
        {
            std::optional<DotnetVersion> best;
            for (const auto &version : candidates)
                if (version.major == major && (!minor || version.minor == *minor)) best = version;
            return best;
        };
        // The lowest major.minor at or above `fromMinor` within `major`, at its latest patch.
        const auto lowestMinorIn = [&](std::uint32_t major, std::uint32_t fromMinor) -> std::optional<DotnetVersion>
        {
            for (const auto &version : candidates)
                if (version.major == major && version.minor >= fromMinor) return latestIn(major, version.minor);
            return std::nullopt;
        };

        if (policy == "disable")
        {
            for (const auto &version : candidates)
                if (version == wanted) return version;
            return std::nullopt;
        }
        if (policy == "latestpatch") return latestIn(wanted.major, wanted.minor);
        if (policy == "latestminor") return latestIn(wanted.major, std::nullopt);
        if (policy == "latestmajor") return candidates.back();
        if (auto version = lowestMinorIn(wanted.major, wanted.minor)) return version;
        if (policy == "major")
            for (const auto &version : candidates)
                if (version.major > wanted.major) return lowestMinorIn(version.major, 0);
        return std::nullopt; // "minor" (the default) stays within the requested major
    }
}
