// Shader-graph variants compiled at export (render/ShaderGraphVariants.h): a game without Slang or shader sources uses
// them, and falls back to the interpreter for graphs nobody precompiled.
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/ShaderGraphCodegen.h"
#include "PlutoGE/render/ShaderGraphVariants.h"
#include "ShaderGraphRenderingChecks.h"
#include "ShaderGraphVariantChecks.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

using namespace PlutoGE;
namespace fs = std::filesystem;

namespace
{
    void Require(bool value, const std::string &message)
    {
        if (!value) throw std::runtime_error(message);
    }

    std::string Read(const fs::path &path)
    {
        std::ifstream input(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), {}};
    }
}

int main()
try
{
    const auto output = fs::temp_directory_path() /
        ("PlutoGE-graph-precompile-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ignored; fs::remove_all(root, ignored); } } cleanup{output};

    // Export: compile every stage of a graph with the build's shader package.
    const auto program = render::BuildShaderGraphProgram(ShaderGraphVariantTesting::KitchenSinkGraph());
    Require(program && program->data.header.x > 0, "The test graph does not build");
    std::string error;
    Require(render::PrecompileShaderGraphVariants(*program, PLUTO_RHI_TEST_SHADER_DIR, output, &error), "Precompiling failed: " + error);
    char structure[17];
    std::snprintf(structure, sizeof(structure), "%016llx", static_cast<unsigned long long>(render::ShaderGraphStructureHash(*program)));
    for (const auto stage : {render::ShaderGraphVariantStage::Surface, render::ShaderGraphVariantStage::Color,
                             render::ShaderGraphVariantStage::ColorMotion, render::ShaderGraphVariantStage::Coverage,
                             render::ShaderGraphVariantStage::IndirectSurface})
    {
        const auto file = output / structure / (std::string(render::ShaderGraphVariantEntryPoint(stage)) + ".spv");
        const auto bytes = Read(file);
        Require(bytes.size() > 4 && bytes.size() % 4 == 0 && static_cast<unsigned char>(bytes[0]) == 0x03 &&
                    static_cast<unsigned char>(bytes[3]) == 0x07, "A stage is not SPIR-V: " + file.string());
    }
    Require(!fs::exists(output / structure / "ShaderGraphGenerated.slang"), "The generated source shipped with the variants");

    // Game: no compiler and no sources, only the precompiled root.
    render::ShaderGraphVariantCache::AddPrecompiledRoot(output);
    render::ShaderGraphVariantCache cache({}, nullptr);
    (void)cache.Find(*program, render::ShaderGraphVariantStage::Surface);
    cache.WaitIdle();
    const auto code = cache.Find(*program, render::ShaderGraphVariantStage::Surface);
    const auto expected = Read(output / structure / "fragmentMain.spv");
    Require(code && code->size() * 4 == expected.size() &&
                std::equal(expected.begin(), expected.end(), reinterpret_cast<const char *>(code->data())),
            "The game did not use the precompiled variant");
    Require(cache.GetStats().diskHits == 1 && cache.GetStats().compiled == 0, "A variant was compiled without a compiler");

    // A graph nobody precompiled: the interpreter draws it, without errors.
    auto other = ShaderGraphVariantTesting::KitchenSinkGraph();
    other.nodes.push_back({.id = 999, .kind = render::ShaderGraphNodeKind::Float, .value = glm::vec4(3)});
    other.links.push_back({999, 999, "Out", 100, "Emission"});
    const auto otherProgram = render::BuildShaderGraphProgram(other);
    if (otherProgram && render::ShaderGraphStructureHash(*otherProgram) != render::ShaderGraphStructureHash(*program))
    {
        (void)cache.Find(*otherProgram, render::ShaderGraphVariantStage::Surface);
        cache.WaitIdle();
        Require(!cache.Find(*otherProgram, render::ShaderGraphVariantStage::Surface) && cache.GetStats().failures == 0,
                "A graph without a precompiled variant did not fall back to the interpreter quietly");
    }
    std::cout << "Shader graph precompile tests passed\n";
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
