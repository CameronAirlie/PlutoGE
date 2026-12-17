#pragma once
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/CloudOcclusion.h"
#include "PlutoGE/render/CloudShadowMap.h"
#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/DdgiPacket.h"
#include "raytracing/RayTracingScene.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <utility>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// Screen-space GI and DDGI on the real multipass paths of either backend. Both replace part of the ambient light the
// geometry pass wrote, so besides showing bounce light they must leave lighting unchanged where nothing occludes it.
namespace GlobalIlluminationChecks
{
    using namespace PlutoGE::render;

    inline void Require(bool value, const char *message)
    {
        if (!value) throw std::runtime_error(message);
    }

    // A quad around `center` spanned by the half-axes u and v, facing cross(u, v).
    inline BasicMesh MakeQuad(BasicRenderer &renderer, glm::vec3 center, glm::vec3 u, glm::vec3 v)
    {
        const glm::vec3 normal = glm::normalize(glm::cross(u, v));
        const std::array<glm::vec3, 4> corners{center - u - v, center + u - v, center + u + v, center - u + v};
        constexpr std::array<std::array<float, 2>, 4> uvs{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
        std::array<BasicVertex, 4> vertices{};
        for (std::size_t index = 0; index < vertices.size(); ++index)
        {
            vertices[index].position = {corners[index].x, corners[index].y, corners[index].z};
            vertices[index].normal = {normal.x, normal.y, normal.z};
            vertices[index].uv = uvs[index];
        }
        constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        return renderer.CreateMesh({vertices, indices});
    }

    // An axis-aligned unit cube centred on the origin, faces outwards; scale it with a draw's model matrix.
    inline BasicMesh MakeCube(BasicRenderer &renderer)
    {
        std::vector<BasicVertex> vertices;
        std::vector<std::uint32_t> indices;
        for (int axis = 0; axis < 3; ++axis)
            for (const float side : {-1.0f, 1.0f})
            {
                glm::vec3 normal(0.0f), u(0.0f), v(0.0f);
                normal[axis] = side;
                u[(axis + 1) % 3] = 0.5f;
                v[(axis + 2) % 3] = 0.5f;
                if (side < 0.0f) std::swap(u, v);
                const glm::vec3 center = normal * 0.5f;
                const auto base = static_cast<std::uint32_t>(vertices.size());
                for (const auto &corner : {center - u - v, center + u - v, center + u + v, center - u + v})
                {
                    BasicVertex vertex{};
                    vertex.position = {corner.x, corner.y, corner.z};
                    vertex.normal = {normal.x, normal.y, normal.z};
                    vertices.push_back(vertex);
                }
                for (const std::uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(base + index);
            }
        return renderer.CreateMesh({vertices, indices});
    }

    // A draw of `cube` (MakeCube) spanning `minimum` to `maximum`.
    inline BasicDraw Box(const BasicMesh &cube, glm::vec3 minimum, glm::vec3 maximum)
    {
        BasicDraw draw{.mesh = &cube};
        draw.model = glm::scale(glm::translate(glm::mat4(1.0f), (minimum + maximum) * 0.5f), maximum - minimum);
        draw.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
        return draw;
    }

    struct Scene
    {
        BasicRenderer &renderer;
        rhi::IRenderDevice &device;
        BasicLighting lighting;
        glm::mat4 projection{1.0f};

        void Look(glm::vec3 eye, glm::vec3 target)
        {
            lighting.cameraPosition = eye;
            lighting.view = glm::lookAtRH(eye, target, glm::vec3(0, 1, 0));
            constexpr float nearPlane = 0.1f, farPlane = 100.0f;
            const float focal = 1.0f / std::tan(glm::radians(55.0f) * 0.5f);
            projection = glm::mat4(0.0f);
            projection[0][0] = focal * float(renderer.GetHeight()) / float(renderer.GetWidth());
            projection[1][1] = focal;
            projection[2][3] = -1;
            const bool zeroToOne = device.UsesZeroToOneClipDepth();
            projection[2][2] = zeroToOne ? nearPlane / (farPlane - nearPlane) : (farPlane + nearPlane) / (farPlane - nearPlane);
            projection[3][2] = zeroToOne ? farPlane * nearPlane / (farPlane - nearPlane)
                                         : 2 * farPlane * nearPlane / (farPlane - nearPlane);
        }

        // Linear HDR scene colour after `frames` frames of the effects (GI before tone mapping). GI's scene is `draws`
        // unless `giDraws` names one (as the scene renderer passes its static geometry).
        std::vector<float> Render(std::span<const BasicDraw> draws, std::span<const BasicPostProcessEffect> effects,
                                  int frames, std::span<const BasicDraw> giDraws = {})
        {
            for (int frame = 0; frame < frames; ++frame)
                renderer.Render(projection * lighting.view, lighting, draws, effects, {}, PostProcessDebugView::None,
                                nullptr, nullptr, true, giDraws.empty() ? draws : giDraws, {}, {}, true);
            auto image = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
            for (const float value : image)
                Require(std::isfinite(value) && value >= 0.0f, "GI produced a negative or non-finite colour");
            return image;
        }
    };

    // Pixels that gained red light without comparable green: bounce light from the red emitter.
    inline std::size_t RedBleed(const std::vector<float> &base, const std::vector<float> &lit)
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < base.size(); i += 4)
        {
            const float red = lit[i] - base[i], green = lit[i + 1] - base[i + 1];
            count += red > 0.005f && red > 4.0f * std::max(green, 0.0f);
        }
        return count;
    }

    // Mean luminance of the pixels the baseline lit (the visible geometry).
    inline std::array<double, 2> LitMeans(const std::vector<float> &base, const std::vector<float> &lit)
    {
        double baseSum = 0.0, litSum = 0.0;
        std::size_t count = 0;
        for (std::size_t i = 0; i < base.size(); i += 4)
        {
            const double baseLuminance = 0.2126 * base[i] + 0.7152 * base[i + 1] + 0.0722 * base[i + 2];
            if (baseLuminance < 0.05) continue;
            baseSum += baseLuminance;
            litSum += 0.2126 * lit[i] + 0.7152 * lit[i + 1] + 0.0722 * lit[i + 2];
            ++count;
        }
        Require(count > 50, "GI check sees too little geometry");
        return {baseSum / double(count), litSum / double(count)};
    }
}

inline void CheckSsgiRendering(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "SSGI viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {4, 0, 0}, {0, 0, -4});
    auto wallMesh = MakeQuad(renderer, {0, 1.5f, -1}, {4, 0, 0}, {0, 1.5f, 0});
    BasicDraw floor{.mesh = &floorMesh};
    BasicDraw wall{.mesh = &wallMesh};
    wall.emission = {2.0f, 0.0f, 0.0f};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 0;
    scene.Look({0, 2.2f, 5}, {0, 0.4f, 0});

    BasicPostProcessEffect ssgi{BasicPostProcessEffectType::SSGI};
    ssgi.quality = 24;
    ssgi.parameters[0] = {1.0f, 4.0f, 0.6f, 0.85f}; // intensity, ray distance, thickness, history weight
    ssgi.parameters[1] = {2.0f, 2.0f, 0.0f, 1.0f};  // rays, denoise passes, debug view, half resolution
    ssgi.parameters[2] = {0.05f, 0.85f, 0.0f, 0.0f};
    const std::array bounceScene{floor, wall};
    const auto base = scene.Render(bounceScene, {}, 2);
    const auto lit = scene.Render(bounceScene, std::span(&ssgi, 1), 24);
    const auto bled = RedBleed(base, lit);
    if (bled <= 50) std::cerr << "SSGI red bleed pixels: " << bled << '\n';
    Require(bled > 50, "SSGI did not bounce the emissive wall onto the floor");

    // Under uniform ambient light an open floor occludes nothing: every ray misses and the image must not change.
    scene.lighting.ambientIntensity = 1.0f;
    const std::array openScene{floor};
    const auto ambientBase = scene.Render(openScene, {}, 2);
    const auto ambientLit = scene.Render(openScene, std::span(&ssgi, 1), 8);
    float largest = 0.0f;
    for (std::size_t i = 0; i < ambientBase.size(); ++i)
        largest = std::max(largest, std::abs(ambientBase[i] - ambientLit[i]));
    if (largest >= 0.002f) std::cerr << "SSGI open floor difference: " << largest << '\n';
    Require(largest < 0.002f, "SSGI changed unoccluded ambient lighting");

    for (const float view : {1.0f, 2.0f})
    {
        ssgi.parameters[1].z = view;
        (void)scene.Render(bounceScene, std::span(&ssgi, 1), 2);
    }
    std::cout << "SSGI bounce light, unoccluded ambient preservation and debug views passed (" << bled
              << " bounce pixels)\n";
}

// Hardware rays rebuild the top level only when the traced draws change: retained packets (revisions) that stay the
// same reuse it, a changed surface or a new packet rebuilds it, and draws below the size threshold are left out.
// Devices without hardware ray tracing skip it.
inline void CheckRayTracedSceneReuse(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "Ray-traced scene viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {6, 0, 0}, {0, 0, -6});
    auto wallMesh = MakeQuad(renderer, {0, 1.5f, -1}, {4, 0, 0}, {0, 1.5f, 0});
    BasicDraw floor{.mesh = &floorMesh, .preparationRevision = 0x7001};
    BasicDraw wall{.mesh = &wallMesh, .preparationRevision = 0x7002};
    wall.emission = {2.0f, 0.0f, 0.0f};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.Look({0, 1.0f, 3.5f}, {0, 0.3f, 0});
    DdgiSettings settings;
    settings.raySource = DdgiRaySource::Hardware;
    const auto ddgi = EncodeDdgiPacket(settings, &settings);
    std::array draws{floor, wall};
    (void)scene.Render(draws, std::span(&ddgi, 1), 3);
    if (!renderer.GetFrameStats().ddgiHardwareRays)
    {
        std::cout << "Ray-traced scene reuse skipped: no hardware ray tracing\n";
        return;
    }
    Require(renderer.GetFrameStats().rayTracedInstances == 2 && !renderer.GetFrameStats().rayTracedSceneRebuilt,
            "An unchanged ray-traced scene rebuilt its top level");
    draws[1].emission = {0.0f, 2.0f, 0.0f};
    (void)scene.Render(draws, std::span(&ddgi, 1), 1);
    Require(renderer.GetFrameStats().rayTracedSceneRebuilt, "A changed hit surface reused the old top level");
    draws[1].preparationRevision = 0x7003;
    (void)scene.Render(draws, std::span(&ddgi, 1), 1);
    Require(renderer.GetFrameStats().rayTracedSceneRebuilt, "A new packet reused the old top level");
    scene.lighting.rayTracedMinimumInstanceRadius = 2.0f;
    draws[0].maxInstanceRadius = 8.0f;
    draws[1].maxInstanceRadius = 1.0f;
    (void)scene.Render(draws, std::span(&ddgi, 1), 1);
    const auto &stats = renderer.GetFrameStats();
    Require(stats.rayTracedSceneRebuilt && stats.rayTracedInstances == 1 && stats.rayTracedSkippedInstances == 1,
            "The ray-traced size threshold did not leave out exactly the small draw");

    // Draws beyond the probe volume's reach are left out, and a camera step within the snapped centre's cell keeps
    // the top level.
    scene.lighting.rayTracedMinimumInstanceRadius = 0.0f;
    auto distant = floor;
    distant.preparationRevision = 0x7004;
    distant.model = glm::translate(glm::mat4(1.0f), glm::vec3(20000.0f, 0.0f, 0.0f));
    distant.shadowBoundsCenter = glm::vec3(20000.0f, 0.0f, 0.0f);
    distant.shadowBoundsRadius = 5.0f;
    const std::array ranged{draws[0], draws[1], distant};
    (void)scene.Render(ranged, std::span(&ddgi, 1), 2);
    Require(renderer.GetFrameStats().rayTracedInstances == 2 && renderer.GetFrameStats().rayTracedOutOfRangeInstances == 1,
            "A draw beyond the probe volume's reach was traced");
    scene.Look({0.05f, 1.0f, 3.5f}, {0.05f, 0.3f, 0});
    (void)scene.Render(ranged, std::span(&ddgi, 1), 1);
    Require(!renderer.GetFrameStats().rayTracedSceneRebuilt, "A small camera step rebuilt the ray-traced scene");

    // Geometry detail: an instanced draw with a LOD chain traces the chain's coarsest LOD under CoarsestLod and what
    // it draws under AsDrawn; other draws trace what they draw either way. Changing the policy rebuilds the top level.
    using PlutoGE::render::RayTracedGeometryDetail;
    using PlutoGE::render::RayTracingScene;
    auto chain = std::make_shared<BasicInstanceLodChain>();
    chain->lods = {{0, 6, std::numeric_limits<float>::infinity()}, {0, 3, 4.0f}};
    auto clustered = floor;
    clustered.preparationRevision = 0x7005;
    clustered.firstIndex = 0;
    clustered.indexCount = 6;
    clustered.instanceLods = chain;
    clustered.instanceModels = std::make_shared<std::vector<glm::mat4>>(
        std::vector<glm::mat4>{glm::mat4(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -8.0f))});
    using Range = std::pair<std::uint32_t, std::uint32_t>;
    Require(RayTracingScene::TracedRange(clustered, RayTracedGeometryDetail::CoarsestLod) == Range{0, 3},
            "An instanced draw must trace its chain's coarsest LOD");
    Require(RayTracingScene::TracedRange(clustered, RayTracedGeometryDetail::AsDrawn) == Range{0, 6},
            "As drawn must trace the drawn range");
    auto single = clustered;
    single.instanceModels.reset();
    Require(RayTracingScene::TracedRange(single, RayTracedGeometryDetail::CoarsestLod) == Range{0, 6},
            "A draw that is not instanced must trace what it draws");
    const std::array detailed{draws[0], clustered};
    scene.lighting.rayTracedGeometryDetail = RayTracedGeometryDetail::AsDrawn;
    (void)scene.Render(detailed, std::span(&ddgi, 1), 2);
    Require(renderer.GetFrameStats().rayTracedInstances == 3, "The instanced draw's instances must all be traced");
    scene.lighting.rayTracedGeometryDetail = RayTracedGeometryDetail::CoarsestLod;
    (void)scene.Render(detailed, std::span(&ddgi, 1), 1);
    Require(renderer.GetFrameStats().rayTracedSceneRebuilt && renderer.GetFrameStats().rayTracedInstances == 3,
            "Changing the traced geometry detail must rebuild the top level with every instance");
    std::cout << "Ray-traced scene reuse, invalidation, size threshold, range and geometry detail passed\n";
}

// Hardware-ray hits take the sun the clouds over them let through, not one cloud factor for the scene taken at the
// camera. A ceiling lit only by bounce light from the sunlit floor around it, seen from below: clouds over the floor
// but not over the camera must take that bounce away, and a cloud over the camera alone must leave it. Devices without
// hardware ray tracing skip it.
inline void CheckDdgiCloudShadedBounce(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "DDGI cloud viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, -4}, {12, 0, 0}, {0, 0, -12});
    auto ceilingMesh = MakeQuad(renderer, {0, 2, -4}, {2, 0, 0}, {0, 0, 2}); // faces down
    const std::array draws{BasicDraw{.mesh = &floorMesh}, BasicDraw{.mesh = &ceilingMesh}};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = true;
    scene.lighting.ambientIntensity = 0;
    scene.lighting.directionalDirection = {0, -1, 0};
    scene.lighting.directionalColor = glm::vec3(1);
    scene.lighting.directionalIntensity = 3;
    scene.Look({0, 0.8f, -4}, {0, 2, -3.8f});

    DdgiSettings settings;
    settings.raySource = DdgiRaySource::Hardware;
    // Tall enough that the finest cascade lights the ceiling, 1.6 cells above the camera (ddgiCellCoverage): the next one
    // out cannot resolve the sunlit strip.
    settings.grid.counts = {16, 10, 24};
    settings.grid.spacing = 0.75f;
    settings.grid.blendedRays = 64;
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.hysteresis = 0.5f;
    const auto ddgi = EncodeDdgiPacket(settings, &settings);
    constexpr int ConvergenceFrames = 48;

    // A closed, dense cloud box between heights 40 and 80, without a shadow map: hits and the camera then read the
    // same deck estimate, so only where each is evaluated differs.
    const auto cloudBox = [](float minimumX, float maximumX)
    {
        BasicPostProcessEffect cloud{BasicPostProcessEffectType::VolumetricCloud};
        cloud.parameters[0] = {1, 1, 1, 1};
        cloud.parameters[1] = {0, 0, 0, 1};
        cloud.parameters[2] = {0, 1, 0, .2f};
        cloud.parameters[3] = {1, 1, 1, 3};
        cloud.parameters[4] = {.9f, .6f, 0, .006f};
        cloud.parameters[5] = {.035f, .3f, 0, 0};
        cloud.parameters[CloudShadowLane] = {0, 1000, 1, 0};
        cloud.quality = PackCloudShapeControls({0.6f, 0.5f});
        cloud.worldToLocal = glm::inverse(glm::translate(glm::mat4(1), glm::vec3((minimumX + maximumX) * .5f, 60, -4)) *
                                          glm::scale(glm::mat4(1), glm::vec3(maximumX - minimumX, 40, 60)));
        return cloud;
    };
    const auto ceilingLight = [&](std::vector<BasicPostProcessEffect> effects)
    {
        effects.push_back(ddgi);
        const auto image = scene.Render(draws, effects, ConvergenceFrames);
        double sum = 0.0;
        for (std::size_t i = 0; i < image.size(); i += 4)
            sum += 0.2126 * image[i] + 0.7152 * image[i + 1] + 0.0722 * image[i + 2];
        return sum / double(image.size() / 4);
    };

    const double clear = ceilingLight({});
    if (!renderer.GetFrameStats().ddgiHardwareRays)
    {
        std::cout << "DDGI cloud-shaded bounce skipped: no hardware ray tracing\n";
        return;
    }
    Require(clear > 0.01, "DDGI bounced no sunlight onto the ceiling");
    // Clouds everywhere but a strip over the camera: the old scene-wide factor, taken at the camera, kept full sun.
    const double floorClouded = ceilingLight({cloudBox(-14, -0.25f), cloudBox(0.25f, 14)});
    // A cloud over that strip alone: the old factor took the sun away everywhere.
    const double cameraClouded = ceilingLight({cloudBox(-0.25f, 0.25f)});
    std::cout << "DDGI cloud-shaded bounce: clear " << clear << ", clouds over the floor " << floorClouded
              << ", cloud over the camera " << cameraClouded << '\n';
    Require(floorClouded < 0.5 * clear, "DDGI kept bouncing sunlight that clouds over the floor block");
    Require(cameraClouded > 0.6 * clear, "A cloud over the camera took DDGI's bounce light away from sunlit ground");
}

// A camera travelling along a street must see its light change gradually. The cascades follow it in whole cells, and the
// probes that enter hold no history: a hand-over between cascades that steps with the grid, or new probes counting fully
// at once, makes the ground ahead pop. Follows fixed points of the ground and measures their change per frame.
inline void CheckDdgiMovingCamera(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(384, 256), "DDGI moving-camera viewport resize failed");
    auto cube = MakeCube(renderer);
    // Blocks of different heights along both sides vary the sky the ground sees over about a fine probe spacing.
    std::vector<BasicDraw> draws{Box(cube, {-12, -1, -40}, {12, 0, 12})};
    for (int block = 0; block < 18; ++block)
    {
        const float z = 8.0f - 2.5f * float(block);
        draws.push_back(Box(cube, {1.0f, 0, z - 1.3f}, {2.4f, 1.0f + float(block * 7 % 5), z}));
        draws.push_back(Box(cube, {-2.4f, 0, z - 2.3f}, {-1.0f, 1.0f + float(block * 3 % 5), z - 1.0f}));
    }
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 1;

    DdgiSettings settings;
    settings.grid.counts = {16, 10, 16};
    settings.grid.spacing = 0.75f;
    settings.grid.blendedRays = 96;
    settings.grid.probesPerFrame = 1200;
    const auto ddgi = EncodeDdgiPacket(settings, &settings);
    constexpr float Step = 0.06f; // twelve frames and a half per cell
    constexpr int SettleFrames = 160, Frames = 150;
    const auto eye = [](int frame) { return glm::vec3(0, 1.2f, 4.0f - Step * float(frame)); };
    const auto look = [&](int frame) { scene.Look(eye(frame), eye(frame) + glm::vec3(0, -0.25f, -1)); };
    look(0);
    (void)scene.Render(draws, std::span(&ddgi, 1), SettleFrames);

    std::array<double, 60> previous{};
    previous.fill(-1.0);
    std::vector<double> changes;
    double largestFrame = 0.0;
    for (int frame = 1; frame <= Frames; ++frame)
    {
        look(frame);
        const auto image = scene.Render(draws, std::span(&ddgi, 1), 1);
        double frameSum = 0.0;
        int frameCount = 0;
        for (std::size_t point = 0; point < previous.size(); ++point)
        {
            const glm::vec3 position(0, 0, 2.0f - 0.25f * float(point));
            const float ahead = eye(frame).z - position.z;
            const glm::vec4 clip = scene.projection * scene.lighting.view * glm::vec4(position, 1);
            if (ahead < 2.5f || ahead > 7.0f) { previous[point] = -1.0; continue; }
            const int x = int((clip.x / clip.w * 0.5f + 0.5f) * float(renderer.GetWidth()));
            const int row = int((0.5f - clip.y / clip.w * 0.5f) * float(renderer.GetHeight()));
            const int y = device.UsesZeroToOneClipDepth() ? row : int(renderer.GetHeight()) - 1 - row;
            const double light = image[(std::size_t(y) * renderer.GetWidth() + std::size_t(x)) * 4 + 1];
            if (previous[point] > 0.0)
            {
                changes.push_back(std::abs(light - previous[point]) / previous[point]);
                frameSum += changes.back();
                ++frameCount;
            }
            previous[point] = light;
        }
        if (frameCount != 0) largestFrame = std::max(largestFrame, frameSum / frameCount);
    }
    Require(changes.size() > 1000, "The moving camera followed too few points");
    std::sort(changes.begin(), changes.end());
    const double high = changes[changes.size() * 99 / 100];
    std::cout << "DDGI moving camera: change per frame p99 " << high * 100.0 << "%, largest " << changes.back() * 100.0
              << "%, largest of the whole ground " << largestFrame * 100.0 << "%\n";
    // 1.7% and 0.6%; fading over the grid's outermost cell, with new probes counting at once, gave 14% and 4.6%.
    Require(high < 0.05 && largestFrame < 0.02, "DDGI popped on the ground ahead of a moving camera");
}

inline void CheckDdgiRendering(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "DDGI viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {6, 0, 0}, {0, 0, -6});
    auto wallMesh = MakeQuad(renderer, {0, 1.5f, -1}, {4, 0, 0}, {0, 1.5f, 0});
    auto roofMesh = MakeQuad(renderer, {0, 1.0f, -1.25f}, {4, 0, 0}, {0, 0, 2.75f});
    BasicDraw floor{.mesh = &floorMesh};
    BasicDraw wall{.mesh = &wallMesh};
    wall.emission = {2.0f, 0.0f, 0.0f};
    BasicDraw roof{.mesh = &roofMesh};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;

    DdgiSettings settings;
    settings.grid.counts = {16, 6, 24};
    settings.grid.spacing = 0.75f;
    settings.grid.blendedRays = 64;
    // Enough for the finest cascade to refresh every probe each frame (CascadeBudget splits it 8:4:2:1).
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.hysteresis = 0.5f;
    settings.voxels = {.resolution = 64, .cascades = 2, .volumeSize = 24.0f, .updateSpeed = 4.0f,
                       .injectLocalLights = false, .commandBudget = 256};
    auto ddgi = EncodeDdgiPacket(settings, &settings);
    constexpr int ConvergenceFrames = 48;

    // Bounce light from an emitter, with no other light in the scene.
    scene.lighting.ambientIntensity = 0;
    scene.Look({0, 1.0f, 3.5f}, {0, 0.3f, 0});
    const std::array bounceScene{floor, wall};
    const auto base = scene.Render(bounceScene, {}, 2);
    const auto lit = scene.Render(bounceScene, std::span(&ddgi, 1), ConvergenceFrames);
    const auto stats = renderer.GetFrameStats();
    Require(stats.ddgiProbesTraced > 0 && stats.ddgiFramesPerSweep == 1, "DDGI traced no probes");
    const auto bled = RedBleed(base, lit);
    if (bled <= 50) std::cerr << "DDGI red bleed pixels: " << bled << '\n';
    Require(bled > 50, "DDGI did not bounce the emissive wall onto the floor");

    // Stable hysteresis only holds changes within the rays' noise: switching the emitter off is far beyond it and must
    // fade as quickly as without it.
    {
        const auto fadeFrames = [&](float stableHysteresis)
        {
            auto stable = settings;
            stable.stableHysteresis = stableHysteresis;
            const auto packet = EncodeDdgiPacket(stable, &stable);
            (void)scene.Render(bounceScene, std::span(&packet, 1), ConvergenceFrames);
            auto dark = wall;
            dark.emission = glm::vec3(0.0f);
            const std::array darkScene{floor, dark};
            const auto darkBase = scene.Render(darkScene, {}, 2);
            int frames = 0;
            while (frames < 4 * ConvergenceFrames &&
                   RedBleed(darkBase, scene.Render(darkScene, std::span(&packet, 1), 1)) > 10)
                ++frames;
            return frames;
        };
        const int responsive = fadeFrames(settings.hysteresis), stable = fadeFrames(0.99f);
        if (stable > responsive + 2)
            std::cerr << "DDGI emitter fade frames: " << responsive << " responsive, " << stable << " stable\n";
        Require(stable <= responsive + 2, "DDGI stable hysteresis delayed a real lighting change");
    }

    // The same scene either side of the world origin, refreshing a sixth of the probes per frame. Probe storage wraps
    // negative cells; every surface must still find its own probes (whole refreshes would hide a wrong lookup).
    {
        auto partial = settings;
        partial.grid.probesPerFrame = settings.grid.ProbeCount() / 6;
        const auto packet = EncodeDdgiPacket(partial, &partial);
        const auto redGain = [&](glm::vec3 offset)
        {
            auto movedFloor = floor, movedWall = wall;
            movedFloor.model = movedWall.model = glm::translate(glm::mat4(1.0f), offset);
            scene.Look(offset + glm::vec3(0, 1.0f, 3.5f), offset + glm::vec3(0, 0.3f, 0));
            const std::array moved{movedFloor, movedWall};
            const auto before = scene.Render(moved, {}, 2);
            const auto after = scene.Render(moved, std::span(&packet, 1), 3 * ConvergenceFrames);
            double gain = 0.0;
            for (std::size_t i = 0; i < before.size(); i += 4) gain += after[i] - before[i];
            return gain;
        };
        // Whole multiples of the probe spacing and voxel size, so both placements align identically.
        const double positive = redGain({36, 0, 36}), straddling = redGain({0, 0, 0});
        if (!(positive > 0.0) || std::abs(straddling - positive) > 0.15 * positive)
            std::cerr << "DDGI red gain at +36: " << positive << ", across the origin: " << straddling << '\n';
        Require(positive > 0.0 && std::abs(straddling - positive) <= 0.15 * positive,
                "DDGI lit the same scene differently across the world origin");
    }

    // Unoccluded flat ambient: the probes see only the environment, which they must reproduce (the geometry pass
    // omits ambient Fresnel, so allow a few percent).
    scene.lighting.ambientIntensity = 1.0f;
    scene.Look({0, 0.5f, 4.5f}, {0, 0.3f, 0});
    const std::array openScene{floor};
    const auto openMeans = LitMeans(scene.Render(openScene, {}, 2),
                                    scene.Render(openScene, std::span(&ddgi, 1), ConvergenceFrames));
    const double openRatio = openMeans[1] / openMeans[0];
    if (openRatio < 0.85 || openRatio > 1.05) std::cerr << "DDGI open floor ratio: " << openRatio << '\n';
    Require(openRatio > 0.85 && openRatio < 1.05, "DDGI changed the brightness of unoccluded ambient lighting");

    // A roof blocks most of the sky above the floor beneath it, which flat ambient light cannot show. Grey surfaces
    // keep the light that multiple bounces return under the roof realistic.
    auto greyFloor = floor;
    greyFloor.baseColor = roof.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
    const std::array roofScene{greyFloor, roof};
    const auto roofMeans = LitMeans(scene.Render(roofScene, {}, 2),
                                    scene.Render(roofScene, std::span(&ddgi, 1), ConvergenceFrames));
    const double roofRatio = roofMeans[1] / roofMeans[0];
    if (roofRatio >= 0.9) std::cerr << "DDGI roofed floor ratio: " << roofRatio << '\n';
    Require(roofRatio < 0.9, "DDGI did not occlude ambient light under a roof");
    // The half-resolution gather (the default) interpolates what the full-resolution apply looks up per pixel.
    {
        auto everyPixel = settings;
        everyPixel.applyResolutionDivisor = 1;
        const auto fullPacket = EncodeDdgiPacket(everyPixel, &everyPixel);
        const double full = LitMeans(scene.Render(roofScene, {}, 2),
                                     scene.Render(roofScene, std::span(&fullPacket, 1), ConvergenceFrames))[1];
        const double gathered = roofMeans[1];
        if (std::abs(gathered / full - 1.0) >= 0.03)
            std::cerr << "DDGI roofed floor, gathered " << gathered << ", every pixel " << full << std::endl;
        Require(std::abs(gathered / full - 1.0) < 0.03, "DDGI's half-resolution gather differs from the per-pixel apply");
    }

    // Coarser cascades extend the volume: a roof beyond the finest cascade (which ends about 9 units in front of the
    // camera here) still shades the floor beneath it, which a single cascade leaves to flat ambient light. Only the
    // floor beneath the roof is measured: it is a few percent of the image, so a whole-image mean mostly measured how
    // the open floor differs from flat ambient light. The roof lies within the second cascade and 2 units up, above
    // where its lookups land: 0.2 and 0.3 spacings off the floor, and on the voxel source at least one and a half of
    // the voxels holding the floor (0.75 units there; DDGICommon.slang ddgiMinimumBias), a slab lower roofs merge with.
    {
        auto bigFloorMesh = MakeQuad(renderer, {0, 0, -10}, {20, 0, 0}, {0, 0, -20});
        auto farRoofMesh = MakeQuad(renderer, {0, 2.0f, -12}, {10, 0, 0}, {0, 0, 5});
        auto footprintMesh = MakeQuad(renderer, {0, 0, -12}, {10, 0, 0}, {0, 0, -5});
        BasicDraw bigFloor{.mesh = &bigFloorMesh}, farRoof{.mesh = &farRoofMesh}, footprint{.mesh = &footprintMesh};
        bigFloor.baseColor = farRoof.baseColor = footprint.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
        const std::array farScene{bigFloor, farRoof};
        scene.Look({0, 1.5f, 4.5f}, {0, 0.5f, -20});
        // The pixels where the floor beneath the roof shows (the camera is below the roof, which hides none of it):
        // those the footprint brightens over the empty view. The ambient sky alone passes LitMeans' threshold.
        const std::array footprintScene{footprint};
        auto beneathBase = scene.Render(footprintScene, {}, 2);
        const auto empty = scene.Render(std::span<const BasicDraw>{}, {}, 2);
        const auto luminance = [](const std::vector<float> &image, std::size_t i)
        { return 0.2126 * image[i] + 0.7152 * image[i + 1] + 0.0722 * image[i + 2]; };
        for (std::size_t i = 0; i < beneathBase.size(); i += 4)
            if (luminance(beneathBase, i) - luminance(empty, i) < 0.05)
                beneathBase[i] = beneathBase[i + 1] = beneathBase[i + 2] = 0.0f;
        const auto farMean = [&](std::span<const BasicDraw> draws, int cascades, DdgiRaySource source)
        {
            auto cascaded = settings;
            cascaded.grid.cascades = cascades;
            cascaded.raySource = source;
            // Coverage, not interpolation, is under test: look the probes up for every pixel.
            cascaded.applyResolutionDivisor = 1;
            const auto packet = EncodeDdgiPacket(cascaded, &cascaded);
            return LitMeans(beneathBase, scene.Render(draws, std::span(&packet, 1), ConvergenceFrames))[1];
        };
        const double single = farMean(farScene, 1, DdgiRaySource::Auto),
                     cascaded = farMean(farScene, 3, DdgiRaySource::Auto);
        if (cascaded >= 0.8 * single)
            std::cerr << "DDGI floor beneath the far roof, 1 cascade: " << single << ", 3: " << cascaded << '\n';
        Require(cascaded < 0.8 * single, "DDGI cascades did not extend the volume beyond the finest cascade");
        // The same floor without the roof keeps its light in the coarser cascades on the voxel source too (on every
        // GPU). The voxel cascade holding it has 0.75-unit voxels, which make the floor a slab that thick; lookups
        // offset by the finest cascade's voxel stayed inside it and this ground fell to 0.6 of flat ambient light.
        const std::array openFloor{bigFloor};
        const double openSingle = farMean(openFloor, 1, DdgiRaySource::Voxels),
                     openCascaded = farMean(openFloor, 3, DdgiRaySource::Voxels);
        if (openCascaded <= 0.85 * openSingle)
            std::cerr << "DDGI open floor in the coarser cascades (voxels), 1 cascade: " << openSingle << ", 3: "
                      << openCascaded << '\n';
        Require(openCascaded > 0.85 * openSingle, "DDGI's voxel rays darkened open ground in the coarser cascades");
        std::cout << "DDGI floor beneath the far roof: 1 cascade " << single << ", 3 cascades " << cascaded
                  << "; open there on voxels: " << openSingle << ", " << openCascaded << '\n';
    }

    // Reflection occlusion: a glossy metal floor reflects the physical sky wherever SSR has no hit. Under a roof the
    // probes see no sky along the reflection, so the sky reflection must give way to the probes' dimmer light; on open
    // ground they see the sky and the reflection must stay. Both sides compare DDGI with and without occlusion, so
    // its diffuse lighting cancels.
    double roofedReflection = 0.0, openReflection = 0.0;
    {
        scene.lighting.ambientIntensity = 0.0f;
        scene.lighting.physicalSkyEnabled = true;
        scene.lighting.physicalSkyExposure = 1.0f;
        scene.lighting.physicalSkyParameters[0] = glm::vec4(glm::normalize(glm::vec3(0.5f, 0.6f, 0.3f)), 1);
        scene.lighting.physicalSkyParameters[1] = {1, 0.98f, 0.95f, 0.65f};
        scene.lighting.physicalSkyParameters[2] = {0.55f, 0.65f, 0.95f, 0.65f};
        scene.lighting.physicalSkyParameters[3] = {0.012f, 0.015f, 0.02f, 1};
        scene.lighting.physicalSkyParameters[4] = {8, 0.27f, 0.035f, 0};
        scene.lighting.physicalSkyParameters[5] = {0.8f, 0.26f, 0, 0};
        auto mirrorFloor = greyFloor;
        mirrorFloor.baseColor = {0.9f, 0.9f, 0.9f, 1.0f};
        mirrorFloor.metallic = 1.0f;
        mirrorFloor.roughness = 0.15f;
        // The camera looks under the roof from beside it, so the reflections it sees point up into the roof.
        scene.Look({0, 0.6f, 4.5f}, {0, 0.2f, -1.0f});
        const auto reflectionRatio = [&](std::span<const BasicDraw> draws)
        {
            auto unoccluded = settings, occluded = settings;
            unoccluded.reflectionOcclusion = 0.0f;
            occluded.reflectionOcclusion = 1.0f;
            const auto withoutPacket = EncodeDdgiPacket(unoccluded, &unoccluded);
            const auto withPacket = EncodeDdgiPacket(occluded, &occluded);
            const auto without = scene.Render(draws, std::span(&withoutPacket, 1), ConvergenceFrames);
            const auto with = scene.Render(draws, std::span(&withPacket, 1), ConvergenceFrames);
            const auto means = LitMeans(without, with);
            return means[1] / means[0];
        };
        const std::array roofedMirror{mirrorFloor, roof};
        roofedReflection = reflectionRatio(roofedMirror);
        if (roofedReflection >= 0.85) std::cerr << "DDGI roofed reflection ratio: " << roofedReflection << '\n';
        Require(roofedReflection < 0.85, "DDGI did not occlude the sky reflected under a roof");
        const std::array openMirror{mirrorFloor};
        openReflection = reflectionRatio(openMirror);
        if (openReflection <= 0.93) std::cerr << "DDGI open reflection ratio: " << openReflection << '\n';
        Require(openReflection > 0.93, "DDGI occluded the sky reflected by open ground");

        // Glass reads the probes in its own shader (DDGIForward.slang): a clear pane just above the grey floor
        // reflects the sky under the roof unless the probes' sky visibility occludes it, which turned windscreens
        // indoors white. Its transmitted floor is the same in both images, so the ratio is the reflection's.
        {
            auto paneMesh = MakeQuad(renderer, {0, 0.05f, 0}, {6, 0, 0}, {0, 0, -6});
            BasicDraw glassPane{.mesh = &paneMesh};
            glassPane.surfaceType = 1;
            glassPane.transmission = 1.0f;
            glassPane.roughness = 0.05f;
            glassPane.castsShadow = false;
            const std::array roofedGlass{greyFloor, glassPane, roof};
            const std::array openGlass{greyFloor, glassPane};
            const double roofedGlassReflection = reflectionRatio(roofedGlass);
            const double openGlassReflection = reflectionRatio(openGlass);
            std::cout << "DDGI glass reflection ratio roofed " << roofedGlassReflection << " / open "
                      << openGlassReflection << '\n';
            Require(roofedGlassReflection < 0.94, "DDGI did not occlude the sky glass reflects under a roof");
            Require(openGlassReflection > 0.96, "DDGI occluded the sky glass reflects in the open");
        }

        // Glossy reflections: under a roof whose underside glows red, the sky the probes cannot see is replaced by
        // what their rays hit along the reflection. The radiance atlas holds the red roof alone; the irradiance
        // atlas' cosine lobe also holds the bluish sky beyond the roof's edge. Both images share every other term,
        // so the floor must be redder with the radiance atlas.
        {
            auto glowingRoof = roof;
            glowingRoof.emission = {1.5f, 0.0f, 0.0f};
            const std::array glowingMirror{mirrorFloor, glowingRoof};
            const auto redness = [&](bool glossy)
            {
                auto variant = settings;
                variant.glossyReflections = glossy;
                const auto packet = EncodeDdgiPacket(variant, &variant);
                const auto image = scene.Render(glowingMirror, std::span(&packet, 1), ConvergenceFrames);
                double red = 0.0, other = 0.0;
                for (std::size_t i = 0; i < image.size(); i += 4)
                {
                    red += image[i];
                    other += image[i + 1] + image[i + 2];
                }
                return red / std::max(other, 1e-6);
            };
            const double irradianceRedness = redness(false), radianceRedness = redness(true);
            if (radianceRedness <= 1.05 * irradianceRedness)
                std::cerr << "DDGI reflection redness, irradiance: " << irradianceRedness << ", radiance: "
                          << radianceRedness << '\n';
            Require(radianceRedness > 1.05 * irradianceRedness,
                    "DDGI glossy reflections did not replace the occluded sky with the radiance the probes' rays hit");
            std::cout << "DDGI reflection redness under a glowing roof: irradiance " << irradianceRedness
                      << ", radiance " << radianceRedness << '\n';
        }

        for (const int view : {PLUTO_DDGI_VIEW_SKY_VISIBILITY, PLUTO_DDGI_VIEW_REFLECTIONS})
        {
            settings.debugView = view;
            ddgi = EncodeDdgiPacket(settings, &settings);
            (void)scene.Render(roofedMirror, std::span(&ddgi, 1), 2);
        }
        scene.lighting.physicalSkyEnabled = false;
        scene.lighting.ambientIntensity = 1.0f;
    }

    for (const int view : {PLUTO_DDGI_VIEW_IRRADIANCE, PLUTO_DDGI_VIEW_INDIRECT, PLUTO_DDGI_VIEW_PROBES})
    {
        settings.debugView = view;
        ddgi = EncodeDdgiPacket(settings, &settings);
        (void)scene.Render(roofScene, std::span(&ddgi, 1), 2);
    }

    std::cout << "DDGI bounce light (" << bled << " pixels), open ambient ratio " << openRatio
              << ", roofed ambient ratio " << roofRatio << ", reflection ratio roofed " << roofedReflection
              << " / open " << openReflection << " and debug views passed\n";
}

// Fallback probes and transparent surfaces (docs/DDGI.md). A red-glowing floor under flat white ambient light; high
// above it, beyond every probe's classification reach, a downward-facing quad left out of the ray source
// (contributesToGi off) and a translucent pane (never in it). No ordinary probe there is active, so without the
// fallback lattice both keep the geometry pass's white ambient light; with it they take the floor's red bounce, the
// pane only while Light Transparent Surfaces is on. Coverage near surfaces must not change with the lattice.
inline void CheckDdgiFallbackProbes(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "DDGI fallback viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {12, 0, 0}, {0, 0, -12});
    // Facing down, 4 units up: its cells' probes are at least 3.75 above the floor, beyond the 1.5-unit reach.
    auto quadMesh = MakeQuad(renderer, {0, 4.0f, 0}, {0, 0, -0.8f}, {0.8f, 0, 0});
    BasicDraw floor{.mesh = &floorMesh};
    floor.emission = {2.0f, 0.0f, 0.0f};
    BasicDraw quad{.mesh = &quadMesh};
    quad.baseColor = {0.8f, 0.8f, 0.8f, 1.0f};
    quad.contributesToGi = false;
    quad.castsShadow = false;
    BasicDraw pane = quad;
    pane.alphaMode = 2;
    pane.baseColor.a = 0.7f;
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 1.0f;
    // Below and beside the quad, looking up at its underside against the empty sky.
    scene.Look({0, 3.0f, 5.0f}, {0, 4.0f, 0});

    DdgiSettings settings;
    // One cascade 12 units tall around the camera: the lattice cell holding the quad (absolute cells 4 to 8 on y, 3 to
    // 6 units) lies inside it.
    settings.grid.counts = {16, 16, 16};
    settings.grid.spacing = 0.75f;
    settings.grid.cascades = 1;
    settings.grid.blendedRays = 64;
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.hysteresis = 0.5f;
    settings.voxels = {.resolution = 64, .cascades = 2, .volumeSize = 24.0f, .updateSpeed = 4.0f,
                       .injectLocalLights = false, .commandBudget = 256};
    constexpr int ConvergenceFrames = 48;

    // The pixels `subject` covers: those it changes against the empty sky.
    const auto redness = [&](const BasicDraw &subject, const DdgiSettings &variant)
    {
        const std::array withSubject{floor, subject};
        const std::array withoutSubject{floor};
        const auto background = scene.Render(withoutSubject, {}, 2);
        const auto covered = scene.Render(withSubject, {}, 2);
        const auto packet = EncodeDdgiPacket(variant, &variant);
        const auto image = scene.Render(withSubject, std::span(&packet, 1), ConvergenceFrames);
        double red = 0.0, other = 0.0;
        std::size_t pixels = 0;
        for (std::size_t i = 0; i < image.size(); i += 4)
        {
            const float change = std::abs(covered[i + 1] - background[i + 1]) + std::abs(covered[i + 2] - background[i + 2]);
            if (change < 0.02f) continue;
            red += image[i];
            other += 0.5 * (image[i + 1] + image[i + 2]);
            ++pixels;
        }
        Require(pixels > 40, "DDGI fallback check cannot see its subject");
        return red / std::max(other, 1e-6);
    };
    auto without = settings, withLattice = settings, opaqueOnly = settings;
    without.fallbackProbeStride = 0;
    withLattice.fallbackProbeStride = 4;
    opaqueOnly.fallbackProbeStride = 4;
    opaqueOnly.transparentSurfaces = false;
    const double quadWithout = redness(quad, without), quadWith = redness(quad, withLattice);
    const double paneWithout = redness(pane, without), paneOpaqueOnly = redness(pane, opaqueOnly),
                 paneWith = redness(pane, withLattice);
    std::cout << "DDGI fallback probes: quad redness " << quadWithout << " -> " << quadWith << "; pane " << paneWithout
              << " (no lattice), " << paneOpaqueOnly << " (opaque only) -> " << paneWith << '\n';

    // Near surfaces the lattice changes nothing: the emitter bounce scene of CheckDdgiRendering, with and without it.
    auto wallMesh = MakeQuad(renderer, {0, 1.5f, -1}, {4, 0, 0}, {0, 1.5f, 0});
    BasicDraw wall{.mesh = &wallMesh};
    wall.emission = {2.0f, 0.0f, 0.0f};
    BasicDraw greyFloor{.mesh = &floorMesh};
    scene.lighting.ambientIntensity = 0.0f;
    scene.Look({0, 1.0f, 3.5f}, {0, 0.3f, 0});
    const std::array bounceScene{greyFloor, wall};
    const auto bounceWithout = EncodeDdgiPacket(without, &without), bounceWith = EncodeDdgiPacket(withLattice, &withLattice);
    // Settle the probes on this scene first: history carried over from the glowing floor above converges slowly where
    // stable hysteresis takes the change for noise, and would make whichever variant renders first differ.
    (void)scene.Render(bounceScene, std::span(&bounceWithout, 1), ConvergenceFrames);
    const auto bounceMeans = LitMeans(scene.Render(bounceScene, std::span(&bounceWithout, 1), ConvergenceFrames),
                                      scene.Render(bounceScene, std::span(&bounceWith, 1), ConvergenceFrames));
    const double bounceRatio = bounceMeans[1] / bounceMeans[0];
    // Every measurement is reported before any is checked.
    std::cout << "DDGI bounce near surfaces with / without fallback probes: " << bounceRatio << '\n';
    Require(quadWithout < 1.15, "DDGI lit an open-air quad without fallback probes");
    Require(quadWith > 1.5 * quadWithout, "DDGI fallback probes did not light an open-air quad with the floor's bounce");
    Require(paneOpaqueOnly < 1.15, "DDGI lit a transparent pane with Light Transparent Surfaces off");
    Require(paneWithout < 1.15, "DDGI lit an open-air transparent pane without fallback probes");
    Require(paneWith > 1.3 * paneOpaqueOnly, "DDGI did not light a transparent pane");
    Require(std::abs(bounceRatio - 1.0) < 0.02, "DDGI fallback probes changed lighting near surfaces");
    std::cout << "DDGI fallback probes and transparent surfaces passed (near-surface ratio " << bounceRatio << ")\n";
}

// A probe classified inactive traces only its fixed rays; its other ray slots keep whatever was traced into them
// before. When geometry appears beside it, classification reactivates it after that partial trace, and it must not
// blend those slots: they once replaced its history with rays from the scene as it was when the probe last traced
// them (DDGIProbeUpdate.slang, PLUTO_DDGI_PROBE_PARTIAL_RAYS).
//
// The probes high above a red emissive floor trace it once, then go inactive (no surface within reach). The floor
// stops emitting and everything settles; a grey wall then appears beside those probes. Lighting it with red would be
// stale rays: nothing in the scene is red any more.
inline void CheckDdgiProbeReactivation(PlutoGE::render::BasicRenderer &renderer,
                                       PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "DDGI reactivation viewport resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {6, 0, 0}, {0, 0, -6});
    auto wallMesh = MakeQuad(renderer, {0, 2.2f, -1}, {3, 0, 0}, {0, 0.6f, 0});
    BasicDraw floor{.mesh = &floorMesh};
    BasicDraw wall{.mesh = &wallMesh};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 1.0f;
    scene.Look({0, 1.6f, 3.5f}, {0, 2.0f, -1});

    DdgiSettings settings;
    settings.grid.counts = {16, 6, 24};
    settings.grid.spacing = 0.75f;
    settings.grid.blendedRays = 64;
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.hysteresis = 0.5f;
    settings.stableHysteresis = 0.5f;
    // Bounces off the floor would carry its red history into the wall's probes legitimately.
    settings.multipleBounces = false;
    settings.voxels = {.resolution = 64, .cascades = 2, .volumeSize = 24.0f, .updateSpeed = 4.0f,
                       .injectLocalLights = false, .secondaryBounce = 0.0f, .commandBudget = 256};
    const auto ddgi = EncodeDdgiPacket(settings, &settings);

    // Share of the image's light that is red without matching green.
    const auto redExcess = [](const std::vector<float> &image)
    {
        double red = 0.0, total = 0.0;
        for (std::size_t i = 0; i < image.size(); i += 4)
        {
            red += std::max(image[i] - image[i + 1], 0.0f);
            total += image[i + 1];
        }
        return total > 0.0 ? red / total : 0.0;
    };

    floor.emission = {4.0f, 0.0f, 0.0f};
    const std::array emitting{floor};
    (void)scene.Render(emitting, std::span(&ddgi, 1), 8);
    floor.emission = glm::vec3(0.0f);
    const std::array settled{floor};
    const double before = redExcess(scene.Render(settled, std::span(&ddgi, 1), 64));
    const std::array walled{floor, wall};
    double peak = 0.0;
    for (int frame = 0; frame < 24; ++frame)
        peak = std::max(peak, redExcess(scene.Render(walled, std::span(&ddgi, 1), 1)));
    // Blending the stale slots peaked at 0.09.
    if (before >= 0.01 || peak >= 0.01)
        std::cerr << "DDGI reactivation red share before the wall " << before << ", peak after " << peak << '\n';
    Require(before < 0.01, "DDGI kept red light after the emitter went dark");
    Require(peak < 0.01, "DDGI reactivated probes blended rays they did not trace");
    std::cout << "DDGI probe reactivation passed (red share peak " << peak << ")\n";
}

namespace GlobalIlluminationChecks
{
    // A sealed room under open sky, built as Basin's buildings are: walls, roof and floor 0.3 thick, under a voxel at
    // the default quality. No light can reach its interior, so the light DDGI gives it is leakage, measured as a share
    // of the unoccluded ambient light the geometry pass gives it without DDGI. `inner` is the room's half extent in x
    // and z and its height; `offset` moves it against the probe grid, since leaks depend on where surfaces fall
    // between probes.
    inline double MeasureDdgiLeak(Scene &scene, const BasicMesh &cube, const DdgiSettings &settings, glm::vec3 offset,
                                  glm::vec3 inner)
    {
        constexpr float Thickness = 0.3f;
        constexpr int Frames = 96;
        const auto at = [&](glm::vec3 minimum, glm::vec3 maximum) { return Box(cube, minimum + offset, maximum + offset); };
        const std::array room{
            at({-30, -Thickness, -30}, {30, 0, 30}), // ground and floor
            at({-inner.x - Thickness, 0, -inner.z - Thickness}, {-inner.x, inner.y, inner.z + Thickness}),
            at({inner.x, 0, -inner.z - Thickness}, {inner.x + Thickness, inner.y, inner.z + Thickness}),
            at({-inner.x, 0, -inner.z - Thickness}, {inner.x, inner.y, -inner.z}),
            at({-inner.x, 0, inner.z}, {inner.x, inner.y, inner.z + Thickness}),
            at({-inner.x - Thickness, inner.y, -inner.z - Thickness},
               {inner.x + Thickness, inner.y + Thickness, inner.z + Thickness})}; // roof
        // From one inside corner towards the opposite one, seeing floor, ceiling and two walls.
        scene.Look(offset + glm::vec3(-0.75f * inner.x, 0.45f * inner.y, 0.75f * inner.z),
                   offset + glm::vec3(0.75f * inner.x, 0.35f * inner.y, -0.75f * inner.z));
        // A frame under another owner discards the probes' history, so each measurement starts from scratch.
        const auto discard = EncodeDdgiPacket(settings, &scene);
        (void)scene.Render(room, std::span(&discard, 1), 1);
        const auto packet = EncodeDdgiPacket(settings, &settings);
        const auto base = scene.Render(room, {}, 2);
        const auto means = LitMeans(base, scene.Render(room, std::span(&packet, 1), Frames));
        return means[1] / means[0];
    }
}

// Light leaking into sealed rooms (MeasureDdgiLeak) at the default quality, with walls at several placements against
// the probe grid. A room wider than two probe spacings keeps probes inside it; one narrower than that (2.4 units
// against a spacing of 2) has every probe around it outside, where standard DDGI normalisation lit it with 35-65% of
// the outside light. `report` prints every measurement (PlutoGEVulkanRhiTests --ddgi-leakage).
inline void CheckDdgiLeakage(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                             bool report = false)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(128, 80), "DDGI leakage viewport resize failed");
    auto cube = MakeCube(renderer);
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 1.0f;
    auto settings = ApplyDdgiQuality(DdgiSettings{}, DdgiQuality::Medium);
    // The voxel source, on every GPU: these leaks come from walls thinner than a voxel. Hardware rays see the walls
    // exactly and let no light in even without leak reduction (0.004), so with them the check could not see leaks.
    settings.raySource = DdgiRaySource::Voxels;
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.voxels.updateSpeed = 4.0f;
    settings.voxels.commandBudget = 256;
    const glm::vec3 wideRoom(4.0f, 3.6f, 4.0f), narrowRoom(1.2f, 2.6f, 1.2f);
    const std::array offsets{glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(0.5f, 0.25f, 0.5f),
                             glm::vec3(1.5f, 1.0f, 0.75f), glm::vec3(0.2f, 1.8f, 1.2f)};
    double wideWorst = 0.0, narrowMean = 0.0;
    for (const bool thin : {false, true})
    {
        settings.relocateFromThinSurfaces = thin;
        for (const auto inner : {wideRoom, narrowRoom})
        {
            if (report) std::cout << "DDGI leak, room " << 2.0f * inner.x << ", thin relocation " << thin << ':';
            for (const auto offset : offsets)
            {
                const double leak = MeasureDdgiLeak(scene, cube, settings, offset, inner);
                if (report) std::cout << ' ' << leak;
                if (inner == wideRoom) wideWorst = std::max(wideWorst, leak);
                else narrowMean += leak / (2.0 * offsets.size());
            }
            if (report) std::cout << '\n';
        }
    }
    // Without leak reduction the narrow room shows what the check guards against.
    settings.relocateFromThinSurfaces = false;
    settings.leakReduction = 0.0f;
    const double unreduced = MeasureDdgiLeak(scene, cube, settings, offsets[0], narrowRoom);
    // Measured: wide rooms below 0.0012 at every placement (thin relocation reached 0.04 before the occlusion volume),
    // the narrow room 0.05 on average; without leak reduction 0.49 when written, 0.24 on the Vega 8 (voxel ray source).
    // Since lookups stopped moving towards the camera (2026-12-17, normal offset only, Vega 8): the narrow room 0.019
    // on average and 0.078 without leak reduction, so its bound is 0.04, and without leak reduction it must leak past
    // one and a half times that bound, so the check still sees leaks.
    if (wideWorst >= 0.005 || narrowMean >= 0.04 || unreduced <= 0.06)
        std::cerr << "DDGI leak: wide room worst " << wideWorst << ", narrow room mean " << narrowMean
                  << ", narrow room without leak reduction " << unreduced << '\n';
    Require(unreduced > 0.06, "DDGI leak check no longer sees light leak into a narrow room");
    Require(wideWorst < 0.005, "DDGI leaked light into a sealed room");
    Require(narrowMean < 0.04, "DDGI leaked light into a sealed room narrower than the probe spacing");
    std::cout << "DDGI leakage passed (wide room worst " << wideWorst << ", narrow room mean " << narrowMean
              << ", " << unreduced << " without leak reduction)\n";
}

// The surface cache must not carry sunlight into a sealed room. The room is one mesh, as an imported building is, so
// one object's cards hold both its sunlit outside and its dark inside: a card facing up shows the sunlit roof, which
// lies above the floor and ceiling inside. Lookups once took a card's surface wherever it lay within their threshold of
// the position, in front or behind: voxels straddling the 0.3 roof and walls (one record normal, +X, +Y or +Z, for both
// faces) took the outside's sunlight with their centre in the room, and hardware hits, whose threshold grows with
// distance, could take the roof's light for the floor beneath it. Measures the room's interior with DDGI under a sun,
// as a share of the sunlit ground outside, with the cache off and on, for each ray source the device has.
inline void CheckDdgiSurfaceCacheLeak(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device,
                                      bool report = false)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(128, 80), "DDGI surface cache leak viewport resize failed");
    auto cube = MakeCube(renderer);
    constexpr float Thickness = 0.3f;
    // Walls and roof around an inside 4 x 2.6 x 4 (the floor is the ground), as one mesh.
    const auto makeRoom = [&](glm::vec3 offset)
    {
        const glm::vec3 inner(2.0f, 2.6f, 2.0f);
        const std::array<std::pair<glm::vec3, glm::vec3>, 5> boxes{{
            {{-inner.x - Thickness, 0, -inner.z - Thickness}, {-inner.x, inner.y, inner.z + Thickness}},
            {{inner.x, 0, -inner.z - Thickness}, {inner.x + Thickness, inner.y, inner.z + Thickness}},
            {{-inner.x, 0, -inner.z - Thickness}, {inner.x, inner.y, -inner.z}},
            {{-inner.x, 0, inner.z}, {inner.x, inner.y, inner.z + Thickness}},
            {{-inner.x - Thickness, inner.y, -inner.z - Thickness}, {inner.x + Thickness, inner.y + Thickness, inner.z + Thickness}}}};
        std::vector<BasicVertex> vertices;
        std::vector<std::uint32_t> indices;
        for (const auto &[minimum, maximum] : boxes)
            for (int axis = 0; axis < 3; ++axis)
                for (const float side : {-1.0f, 1.0f})
                {
                    glm::vec3 normal(0.0f), u(0.0f), v(0.0f);
                    normal[axis] = side;
                    const glm::vec3 half = (maximum - minimum) * 0.5f;
                    u[(axis + 1) % 3] = half[(axis + 1) % 3];
                    v[(axis + 2) % 3] = half[(axis + 2) % 3];
                    if (side < 0.0f) std::swap(u, v);
                    const glm::vec3 center = (minimum + maximum) * 0.5f + offset + normal * half[axis];
                    const auto base = static_cast<std::uint32_t>(vertices.size());
                    for (const auto &corner : {center - u - v, center + u - v, center + u + v, center - u + v})
                    {
                        BasicVertex vertex{};
                        vertex.position = {corner.x, corner.y, corner.z};
                        vertex.normal = {normal.x, normal.y, normal.z};
                        vertices.push_back(vertex);
                    }
                    for (const std::uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(base + index);
                }
        return renderer.CreateMesh({vertices, indices});
    };
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = true;
    scene.lighting.ambientIntensity = 0.0f;
    scene.lighting.directionalDirection = glm::normalize(glm::vec3(0.35f, -1.0f, 0.25f));
    scene.lighting.directionalColor = glm::vec3(1.0f);
    scene.lighting.directionalIntensity = 3.0f;

    auto settings = ApplyDdgiQuality(DdgiSettings{}, DdgiQuality::Medium);
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.voxels.updateSpeed = 4.0f;
    settings.voxels.commandBudget = 256;
    settings.surfaceCache.minimumRadius = 0.0f;
    constexpr int Frames = 96;
    const auto luminance = [](const std::vector<float> &image) {
        double sum = 0.0;
        for (std::size_t i = 0; i < image.size(); i += 4)
            sum += 0.2126 * image[i] + 0.7152 * image[i + 1] + 0.0722 * image[i + 2];
        return sum / double(image.size() / 4);
    };

    double worstOff = 0.0, worstOn = 0.0, worstGain = 0.0;
    bool hardwareMeasured = false;
    const std::array offsets{glm::vec3(0.0f), glm::vec3(0.4f, 0.2f, 0.55f), glm::vec3(0.7f, 0.5f, 0.15f)};
    for (const auto source : {DdgiRaySource::Voxels, DdgiRaySource::Hardware})
    {
        if (source == DdgiRaySource::Hardware && !device.GetRayTracingSupport().supported)
            continue;
        settings.raySource = source;
        for (const auto offset : offsets)
        {
            auto roomMesh = makeRoom(offset);
            BasicDraw room{.mesh = &roomMesh};
            room.baseColor = {0.8f, 0.8f, 0.8f, 1.0f};
            // The cache gives cards to draws with local bounds.
            room.localBoundsMin = offset + glm::vec3(-2.0f - Thickness, 0.0f, -2.0f - Thickness);
            room.localBoundsMax = offset + glm::vec3(2.0f + Thickness, 2.6f + Thickness, 2.0f + Thickness);
            auto ground = Box(cube, glm::vec3(-30, -Thickness, -30) + offset, glm::vec3(30, 0, 30) + offset);
            ground.localBoundsMin = glm::vec3(-0.5f);
            ground.localBoundsMax = glm::vec3(0.5f);
            const std::array draws{ground, room};
            // The sunlit ground outside, without GI: the reference the interior's light is a share of.
            scene.Look(offset + glm::vec3(-6.0f, 1.5f, 6.0f), offset + glm::vec3(-9.0f, 0.0f, 9.0f));
            const double outside = luminance(scene.Render(draws, {}, 2));
            Require(outside > 0.05, "DDGI surface cache leak check sees no sunlit ground");
            // From one inside corner towards the opposite one, seeing floor, ceiling and two walls.
            scene.Look(offset + glm::vec3(-1.5f, 1.2f, 1.5f), offset + glm::vec3(1.5f, 0.9f, -1.5f));
            double shares[2]{};
            for (const bool cached : {false, true})
            {
                settings.surfaceCache.enabled = cached;
                const auto discard = EncodeDdgiPacket(settings, &scene);
                (void)scene.Render(draws, std::span(&discard, 1), 1);
                const auto packet = EncodeDdgiPacket(settings, &settings);
                shares[cached] = luminance(scene.Render(draws, std::span(&packet, 1), Frames)) / outside;
                if (cached)
                {
                    const auto &stats = renderer.GetFrameStats();
                    if (report)
                        std::cout << "  cache objects " << stats.surfaceCacheObjects << ", resident "
                                  << stats.surfaceCacheResident << ", grid " << stats.surfaceCacheGridObjects << '\n';
                    Require(stats.surfaceCacheGridObjects == 2, "DDGI surface cache leak check ran without the cache");
                }
                if (source == DdgiRaySource::Hardware)
                    hardwareMeasured = hardwareMeasured || renderer.GetFrameStats().ddgiHardwareRays;
            }
            worstOff = std::max(worstOff, shares[0]);
            worstOn = std::max(worstOn, shares[1]);
            worstGain = std::max(worstGain, shares[1] - shares[0]);
            if (report)
                std::cout << "DDGI surface cache leak, " << (source == DdgiRaySource::Voxels ? "voxels" : "hardware")
                          << " offset (" << offset.x << ", " << offset.y << ", " << offset.z << "): cache off "
                          << shares[0] << ", on " << shares[1] << '\n';
        }
    }
    std::cout << "DDGI surface cache leak: interior share of the sunlit ground, worst " << worstOff << " without the cache, "
              << worstOn << " with it" << (hardwareMeasured ? " (voxel and hardware rays)" : " (voxel rays)") << '\n';
    // Measured 2026-12-17 (voxels): before the lookup refused surfaces behind the position, the cache lit the room to
    // 1.28 of the sunlit ground where it was 0.15 without the cache (and 0.097 against 0.030 at the second placement);
    // since, the cache never adds more than run-to-run noise (0.0003). Hardware rays changed by less than 0.001 either
    // way: in a room this small their threshold stays under the wall's distance from the roof. The voxel source leaks
    // 0.84 at the third placement without the cache, a voxel resolution leak this check does not judge.
    if (worstGain >= 0.01)
        std::cerr << "DDGI surface cache leak: the interior gained " << worstGain << " of the sunlit ground\n";
    Require(worstGain < 0.01, "DDGI's surface cache carried sunlight into a sealed room");
}

// A surface's indirect light does not depend on where it is seen from (DdgiSettings::normalBias). Lookups used to move
// towards the camera as well, as standard DDGI's view bias does, so the same floor point beside a glowing wall read
// different probes from each viewpoint and its ambient light changed as the camera moved or orbited it. Cameras around
// one floor point read its irradiance (the Irradiance debug view) at the centre of the image.
inline void CheckDdgiViewIndependence(PlutoGE::render::BasicRenderer &renderer, PlutoGE::render::rhi::IRenderDevice &device)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(96, 64), "DDGI view independence viewport resize failed");
    auto cube = MakeCube(renderer);
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.directionalIntensity = 0;
    scene.lighting.ambientIntensity = 1.0f;
    auto wall = Box(cube, {1.0f, 0.0f, -3.0f}, {1.3f, 3.0f, 3.0f});
    wall.emission = {3.0f, 0.0f, 0.0f};
    const std::array draws{Box(cube, {-6.0f, -0.3f, -6.0f}, {6.0f, 0.0f, 6.0f}), wall,
                           Box(cube, {-1.0f, 3.0f, -3.0f}, {1.3f, 3.3f, 3.0f})};
    auto settings = ApplyDdgiQuality(DdgiSettings{}, DdgiQuality::Medium);
    settings.raySource = DdgiRaySource::Voxels;
    settings.grid.probesPerFrame = DdgiGridSettings::MaxProbesPerFrame;
    settings.voxels.updateSpeed = 4.0f;
    settings.voxels.commandBudget = 256;
    settings.debugView = PLUTO_DDGI_VIEW_IRRADIANCE;
    const auto packet = EncodeDdgiPacket(settings, &settings);
    // Between probes, 0.4 units from the wall: the light changes fastest here, so a lookup that moved read differently.
    const glm::vec3 target(0.6f, 0.0f, 0.3f);
    const auto centre = [&](const std::vector<float> &image) {
        const int width = int(renderer.GetWidth()), height = int(renderer.GetHeight());
        double sum = 0.0;
        for (int y = height / 2 - 1; y <= height / 2; ++y)
            for (int x = width / 2 - 1; x <= width / 2; ++x)
            {
                const auto *texel = &image[(std::size_t(y) * width + x) * 4];
                sum += 0.2126 * texel[0] + 0.7152 * texel[1] + 0.0722 * texel[2];
            }
        return sum / 4.0;
    };
    const std::array<glm::vec3, 5> offsets{glm::vec3(-2.0f, 0.6f, 0.0f), glm::vec3(-1.4f, 1.5f, 1.4f),
                                           glm::vec3(-1.4f, 2.5f, -1.4f), glm::vec3(-0.5f, 1.0f, 1.9f),
                                           glm::vec3(-0.5f, 2.0f, -1.9f)};
    scene.Look(target + offsets[0], target);
    (void)scene.Render(draws, std::span(&packet, 1), 96);
    double lowest = 1e30, highest = 0.0;
    std::cout << "DDGI irradiance at one floor point from each viewpoint:";
    for (const auto offset : offsets)
    {
        scene.Look(target + offset, target);
        const double value = centre(scene.Render(draws, std::span(&packet, 1), 4));
        std::cout << ' ' << value;
        lowest = std::min(lowest, value);
        highest = std::max(highest, value);
    }
    const double spread = (highest - lowest) / std::max(highest, 1e-6);
    std::cout << " (spread " << spread << ")\n";
    Require(lowest > 0.01, "DDGI view independence check sees no indirect light at its floor point");
    Require(spread < 0.05, "DDGI gave one surface different indirect light from different viewpoints");
}

// Steady-state GPU timings of SSGI and of DDGI at each quality level, in a lit room with an emissive panel. Stage
// scopes are reported as recorded; DDGI's includes its share of the voxel scene's upkeep.
inline void CheckGlobalIlluminationPerformance(PlutoGE::render::BasicRenderer &renderer,
                                               PlutoGE::render::rhi::IRenderDevice &device,
                                               PlutoGE::render::rhi::Extent2D extent)
{
    using namespace GlobalIlluminationChecks;
    Require(renderer.Resize(extent.width, extent.height), "GI benchmark resize failed");
    auto floorMesh = MakeQuad(renderer, {0, 0, 0}, {8, 0, 0}, {0, 0, -8});
    auto backMesh = MakeQuad(renderer, {0, 3, -8}, {8, 0, 0}, {0, 3, 0});
    auto leftMesh = MakeQuad(renderer, {-8, 3, 0}, {0, 0, -8}, {0, 3, 0});
    auto panelMesh = MakeQuad(renderer, {4, 1.5f, -7.9f}, {1.5f, 0, 0}, {0, 1, 0});
    BasicDraw floor{.mesh = &floorMesh}, back{.mesh = &backMesh}, left{.mesh = &leftMesh}, panel{.mesh = &panelMesh};
    floor.baseColor = {0.7f, 0.7f, 0.7f, 1.0f};
    back.baseColor = {0.8f, 0.3f, 0.2f, 1.0f};
    panel.emission = {4.0f, 3.0f, 2.0f};
    const std::array draws{floor, back, left, panel};
    Scene scene{renderer, device};
    scene.lighting.shadowsEnabled = false;
    scene.lighting.ambientIntensity = 0.3f;
    scene.lighting.directionalIntensity = 2.0f;
    scene.lighting.directionalDirection = glm::normalize(glm::vec3(0.4f, -1.0f, -0.3f));
    scene.Look({3, 2, 6}, {-1, 1, -4});

    const auto measure = [&](const char *label, const BasicPostProcessEffect &effect, const char *prefix,
                             const char *total)
    {
        double totalMs = 0.0;
        std::vector<std::pair<std::string, double>> stages;
        int samples = 0;
        for (int frame = 0; frame < 96 + 192; ++frame)
        {
            renderer.Render(scene.projection * scene.lighting.view, scene.lighting, draws, std::span(&effect, 1), {},
                            PostProcessDebugView::None, nullptr, nullptr, true, draws);
            const auto timing = device.GetTimingStats("Scene");
            if (frame < 96 || !timing.hasGpuResult) continue;
            for (const auto &gpuScope : timing.gpuScopes)
            {
                if (gpuScope.name == total) totalMs += gpuScope.milliseconds;
                if (!gpuScope.name.starts_with(prefix) && gpuScope.name != "RHI Voxel Scene") continue;
                const auto stage = std::ranges::find(stages, gpuScope.name, &std::pair<std::string, double>::first);
                if (stage == stages.end()) stages.emplace_back(gpuScope.name, gpuScope.milliseconds);
                else stage->second += gpuScope.milliseconds;
            }
            ++samples;
        }
        Require(samples > 0, "GI benchmark has no GPU timings");
        std::cout << label << " (" << extent.width << " x " << extent.height << "): " << totalMs / samples << " ms";
        for (const auto &[name, milliseconds] : stages) std::cout << ", " << milliseconds / samples << " ms " << name.substr(4);
        std::cout << " (" << samples << " samples)\n";
    };

    BasicPostProcessEffect ssgi{BasicPostProcessEffectType::SSGI};
    ssgi.quality = 16;
    ssgi.parameters[0] = {1.0f, 4.0f, 0.45f, 0.88f};
    ssgi.parameters[1] = {2.0f, 2.0f, 0.0f, 1.0f};
    ssgi.parameters[2] = {0.03f, 0.9f, 0.0f, 0.0f};
    measure("SSGI defaults", ssgi, "RHI SSGI / ", "RHI SSGI");
    for (const auto quality : {DdgiQuality::Low, DdgiQuality::Medium, DdgiQuality::High})
    {
        const auto settings = ApplyDdgiQuality(DdgiSettings{}, quality);
        const auto ddgi = EncodeDdgiPacket(settings, &settings);
        const auto label = std::string("DDGI ") + std::string(DdgiQualityNames[static_cast<std::size_t>(quality)]);
        measure(label.c_str(), ddgi, "RHI DDGI / ", "RHI DDGI");
    }
}
