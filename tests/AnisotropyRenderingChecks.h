#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/ShaderGraphCodegen.h"
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

// Anisotropic GGX (SurfaceBrdf.slang brdfSetAnisotropy) and the shader graph's optional layer outputs
// (ShaderGraphProgramData::outputs2). A smooth metal quad, seen head-on under a point light over its centre, shows a
// round highlight; anisotropy stretches it along one screen axis and the rotation turns it onto the other.
inline PlutoGE::render::ShaderGraph LayerOutputTestGraph(const char *pin, PlutoGE::render::ShaderGraphNodeKind kind,
                                                         glm::vec4 value)
{
    using namespace PlutoGE::render;
    ShaderGraph graph;
    graph.nodes = {{.id = 1, .kind = kind, .value = value}, {.id = 100, .kind = ShaderGraphNodeKind::Output}};
    const char *from = kind == ShaderGraphNodeKind::Vec2 ? "Vec2" : kind == ShaderGraphNodeKind::Vec3 ? "Vec3" : "Out";
    graph.links = {{1, 1, from, 100, pin}};
    return graph;
}

inline void CheckShaderGraphLayerOutputCompiler()
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    std::string error;
    auto direction = BuildShaderGraphProgram(LayerOutputTestGraph("Anisotropy", ShaderGraphNodeKind::Vec2, {0, 0.8f, 0, 0}), {}, &error);
    require(bool(direction), "Anisotropy Vec2 graph did not build: " + error);
    require((direction->data.outputs2.w >> 8) == 2 && (direction->data.outputs2.w & 255) != 0, "Anisotropy output not recorded");
    require(ShaderGraphHasLayerOutputs(direction->data), "Anisotropy graph not routed to the layer pipelines");
    ShaderGraphSample sample;
    const auto evaluated = EvaluateShaderGraph(*direction, sample);
    require(std::abs(evaluated.anisotropy.y - 0.8f) < 1e-5f && evaluated.anisotropy.x == 0.0f, "CPU anisotropy output differs");
    require(evaluated.occlusion == 1.0f && evaluated.clearCoat == 0.0f, "Unconnected layer outputs changed");
    const auto code = GenerateShaderGraphSlang(direction->data);
    require(code.find("state.anisotropyOutput=r") != std::string::npos, "Generated variant lost the anisotropy output");

    auto occlusion = BuildShaderGraphProgram(LayerOutputTestGraph("Ambient Occlusion", ShaderGraphNodeKind::Float, glm::vec4(0.25f)));
    require(occlusion && occlusion->data.outputs2.x != 0 && !ShaderGraphHasLayerOutputs(occlusion->data),
            "Ambient Occlusion output should not need the layer pipelines");
    require(std::abs(EvaluateShaderGraph(*occlusion, sample).occlusion - 0.25f) < 1e-5f, "CPU occlusion output differs");

    require(!ValidateShaderGraph(LayerOutputTestGraph("Anisotropy", ShaderGraphNodeKind::Vec3, glm::vec4(1))),
            "Anisotropy accepted a Vec3");
    require(!ValidateShaderGraph(LayerOutputTestGraph("Clear Coat", ShaderGraphNodeKind::Vec2, glm::vec4(1))),
            "Clear Coat accepted a Vec2");
    auto unlit = LayerOutputTestGraph("Clear Coat", ShaderGraphNodeKind::Float, glm::vec4(1));
    unlit.unlit = true;
    require(!ValidateShaderGraph(unlit), "Unlit graph accepted Clear Coat");
    // Graphs without layer outputs keep their data (and structure hashes) apart from the version.
    auto plain = BuildShaderGraphProgram(LayerOutputTestGraph("Metallic", ShaderGraphNodeKind::Float, glm::vec4(1)));
    require(plain && plain->data.outputs2 == glm::ivec4(0), "A graph without layer outputs set outputs2");
    std::cout << "Shader graph layer outputs: compiler, CPU evaluation and codegen passed\n";
}

template <class ReadPixels>
void CheckAnisotropy(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    CheckShaderGraphLayerOutputCompiler();
    std::array<BasicVertex, 4> vertices{};
    const std::array<std::array<float, 3>, 4> positions{{{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
    const std::array<std::array<float, 2>, 4> uvs{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    for (unsigned i = 0; i < 4; ++i)
    {
        vertices[i].position = positions[i];
        vertices[i].normal = {0, 0, 1};
        vertices[i].uv = uvs[i];
        vertices[i].tangent = {1, 0, 0, 1};
    }
    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    auto mesh = renderer.CreateMesh({vertices, indices});

    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.contactShadowLength = 0.0f;
    lighting.ambientIntensity = 0.0f;
    lighting.directionalIntensity = 0.0f;
    lighting.cameraPosition = {0, 0, 2.5f};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(0), glm::vec3(0, 1, 0));
    BasicPointLight light;
    light.position = {0, 0, 1.0f};
    light.range = 8.0f;
    light.intensity = 2.0f;
    light.tracedShadows = false;
    lighting.pointLights.push_back(light);
    const float aspect = float(renderer.GetWidth()) / float(renderer.GetHeight());
    const auto projection = glm::perspectiveRH_ZO(glm::radians(50.0f), aspect, 100.0f, 0.1f);
    BasicDraw draw;
    draw.mesh = &mesh;
    draw.baseColor = {0.9f, 0.9f, 0.9f, 1.0f};
    draw.metallic = 1.0f;
    draw.roughness = 0.25f;

    struct Highlight
    {
        int across = 0, down = 0, centre = 0;
    };
    const auto measure = [&] {
        renderer.Render(projection * lighting.view, lighting, std::span(&draw, 1));
        const auto image = readPixels(renderer.GetColorTexture());
        const auto width = renderer.GetWidth(), height = renderer.GetHeight();
        const auto sum = [&](unsigned x, unsigned y) {
            const auto at = (std::size_t(y) * width + x) * 4;
            return int(image[at]) + int(image[at + 1]) + int(image[at + 2]);
        };
        Highlight result;
        result.centre = sum(width / 2, height / 2);
        const int threshold = std::max(result.centre / 3, 30);
        for (unsigned x = 0; x < width; ++x)
            result.across += sum(x, height / 2) > threshold;
        for (unsigned y = 0; y < height; ++y)
            result.down += sum(width / 2, y) > threshold;
        return result;
    };
    const auto round = measure();
    draw.anisotropyRotation = 1.0f;
    const auto inert = measure();
    draw.anisotropy = 0.9f;
    draw.anisotropyRotation = 0.0f;
    const auto alongU = measure();
    draw.anisotropyRotation = glm::radians(90.0f);
    const auto alongV = measure();
    std::cout << "Anisotropy: round " << round.across << "x" << round.down << " (centre " << round.centre << "), along U "
              << alongU.across << "x" << alongU.down << ", along V " << alongV.across << "x" << alongV.down << '\n';
    require(round.centre > 30, "Anisotropy scene has no highlight");
    require(inert.across == round.across && inert.down == round.down && inert.centre == round.centre,
            "A rotation without anisotropy changed the highlight");
    require(alongU.across > alongU.down * 3 / 2, "Anisotropy along U did not stretch the highlight across the screen");
    require(alongV.down > alongV.across * 3 / 2, "A 90 degree rotation did not turn the highlight onto V");

    // The graph's Anisotropy output: a Vec2 along V stands in for the material's rotation.
    draw.anisotropy = 0.0f;
    draw.anisotropyRotation = 0.0f;
    draw.shaderGraphProgram = BuildShaderGraphProgram(
        LayerOutputTestGraph("Anisotropy", ShaderGraphNodeKind::Vec2, {0.0f, 0.9f, 0.0f, 0.0f}));
    require(bool(draw.shaderGraphProgram), "Anisotropy graph did not build");
    const auto graphAlongV = measure();
    std::cout << "Anisotropy (graph, along V): " << graphAlongV.across << "x" << graphAlongV.down << '\n';
    require(std::abs(graphAlongV.down - alongV.down) <= 2 && std::abs(graphAlongV.across - alongV.across) <= 2,
            "The graph's Anisotropy output differs from the material's");

    // Clear Coat from a graph adds the coat's highlight over a rough base, as the material's does.
    draw.shaderGraphProgram.reset();
    draw.metallic = 0.0f;
    draw.roughness = 0.9f;
    draw.baseColor = {0.05f, 0.05f, 0.05f, 1.0f};
    const auto rough = measure();
    draw.clearCoat = 1.0f;
    draw.clearCoatRoughness = 0.3f;
    const auto materialCoat = measure();
    draw.clearCoat = 0.0f;
    draw.clearCoatRoughness = 0.0f;
    auto coatGraph = LayerOutputTestGraph("Clear Coat", ShaderGraphNodeKind::Float, glm::vec4(1.0f));
    coatGraph.nodes.push_back({.id = 2, .kind = ShaderGraphNodeKind::Float, .value = glm::vec4(0.3f)});
    coatGraph.links.push_back({2, 2, "Out", 100, "Clear Coat Roughness"});
    draw.shaderGraphProgram = BuildShaderGraphProgram(coatGraph);
    const auto graphCoat = measure();
    std::cout << "Clear coat: rough " << rough.centre << ", material " << materialCoat.centre << ", graph "
              << graphCoat.centre << '\n';
    require(materialCoat.centre > rough.centre + 30, "Material clear coat added no highlight");
    require(std::abs(graphCoat.centre - materialCoat.centre) <= 3, "The graph's Clear Coat output differs from the material's");

    // Ambient Occlusion from a graph darkens ambient light.
    lighting.pointLights.clear();
    lighting.ambientIntensity = 1.0f;
    draw.baseColor = {0.8f, 0.8f, 0.8f, 1.0f};
    draw.shaderGraphProgram.reset();
    const auto open = measure();
    draw.shaderGraphProgram = BuildShaderGraphProgram(
        LayerOutputTestGraph("Ambient Occlusion", ShaderGraphNodeKind::Float, glm::vec4(0.2f)));
    const auto occluded = measure();
    std::cout << "Ambient occlusion (graph): " << open.centre << " -> " << occluded.centre << '\n';
    require(open.centre > 30 && occluded.centre < open.centre * 2 / 3, "The graph's Ambient Occlusion output did not darken ambient light");
}
