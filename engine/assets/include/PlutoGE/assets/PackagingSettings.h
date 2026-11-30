#pragma once

#include <iosfwd>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace PlutoGE::assets
{
    // How a game build packages its content and runtime (docs/dev/CONTENT_PACKAGING_PLAN.md). Stored in the project
    // manifest as PACKAGING_* lines; every setting has a default that keeps a project without them building as before.
    // PACKAGING_GROUP <name> <folder>: the project folder's assets (a project:// reference to a folder, such as
    // project://DLC/Forest) ship in their own pack, <Game>-<name>.plutopack, which the game mounts when it is present:
    // downloadable content and optional downloads. Names are letters, digits and underscores.
    struct ContentGroupSetting
    {
        std::string name;
        std::string folder;
        bool operator==(const ContentGroupSetting &) const = default;
    };
    [[nodiscard]] bool IsValidContentGroupName(std::string_view name) noexcept;

    struct ProjectPackagingSettings
    {
        // PACKAGING_DLSS <0|1>: ship NVIDIA DLSS (nvngx_dlss.dll and the Streamline DLLs, about 60 MB) so players can
        // choose it. On by default: scripts can offer any upscaler at run time (GraphicsSettings.TrySetUpscaler), so
        // the project's default upscaler cannot tell whether it is needed. Without it, DLSS reports itself unavailable.
        bool includeDlss = true;
        // PACKAGING_COMPRESSION_LEVEL <n>: zstd level for the content pack (1-22). 0 chooses by profile: fast for
        // Development, small for Shipping.
        int compressionLevel = 0;
        // PACKAGING_NAME_TABLE <0|1>: store asset paths in the pack. Mods (patch packs, .plutomounts) and scripts that
        // list content need them; without them a pack only answers lookups by path.
        bool nameTable = true;
        // PACKAGING_CONTENT_VERSION <n>: recorded in the content pack; patches name the version they apply to.
        std::uint64_t contentVersion = 0;
        // PACKAGING_BINARY_TEXT <0|1>: store text assets (scenes, materials, particle systems...) as binary text
        // (platform/ContentText.h), which the game reads unchanged and a text editor cannot.
        bool binaryText = true;
        // PACKAGING_PRECOMPILE_SHADER_GRAPHS <0|1>: compile every shipped shader graph's specialised shaders at export
        // (Vulkan), so the game ships neither the Slang compiler (about 40 MB) nor the shader sources. A graph that
        // does not precompile is drawn by the graph interpreter, as when Slang is missing.
        bool precompileShaderGraphs = true;
        std::vector<ContentGroupSetting> groups;
        // PACKAGING_ENCRYPT <0|1>: encrypt the content packs (platform/ContentCipher.h). Off by default. Keeps players
        // from browsing or extracting assets with ordinary tools; the key ships inside the game, so it cannot stop
        // someone who reverse-engineers the executable. Mods then need the key to read the game's packs (their own
        // packs need none).
        bool encrypt = false;
        // PACKAGING_ENCRYPTION_KEY <64 hex digits>: the project's key, kept from build to build so patches and store
        // updates apply. The editor creates one when encryption is first turned on.
        std::string encryptionKey;

        bool operator==(const ProjectPackagingSettings &) const = default;
    };

    // Reads one manifest line already split into tab-separated tokens. Returns false when the line is not a
    // packaging setting (the caller tries its other keys).
    bool ParsePackagingSetting(std::span<const std::string> tokens, ProjectPackagingSettings &settings);
    // Writes every setting that differs from its default, one manifest line each.
    void WritePackagingSettings(std::ostream &output, const ProjectPackagingSettings &settings);
}
