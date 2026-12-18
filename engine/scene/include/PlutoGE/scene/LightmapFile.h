#pragma once

#include "PlutoGE/render/BakedLighting.h"

#include <filesystem>
#include <optional>
#include <string>

namespace PlutoGE::assets
{
    class Project;
}

namespace PlutoGE::scene
{
    // A .plutolightmap file: one lightmap atlas (render::LightmapAtlas) as written by a bake.
    //   "PLMAP\0\0\0", uint32 version (2), uint32 layer count, uint32 width, uint32 height,
    //   one uint32 encoding per layer, then each layer's width * height * 4 half floats (RGBA, little-endian, rows from
    //   UV v = 0).
    // Version 3 (atlases of more than one page) adds uint32 page count after the height; each layer then holds its pages
    // one after another. One-page atlases are still written as version 2, which older builds read.
    // Version 1 files ("PLMAP\0\0\0", 1, encoding, width, height, texels) still read, as a single layer. Readers reject
    // other versions, unknown or repeated encodings, sizes above kMaxLightmapAtlasSize and more than
    // render::kMaxLightmapPages pages.
    inline constexpr std::uint32_t kLightmapFileVersion = 2;
    inline constexpr std::uint32_t kLightmapPagedFileVersion = 3;
    inline constexpr std::uint32_t kMaxLightmapLayers = 8;
    inline constexpr std::uint32_t kMaxLightmapAtlasSize = 8192;
    // Texels over every page: as many as one page of the largest size (16 pages of 2048 x 2048).
    inline constexpr std::size_t kMaxLightmapTexels = std::size_t(kMaxLightmapAtlasSize) * kMaxLightmapAtlasSize;
    inline constexpr const char *kLightmapFileExtension = ".plutolightmap";

    bool WriteLightmapFile(const std::filesystem::path &path, const render::LightmapAtlas &atlas, std::string *error = nullptr);
    std::optional<render::LightmapAtlas> ReadLightmapFile(const std::filesystem::path &path, std::string *error = nullptr);

    // Writes <asset directory>/<folder>/<name>.plutolightmap into the project, gives it a stable identity sidecar on
    // first write, registers it and includes it in builds (it is only referenced from scene data). Returns its
    // project:// reference.
    std::optional<std::string> SaveLightmapAsset(assets::Project &project, const render::LightmapAtlas &atlas,
                                                 const std::string &name, const std::string &folder = "Lightmaps",
                                                 std::string *error = nullptr);
    // The registration half of SaveLightmapAsset for any baked data file already written into the project's asset
    // directory: identity sidecar, asset entry, always included in builds. Returns its project:// reference.
    std::optional<std::string> RegisterBakedDataAsset(assets::Project &project, const std::filesystem::path &path,
                                                      std::string *error = nullptr);
}
