#pragma once
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentPatching.h"
#include "PlutoGE/platform/ContentCipher.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace PlutoGE
{
    /// Owns process-local packed content mounts and their materialized managed files.
    class RuntimeContent
    {
    public:
        RuntimeContent() = default;
        RuntimeContent(const RuntimeContent &) = delete;
        RuntimeContent &operator=(const RuntimeContent &) = delete;
        ~RuntimeContent()
        {
            content::UnmountAll();
            if (!m_directory.empty()) { std::error_code error; std::filesystem::remove_all(m_directory, error); }
        }
        std::filesystem::path MountProject(const std::filesystem::path &packPath)
        {
            if (!m_directory.empty()) throw std::logic_error("Runtime content already mounted");
            const auto pack = std::filesystem::absolute(packPath).lexically_normal();
            const auto unique = pack.stem().string() + "-" +
                std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
            const auto directory = std::filesystem::temp_directory_path() / "PlutoGE" / "Content" / unique;
            std::filesystem::create_directories(directory.parent_path());
            if (!std::filesystem::create_directory(directory)) throw std::runtime_error("Cannot reserve runtime content directory");
            m_directory = directory;
            // The base pack, content groups, patches and mods beside it (ContentPatching.h), with this executable's key.
            content::RegisterAvailablePackKeys();
            std::string error;
            content::GameContentPacks packs;
            if (!content::DiscoverGameContent(pack, packs, &error) || !content::MountGameContent(packs, m_directory, &error))
                throw std::runtime_error(error);
            for (const auto &path : content::Files(m_directory))
            {
                auto extension = path.extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                // hostfxr starts .NET from files: ScriptCore and the runtime configuration. Game scripts load from memory
                // (HostFxrScriptRuntime), or are extracted by it for an older ScriptCore. Input mappings are read by
                // managed code from disk.
                const bool scriptCore = path.stem().string().starts_with("PlutoGE.ScriptCore");
                if ((scriptCore && (extension == ".dll" || extension == ".pdb")) || extension == ".plutoinput" || extension == ".json")
                    if (!content::Materialize(path, &error)) throw std::runtime_error(error);
            }
            auto manifest = pack.filename(); manifest.replace_extension(".plutoproject");
            return m_directory / manifest;
        }
    private:
        std::filesystem::path m_directory;
    };
}
