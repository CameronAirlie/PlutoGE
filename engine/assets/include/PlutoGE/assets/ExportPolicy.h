#pragma once

#include "PlutoGE/platform/ContentPack.h"

#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace PlutoGE::assets
{
    struct ProjectManifest;

    // What a game build needs from the engine's runtime files, decided once from the project (graphics API,
    // packaging settings, build profile). Export asks it which files ship, instead of copying everything the editor's
    // runtime folder holds (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 1). New platforms, APIs or optional runtime
    // components add a field here and a rule below.
    struct ExportTarget
    {
        bool openGl = false;   // the runtime reads OpenGL shader sources (.glsl)
        bool dlss = false;     // NVIDIA DLSS and its Streamline DLLs
        bool shipping = false; // Shipping profile: no debug symbols
        // Shader-graph variants are compiled at export (Vulkan): no Slang compiler or shader sources ship.
        bool precompiledShaderGraphs = false;

        [[nodiscard]] static ExportTarget FromManifest(const ProjectManifest &manifest);

        // A DLL (or shared object) beside the runtime executable.
        [[nodiscard]] bool ShipsRuntimeLibrary(const std::filesystem::path &fileName) const;
        // A file under the runtime's Shaders directory, by its path relative to that directory.
        [[nodiscard]] bool ShipsShaderFile(const std::filesystem::path &relativePath) const;
        // A cooked project file, by its project:// reference.
        [[nodiscard]] bool ShipsCookedReference(std::string_view reference) const;

        // How the game's content pack is written: zstd at the profile's level (packaging can override), payloads in a
        // stable, 4 KiB aligned layout so a rebuild changes only what changed (store patches stay small), and the
        // project's name table and content version.
        int compressionLevel = 3;
        bool nameTable = true;
        bool binaryText = true;
        // The content packs' encryption key (PACKAGING_ENCRYPT); export also writes it into the game's executable.
        std::optional<std::array<std::uint8_t, 32>> encryptionKey;
        // A staged content file (path relative to the content root) the export stores as binary text: engine text
        // formats read only through the content layer. Not manifests and model packages, whose bytes are checked
        // against recorded digests, nor files scripts read from disk (input mappings) or the project manifest.
        [[nodiscard]] bool EncodesAsBinaryText(const std::filesystem::path &relativePath) const;
        std::uint64_t contentVersion = 0;
        [[nodiscard]] content::PackOptions PackOptions(bool compress) const;
    };

    // A .NET framework version: major.minor.patch, plus an optional pre-release label ("10.0.0-rc.1").
    struct DotnetVersion
    {
        std::uint32_t major = 0, minor = 0, patch = 0;
        std::string prerelease;

        [[nodiscard]] static std::optional<DotnetVersion> Parse(std::string_view text);
        [[nodiscard]] std::string ToString() const;
        // Release versions order after their pre-releases; pre-release labels compare as text.
        [[nodiscard]] std::strong_ordering operator<=>(const DotnetVersion &other) const;
        bool operator==(const DotnetVersion &other) const = default;
    };

    // The shared framework an app's runtimeconfig.json asks for.
    struct DotnetFrameworkRequest
    {
        std::string name = "Microsoft.NETCore.App";
        DotnetVersion version;
        // runtimeOptions.rollForward: LatestPatch, Minor (the .NET default), Major, LatestMinor, LatestMajor, Disable.
        std::string rollForward = "Minor";

        // Reads runtimeOptions.framework (or the Microsoft.NETCore.App entry of runtimeOptions.frameworks).
        [[nodiscard]] static std::optional<DotnetFrameworkRequest> ParseRuntimeConfig(std::string_view json,
                                                                                      std::string *error = nullptr);
    };

    // The installed framework version the .NET host would run `request` on, by its roll-forward rules
    // (learn.microsoft.com/dotnet/core/versions/selection): within the chosen major.minor the latest patch, and
    // releases before pre-releases. None when no installed version satisfies the request.
    [[nodiscard]] std::optional<DotnetVersion> SelectDotnetFramework(const DotnetFrameworkRequest &request,
                                                                     std::span<const DotnetVersion> installed);
}
