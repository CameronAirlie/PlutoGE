#include "PlutoGE/assets/ExportCookSteps.h"

#include "PlutoGE/assets/TextureCook.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/ShaderGraphVariants.h"
#include "PlutoGE/import/PackagedMeshes.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentText.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <system_error>

namespace PlutoGE::assets
{
    namespace
    {
        std::string Lower(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        class MaterialTextureCookStep final : public ExportCookStep
        {
        public:
            std::string_view Name() const override { return "Compressing material textures"; }
            bool Run(const ExportCookContext &context, std::string *error) override
            {
                return CookMaterialTextures(context.stagingRoot, context.manifest.assetDirectory,
                                            context.manifest.assetPipelineVersion, nullptr, error);
            }
        };

        class CookedOnlyTextureStep final : public ExportCookStep
        {
        public:
            std::string_view Name() const override { return "Leaving out cooked texture sources"; }
            bool Run(const ExportCookContext &context, std::string *) override
            {
                (void)RemoveCookedTextureSources(context.stagingRoot, context.manifest.assetDirectory, context.report.materialOnlyTextures);
                return true;
            }
        };

        class SourceModelCookStep final : public ExportCookStep
        {
        public:
            std::string_view Name() const override { return "Cooking source models"; }
            bool Run(const ExportCookContext &context, std::string *error) override
            {
                const auto assets = context.stagingRoot / std::filesystem::path(context.manifest.assetDirectory);
                std::vector<std::filesystem::path> models;
                std::error_code iterationError;
                for (std::filesystem::recursive_directory_iterator it(assets, iterationError), end; !iterationError && it != end;
                     it.increment(iterationError))
                {
                    const auto name = it->path().filename().string();
                    // Infrastructure (editor caches, accepted model generations) is not authored content.
                    if (it->is_directory() && (name == ".plutoge-cache" || name == ".pluto-generations"))
                    {
                        it.disable_recursion_pending();
                        continue;
                    }
                    const auto extension = Lower(it->path().extension().string());
                    if (it->is_regular_file() && (extension == ".glb" || extension == ".gltf" || extension == ".fbx"))
                        models.push_back(it->path());
                }
                for (const auto &model : models)
                {
                    const auto relative = model.lexically_relative(context.stagingRoot).generic_string();
                    const auto hints = assetimport::CachedMeshImportVariants(context.source.GetRootDirectory() / relative);
                    // The variants a mesh component asks for by its own settings (generated LODs, generated lightmap UVs
                    // for baked lighting), then every one the editor recorded.
                    std::vector<assetimport::MeshImportOptions> variants;
                    for (const bool lods : {false, true})
                        for (const bool lightmapUvs : {false, true})
                        {
                            assetimport::MeshImportOptions variant;
                            variant.generateLods = lods;
                            variant.generateLightmapUvs = lightmapUvs;
                            variants.push_back(variant);
                        }
                    variants.insert(variants.end(), hints.begin(), hints.end());
                    std::vector<std::filesystem::path> written;
                    for (const auto &variant : variants)
                    {
                        const auto path = assetimport::PackagedMeshPath(context.stagingRoot, relative, variant);
                        if (std::find(written.begin(), written.end(), path) != written.end())
                            continue;
                        if (!assetimport::CookPackagedMesh(model, context.stagingRoot, relative, variant, error))
                            return false;
                        written.push_back(path);
                    }
                    // Only self-contained files: a .gltf's buffers and images stay beside it either way.
                    const auto extension = Lower(model.extension().string());
                    if (context.options.cookedOnlyModels && !hints.empty() && extension != ".gltf")
                    {
                        std::error_code removeError;
                        std::filesystem::remove(model, removeError);
                    }
                }
                return true;
            }
        };
    }

    namespace
    {
        class BinaryTextCookStep final : public ExportCookStep
        {
        public:
            std::string_view Name() const override { return "Encoding text assets"; }
            bool Run(const ExportCookContext &context, std::string *error) override
            {
                std::vector<std::filesystem::path> files;
                std::error_code iterationError;
                for (std::filesystem::recursive_directory_iterator it(context.stagingRoot, iterationError), end; !iterationError && it != end;
                     it.increment(iterationError))
                    if (it->is_regular_file() && context.target.EncodesAsBinaryText(it->path().lexically_relative(context.stagingRoot)))
                        files.push_back(it->path());
                for (const auto &file : files)
                {
                    std::string text;
                    if (!content::ReadFile(file, text, error)) return false;
                    if (content::IsBinaryText(text)) continue;
                    const auto encoded = content::EncodeBinaryText(text);
                    std::ofstream output(file, std::ios::binary | std::ios::trunc);
                    output.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
                    if (!output)
                    {
                        if (error) *error = "Cannot write " + file.string();
                        return false;
                    }
                }
                return true;
            }
        };
    }

    namespace
    {
        class ShaderGraphVariantCookStep final : public ExportCookStep
        {
        public:
            std::string_view Name() const override { return "Compiling shader graphs"; }
            bool Run(const ExportCookContext &context, std::string *) override
            {
                if (!context.target.precompiledShaderGraphs) return true;
                // Graphs resolve as the game will: its asset directory and catalog (sub-graphs included).
                AssetManager resolver;
                resolver.SetProjectContext(context.stagingRoot.string(), context.manifest.assetDirectory, context.manifest.assetPipelineVersion);
                if (const auto catalog = context.stagingRoot / "PlutoAssetCatalog.manifest"; std::filesystem::exists(catalog))
                    resolver.LoadAssetCatalog(catalog.string());
                std::vector<std::string> graphs{std::string(Project::kBuiltinDefaultShaderGraphReference),
                                                std::string(Project::kBuiltinDefaultUnlitShaderGraphReference)};
                const auto assets = context.stagingRoot / std::filesystem::path(context.manifest.assetDirectory);
                std::error_code iterationError;
                for (std::filesystem::recursive_directory_iterator it(assets, iterationError), end; !iterationError && it != end;
                     it.increment(iterationError))
                    if (it->is_regular_file() && Lower(it->path().extension().string()) == ".plutoshadergraph")
                        graphs.push_back(std::string(Project::kProjectAssetScheme) + it->path().lexically_relative(assets).generic_string());
                const auto output = context.stagingRoot / "Cooked" / "ShaderGraphVariants";
                for (const auto &reference : graphs)
                {
                    bool loaded = false;
                    const auto graph = resolver.LoadShaderGraphAsset(reference, &loaded);
                    std::string error;
                    const auto program = loaded ? render::BuildShaderGraphProgram(graph, {}, &error) : nullptr;
                    if (program && render::PrecompileShaderGraphVariants(*program, context.shaderRoot, output, &error)) continue;
                    // Not fatal: the game draws this graph with the interpreter.
                    std::cerr << "Shader graph " << reference << " was not precompiled; the game interprets it. " << error << std::endl;
                }
                return true;
            }
        };
    }

    std::shared_ptr<ExportCookStep> CreateShaderGraphVariantCookStep() { return std::make_shared<ShaderGraphVariantCookStep>(); }
    std::shared_ptr<ExportCookStep> CreateSourceModelCookStep() { return std::make_shared<SourceModelCookStep>(); }
    std::shared_ptr<ExportCookStep> CreateBinaryTextCookStep() { return std::make_shared<BinaryTextCookStep>(); }

    std::vector<std::shared_ptr<ExportCookStep>> CreateExportCookSteps(const ExportOptions &options)
    {
        std::vector<std::shared_ptr<ExportCookStep>> steps;
        if (options.cookTextures)
            steps.push_back(std::make_shared<MaterialTextureCookStep>());
        if (options.cookModels)
            steps.push_back(CreateSourceModelCookStep());
        // After the cook steps whose outputs it relies on.
        if (options.cookTextures && options.cookedOnlyTextures)
            steps.push_back(std::make_shared<CookedOnlyTextureStep>());
        steps.push_back(CreateShaderGraphVariantCookStep());
        // Last of the engine's steps: earlier ones parse these files from disk.
        steps.push_back(CreateBinaryTextCookStep());
        steps.insert(steps.end(), options.additionalCookSteps.begin(), options.additionalCookSteps.end());
        return steps;
    }
}
