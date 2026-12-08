#pragma once

#include "PlutoGE/render/LightProfile.h"

#include <filesystem>
#include <string>

// IES light profiles as project assets (docs/LIGHT_PROFILES.md): a LightComponent's "IES Profile" names a .ies file.
namespace PlutoGE::scene
{
    inline constexpr const char *kLightProfileFileExtension = ".ies";

    // Reads and parses an IES file through the content layer (an exported game's profiles are in its content pack).
    // `reference` names the asset in the result. Null with a message on failure.
    [[nodiscard]] render::LightProfileHandle ReadLightProfileFile(const std::filesystem::path &path, std::string reference,
                                                                  std::string *error = nullptr);

    // The profile a reference (project:// or a file path) names, loaded once and shared by every light that uses it
    // while any of them holds it. Null with a message when it cannot be resolved, read or parsed.
    [[nodiscard]] render::LightProfileHandle LoadLightProfile(const std::string &reference, std::string *error = nullptr);
}
