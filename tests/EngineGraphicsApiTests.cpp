#include "PlutoGE/render/ShaderArtifacts.h"
#include <GLFW/glfw3.h>
#include "PlutoGE/render/SceneEnvironment.h"
#include "PlutoGE/render/postprocess/GammaCorrectionEffect.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/render/postprocess/VoxelConeTracingEffect.h"
#include "PlutoGE/render/postprocess/DDGIEffect.h"
#include "PlutoGE/render/postprocess/PostProcessEffectFactory.h"
#include "PlutoGE/render/postprocess/ToneMappingEffect.h"
#include <filesystem>
#include <fstream>
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/render/TextureManager.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/import/MeshImporter.h"
#include "PlutoGE/render/postprocess/TAAEffect.h"
#include "PlutoGE/render/postprocess/SSREffect.h"
#include "LodSelectionChecks.h"

#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <string_view>

namespace
{
    // Capture the actual runtime output without requiring a visible window.
    class CaptureSwapchain final : public PlutoGE::render::rhi::ISwapchain
    {
    public:
        PlutoGE::render::rhi::Format GetFormat() const noexcept override
        { return PlutoGE::render::rhi::Format::R8G8B8A8Unorm; }
        std::uint32_t GetWidth() const noexcept override { return extentWidth; }
        std::uint32_t GetHeight() const noexcept override { return extentHeight; }
        bool IsVSyncEnabled() const noexcept override { return false; }
        bool SetVSyncEnabled(bool) override { return true; }
        bool Resize(std::uint32_t, std::uint32_t) override { return true; }
        bool Present(PlutoGE::render::rhi::TextureHandle source, bool flipY = false) override
        {
            texture = source;
            flipped = flipY;
            return true;
        }
        PlutoGE::render::rhi::TextureHandle texture;
        bool flipped = false;
        unsigned extentWidth = 64, extentHeight = 64;
    };
}

int main(int argc, char **argv)
{
    using namespace PlutoGE;
    auto &engine = core::Engine::GetInstance();
    core::EngineConfig config;
    config.graphicsApi = render::rhi::GraphicsApi::Vulkan;
    config.windowConfig = {
        .title = "PlutoGE Vulkan engine configuration test",
        .width = 64,
        .height = 64,
        .resizable = false,
        .visible = false,
    };
    if (!engine.Initialize(config))
        return 1;
    try { CheckLodSelection(); }
    catch (const std::exception &error) { std::cerr << error.what() << std::endl; return 48; }
    if (glfwGetWindowAttrib(static_cast<GLFWwindow *>(engine.GetWindow().GetWindow()), GLFW_CLIENT_API) != GLFW_NO_API)
        return 2;
    if (!engine.GetRenderDevice() || engine.GetRenderDevice()->GetApi() != render::rhi::GraphicsApi::Vulkan)
        return 3;
    if (!engine.GetSwapchain())
        return 4;
    if (!engine.GetRhiRenderService().IsInitialized() ||
        engine.GetRhiRenderService().GetGraphicsApi() != render::rhi::GraphicsApi::Vulkan)
        return 5;
    if (!engine.GetRhiRenderService().RenderAndPresent(glm::mat4(1.0f), render::BasicLighting{}, {}))
        return 6;
    if (!engine.GetRhiRenderService().Present())
        return 7;
    const auto presentationTiming = engine.GetRenderDevice()->GetTimingStats("Presentation");
    if (presentationTiming.presentTotalMs <= 0.0f ||
        presentationTiming.presentFenceWaitMs < 0.0f ||
        presentationTiming.presentAcquireMs < 0.0f ||
        presentationTiming.presentRecordMs < 0.0f ||
        presentationTiming.presentSubmitMs < 0.0f ||
        presentationTiming.presentQueueMs < 0.0f)
        return 8;

    // Optional project-backed GI comparison or shadow CPU benchmark. Assets are only loaded;
    // captures are written to the explicitly supplied output directory.
    const bool vsmCapture = argc >= 6 && std::string_view(argv[1]) == "--vsm-scene";
    const bool motionCapture = argc >= 6 && std::string_view(argv[1]) == "--vct-motion";
    const bool projectCapture = argc >= 6 && std::string_view(argv[1]) == "--vct-project";
    const bool bistroBenchmark = argc >= 6 && std::string_view(argv[1]) == "--bistro-benchmark";
    const bool bistroSaved = bistroBenchmark || (argc >= 6 && std::string_view(argv[1]) == "--bistro-saved-scene");
    const bool bistroCapture = bistroSaved || (argc >= 6 && std::string_view(argv[1]) == "--bistro-scene");
    // DDGI on a project scene: captures without DDGI, with it, and its irradiance and probe views.
    const bool ddgiCapture = argc >= 6 && std::string_view(argv[1]) == "--ddgi-scene";
    if (argc >= 6 && (std::string_view(argv[1]) == "--vct-scene" || projectCapture || motionCapture || vsmCapture || bistroCapture || ddgiCapture))
    {
        engine.GetAssetManager().SetProjectContext(argv[2]);
        std::string error;
        // Source-project captures need the same stable identities and Library routes as the runtime.
        if (ddgiCapture)
            for (const auto &entry : std::filesystem::directory_iterator(argv[2]))
                if (entry.path().extension() == ".plutoproject")
                {
                    auto project = assets::Project::Load(entry.path(), &error);
                    if (!project) { std::cerr << error << std::endl; return 30; }
                    assets::AssetDatabase database;
                    assets::AssetScanOptions options;
                    options.createMissingMetadata = options.hashContent = options.collectDependencies = false;
                    if (!database.Scan(*project, options, &error))
                    { std::cerr << error << std::endl; return 30; }
                    engine.GetAssetManager().SetProjectContext(argv[2], project->GetManifest().assetDirectory,
                                                               project->GetManifest().assetPipelineVersion);
                    engine.GetAssetManager().SetAssetSnapshot(database.GetCatalog(), database.GetStorageMap());
                    break;
                }
        auto scene = scene::SceneSerializer::Load(argv[3], &error);
        if (!scene) { std::cerr << error << std::endl; return 30; }
        engine.SetScene(scene.get());
        assetimport::MeshImporter bistroImporter;
        if (bistroCapture)
        {
            auto *root = scene->FindEntityByName("BistroInterior");
            if (!root) return 34;
            if (!bistroSaved)
            {
                auto imported = bistroImporter.ImportMeshAsset((std::filesystem::path(argv[2])/"Assets/SourceModels/BistroInterior/BistroInterior.fbx").string());
                root->SetScale(glm::vec3(1)); root->SetRotation(glm::vec3(0));
                const auto replace = [&](auto &&self, scene::Entity *entity)->void {
                    if (auto *mesh = entity->GetComponent<scene::MeshComponent>()) mesh->SetMesh(imported.mesh);
                    for (auto *child : entity->GetChildren()) self(self, child);
                };
                replace(replace,root);
            }
            // Submit consecutive frames: stationary FBX nodes must have zero
            // object motion, including nodes with inherited animation components.
            scene->SubmitRenderCommands();
            engine.GetRenderScene().ClearRenderCommands();
        }
        scene->SubmitRenderCommands();
        const auto &commands = engine.GetRenderScene().GetSceneRenderCommands();
        std::size_t triangles = 0, emitters = 0, textured = 0;
        for (const auto &draw : commands)
        {
            if (draw.mesh) triangles += draw.mesh->GetSubmeshLodIndexCount(draw.submeshIndex)/3;
            if (draw.material && glm::length(draw.material->GetConfig().emission)>0) ++emitters;
            if (draw.material && draw.material->GetConfig().albedoTexture) ++textured;
        }
        std::cout << "Scene commands=" << commands.size() << " triangles=" << triangles << " emitters=" << emitters << " textured=" << textured << std::endl;
        if (bistroCapture)
            for (const auto &draw : commands)
                for (int c=0;c<4;++c) for (int r=0;r<4;++r)
                    if (std::abs(draw.model[c][r]-draw.previousModel[c][r])>0.00001f) return 35;
        auto &device = static_cast<render::rhi::vulkan::VulkanDevice &>(*engine.GetRenderDevice());
        device.GetImmediateContext().SetGpuProfilingEnabled(true);
        CaptureSwapchain output; output.extentWidth=320; output.extentHeight=180;
        render::RhiRenderService service;
        if (vsmCapture) { output.extentWidth = 1603; output.extentHeight = 672; }
        if (ddgiCapture) { output.extentWidth = 640; output.extentHeight = 360; }
        if (!service.Initialize(device, output)) return 31;
        glm::vec3 eye(-7,2,3), target(-7,2,-5);
        if (argc >= 12)
        {
            eye={std::stof(argv[6]),std::stof(argv[7]),std::stof(argv[8])};
            target={std::stof(argv[9]),std::stof(argv[10]),std::stof(argv[11])};
        }
        render::CameraData camera{.view=glm::lookAtRH(eye,target,glm::vec3(0,1,0)),
            .projection=glm::perspective(glm::radians(70.0f),320.0f/180.0f,1000.0f,.1f),.nearPlane=.1f,.farPlane=1000};
        auto lighting = render::BuildSceneLighting(camera,scene.get());
        std::cout << "lighting local=" << lighting.pointLights.size() << " sun=" << lighting.directionalIntensity << std::endl;

        render::VoxelConeTracingEffect gi;
        gi.ApplyParameters({{"World Cache",render::PostProcessParameterType::Bool,"false"},
            {"Inject Local Lights",render::PostProcessParameterType::Bool,"true"},
            {"Intensity",render::PostProcessParameterType::Float,"4"},
            {"Max Distance",render::PostProcessParameterType::Float,"100"},
            {"Temporal Blend",render::PostProcessParameterType::Float,"0"},
            {"Indirect Only",render::PostProcessParameterType::Bool,"true"}});
        if (motionCapture)
        {
            bool loaded = false;
            const auto preset = engine.GetAssetManager().LoadPostProcessPresetAsset("project://PostProcessing/main.plutopostprocess", &loaded);
            if (!loaded) return 33;
            for (const auto &effect : preset.effects)
                if (effect.typeName == "VCTGI") gi.ApplyParameters(effect.parameters);
            gi.ApplyParameters({{"Indirect Only",render::PostProcessParameterType::Bool,"true"},
                                {"World Cache",render::PostProcessParameterType::Bool,"true"}});
        }
        render::TAAEffect taa;
        render::ToneMappingEffect tone;
        render::GammaCorrectionEffect gamma;
        std::vector<render::IPostProcessEffect *> effects{&gi};
        if (projectCapture)
        {
            bool loaded = false;
            const auto preset = engine.GetAssetManager().LoadPostProcessPresetAsset("project://PostProcessing/Main.plutopostprocess", &loaded);
            if (!loaded) return 33;
            for (const auto &effect : preset.effects)
                if (effect.typeName == "VCTGI") gi.ApplyParameters(effect.parameters);
            gi.ApplyParameters({{"Voxelization Command Budget",render::PostProcessParameterType::Int,"256"}});
            if (argc > 12) gi.ApplyParameters({{"Debug View",render::PostProcessParameterType::Enum,argv[12]}});
            if (argc > 13) gi.ApplyParameters({{"Resolution",render::PostProcessParameterType::Enum,argv[13]}});
            if (argc > 14) gi.ApplyParameters({{"Indirect Only",render::PostProcessParameterType::Bool,argv[14]}});
            effects = {&gi,&tone,&gamma};
        }
        if (bistroCapture)
        {
            bool loaded = false;
            const auto preset = engine.GetAssetManager().LoadPostProcessPresetAsset("project://Managed/main.plutopostprocess", &loaded);
            if (!loaded) return 36;
            for (const auto &effect : preset.effects)
                if (effect.typeName == "VCTGI") gi.ApplyParameters(effect.parameters);
            gi.ApplyParameters({{"Indirect Only",render::PostProcessParameterType::Bool,"false"},
                {"Intensity",render::PostProcessParameterType::Float,"1"},
                {"Temporal Blend",render::PostProcessParameterType::Float,"0.92"},
                {"World Cache",render::PostProcessParameterType::Bool,"true"},
                {"Voxelization Command Budget",render::PostProcessParameterType::Int,"256"}});
            effects = {&gi,&taa,&tone,&gamma};
            lighting.ambientIntensity = 0.15f;
            lighting.directionalIntensity = 1.0f;
        }
        std::filesystem::create_directories(argv[4]);
        if (ddgiCapture)
        {
            camera.projection = glm::perspective(glm::radians(70.0f), 640.0f / 360.0f, 1000.0f, .1f);
            render::RhiSceneRenderer::TexturePixelReader textures = [](const render::Texture &texture) {
                const auto pixels = std::as_bytes(texture.GetRgba8Pixels());
                return std::vector<std::byte>(pixels.begin(), pixels.end());
            };
            render::DDGIEffect ddgi;
            const auto save = [&](const char *name) {
                const auto pixels = device.ReadTextureRgba8(output.texture);
                std::ofstream file(std::filesystem::path(argv[4]) / (std::string(name) + ".ppm"), std::ios::binary);
                file << "P6\n" << output.extentWidth << ' ' << output.extentHeight << "\n255\n";
                for (std::size_t i = 0; i < pixels.size(); i += 4) file.write(reinterpret_cast<const char *>(pixels.data() + i), 3);
            };
            const auto run = [&](std::vector<render::IPostProcessEffect *> stack, int count, const char *name) {
                for (int frame = 0; frame < count; ++frame)
                    if (!service.RenderSceneAndPresent(camera, lighting, commands, textures, scene.get(), stack)) return false;
                save(name);
                return true;
            };
            // Optional arguments after the camera: preset=<project post-process preset> applies its DDGI settings,
            // move=<units per frame> dollies the camera sideways while measuring stability, full=1 measures with the
            // preset's whole effect stack (TAA, exposure and so on, DDGI in its place), probeframes=<n> saves n frames
            // of the probe view, Effect:Name=Value overrides a preset effect parameter (after preset=),
            // Effect:Enabled=0/1 disables/enables it, and Name=Value overrides one DDGI parameter.
            // ablations=1 measures the full stack without each other indirect/atmospheric effect, then stops.
            // cacheviews=1 also saves the surface cache's debug views (with "Surface Cache=1").
            float move = 0.0f;
            int probeFrames = 0;
            bool full = false, timeOnly = false, ablations = false, cacheViews = false;
            std::vector<std::unique_ptr<render::IPostProcessEffect>> presetEffects;
            std::vector<render::IPostProcessEffect *> fullStack;
            for (int argument = 12; argument < argc; ++argument)
            {
                const std::string text = argv[argument];
                const auto split = text.find('=');
                if (split == std::string::npos) continue;
                const auto name = text.substr(0, split), value = text.substr(split + 1);
                if (name == "preset")
                {
                    bool loaded = false;
                    const auto preset = engine.GetAssetManager().LoadPostProcessPresetAsset(value, &loaded);
                    if (!loaded) return 33;
                    for (const auto &effect : preset.effects)
                    {
                        if (effect.typeName == "DDGI")
                        {
                            ddgi.ApplyParameters(effect.parameters);
                            fullStack.push_back(&ddgi);
                            continue;
                        }
                        auto created = render::CreatePostProcessEffect(effect.typeName);
                        if (!created) continue;
                        created->SetEnabled(effect.enabled);
                        created->ApplyParameters(effect.parameters);
                        fullStack.push_back(created.get());
                        presetEffects.push_back(std::move(created));
                    }
                }
                else if (name.find(':') != std::string::npos)
                {
                    const auto separator = name.find(':');
                    for (auto &effect : presetEffects)
                        if (effect->GetTypeName() == name.substr(0, separator))
                        {
                            if (name.substr(separator + 1) == "Enabled") effect->SetEnabled(value != "0");
                            else effect->ApplyParameters({{name.substr(separator + 1), render::PostProcessParameterType::String, value}});
                        }
                }
                else if (name == "full")
                    full = value == "1";
                else if (name == "ablations")
                    ablations = value == "1";
                else if (name == "timeonly")
                    timeOnly = value == "1";
                else if (name == "cacheviews")
                    cacheViews = value == "1";
                else if (name == "probeframes")
                    probeFrames = std::stoi(value);
                else if (name == "move")
                    move = std::stof(value);
                else
                    ddgi.ApplyParameters({{name, render::PostProcessParameterType::String, value}});
            }
            ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "0"}});
            const int frames = std::stoi(argv[5]);
            if (!run({&tone, &gamma}, 4, "off")) return 32;
            if (!run({&ddgi, &tone, &gamma}, frames, "ddgi")) return 32;
            if (cacheViews)
            {
                for (const auto &[view, label] : {std::pair{"6", "cache-atlas"}, std::pair{"7", "cache-coverage"},
                                                  std::pair{"8", "cache-radiance"}})
                {
                    ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, view}});
                    if (!run({&ddgi, &tone, &gamma}, 2, label)) return 32;
                }
                ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "0"}});
            }
            // GPU cost of each DDGI stage, averaged over frames after the volume settled (timeonly=1 stops here).
            {
                std::vector<std::pair<std::string, double>> stages;
                int samples = 0;
                const std::vector<render::IPostProcessEffect *> stack{&ddgi, &tone, &gamma};
                for (int frame = 0; frame < 64; ++frame)
                {
                    if (!service.RenderSceneAndPresent(camera, lighting, commands, textures, scene.get(), stack))
                        return 32;
                    const auto timing = device.GetTimingStats("Scene");
                    if (!timing.hasGpuResult) continue;
                    for (const auto &gpuScope : timing.gpuScopes)
                    {
                        if (!gpuScope.name.starts_with("RHI DDGI") && gpuScope.name != "RHI Voxel Scene" &&
                            !gpuScope.name.starts_with("RHI Surface Cache") && gpuScope.name != "RHI VCT Surface Relight") continue;
                        const auto stage = std::ranges::find(stages, gpuScope.name, &std::pair<std::string, double>::first);
                        if (stage == stages.end()) stages.emplace_back(gpuScope.name, gpuScope.milliseconds);
                        else stage->second += gpuScope.milliseconds;
                    }
                    ++samples;
                }
                std::cout << "DDGI timing (" << samples << " samples)";
                for (const auto &[name, milliseconds] : stages)
                    std::cout << ", " << name.substr(4) << " " << milliseconds / std::max(samples, 1) << " ms";
                std::cout << std::endl;
                if (timeOnly)
                {
                    service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
                }
            }
            // Temporal stability: mean and 99th percentile of the second temporal difference |L(t+1) - 2 L(t) + L(t-1)|
            // of the final image (8-bit display values), without DDGI, with it, and of the indirect light alone. Smooth
            // camera motion leaves it near zero; flicker, and aliased edges crawling without TAA, do not.
            const auto stability = [&](const std::vector<render::IPostProcessEffect *> &stack, const char *label)
            {
                std::vector<std::byte> previous, older;
                std::vector<float> changes, map(std::size_t(output.extentWidth) * output.extentHeight, 0.0f);
                for (int frame = 0; frame < 96; ++frame)
                {
                    const glm::vec3 offset(move * float(frame), 0.0f, 0.0f);
                    camera.view = glm::lookAtRH(eye + offset, target + offset, glm::vec3(0, 1, 0));
                    lighting.view = camera.view;
                    lighting.cameraPosition = eye + offset;
                    if (!service.RenderSceneAndPresent(camera, lighting, commands, textures, scene.get(), stack)) return false;
                    auto pixels = device.ReadTextureRgba8(output.texture);
                    if (!older.empty())
                        for (std::size_t i = 0; i < pixels.size(); i += 4)
                        {
                            float change = 0;
                            for (int channel = 0; channel < 3; ++channel)
                                change = std::max(change, std::abs(float(pixels[i + channel]) -
                                    2.0f * float(previous[i + channel]) + float(older[i + channel])));
                            changes.push_back(change);
                            map[i / 4] += change;
                        }
                    older = std::move(previous);
                    previous = std::move(pixels);
                }
                double mean = 0;
                std::size_t flashes = 0;
                for (const float change : changes)
                {
                    mean += change;
                    // A visible pop: far beyond the one or two levels dithering and slow drift cause.
                    if (change > 16.0f) ++flashes;
                }
                std::nth_element(changes.begin(), changes.begin() + changes.size() * 999 / 1000, changes.end());
                const float p999 = changes[changes.size() * 999 / 1000];
                std::nth_element(changes.begin(), changes.begin() + changes.size() * 99 / 100, changes.end());
                std::cout << "DDGI flicker " << label << " mean " << mean / changes.size() << " p99 "
                          << changes[changes.size() * 99 / 100] << " p99.9 " << p999 << " flashes per million "
                          << 1.0e6 * double(flashes) / double(changes.size()) << std::endl;
                // Where it flickers: accumulated second differences, bright where unstable.
                std::ofstream file(std::filesystem::path(argv[4]) / (std::string("flicker-") + label + ".pgm"), std::ios::binary);
                file << "P5\n" << output.extentWidth << ' ' << output.extentHeight << "\n255\n";
                for (const float value : map)
                {
                    const auto byte = static_cast<unsigned char>(std::min(255.0f, value * 2.0f));
                    file.write(reinterpret_cast<const char *>(&byte), 1);
                }
                return true;
            };
            if (full)
            {
                std::erase_if(fullStack, [](auto *effect) { return !effect->IsEnabled(); });
                std::vector<render::IPostProcessEffect *> withoutDdgi;
                for (auto *effect : fullStack)
                    if (effect != &ddgi) withoutDdgi.push_back(effect);
                if (!run(withoutDdgi, frames, "preset-off-warm") || !stability(withoutDdgi, "preset off") ||
                    !run(fullStack, frames, "preset-on-warm") || !stability(fullStack, "preset on")) return 32;
                if (ablations)
                {
                    for (const auto type : {"SSGI", "AutoExposure", "SSAO"})
                    {
                        auto isolated = fullStack;
                        std::erase_if(isolated, [&](auto *effect) { return effect->GetTypeName() == type; });
                        const std::string label = std::string("without-") + type;
                        if (!run(isolated, frames, label.c_str()) || !stability(isolated, label.c_str())) return 32;
                    }
                    service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
                }
                // The settled image with the whole stack, without auto exposure and without DDGI.
                std::vector<render::IPostProcessEffect *> withoutExposure;
                for (auto *effect : fullStack)
                    if (effect->GetTypeName() != "AutoExposure") withoutExposure.push_back(effect);
                if (!run(fullStack, 180, "preset") || !run(withoutExposure, 180, "preset-noexposure") ||
                    !run(withoutDdgi, 180, "preset-noddgi")) return 32;
            }
            if (!stability({&tone, &gamma}, "off") || !stability({&ddgi, &tone, &gamma}, "on")) return 32;
            ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "2"}});
            if (!stability({&ddgi, &tone, &gamma}, "indirect")) return 32;
            ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "4"}});
            if (!stability({&ddgi, &tone, &gamma}, "sky")) return 32;
            ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "5"}});
            if (!stability({&ddgi, &tone, &gamma}, "reflections")) return 32;
            // Probes that keep relocating show as unstable spheres.
            ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, "3"}});
            if (!stability({&ddgi, &tone, &gamma}, "probes")) return 32;
            // probeframes=<n> saves n consecutive frames of the probe view, to follow a probe that keeps moving.
            for (int frame = 0; frame < probeFrames; ++frame)
                if (!run({&ddgi, &tone, &gamma}, 1, ("probes-" + std::to_string(frame)).c_str())) return 32;
            for (const auto &[view, name] : {std::pair{"1", "irradiance"}, std::pair{"2", "indirect"}, std::pair{"3", "probes"},
                                             std::pair{"4", "sky"}, std::pair{"5", "reflections"}})
            {
                ddgi.ApplyParameters({{"Debug View", render::PostProcessParameterType::Enum, view}});
                if (!run({&ddgi, &tone, &gamma}, 2, name)) return 32;
            }
            service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
        }
        render::RhiSceneRenderer::TexturePixelReader readPixels;
        if (bistroCapture || projectCapture) readPixels = [](const render::Texture &texture) {
            const auto pixels = std::as_bytes(texture.GetRgba8Pixels());
            return std::vector<std::byte>(pixels.begin(), pixels.end());
        };
        const int frames=std::stoi(argv[5]);
        if (bistroBenchmark)
        {
            std::map<std::array<float, 16>, size_t> transforms;
            for (const auto &draw : commands)
            {
                std::array<float, 16> key;
                for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) key[c * 4 + r] = draw.model[c][r];
                ++transforms[key];
            }
            std::cout << "Unique command transforms=" << transforms.size() << std::endl;
            using Clock = std::chrono::steady_clock;
            double updateMs = 0, submissionMs = 0, renderMs = 0;
            std::uint64_t indexed = 0, fullscreen = 0;
            int samples = 0;
            for (int frame = 0; frame < frames; ++frame)
            {
                engine.GetRenderScene().ClearRenderCommands();
                const auto begin = Clock::now();
                scene->Update(1.0f / 60.0f);
                const auto updated = Clock::now();
                if (!service.RenderSceneAndPresent(camera, lighting, commands, readPixels, scene.get(), effects)) return 32;
                const auto rendered = Clock::now();
                if (frame < 100) continue;
                const double submission = scene->GetUpdateTimingStats().meshSubmissionMs;
                updateMs += std::chrono::duration<double, std::milli>(updated - begin).count() - submission;
                submissionMs += submission;
                renderMs += std::chrono::duration<double, std::milli>(rendered - updated).count();
                const auto timing = device.GetTimingStats("Scene");
                indexed += timing.indexedDrawCalls;
                fullscreen += timing.drawCalls;
                ++samples;
            }
            if (samples) std::cout << "Bistro benchmark samples=" << samples << " update_ms=" << updateMs / samples
                << " submission_ms=" << submissionMs / samples << " render_ms=" << renderMs / samples
                << " indexed=" << indexed / samples << " nonindexed=" << fullscreen / samples << std::endl;
            const auto pixels = device.ReadTextureRgba8(output.texture);
            std::ofstream file(std::filesystem::path(argv[4]) / "benchmark.ppm", std::ios::binary);
            file << "P6\n" << output.extentWidth << ' ' << output.extentHeight << "\n255\n";
            for (std::size_t i = 0; i < pixels.size(); i += 4) file.write(reinterpret_cast<const char *>(pixels.data() + i), 3);
            // Measure the editor's visibility path independently of the small
            // render-service target. Re-submit source commands every iteration
            // just as Scene::Update does; only preparation is inside the timer.
            for (bool moving : {false, true})
            {
                double visibilityMs = 0;
                // Diagnostic within a process only: render order includes
                // pointer keys, so this checksum is not stable across launches.
                std::uint64_t checksum = 1469598103934665603ull;
                auto &renderer = engine.GetRenderScene();
                for (int frame = 0; frame < 280; ++frame)
                {
                    renderer.ClearRenderCommands();
                    scene->SubmitRenderCommands();
                    auto view = camera;
                    if (moving)
                        view.view = glm::lookAtRH(eye + glm::vec3(std::sin(frame * .02f), 0, 0), target, glm::vec3(0, 1, 0));
                    const auto start = Clock::now();
                    renderer.PrepareVisibleRenderCommands(view, 1137);
                    const auto end = Clock::now();
                    if (frame < 40) continue;
                    visibilityMs += std::chrono::duration<double, std::milli>(end - start).count();
                    for (const auto &draw : renderer.GetVisibleRenderCommands())
                    {
                        checksum = (checksum ^ draw.submeshIndex) * 1099511628211ull;
                        checksum = (checksum ^ draw.lodIndex) * 1099511628211ull;
                        checksum = (checksum ^ draw.minLodIndex) * 1099511628211ull;
                    }
                }
                std::cout << "Bistro visibility " << (moving ? "moving" : "stationary")
                          << " samples=240 cpu_ms=" << visibilityMs / 240 << " checksum=" << checksum << std::endl;
            }
            service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
        }
        if (vsmCapture)
        {
            camera.projection = glm::perspective(glm::radians(70.0f), float(output.extentWidth) / output.extentHeight, 1000.0f, .1f);
            lighting.directionalIntensity = 1.0f;
            lighting.shadowsEnabled = true;
            lighting.shadowMethod = render::ShadowMethod::Virtual;
            // Warm up before measuring stationary and translating camera workloads.
            for (int scenario = 0; scenario < 3; ++scenario)
            {
                double elapsed = 0, descriptors = 0, receiverCpu = 0, pageCpu = 0;
                std::uint64_t draws = 0, uploaded = 0;
                int samples = 0;
                for (int frame = 0; frame < frames; ++frame)
                {
                    const glm::vec3 offset(scenario == 2 ? float(frame) * .005f : 0, 0, 0);
                    camera.view = glm::lookAtRH(eye + offset, target + offset, glm::vec3(0, 1, 0));
                    lighting.view = camera.view; lighting.cameraPosition = eye + offset;
                    const auto begin = std::chrono::steady_clock::now();
                    if (!service.RenderSceneAndPresent(camera, lighting, commands, {}, scene.get(), effects)) return 32;
                    if (scenario == 0 || frame < 10) continue;
                    elapsed += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    const auto timing = device.GetTimingStats("Scene");
                    descriptors += timing.descriptorCpuMs; draws += timing.indexedDrawCalls; uploaded += timing.uniformBytesUploaded;
                    for (const auto &scope : timing.gpuScopes)
                    {
                        if (scope.name == "RHI VSM Receiver Depth") receiverCpu += scope.cpuMilliseconds;
                        if (scope.name == "RHI Virtual Shadow Pages") pageCpu += scope.cpuMilliseconds;
                    }
                    ++samples;
                }
                if (samples) std::cout << "Bistro VSM " << (scenario == 1 ? "stationary" : "moving")
                    << " render_ms=" << elapsed / samples << " descriptor_ms=" << descriptors / samples
                    << " receiver_cpu_ms=" << receiverCpu / samples << " pages_cpu_ms=" << pageCpu / samples
                    << " indexed=" << draws / samples << " uniform_bytes=" << uploaded / samples << std::endl;
                if (scenario == 1)
                {
                    const auto pixels = device.ReadTextureRgba8(output.texture);
                    std::ofstream file(std::filesystem::path(argv[4]) / "stationary.ppm", std::ios::binary);
                    file << "P6\n" << output.extentWidth << " " << output.extentHeight << "\n255\n";
                    for (std::size_t i = 0; i < pixels.size(); i += 4) file.write(reinterpret_cast<const char*>(pixels.data() + i), 3);
                }
            }
            service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
        }
        std::vector<std::byte> off;
        int phase = 0;
        for (int gain : {0,1,0,1})
        {
            if ((bistroCapture || projectCapture) && phase > 0) break;
            if (bistroCapture || projectCapture) gain = 1;
            if (motionCapture && phase > 1) break;
            if (motionCapture) gain = 1;
            gi.ApplyParameters({{"Secondary Bounce",render::PostProcessParameterType::Float,std::to_string(gain)}});
            const auto begin=std::chrono::steady_clock::now();
            const int phaseFrames = motionCapture && phase == 1 ? 300 : frames;
            for (int frame=0;frame<phaseFrames;++frame)
            {
                if (bistroCapture)
                {
                    const float offset = frame >= 200 && frame < 300 ? 0.3f * std::sin(float(frame-200)*0.06283185f) : 0.0f;
                    camera.view = glm::lookAtRH(eye+glm::vec3(offset,0,0),target+glm::vec3(offset,0,0),glm::vec3(0,1,0));
                }
                if (motionCapture && phase == 1)
                {
                    const auto offset = glm::normalize(target-eye) * (18.0f * float(frame) / 299.0f);
                    camera.view = glm::lookAtRH(eye+offset,target+offset,glm::vec3(0,1,0));
                    lighting = render::BuildSceneLighting(camera,scene.get());
                }
                if (!service.RenderSceneAndPresent(camera,lighting,commands,readPixels,scene.get(),effects)) return 32;
                if ((motionCapture && phase == 1) || frame < 20 || (frame+1)%100==0 || frame+1==phaseFrames)
                {
                    const auto pixels=device.ReadTextureRgba8(output.texture);
                    const auto path=std::filesystem::path(argv[4])/(std::to_string(phase)+"-"+std::to_string(gain)+"-"+std::to_string(frame+1)+".ppm");
                    std::ofstream file(path,std::ios::binary); file << "P6\n320 180\n255\n";
                    double energy=0,difference=0;
                    for (std::size_t i=0;i<pixels.size();i+=4)
                    {
                        const auto pixel = i / 4;
                        const auto sourceIndex = (bistroCapture || projectCapture) && output.flipped
                            ? ((output.extentHeight - 1 - pixel/output.extentWidth)*output.extentWidth + pixel%output.extentWidth)*4 : i;
                        file.write(reinterpret_cast<const char*>(pixels.data()+sourceIndex),3);
                        energy+=int(pixels[i])+int(pixels[i+1])+int(pixels[i+2]);
                        if (!off.empty()) for (int c=0;c<3;++c) difference+=std::abs(int(pixels[i+c])-int(off[i+c]));
                    }
                    std::cout << "gain=" << gain << " frame=" << frame+1 << " energy=" << energy << " diff=" << difference
                        << " elapsed=" << std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count() << std::endl;
                    const auto timings = device.GetTimingStats("Scene");
                    for (const auto &scope : timings.gpuScopes)
                        if (scope.name.find("VCT") != std::string::npos)
                            std::cout << "  " << scope.name << " gpu_ms=" << scope.milliseconds << std::endl;
                    if (gain==0 && frame+1==frames) off=pixels;
                }
            }
            ++phase;
        }
        service.Shutdown(); engine.SetScene(nullptr); scene.reset(); engine.Shutdown(); return 0;
    }

    render::MeshConfig meshConfig;
    meshConfig.data.vertices = {
        {{-0.6f, -0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{0.6f, -0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{0.0f, 0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.5f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
    };
    meshConfig.data.indices = {0, 1, 2};
    render::Mesh mesh(meshConfig);
    const std::array<unsigned char, 4> texturePixels{255, 64, 32, 255};
    auto *texture = engine.GetTextureManager().LoadTextureFromMemory(
        "vulkan-cpu-texture", texturePixels.data(), 1, 1, 4);
    if (!texture || texture->GetRgba8Pixels().size() != 4)
        return 9;
    render::Material material({.color = glm::vec4(0.8f, 0.2f, 0.1f, 1.0f), .albedoTexture = texture});
    // Imported node transforms and mesh offsets must be present in both
    // current and previous models, on cached and animation-driven paths.
    for (bool animated : {false, true})
    {
        auto nodeConfig = meshConfig;
        nodeConfig.submeshes = {{.indexOffset=0, .indexCount=3, .animatedNodeIndex=0}};
        glm::mat4 nodeTransform = glm::translate(glm::mat4(1), glm::vec3(3,4,5));
        nodeTransform = glm::rotate(nodeTransform, 0.7f, glm::vec3(1,0,0));
        nodeConfig.animationNodes = {{.name="Node", .localBindTransform=nodeTransform}};
        render::Mesh nodeMesh(nodeConfig);
        scene::Entity entity;
        auto *component = entity.CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{});
        component->SetMesh(&nodeMesh); component->SetMaterial(&material);
        component->SetSubmeshPositionOffset(0, glm::vec3(0.5f,0,0));
        if (animated) entity.CreateComponent<scene::AnimationComponent>()->SetClipsFromImportedAnimations({render::AnimationClip{.name="Idle", .duration=1}});
        glm::mat4 last(1);
        for (int frame=0;frame<4;++frame)
        {
            if (frame==2) entity.SetPosition(glm::vec3(1,0,0));
            engine.GetRenderScene().ClearRenderCommands(); component->SubmitRenderCommands();
            const auto &draws=engine.GetRenderScene().GetSceneRenderCommands();
            if (draws.size()!=1) return 40;
            const auto expected=frame==0?draws[0].model:last;
            for (int c=0;c<4;++c) for (int r=0;r<4;++r)
                if (std::abs(draws[0].previousModel[c][r]-expected[c][r])>0.00001f) return 41;
            last=draws[0].model;
        }
        engine.GetRenderScene().ClearRenderCommands();
    }
    render::RenderCommand command{.material = &material, .mesh = &mesh};
    {
        // A camera clip must not make unrelated rigid geometry dynamic. A
        // replacement clip with the same channel count must rebuild bindings.
        auto nodeConfig = meshConfig;
        nodeConfig.animationNodes = {{.name="Camera"}, {.name="Parent"}, {.name="Mesh", .parentNodeIndex=1}};
        nodeConfig.submeshes = {{.indexOffset=0, .indexCount=3, .animatedNodeIndex=2}};
        render::Mesh nodeMesh(nodeConfig);
        scene::Entity entity;
        auto *component = entity.CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{});
        component->SetMesh(&nodeMesh);
        component->SetMaterial(&material);
        auto *animation = entity.CreateComponent<scene::AnimationComponent>();
        animation->SetEditorPreviewMode(true);
        render::AnimationChannel channel;
        channel.targetName = "Camera";
        channel.path = render::AnimationTargetPath::Translation;
        channel.times = {0, 1};
        channel.values = {{0,0,0,0}, {2,0,0,0}};
        render::AnimationClip clip{.name="Move", .duration=1, .channels={channel}};
        const auto submit = [&]() {
            engine.GetRenderScene().ClearRenderCommands();
            component->SubmitRenderCommands();
            return engine.GetRenderScene().GetSceneRenderCommands().front();
        };
        animation->SetClipsFromImportedAnimations({clip});
        if (animation->CanAnimateNode(nodeMesh.GetAnimationNodes(), 2)) return 42;
        submit();
        animation->SetTime(.5f);
        if (submit().model[3].x != 0) return 43;
        clip.channels.Mutable()[0].targetName = "Parent";
        animation->SetClipsFromImportedAnimations({clip});
        if (!animation->CanAnimateNode(nodeMesh.GetAnimationNodes(), 2)) return 44;
        animation->SetTime(.5f);
        const auto moved = submit();
        if (std::abs(moved.model[3].x - 1) > .0001f || moved.previousModel[3].x != 0) return 45;
        animation->SetClipsFromImportedAnimations({});
        const auto restored = submit();
        if (restored.model[3].x != 0 || std::abs(restored.previousModel[3].x - 1) > .0001f) return 46;
        if (submit().previousModel != glm::mat4(1)) return 47;
        engine.GetRenderScene().ClearRenderCommands();
    }
    const std::array commands{command};
    render::CameraData cameraData{.view = glm::mat4(1.0f), .projection = glm::mat4(1.0f)};
    if (!engine.GetRhiRenderService().RenderSceneAndPresent(cameraData, {}, commands))
        return 10;
    {
        // Editor, game and render-texture views must share immutable GPU images.
        // Revisions/invalidation must still reach every view, and closing one
        // view must not destroy images used by another.
        struct MutableTexture : render::Texture
        {
            MutableTexture() : Texture({}) { m_width = m_height = 1; m_channels = 4; ReplaceRgba8Pixels({255, 0, 0, 255}); }
            void Change() { ReplaceRgba8Pixels({0, 0, 255, 255}); ++m_contentRevision; }
        } source;
        auto shaders = render::ShaderArtifactLibrary{}.LoadBasicRendererPackage();
        shaders.virtualShadows = {};
        auto &device = *engine.GetRenderDevice();
        render::RhiSceneRenderer editorView, gameView;
        if (!editorView.Initialize(device, shaders) || !gameView.Initialize(device, shaders)) return 52;
        editorView.SetImmediateTextureUploads(true);
        gameView.SetImmediateTextureUploads(true);
        render::Material textured({.albedoTexture = &source, .normalTexture = &source});
        const std::array draws{render::RenderCommand{.material = &textured, .mesh = &mesh}};
        unsigned reads = 0;
        const render::RhiSceneRenderer::TexturePixelReader pixels = [&](const render::Texture &texture) {
            ++reads;
            const auto bytes = std::as_bytes(texture.GetRgba8Pixels());
            return std::vector<std::byte>(bytes.begin(), bytes.end());
        };
        const auto renderView = [&](render::RhiSceneRenderer &view) {
            return view.Render(32, 32, cameraData, {}, draws, draws, {}, {}, pixels);
        };
        if (!renderView(editorView) || !renderView(gameView) || reads != 2) return 53;
        source.Change();
        if (!renderView(gameView) || !renderView(editorView) || reads != 4) return 54;
        editorView.InvalidateAssetCache();
        if (!renderView(gameView) || !renderView(editorView) || reads != 6) return 55;
        editorView.Shutdown();
        if (!renderView(gameView) || reads != 6) return 56;
        gameView.Shutdown();
    }
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark")
    {
        std::vector<std::unique_ptr<scene::Entity>> entities;
        std::vector<scene::MeshComponent *> meshes;
        for (int index = 0; index < 1532; ++index)
        {
            auto &entity = entities.emplace_back(std::make_unique<scene::Entity>());
            auto *component = entity->CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{});
            component->SetMesh(&mesh);
            component->SetMaterial(&material);
            meshes.push_back(component);
        }
        double submission = 0.0, visibility = 0.0;
        auto &renderer = engine.GetRenderScene();
        for (int frame = 0; frame < 120; ++frame)
        {
            renderer.ClearRenderCommands();
            const auto start = std::chrono::steady_clock::now();
            for (auto *component : meshes)
                component->SubmitRenderCommands();
            const auto submitted = std::chrono::steady_clock::now();
            renderer.PrepareVisibleRenderCommands(cameraData, 827);
            const auto prepared = std::chrono::steady_clock::now();
            if (frame >= 20)
            {
                submission += std::chrono::duration<double, std::milli>(submitted - start).count();
                visibility += std::chrono::duration<double, std::milli>(prepared - submitted).count();
            }
        }
        std::cout << "1532 stationary meshes: submission " << submission / 100.0
                  << " ms, visibility " << visibility / 100.0 << " ms\n";
        renderer.ClearRenderCommands();
    }
    {
        scene::Entity parent;
        scene::Entity child;
        auto *parentMesh = parent.CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{.mesh = &mesh, .material = &material});
        auto *childMesh = child.CreateComponent<scene::MeshComponent>(scene::MeshComponentConfig{.mesh = &mesh, .material = &material});
        childMesh->SetSubmeshIndex(0);
        child.SetParent(&parent);
        auto &renderer = engine.GetRenderScene();
        const auto checkPosition = [&](float expectedX)
        {
            renderer.ClearRenderCommands();
            childMesh->SubmitRenderCommands();
            renderer.PrepareVisibleRenderCommands(cameraData, 827);
            const auto &visible = renderer.GetVisibleRenderCommands();
            return visible.size() == 1 && std::abs(visible[0].model[3].x - expectedX) < 0.00001f;
        };
        if (!checkPosition(0.0f) || !checkPosition(0.0f)) return 11;
        parent.SetPosition({0.1f, 0, 0});
        if (!checkPosition(0.1f) || !checkPosition(0.1f)) return 12;
        parentMesh->SetMeshPositionOffset({0.2f, 0, 0});
        if (!checkPosition(0.3f) || !checkPosition(0.3f)) return 13;
        child.SetPosition({0.1f, 0, 0});
        if (!checkPosition(0.4f) || !checkPosition(0.4f)) return 14;
        parentMesh->SetMeshRotationOffset({0, 0, 45.0f});
        if (!checkPosition(0.4f) || !checkPosition(0.4f) ||
            std::abs(renderer.GetVisibleRenderCommands()[0].model[0][0] - 0.7071068f) > 0.00001f)
            return 16;
        child.SetParent(nullptr);
        if (!checkPosition(0.1f) || !checkPosition(0.1f)) return 15;
        renderer.ClearRenderCommands();
    }
    {
        auto &device = static_cast<render::rhi::vulkan::VulkanDevice &>(*engine.GetRenderDevice());
        CaptureSwapchain output;
        render::RhiRenderService runtime;
        if (!runtime.Initialize(device, output)) return 20;
        // Material snapshots are frame-local even when many commands share the
        // same mutable material and the mesh/texture caches are already warm.
        render::Material sharedMaterial({.emission = glm::vec3(.5f,0,0)});
        std::array<render::RenderCommand, 2> sharedDraws;
        for (size_t i = 0; i < sharedDraws.size(); ++i)
        {
            auto &draw = sharedDraws[i];
            draw.mesh = &mesh;
            draw.material = &sharedMaterial;
            draw.model = glm::translate(glm::mat4(1), glm::vec3(i == 0 ? -.45f : .45f, 0, .5f)) *
                         glm::scale(glm::mat4(1), glm::vec3(.4f));
            draw.previousModel = draw.model;
        }
        render::BasicLighting dark;
        dark.ambientIntensity = dark.directionalIntensity = 0;
        const auto materialEnergy = [&]() {
            if (!runtime.RenderSceneAndPresent(cameraData, dark, sharedDraws)) return glm::uvec3(0);
            const auto pixels = device.ReadTextureRgba8(output.texture);
            glm::uvec3 energy(0);
            for (size_t i = 0; i < pixels.size(); i += 4)
                for (size_t c = 0; c < 3; ++c) energy[c] += static_cast<unsigned>(pixels[i+c]);
            return energy;
        };
        const auto red = materialEnergy();
        sharedMaterial.GetConfig().emission = {0,.5f,0};
        const auto green = materialEnergy();
        if (red.r <= red.g || green.g <= green.r || green.g < 1000) return 48;
        scene::Scene atmosphereScene;
        auto skyEntity = std::make_unique<scene::Entity>();
        auto *sky = skyEntity->CreateComponent<scene::PhysicalSkyComponent>();
        atmosphereScene.AddEntity(std::move(skyEntity));
        const render::CameraData camera{
            .view = glm::mat4(1.0f),
            .projection = glm::perspective(glm::radians(60.0f), 1.0f, 100.0f, 0.1f)};
        const auto lighting = render::BuildSceneLighting(camera, &atmosphereScene);
        if (!runtime.RenderSceneAndPresent(camera, lighting, {}, {}, &atmosphereScene) || !output.flipped)
            return 21;
        const auto skyPixels = device.ReadTextureRgba8(output.texture);
        render::GammaCorrectionEffect gamma(2.2f);
        const std::array<render::IPostProcessEffect *, 1> effects{&gamma};
        if (!runtime.RenderSceneAndPresent(camera, lighting, {}, {}, &atmosphereScene, effects))
            return 22;
        const auto gradedPixels = device.ReadTextureRgba8(output.texture);
        // Quality overrides skip GPU passes while preserving authored effects.
        render::SSREffect reflections;
        const std::array<render::IPostProcessEffect *, 2> qualityEffects{&reflections, &gamma};
        const auto low = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low);
        if (!runtime.SetGraphicsQuality(low) ||
            !runtime.RenderSceneAndPresent(camera, lighting, {}, {}, &atmosphereScene, qualityEffects) ||
            runtime.GetTimingStats().ssrSteps != 0 || !reflections.IsEnabled()) return 49;
        auto invalidQuality = low;
        invalidQuality.shadowResolution = 0;
        if (runtime.SetGraphicsQuality(invalidQuality) || runtime.GetGraphicsQuality() != low) return 50;
        if (!runtime.SetGraphicsQuality({}) ||
            !runtime.RenderSceneAndPresent(camera, lighting, {}, {}, &atmosphereScene, qualityEffects) ||
            runtime.GetTimingStats().ssrSteps == 0) return 51;
        if (skyPixels.empty() || skyPixels == gradedPixels)
        {
            std::cerr << "Runtime camera post-processing did not change the rendered sky.\n";
            return 23;
        }
        sky->SetEnabled(false);
        if (!runtime.RenderSceneAndPresent(camera, lighting, {}, {}, &atmosphereScene)) return 24;
        if (skyPixels == device.ReadTextureRgba8(output.texture))
        {
            std::cerr << "Runtime atmosphere was not included in scene output.\n";
            return 25;
        }
        if (!engine.GetSwapchain()->Present(output.texture, true)) return 26;
        runtime.Shutdown();
    }
    {
        // With no visible emission or direct light, the indirect-only preview
        // must match the normally tone-mapped scene at the same fixed exposure.
        auto &device=static_cast<render::rhi::vulkan::VulkanDevice &>(*engine.GetRenderDevice());
        CaptureSwapchain output;
        render::RhiRenderService preview;
        if (!preview.Initialize(device,output)) return 40;
        render::Material diffuse({.color=glm::vec4(1)});
        render::Material emissive({.color=glm::vec4(1),.emission=glm::vec3(.01f)});
        std::array<render::RenderCommand,2> room{
            render::RenderCommand{.material=&diffuse,.mesh=&mesh},
            render::RenderCommand{.material=&emissive,.mesh=&mesh,
                .model=glm::translate(glm::mat4(1),glm::vec3(0,0,.5f))*
                       glm::rotate(glm::mat4(1),glm::radians(180.0f),glm::vec3(0,1,0))}};
        const glm::vec3 eye(0,0,.25f);
        render::CameraData camera{.view=glm::lookAtRH(eye,glm::vec3(0),glm::vec3(0,1,0)),
            .projection=glm::perspective(glm::radians(60.0f),1.0f,100.0f,.01f),.nearPlane=.01f,.farPlane=100};
        render::BasicLighting lighting; lighting.cameraPosition=eye; lighting.view=camera.view;
        lighting.ambientIntensity=lighting.directionalIntensity=0;
        render::VoxelConeTracingEffect gi;
        gi.ApplyParameters({{"Volume Size",render::PostProcessParameterType::Float,"4"},
            {"World Cache",render::PostProcessParameterType::Bool,"false"},
            {"Cascade Count",render::PostProcessParameterType::Int,"1"},
            {"Secondary Bounce",render::PostProcessParameterType::Float,"0"},
            {"Temporal Blend",render::PostProcessParameterType::Float,"0"},
            {"Indirect Only",render::PostProcessParameterType::Bool,"true"}});
        render::ToneMappingEffect toneMapping(1.0f,2.2f);
        const std::array<render::IPostProcessEffect*,2> effects{&gi,&toneMapping};
        gi.ApplyParameters({{"Indirect Only",render::PostProcessParameterType::Bool,"false"}});
        for(int frame=0;frame<8;++frame)
            if(!preview.RenderSceneAndPresent(camera,lighting,room,{},nullptr,effects)) return 41;
        const auto reference=device.ReadTextureRgba8(output.texture);
        gi.ApplyParameters({{"Indirect Only",render::PostProcessParameterType::Bool,"true"}});
        for(int frame=0;frame<8;++frame)
            if(!preview.RenderSceneAndPresent(camera,lighting,room,{},nullptr,effects)) return 41;
        const auto pixels=device.ReadTextureRgba8(output.texture);
        const int center=int(pixels.at((32*64+32)*4));
        const int expected=int(reference.at((32*64+32)*4));
        std::cout << "Faint GI preview center=" << center << ", reference=" << expected << std::endl;
        if(expected==0 || center!=expected) { std::cerr << "Indirect-only preview did not match fixed-exposure scene lighting\n"; return 42; }
        gi.ApplyParameters({{"Intensity",render::PostProcessParameterType::Float,"0"}});
        if(!preview.RenderSceneAndPresent(camera,lighting,room,{},nullptr,effects)) return 43;
        if(int(device.ReadTextureRgba8(output.texture).at((32*64+32)*4))!=0) return 44;
        preview.Shutdown();
    }
    engine.Shutdown();
    return 0;
}
