#pragma once

#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/assets/ExportPolicy.h"
#include "PlutoGE/assets/Project.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The steps that turn a game's staged content into what ships, after the cook has copied the project's assets
// (CookProjectContent) and before the content is packed (docs/dev/CONTENT_PACKAGING_PLAN.md). Each step reads and
// rewrites the staging directory: it adds cooked forms (compressed textures, imported models) and may remove sources
// those forms replace. New packaging features add a step instead of growing ExportStandaloneProject.
namespace PlutoGE::assets
{
    struct ExportCookContext
    {
        const Project &source;                 // the project being exported (its editor caches are hints only)
        std::filesystem::path stagingRoot;      // the game's content root as it will be mounted
        const ProjectManifest &manifest;
        const ExportTarget &target;
        const ExportOptions &options;
        const CookReport &report;
        std::filesystem::path shaderRoot;      // the runtime's shader package (Shaders/, with source/)
    };

    class ExportCookStep
    {
    public:
        virtual ~ExportCookStep() = default;
        // Shown in progress and errors.
        [[nodiscard]] virtual std::string_view Name() const = 0;
        // False, with `error`, fails the export.
        virtual bool Run(const ExportCookContext &context, std::string *error) = 0;
    };

    // The engine's steps for `options`, in order, followed by options.additionalCookSteps.
    [[nodiscard]] std::vector<std::shared_ptr<ExportCookStep>> CreateExportCookSteps(const ExportOptions &options);

    // Cooks every source model (.glb, .gltf, .fbx) in the staged content into the game's packaged imports
    // (import/PackagedMeshes.h): the default and generated-LOD variants, and every variant the editor's cache shows the
    // project uses. With ExportOptions::cookedOnlyModels, a self-contained source (.glb, .fbx) the editor has loaded is
    // then left out: the game loads its cooked imports. A source the editor never loaded keeps its file, since a scene
    // may ask for variants nothing recorded.
    [[nodiscard]] std::shared_ptr<ExportCookStep> CreateSourceModelCookStep();

    // Compiles the specialised shaders of every shader graph the game ships (and the built-in graphs) into
    // Cooked/ShaderGraphVariants (render/ShaderGraphVariants.h), when ExportTarget::precompiledShaderGraphs.
    [[nodiscard]] std::shared_ptr<ExportCookStep> CreateShaderGraphVariantCookStep();

    // Stores the staged text assets ExportTarget::EncodesAsBinaryText names as binary text (platform/ContentText.h).
    // Runs after every step that parses those files from disk.
    [[nodiscard]] std::shared_ptr<ExportCookStep> CreateBinaryTextCookStep();
}
