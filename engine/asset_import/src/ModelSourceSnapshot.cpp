#include "PlutoGE/asset_import/ModelSourceSnapshot.h"

#include <set>
#include <stdexcept>

namespace PlutoGE::assetimport
{
    std::string GetModelTextureSourceKey(const std::filesystem::path &source,
        const ImportedTextureData &texture, std::size_t index)
    {
        if (texture.sourcePath.empty())
            return "texture/embedded/" + std::to_string(index) + "/space/" + std::to_string(static_cast<unsigned>(texture.colorSpace));
        const std::filesystem::path path(texture.sourcePath);
        auto relative = path.lexically_relative(source.parent_path());
        // Paths spelled differently (a drive letter's case on Windows: "s:" against "S:") relate only once resolved.
        // Without this every texture outside the model's folder got the same empty key, and so one identity.
        if (relative.empty())
        {
            std::error_code pathError, baseError;
            const auto resolvedPath = std::filesystem::weakly_canonical(path, pathError);
            const auto resolvedBase = std::filesystem::weakly_canonical(source.parent_path(), baseError);
            if (!pathError && !baseError)
                relative = resolvedPath.lexically_relative(resolvedBase);
        }
        if (relative.empty())
            relative = path.filename();
        return "texture/file/" + relative.generic_string() + "/space/" + std::to_string(static_cast<unsigned>(texture.colorSpace));
    }
    namespace
    {
        std::set<std::filesystem::path> Dependencies(const std::filesystem::path &source,
                                                    const ImportedMeshSourceAsset &imported)
        {
            std::set<std::filesystem::path> paths{std::filesystem::weakly_canonical(source)};
            for (const auto &dependency : imported.sourceDependencies)
            {
                // A missing file has no content to track; the model imports without it.
                const auto path = std::filesystem::u8path(dependency);
                std::error_code error;
                if (std::filesystem::is_regular_file(path, error)) paths.insert(std::filesystem::weakly_canonical(path));
            }
            return paths;
        }

        std::string Utf8(const std::filesystem::path &path)
        {
            const auto text = path.generic_u8string();
            return {reinterpret_cast<const char *>(text.data()), text.size()};
        }
    }

    bool ReadModelSourceSnapshot(const std::filesystem::path &source, const MeshImportOptions &options,
                                 ModelSourceSnapshot &snapshot, std::string *errorMessage)
    {
        try
        {
            const auto absolute = std::filesystem::weakly_canonical(source);
            const auto dependencies = Dependencies(absolute, MeshImporter{}.ImportMeshSourceAsset(
                absolute.string(), options, MeshSourceCachePolicy::Bypass));
            ModelSourceSnapshot candidate;
            for (const auto &path : dependencies)
            {
                ArtifactInput input;
                input.identity = path == absolute ? "source" : "dependency/" + Utf8(path.lexically_relative(absolute.parent_path()));
                input.path = path;
                if (!content::HashFileContent(path, input.digest, errorMessage)) return false;
                candidate.inputs.push_back(std::move(input));
            }
            candidate.imported = MeshImporter{}.ImportMeshSourceAsset(absolute.string(), options, MeshSourceCachePolicy::Bypass);
            if (Dependencies(absolute, candidate.imported) != dependencies)
                throw std::runtime_error("Model dependency set changed during import; retry after saving completes.");
            ArtifactRecipe validation;
            validation.inputs = candidate.inputs;
            if (!AreArtifactInputsCurrent(validation, errorMessage)) return false;
            snapshot = std::move(candidate);
            if (errorMessage) errorMessage->clear();
            return true;
        }
        catch (const std::exception &exception)
        {
            if (errorMessage) *errorMessage = std::string("Cannot capture model inputs: ") + exception.what();
            return false;
        }
    }
}
