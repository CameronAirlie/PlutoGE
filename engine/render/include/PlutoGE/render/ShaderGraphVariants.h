#pragma once

#include "PlutoGE/render/ShaderGraph.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace PlutoGE::render
{
    // Fragment entry points whose graph evaluation can be specialised. Each one is described by
    // kShaderGraphVariantStages; a new stage is added there and is then compiled, cached and precompiled at export.
    enum class ShaderGraphVariantStage : std::uint8_t
    {
        Surface,         // fragmentMain: all geometry outputs
        Color,           // colorMain
        ColorMotion,     // colorMotionMain
        Coverage,        // coverageMain: graph-aware depth prepass
        IndirectSurface, // indirectMain: indirect lighting replaces the albedo export
        Transparent,     // Glass.slang transparentMain: blended translucency
    };

    // Where a stage's fragment shader comes from: the Slang module (a shaders/<module>.slang file that includes
    // BasicLit.slang) and its entry point. The entry point also names the stage's SPIR-V file in the variant
    // caches and in exported games, so entry points are unique across stages.
    struct ShaderGraphVariantStageInfo
    {
        ShaderGraphVariantStage stage;
        std::string_view module;
        std::string_view entryPoint;
    };
    inline constexpr std::array kShaderGraphVariantStages{
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::Surface, "BasicLit", "fragmentMain"},
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::Color, "BasicLit", "colorMain"},
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::ColorMotion, "BasicLit", "colorMotionMain"},
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::Coverage, "BasicLit", "coverageMain"},
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::IndirectSurface, "BasicLit", "indirectMain"},
        ShaderGraphVariantStageInfo{ShaderGraphVariantStage::Transparent, "Glass", "transparentMain"},
    };
    [[nodiscard]] const ShaderGraphVariantStageInfo &DescribeShaderGraphVariantStage(ShaderGraphVariantStage stage) noexcept;
    [[nodiscard]] inline std::string_view ShaderGraphVariantEntryPoint(ShaderGraphVariantStage stage) noexcept
    {
        return DescribeShaderGraphVariantStage(stage).entryPoint;
    }

    // Compiles a stage's module to SPIR-V with PLUTO_SHADER_GRAPH_GENERATED defined,
    // resolving ShaderGraphGenerated.slang from the variant directory.
    class ShaderGraphVariantCompiler
    {
    public:
        struct Request
        {
            std::filesystem::path variantDirectory; // Holds ShaderGraphGenerated.slang.
            std::filesystem::path sourceDirectory;  // Directory containing the shader package's .slang sources.
            std::string_view module = "BasicLit";   // ShaderGraphVariantStageInfo::module
            std::string_view entryPoint;
        };
        virtual ~ShaderGraphVariantCompiler() = default;
        // Identifies the compiler build; part of the cache key.
        [[nodiscard]] virtual std::string Identity() = 0;
        // Throws std::runtime_error with diagnostics on failure.
        [[nodiscard]] virtual std::vector<std::uint32_t> CompileFragment(const Request &request) = 0;
    };

    // Loads the Slang runtime library on demand. Returns null when it is not
    // installed beside the executable; graphs then remain interpreted.
    [[nodiscard]] std::unique_ptr<ShaderGraphVariantCompiler> CreateSlangShaderGraphCompiler();

    // Specialised BasicLit fragment shaders per graph structure. Lookups never
    // block the render thread: a missing variant is generated, compiled and
    // cached on disk by a worker thread, and the caller keeps using the
    // interpreter until it becomes available. Variants are Vulkan SPIR-V.
    class ShaderGraphVariantCache
    {
    public:
        using Code = std::shared_ptr<const std::vector<std::uint32_t>>;
        struct Options
        {
            // Shader package sources: shaders/BasicLit.slang and the headers it
            // includes. Every file contributes to the cache key.
            std::filesystem::path sourceRoot;
            std::filesystem::path cacheDirectory; // Writable compiled-variant cache.
        };

        // A null compiler serves precompiled variants only.
        ShaderGraphVariantCache(Options options, std::unique_ptr<ShaderGraphVariantCompiler> compiler);
        ~ShaderGraphVariantCache();
        ShaderGraphVariantCache(const ShaderGraphVariantCache &) = delete;
        ShaderGraphVariantCache &operator=(const ShaderGraphVariantCache &) = delete;

        // Shared per shader package, using the Slang runtime and a per-user cache.
        // Without sources or Slang (an exported game), it serves only precompiled variants (AddPrecompiledRoot).
        // Null when there is neither, or PLUTOGE_SHADER_GRAPH_VARIANTS=0 disables specialisation.
        [[nodiscard]] static std::shared_ptr<ShaderGraphVariantCache> ForShaderPackage(
            const std::filesystem::path &shaderRoot);
        // A directory of variants compiled ahead of time (PrecompileShaderGraphVariants), searched first, through the
        // content layer: an exported game's are in its content pack. Register before renderers are created.
        static void AddPrecompiledRoot(const std::filesystem::path &directory);

        // Returns the compiled variant, or null while pending or after failure.
        [[nodiscard]] Code Find(const ShaderGraphProgram &program, ShaderGraphVariantStage stage);
        // Blocks until every scheduled variant is resolved. For tests and warm-up.
        void WaitIdle();

        struct Stats
        {
            std::uint64_t compiled = 0, diskHits = 0, failures = 0;
        };
        [[nodiscard]] Stats GetStats() const;

    private:
        struct State;
        std::unique_ptr<State> m_state;
    };

    // Compiles `program`'s variant for every stage (kShaderGraphVariantStages) into `outputRoot` (as AddPrecompiledRoot reads them), with the
    // shader package at `shaderRoot` (its source/ folder). An export does this for each shader graph a game ships, so
    // the game needs neither Slang nor the shader sources. False, with `error`, when Slang or the sources are missing or
    // a stage does not compile.
    bool PrecompileShaderGraphVariants(const ShaderGraphProgram &program, const std::filesystem::path &shaderRoot,
                                       const std::filesystem::path &outputRoot, std::string *error = nullptr);
}
