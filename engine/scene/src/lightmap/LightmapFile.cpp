#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/platform/ContentPack.h"

#include "PlutoGE/assets/AssetMetadata.h"
#include "PlutoGE/assets/Project.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <vector>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr std::array<char, 8> kMagic{'P', 'L', 'M', 'A', 'P', 0, 0, 0};

        void Fail(std::string *error, std::string message)
        {
            if (error)
                *error = std::move(message);
        }

        bool KnownEncoding(std::uint32_t encoding)
        {
            return std::ranges::any_of(render::LightmapLayerOrder, [&](render::LightmapEncoding known)
                                       { return static_cast<std::uint32_t>(known) == encoding; });
        }
    }

    bool WriteLightmapFile(const std::filesystem::path &path, const render::LightmapAtlas &atlas, std::string *error)
    {
        if (!atlas.IsValid() || atlas.width > kMaxLightmapAtlasSize || atlas.height > kMaxLightmapAtlasSize ||
            atlas.layers.size() > kMaxLightmapLayers || std::size_t(atlas.width) * atlas.height * atlas.pages > kMaxLightmapTexels)
        {
            Fail(error, "Invalid lightmap atlas.");
            return false;
        }
        std::error_code ignored;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ignored);
        // Write beside the target and swap in, so a failed write never leaves a truncated lightmap behind.
        auto temporary = path;
        temporary += ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            const bool paged = atlas.pages > 1;
            const std::array<std::uint32_t, 4> header{paged ? kLightmapPagedFileVersion : kLightmapFileVersion,
                                                      static_cast<std::uint32_t>(atlas.layers.size()), atlas.width, atlas.height};
            file.write(kMagic.data(), kMagic.size());
            file.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
            if (paged)
                file.write(reinterpret_cast<const char *>(&atlas.pages), sizeof(atlas.pages));
            for (const auto &layer : atlas.layers)
            {
                const auto encoding = static_cast<std::uint32_t>(layer.encoding);
                file.write(reinterpret_cast<const char *>(&encoding), sizeof(encoding));
            }
            for (const auto &layer : atlas.layers)
                file.write(reinterpret_cast<const char *>(layer.texels.data()),
                           static_cast<std::streamsize>(layer.texels.size() * sizeof(std::uint16_t)));
            if (!file)
            {
                Fail(error, "Could not write " + temporary.string());
                return false;
            }
        }
        std::filesystem::rename(temporary, path, ignored);
        if (ignored)
        {
            std::filesystem::remove(path, ignored);
            std::error_code renamed;
            std::filesystem::rename(temporary, path, renamed);
            if (renamed)
            {
                Fail(error, "Could not replace " + path.string() + ": " + renamed.message());
                return false;
            }
        }
        return true;
    }

    std::optional<render::LightmapAtlas> ReadLightmapFile(const std::filesystem::path &path, std::string *error)
    {
        // Through the content layer: an exported game's lightmaps are inside its content pack.
        content::InputFile file(path, std::ios::binary);
        if (!file.is_open())
        {
            Fail(error, "Could not open " + path.string());
            return std::nullopt;
        }
        std::array<char, 8> magic{};
        std::array<std::uint32_t, 4> header{};
        file.read(magic.data(), magic.size());
        file.read(reinterpret_cast<char *>(header.data()), sizeof(header));
        if (!file || magic != kMagic)
        {
            Fail(error, path.string() + " is not a lightmap.");
            return std::nullopt;
        }
        const auto [version, second, width, height] = header;
        const auto unsupported = [&]() -> std::optional<render::LightmapAtlas>
        {
            Fail(error, path.string() + " has an unsupported lightmap version, encoding or size.");
            return std::nullopt;
        };
        if ((version != 1 && version != kLightmapFileVersion && version != kLightmapPagedFileVersion) || width == 0 ||
            height == 0 || width > kMaxLightmapAtlasSize || height > kMaxLightmapAtlasSize)
            return unsupported();
        std::uint32_t pages = 1;
        if (version == kLightmapPagedFileVersion)
        {
            file.read(reinterpret_cast<char *>(&pages), sizeof(pages));
            if (!file || pages == 0 || pages > render::kMaxLightmapPages ||
                std::size_t(width) * height * pages > kMaxLightmapTexels)
                return unsupported();
        }
        // Version 1 holds one layer and names its encoding in the header; version 2 counts layers and lists theirs.
        std::vector<std::uint32_t> encodings;
        if (version == 1)
            encodings.push_back(second);
        else
        {
            if (second == 0 || second > kMaxLightmapLayers)
                return unsupported();
            encodings.resize(second);
            file.read(reinterpret_cast<char *>(encodings.data()),
                      static_cast<std::streamsize>(encodings.size() * sizeof(std::uint32_t)));
        }
        render::LightmapAtlas atlas;
        atlas.width = width;
        atlas.height = height;
        atlas.pages = pages;
        for (const auto encoding : encodings)
        {
            if (!KnownEncoding(encoding))
                return unsupported();
            auto &layer = atlas.layers.emplace_back();
            layer.encoding = static_cast<render::LightmapEncoding>(encoding);
            layer.texels.resize(atlas.PageValues() * pages);
        }
        for (auto &layer : atlas.layers)
            file.read(reinterpret_cast<char *>(layer.texels.data()),
                      static_cast<std::streamsize>(layer.texels.size() * sizeof(std::uint16_t)));
        if (!file)
        {
            Fail(error, path.string() + " is truncated.");
            return std::nullopt;
        }
        if (!atlas.IsValid())
            return unsupported();
        return atlas;
    }

    std::optional<std::string> SaveLightmapAsset(assets::Project &project, const render::LightmapAtlas &atlas,
                                                 const std::string &name, const std::string &folder, std::string *error)
    {
        if (name.empty() || name.find_first_of("/\\:") != std::string::npos)
        {
            Fail(error, "Invalid lightmap name.");
            return std::nullopt;
        }
        const auto path = project.GetAssetDirectoryPath() / std::filesystem::path(folder).relative_path() /
                          (name + kLightmapFileExtension);
        if (!WriteLightmapFile(path, atlas, error))
            return std::nullopt;
        return RegisterBakedDataAsset(project, path, error);
    }

    std::optional<std::string> RegisterBakedDataAsset(assets::Project &project, const std::filesystem::path &path,
                                                      std::string *error)
    {
        // A stable identity sidecar on first write; rebakes keep the existing ID.
        assets::AssetMetadata metadata;
        const auto metadataPath = assets::GetAssetMetadataPath(path);
        const auto status = assets::LoadAssetMetadata(metadataPath, metadata);
        if (status == assets::AssetMetadataStatus::Missing)
        {
            metadata = {};
            metadata.id = assets::GenerateAssetId();
            if (!assets::SaveAssetMetadata(metadataPath, metadata, assets::AssetMetadataWriteMode::CreateOnly, error))
                return std::nullopt;
        }
        else if (status != assets::AssetMetadataStatus::Success)
        {
            Fail(error, "Unreadable asset metadata " + metadataPath.string());
            return std::nullopt;
        }
        if (!project.RefreshAssetEntry(path, error))
            return std::nullopt;
        auto reference = project.MakeAssetReference(path);
        // Scenes name the file only inside baked data, which the build's dependency scan does not read.
        auto &include = project.GetManifest().buildAlwaysInclude;
        if (std::find(include.begin(), include.end(), reference) == include.end())
            include.push_back(reference);
        if (!project.Save(error))
            return std::nullopt;
        return reference;
    }
}
