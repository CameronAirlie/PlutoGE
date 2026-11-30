// Source models cooked into an exported game's content (import/PackagedMeshes.h): the game loads them from a mounted
// pack without the source file, falls back to another cooked variant when asked for one nobody cooked, and reads the
// editor cache's variants as hints.
#include "PlutoGE/import/MeshImporter.h"
#include "PlutoGE/import/PackagedMeshes.h"
#include "PlutoGE/platform/ContentPack.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE;
namespace fs = std::filesystem;

namespace
{
    void Require(bool value, const char *message)
    {
        if (!value) throw std::runtime_error(message);
    }

    struct Scratch
    {
        fs::path root = fs::temp_directory_path() /
            ("PlutoGE-packaged-mesh-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Scratch() { fs::create_directories(root); }
        ~Scratch()
        {
            content::UnmountAll();
            std::error_code error;
            fs::remove_all(root, error);
        }
    };

    // One triangle: a glTF and its buffer.
    void WriteTriangle(const fs::path &directory)
    {
        fs::create_directories(directory);
        std::ofstream(directory / "tri.gltf") << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
            "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
            "buffers":[{"uri":"tri.bin","byteLength":36}],
            "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}]})";
        const float positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        std::ofstream(directory / "tri.bin", std::ios::binary).write(reinterpret_cast<const char *>(positions), sizeof(positions));
    }

    void CookedOnly(const Scratch &scratch)
    {
        // A staged game: the model under its asset directory, cooked, then its source removed and the content packed.
        const auto staging = scratch.root / "staging";
        WriteTriangle(staging / "Assets/Models");
        assetimport::MeshImportOptions lods;
        lods.generateLods = true;
        std::string error;
        for (const auto &options : {assetimport::MeshImportOptions{}, lods})
            Require(assetimport::CookPackagedMesh(staging / "Assets/Models/tri.gltf", staging, "Assets/Models/tri.gltf", options, &error),
                    error.c_str());
        Require(fs::exists(assetimport::PackagedMeshPath(staging, "Assets/Models/tri.gltf", {})), "The cooked import is under the content root");
        Require(assetimport::PackagedMeshPath(staging, "assets/models/TRI.gltf", {}) ==
                    assetimport::PackagedMeshPath(staging, "Assets/Models/tri.gltf", {}),
                "A model's cooked imports do not depend on its path's case");
        fs::remove(staging / "Assets/Models/tri.gltf");
        fs::remove(staging / "Assets/Models/tri.bin");
        const auto pack = scratch.root / "Game.plutopack";
        Require(content::WritePack(staging, pack, {}, &error), error.c_str());

        // The game: the pack mounted at its content root, the source absent.
        const auto mounted = scratch.root / "game";
        Require(content::Mount(pack, mounted, &error), error.c_str());
        const auto model = (mounted / "Assets/Models/tri.gltf").string();
        Require(!content::Exists(model), "The source model is not in the game");
        assetimport::MeshImporter importer;
        const auto imported = importer.ImportMeshAsset(model);
        Require(imported.mesh && imported.mesh->GetVertexCount() == 3, "The game loads the cooked import without the source");

        // A variant nobody cooked: another cooked variant of the same model serves (the same LOD choice first).
        assetimport::MeshImportOptions uncooked;
        uncooked.generateLightmapUvs = true;
        const auto fallback = importer.ImportMeshAsset(model, uncooked);
        Require(fallback.mesh && fallback.mesh->GetVertexCount() >= 3, "An uncooked variant falls back to a cooked one");
        content::UnmountAll();
    }

    void EditorHints(const Scratch &scratch)
    {
        const auto project = scratch.root / "project/Assets/Models";
        WriteTriangle(project);
        Require(assetimport::CachedMeshImportVariants(project / "tri.gltf").empty(), "A model the editor never loaded has no hints");
        // Loading it the way the editor does fills the editor cache.
        assetimport::MeshImporter importer;
        assetimport::MeshImportOptions lightmapped;
        lightmapped.generateLightmapUvs = true;
        Require(importer.ImportMeshAsset((project / "tri.gltf").string(), lightmapped).mesh != nullptr, "The editor imports the model");
        const auto hints = assetimport::CachedMeshImportVariants(project / "tri.gltf");
        Require(hints.size() == 1 && hints.front().generateLightmapUvs && !hints.front().generateLods,
                "The editor cache's variants are read back as import options");
    }
}

int main()
try
{
    Scratch scratch;
    CookedOnly(scratch);
    EditorHints(scratch);
    std::cout << "Packaged mesh tests passed\n";
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
