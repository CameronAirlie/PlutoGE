#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/OcclusionCulling.h"
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// GPU-driven opaque draws (bindless materials, multi-draw indirect) must produce the image of the bound-material
// path: textured and untextured materials, mirrored and two-sided surfaces, GPU occlusion culling, motion history
// and the geometry layouts that post effects select.
template <class ReadPixels>
void CheckGpuDrivenOpaque(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                          ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto require = [](bool value, const std::string &message) { if (!value) throw std::runtime_error(message); };
    constexpr std::uint32_t width = 160, height = 120;
    require(renderer.Resize(width, height), "GPU-driven fixture resize failed");

    constexpr std::array<BasicVertex, 8> cubeVertices = {{
        {{{-0.5f, -0.5f, -0.5f}}, {{-0.577f, -0.577f, -0.577f}}, {{0, 0}}},
        {{{0.5f, -0.5f, -0.5f}}, {{0.577f, -0.577f, -0.577f}}, {{1, 0}}},
        {{{0.5f, 0.5f, -0.5f}}, {{0.577f, 0.577f, -0.577f}}, {{1, 1}}},
        {{{-0.5f, 0.5f, -0.5f}}, {{-0.577f, 0.577f, -0.577f}}, {{0, 1}}},
        {{{-0.5f, -0.5f, 0.5f}}, {{-0.577f, -0.577f, 0.577f}}, {{0, 0}}},
        {{{0.5f, -0.5f, 0.5f}}, {{0.577f, -0.577f, 0.577f}}, {{1, 0}}},
        {{{0.5f, 0.5f, 0.5f}}, {{0.577f, 0.577f, 0.577f}}, {{1, 1}}},
        {{{-0.5f, 0.5f, 0.5f}}, {{-0.577f, 0.577f, 0.577f}}, {{0, 1}}},
    }};
    constexpr std::array<std::uint32_t, 36> cubeIndices = {
        0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
        1, 2, 6, 1, 6, 5, 3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4};
    constexpr std::array<BasicVertex, 4> quadVertices = {{
        {{{-1, 0, -1}}, {{0, 1, 0}}, {{0, 0}}}, {{{1, 0, -1}}, {{0, 1, 0}}, {{4, 0}}},
        {{{1, 0, 1}}, {{0, 1, 0}}, {{4, 4}}}, {{{-1, 0, 1}}, {{0, 1, 0}}, {{0, 4}}}}};
    constexpr std::array<std::uint32_t, 6> quadIndices = {0, 2, 1, 0, 3, 2};
    auto cube = renderer.CreateMesh({cubeVertices, cubeIndices});
    auto quad = renderer.CreateMesh({quadVertices, quadIndices});

    // Two small material textures: a checker base colour and a roughness/metal gradient.
    std::vector<std::byte> checker(8 * 8 * 4), gradient(8 * 8 * 4);
    for (std::uint32_t texel = 0; texel < 64; ++texel)
    {
        const bool odd = ((texel % 8) + texel / 8) % 2 != 0;
        for (std::uint32_t channel = 0; channel < 3; ++channel)
            checker[texel * 4 + channel] = std::byte(odd ? 230 : 40 + 60 * channel);
        checker[texel * 4 + 3] = std::byte{255};
        gradient[texel * 4] = gradient[texel * 4 + 1] = gradient[texel * 4 + 2] = std::byte(texel * 4);
        gradient[texel * 4 + 3] = std::byte{255};
    }
    rhi::Texture checkerTexture(device, device.CreateTexture(
        {8, 8, rhi::Format::R8G8B8A8Srgb, rhi::TextureUsage::Sampled, "GPU-driven checker"}, checker));
    rhi::Texture gradientTexture(device, device.CreateTexture(
        {8, 8, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "GPU-driven gradient"}, gradient));

    std::vector<BasicDraw> draws;
    BasicDraw ground;
    ground.mesh = &quad;
    ground.model = glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, -0.6f, -4)), glm::vec3(12, 1, 12));
    ground.baseColorTexture = checkerTexture.Get();
    ground.roughnessTexture = gradientTexture.Get();
    ground.uvScale = {2, 2};
    draws.push_back(ground);
    for (int index = 0; index < 48; ++index)
    {
        BasicDraw draw;
        draw.mesh = &cube;
        const float x = float(index % 8) * 1.4f - 4.9f, z = -float(index / 8) * 1.6f;
        auto model = glm::translate(glm::mat4(1), glm::vec3(x, 0, z)) * glm::rotate(glm::mat4(1), 0.3f * index, glm::vec3(0, 1, 0));
        if (index % 5 == 0)
            model = glm::scale(model, glm::vec3(-1, 1, 1)); // mirrored: front-face culling
        draw.model = model;
        draw.previousModel = glm::translate(model, glm::vec3(0.02f * (index % 3), 0, 0));
        draw.baseColor = {0.3f + 0.1f * (index % 7), 0.5f, 0.9f - 0.1f * (index % 4), 1};
        draw.metallic = (index % 3) * 0.4f;
        draw.roughness = 0.3f + (index % 4) * 0.2f;
        draw.twoSided = index % 7 == 0;
        if (index % 2 == 0) draw.baseColorTexture = checkerTexture.Get();
        if (index % 3 == 0) draw.metallicTexture = gradientTexture.Get();
        if (index % 11 == 0) draw.emission = {0.4f, 0.1f, 0.0f};
        draw.shadowBoundsCenter = glm::vec3(model[3]);
        draw.shadowBoundsRadius = 1.0f;
        OcclusionCulling::SetRigidBounds(draw, glm::vec3(-0.5f), glm::vec3(0.5f));
        draws.push_back(draw);
    }
    // A wall hiding the back rows, so GPU occlusion culls some GPU-driven draws.
    BasicDraw wall;
    wall.mesh = &cube;
    wall.model = glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, 0.5f, -4.4f)), glm::vec3(14, 3, 0.2f));
    wall.shadowBoundsCenter = glm::vec3(wall.model[3]);
    wall.shadowBoundsRadius = 8.0f;
    OcclusionCulling::SetRigidBounds(wall, glm::vec3(-0.5f), glm::vec3(0.5f));
    draws.push_back(wall);

    BasicLighting lighting;
    lighting.view = glm::lookAtRH(glm::vec3(0, 2.5f, 4.5f), glm::vec3(0, 0, -3), glm::vec3(0, 1, 0));
    lighting.cameraPosition = glm::vec3(glm::inverse(lighting.view)[3]);
    lighting.directionalDirection = glm::normalize(glm::vec3(0.3f, -1, -0.4f));
    lighting.ambientIntensity = 0.3f;
    lighting.pointLights.push_back({{1, 1, -1}, 6.0f, {1, 0.6f, 0.3f}, 4.0f});
    glm::mat4 projection(0.0f);
    constexpr float nearPlane = 0.1f, farPlane = 100.0f;
    const float focal = 1.0f / std::tan(glm::radians(60.0f) * 0.5f);
    projection[0][0] = focal / (float(width) / float(height));
    projection[1][1] = focal;
    projection[2][2] = nearPlane / (farPlane - nearPlane);
    projection[2][3] = -1.0f;
    projection[3][2] = farPlane * nearPlane / (farPlane - nearPlane);

    const auto compare = [&](std::span<const BasicPostProcessEffect> effects, OcclusionMode occlusion, const char *label)
    {
        lighting.occlusionMode = occlusion;
        const auto render = [&](bool gpuDriven)
        {
            renderer.SetGpuDrivenOpaqueEnabled(gpuDriven);
            // Two frames: the second has motion history and last frame's occlusion results.
            for (int frame = 0; frame < 2; ++frame)
                renderer.Render(projection * lighting.view, lighting, draws, effects);
            return readPixels(renderer.GetColorTexture());
        };
        const auto expected = render(false);
        require(renderer.GetFrameStats().gpuDrivenDraws == 0, "The bound-material reference used GPU-driven draws");
        const auto actual = render(true);
        const auto &stats = renderer.GetFrameStats();
        require(stats.gpuDrivenDraws == draws.size(), std::string(label) + ": " + std::to_string(stats.gpuDrivenDraws) +
                " of " + std::to_string(draws.size()) + " opaque draws were GPU-driven");
        // Three pipelines (back, front and no culling) over two geometry buffers at most.
        require(stats.gpuDrivenBatches <= 6, std::string(label) + ": GPU-driven draws were not bucketed (" +
                std::to_string(stats.gpuDrivenBatches) + " multi-draw calls)");
        require(actual.size() == expected.size() && !actual.empty(), "GPU-driven readback size mismatch");
        for (std::size_t index = 0; index < actual.size(); ++index)
            if (actual[index] != expected[index])
                throw std::runtime_error(std::string(label) + ": GPU-driven opaque changed the image at byte " +
                                         std::to_string(index));
        std::cout << label << ": " << stats.gpuDrivenDraws << " GPU-driven draws in " << stats.gpuDrivenBatches
                  << " multi-draw calls with " << stats.gpuDrivenMaterials << " bindless materials match the bound path"
                  << (stats.occlusionActive ? " (occlusion culled " + std::to_string(stats.occlusion.rejected) + ")" : "") << "\n";
    };
    compare({}, OcclusionMode::Off, "GPU-driven colour");
    compare({}, OcclusionMode::Cull, "GPU-driven colour, occlusion");
    const std::array surfaceEffects{BasicPostProcessEffect{BasicPostProcessEffectType::SSAO},
                                    BasicPostProcessEffect{BasicPostProcessEffectType::ToneMapping}};
    compare(surfaceEffects, OcclusionMode::Cull, "GPU-driven surface outputs");
    renderer.SetGpuDrivenOpaqueEnabled(true);

    // Indirect-count compaction: the multi-draws read only the commands occlusion kept, with the same image.
    if (!renderer.IndirectCountCompactionAvailable())
    {
        std::cout << "GPU-driven compaction: unavailable (no drawIndirectCount); skipped\n";
        return;
    }
    lighting.occlusionMode = OcclusionMode::Cull;
    const auto renderCompaction = [&](bool compaction)
    {
        renderer.SetIndirectCountCompactionEnabled(compaction);
        // Readbacks arrive frames later.
        for (int frame = 0; frame < 6; ++frame)
            renderer.Render(projection * lighting.view, lighting, draws, {});
        return readPixels(renderer.GetColorTexture());
    };
    const auto uncompacted = renderCompaction(false);
    require(renderer.GetFrameStats().gpuDrivenCountBatches == 0, "Compaction off still drew with count buffers");
    const auto compacted = renderCompaction(true);
    const auto &stats = renderer.GetFrameStats();
    require(stats.gpuDrivenCountBatches == stats.gpuDrivenBatches && stats.gpuDrivenCountBatches != 0,
            "Compaction drew " + std::to_string(stats.gpuDrivenCountBatches) + " of " +
            std::to_string(stats.gpuDrivenBatches) + " multi-draws with count buffers");
    require(stats.gpuDrivenCompactionValid, "Compaction counts were never read back");
    require(stats.gpuDrivenCompactedCommands == draws.size(), "Compaction read back " +
            std::to_string(stats.gpuDrivenCompactedCommands) + " commands, not " + std::to_string(draws.size()));
    require(stats.gpuDrivenVisibleCommands > 0 && stats.gpuDrivenVisibleCommands < stats.gpuDrivenCompactedCommands,
            "Compaction kept " + std::to_string(stats.gpuDrivenVisibleCommands) + " of " +
            std::to_string(stats.gpuDrivenCompactedCommands) + " commands behind the wall");
    require(stats.occlusionActive && stats.gpuDrivenVisibleCommands + stats.occlusion.rejected == draws.size(),
            "Compaction kept " + std::to_string(stats.gpuDrivenVisibleCommands) + " commands but occlusion rejected " +
            std::to_string(stats.occlusion.rejected) + " of " + std::to_string(draws.size()));
    require(compacted.size() == uncompacted.size() && !compacted.empty(), "Compaction readback size mismatch");
    for (std::size_t index = 0; index < compacted.size(); ++index)
        if (compacted[index] != uncompacted[index])
            throw std::runtime_error("GPU-driven compaction changed the image at byte " + std::to_string(index));
    std::cout << "GPU-driven compaction: " << stats.gpuDrivenVisibleCommands << " of " << stats.gpuDrivenCompactedCommands
              << " commands drawn through " << stats.gpuDrivenCountBatches << " count-buffer multi-draws; image unchanged\n";
}

// Cluster culling: a dense wall split into column clusters, its ends outside the view and its middle behind a box,
// must draw the image of whole draws and of the bound path while the hidden clusters get no instances.
template <class ReadPixels>
void CheckGpuClusterCulling(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                            ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    (void)device;
    const auto require = [](bool value, const std::string &message) { if (!value) throw std::runtime_error(message); };
    constexpr std::uint32_t width = 160, height = 120;
    require(renderer.Resize(width, height), "Cluster fixture resize failed");

    // 24 columns of 128 quads, column by column: each column is one 256-triangle draw cluster.
    constexpr std::uint32_t columns = 24, rows = 128;
    std::vector<BasicVertex> wallVertices;
    for (std::uint32_t x = 0; x <= columns; ++x)
        for (std::uint32_t y = 0; y <= rows; ++y)
            wallVertices.push_back({{{float(x) / columns * 2 - 1, float(y) / rows * 2 - 1, 0}}, {{0, 0, 1}},
                                    {{float(x) / columns * 4, float(y) / rows}}});
    std::vector<std::uint32_t> wallIndices;
    for (std::uint32_t x = 0; x < columns; ++x)
        for (std::uint32_t y = 0; y < rows; ++y)
        {
            const auto a = x * (rows + 1) + y, b = a + rows + 1;
            wallIndices.insert(wallIndices.end(), {a, b, b + 1, a, b + 1, a + 1});
        }
    auto wall = renderer.CreateMesh({wallVertices, wallIndices});
    require(wall.GetDrawClusters().size() == columns, "The wall has " + std::to_string(wall.GetDrawClusters().size()) +
            " draw clusters, not " + std::to_string(columns));
    constexpr std::array<BasicVertex, 8> cubeVertices = {{
        {{{-0.5f, -0.5f, -0.5f}}, {{-0.577f, -0.577f, -0.577f}}, {{0, 0}}},
        {{{0.5f, -0.5f, -0.5f}}, {{0.577f, -0.577f, -0.577f}}, {{1, 0}}},
        {{{0.5f, 0.5f, -0.5f}}, {{0.577f, 0.577f, -0.577f}}, {{1, 1}}},
        {{{-0.5f, 0.5f, -0.5f}}, {{-0.577f, 0.577f, -0.577f}}, {{0, 1}}},
        {{{-0.5f, -0.5f, 0.5f}}, {{-0.577f, -0.577f, 0.577f}}, {{0, 0}}},
        {{{0.5f, -0.5f, 0.5f}}, {{0.577f, -0.577f, 0.577f}}, {{1, 0}}},
        {{{0.5f, 0.5f, 0.5f}}, {{0.577f, 0.577f, 0.577f}}, {{1, 1}}},
        {{{-0.5f, 0.5f, 0.5f}}, {{-0.577f, 0.577f, 0.577f}}, {{0, 1}}},
    }};
    constexpr std::array<std::uint32_t, 36> cubeIndices = {
        0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
        1, 2, 6, 1, 6, 5, 3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4};
    auto cube = renderer.CreateMesh({cubeVertices, cubeIndices});

    std::vector<BasicDraw> draws;
    BasicDraw wallDraw;
    wallDraw.mesh = &wall;
    wallDraw.model = glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, 0, -12)), glm::vec3(30, 5, 1));
    wallDraw.baseColor = {0.8f, 0.5f, 0.3f, 1};
    wallDraw.roughness = 0.6f;
    wallDraw.shadowBoundsCenter = glm::vec3(wallDraw.model[3]);
    wallDraw.shadowBoundsRadius = 31.0f;
    OcclusionCulling::SetRigidBounds(wallDraw, glm::vec3(-1, -1, 0), glm::vec3(1, 1, 0));
    draws.push_back(wallDraw);
    BasicDraw box;
    box.mesh = &cube;
    box.model = glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, 0, -3)), glm::vec3(2.4f, 6, 0.5f));
    box.baseColor = {0.3f, 0.6f, 0.9f, 1};
    box.shadowBoundsCenter = glm::vec3(box.model[3]);
    box.shadowBoundsRadius = 4.0f;
    OcclusionCulling::SetRigidBounds(box, glm::vec3(-0.5f), glm::vec3(0.5f));
    draws.push_back(box);

    BasicLighting lighting;
    lighting.view = glm::lookAtRH(glm::vec3(0, 0, 2), glm::vec3(0, 0, -3), glm::vec3(0, 1, 0));
    lighting.cameraPosition = glm::vec3(glm::inverse(lighting.view)[3]);
    lighting.directionalDirection = glm::normalize(glm::vec3(0.3f, -1, -0.4f));
    lighting.ambientIntensity = 0.3f;
    lighting.occlusionMode = OcclusionMode::Cull;
    glm::mat4 projection(0.0f);
    constexpr float nearPlane = 0.1f, farPlane = 100.0f;
    const float focal = 1.0f / std::tan(glm::radians(60.0f) * 0.5f);
    projection[0][0] = focal / (float(width) / float(height));
    projection[1][1] = focal;
    projection[2][2] = nearPlane / (farPlane - nearPlane);
    projection[2][3] = -1.0f;
    projection[3][2] = farPlane * nearPlane / (farPlane - nearPlane);

    const auto render = [&](bool gpuDriven, bool clusters, bool compaction)
    {
        renderer.SetGpuDrivenOpaqueEnabled(gpuDriven);
        renderer.SetClusterCullingEnabled(clusters);
        renderer.SetIndirectCountCompactionEnabled(compaction);
        for (int frame = 0; frame < 6; ++frame)
            renderer.Render(projection * lighting.view, lighting, draws, {});
        return readPixels(renderer.GetColorTexture());
    };
    const auto same = [&](const auto &a, const auto &b, const char *label)
    {
        require(a.size() == b.size() && !a.empty(), std::string(label) + ": readback size mismatch");
        for (std::size_t index = 0; index < a.size(); ++index)
            if (a[index] != b[index])
                throw std::runtime_error(std::string(label) + ": changed the image at byte " + std::to_string(index));
    };
    const auto bound = render(false, true, true);
    const auto whole = render(true, false, true);
    require(renderer.GetFrameStats().gpuDrivenClusteredDraws == 0 && renderer.GetFrameStats().gpuDrivenCommands == draws.size(),
            "Cluster culling off still split draws");
    same(bound, whole, "GPU-driven whole draws");
    const auto clustered = render(true, true, true);
    const auto stats = renderer.GetFrameStats();
    require(stats.gpuDrivenClusteredDraws == 1 && stats.gpuDrivenCommands == columns + 1,
            "Cluster culling split " + std::to_string(stats.gpuDrivenClusteredDraws) + " draws into " +
            std::to_string(stats.gpuDrivenCommands) + " commands");
    require(stats.gpuDrivenClustersTested, "Clusters were not tested against the depth hierarchy");
    same(whole, clustered, "Cluster culling");
    if (renderer.IndirectCountCompactionAvailable())
    {
        require(stats.gpuDrivenCompactionValid && stats.gpuDrivenCompactedCommands == columns + 1,
                "Cluster compaction read back " + std::to_string(stats.gpuDrivenCompactedCommands) + " commands");
        // The box hides the middle columns and the view the outer ones; the box itself stays.
        require(stats.gpuDrivenVisibleCommands > 2 && stats.gpuDrivenVisibleCommands < columns - 4,
                "Cluster culling kept " + std::to_string(stats.gpuDrivenVisibleCommands) + " of " +
                std::to_string(columns + 1) + " commands");
    }
    const auto uncompacted = render(true, true, false);
    same(whole, uncompacted, "Cluster culling without compaction");
    std::cout << "GPU cluster culling: wall of " << columns << " clusters, " << stats.gpuDrivenVisibleCommands << " of "
              << stats.gpuDrivenCommands << " commands visible; image matches whole draws and the bound path\n";
    renderer.SetGpuDrivenOpaqueEnabled(true);
    renderer.SetClusterCullingEnabled(true);
    renderer.SetIndirectCountCompactionEnabled(true);
}
