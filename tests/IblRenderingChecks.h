#pragma once
#include "PlutoGE/render/RhiSceneRenderer.h"
#include <glm/gtc/matrix_transform.hpp>
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/render/RenderCommand.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/components/IblCaptureComponent.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/Entity.h"
#include <cmath>
#include <array>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

inline void CheckIblRendering(PlutoGE::render::rhi::IRenderDevice &device,
                             PlutoGE::render::BasicRendererShaderPackage shaders,
                             const PlutoGE::render::BasicRendererShaderPackage *referenceShaders = nullptr)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const char *message) { if (!ok) throw std::runtime_error(message); };
    constexpr int resolution = 32;
    const auto faces = [](glm::vec3 color) {
        std::vector<float> pixels(resolution * resolution * 24);
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i] = color.r; pixels[i+1] = color.g; pixels[i+2] = color.b; pixels[i+3] = 1;
        }
        return pixels;
    };
    scene::IblCaptureComponent component;
    component.SetAutomaticallyPlaced(true);
    component.SetResolution(resolution);
    require(component.SetCapturePixels(faces({2,0,0})), "Cannot retain HDR capture");
    scene::IblCaptureComponent restored;
    restored.Deserialize(component.Serialize());
    require(restored.IsAutomaticallyPlaced(), "Generated reflection ownership is not persisted");
    require(restored.GetCaptureTexture() && restored.GetCaptureTexture()->GetCubemapPixels()[0] == 2,
        "Saved HDR capture clips highlights");
    require(!restored.SetCapturePixels({}), "Invalid capture replaced the previous result");
    scene::Scene scene;
    auto volume = restored.BuildCaptureVolume();
    volume.origin = {-2,-2,-2}; volume.size = {4,4,4}; volume.blendDistance = 0;
    scene.AddIblCaptureVolume(volume);
    Material material({.castsShadow=false, .twoSided=true});
    MeshConfig config;
    config.data.vertices = {{{-1,-1,.5f},{0,0,1},{0,0},{1,0,0,1}},
        {{3,-1,.5f},{0,0,1},{0,0},{1,0,0,1}}, {{-1,3,.5f},{0,0,1},{0,0},{1,0,0,1}}};
    config.data.indices = {0,1,2};
    Mesh mesh(config);
    RenderCommand command; command.mesh = &mesh; command.material = &material; command.castsShadow = false;
    command.worldBounds = command.previousWorldBounds = mesh.GetBounds();
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize IBL scene renderer");
    std::unique_ptr<RhiSceneRenderer> reference;
    if (referenceShaders)
    {
        auto package = *referenceShaders;
        package.virtualShadows = {};
        reference = std::make_unique<RhiSceneRenderer>();
        require(reference->Initialize(device, package), "Cannot initialize reference IBL renderer");
    }
    BasicLighting lighting; lighting.shadowsEnabled = false; lighting.ambientIntensity = lighting.directionalIntensity = 0;
    CameraData camera{glm::mat4(1),glm::mat4(1)};
    const auto frame = [&] {
        require(renderer.Render(32,32,camera,lighting,std::span(&command,1),{},{},{},{},
            PostProcessDebugView::None,true,&scene,std::nullopt,{},true), "IBL scene render failed");
        const auto image = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        require(image.size() == 32*32*4, "HDR readback dimensions differ");
        if (reference)
        {
            require(reference->Render(32,32,camera,lighting,std::span(&command,1),{},{},{},{},
                PostProcessDebugView::None,true,&scene,std::nullopt,{},true), "Reference IBL render failed");
            const auto expected = device.ReadTextureRgbaFloat(reference->GetColorTexture());
            require(expected.size() == image.size(), "Reference IBL dimensions differ");
            for (std::size_t i = 0; i < image.size(); ++i)
                require(std::isfinite(image[i]) && std::abs(image[i] - expected[i]) <= .001f + std::abs(expected[i]) * .0001f,
                        "Optimized ambient lighting differs from the reference image");
        }
        const auto center = (16*32+16)*4;
        return glm::vec3(image[center],image[center+1],image[center+2]);
    };
    const auto red = frame();
    require(red.r > 1.5f && red.g < .01f && red.b < .01f, "Diffuse IBL is absent, miscoloured, or HDR readback clips values");
    require(glm::length(frame() - red) < .01f, "Stable IBL changes across frames");
    auto *texture = restored.GetCaptureTexture();
    require(texture->SetCubemapPixels(faces({0,0,2})), "Cannot update HDR faces");
    const auto blue = frame();
    require(blue.b > 1.5f && blue.r < .01f, "IBL upload ignores content revision");
    std::unique_ptr<Texture> redTexture(Texture::CpuColorCubemap(resolution, faces({2,0,0})));
    // A nested capture fully covering the receiver replaces the enclosing one.
    auto second = volume; second.environmentMapTexture = redTexture.get();
    second.origin = {-1,-1,-1}; second.size = {2,2,2};
    scene.AddIblCaptureVolume(second);
    const auto nested = frame();
    require(nested.r > 1.5f && nested.b < .03f, "A smaller nested IBL capture does not take precedence");
    // Priority outranks size.
    scene.ClearIblCaptureVolumes();
    auto prioritized = volume; prioritized.priority = 1;
    scene.AddIblCaptureVolume(second); scene.AddIblCaptureVolume(prioritized);
    const auto overlap = frame();
    require(overlap.b > 1.5f && overlap.r < .03f, "IBL capture priority does not outrank volume size");
    scene.ClearIblCaptureVolumes();
    volume.origin = {4,4,4}; scene.AddIblCaptureVolume(volume);
    require(glm::length(frame()) < .01f, "IBL leaks beyond volume bounds");
    scene.ClearIblCaptureVolumes();
    volume.origin = {-2,-2,-2}; volume.blendDistance = 4; scene.AddIblCaptureVolume(volume);
    const auto fade = frame();
    require(fade.b > .4f && fade.b < blue.b * .6f, "IBL does not fade at volume edges");
    volume.blendDistance = 0; volume.intensity = .25f;
    scene.ClearIblCaptureVolumes(); scene.AddIblCaptureVolume(volume);
    require(std::abs(frame().b - blue.b * .25f) < .03f, "IBL intensity does not scale radiance");
    // A smooth metal must use the reflected face, rather than diffuse SH or a global sky.
    auto directionalFaces = faces({2,0,0});
    for (std::size_t i = 5 * resolution * resolution * 4; i < directionalFaces.size(); i += 4)
    {
        directionalFaces[i] = 0; directionalFaces[i+2] = 2;
    }
    texture->SetCubemapPixels(directionalFaces);
    volume.intensity = 1;
    scene.ClearIblCaptureVolumes(); scene.AddIblCaptureVolume(volume);
    material.SetMetallic(1); material.SetRoughness(.02f);
    const auto reflection = frame();
    if (!(reflection.b > 1.8f && reflection.r < .01f))
        throw std::runtime_error("Specular IBL samples the wrong cubemap face: " + std::to_string(reflection.r) + "," + std::to_string(reflection.g) + "," + std::to_string(reflection.b));
    command.probeDebug = {2,0};
    lighting.directionalIntensity = 100;
    const auto preview = frame();
    require(preview.b > 1.95f && preview.r < .01f, "Reflection preview adds scene lights or ignores its capture index");
    command.probeDebug = {3,0};
    const auto rejected = frame();
    require(rejected.r > .95f && rejected.g < .04f, "Rejected probe preview is not red or its cached mode is stale");
    command.probeDebug = {0,0};
    lighting.directionalIntensity = 0;
    material.SetRoughness(1);
    const auto roughReflection = frame();
    // GGX convolution deliberately mixes cubemap faces at high roughness.
    require(roughReflection.r > reflection.r + .1f && roughReflection.b < reflection.b,
            "Rough IBL convolution does not broaden the reflected lobe");
    // Baked atlases are prefiltered on the GPU (BakedCapturePrefilter) when the package has the shader, and must match
    // the CPU's BuildIblPrefilterAtlas, which builds them without it.
    if (!shaders.reflectionCapturePrefilter.spirv.empty())
    {
        auto cpuShaders = shaders;
        cpuShaders.reflectionCapturePrefilter = {};
        RhiSceneRenderer cpuRenderer;
        require(cpuRenderer.Initialize(device, cpuShaders), "Cannot initialize the CPU-prefilter IBL renderer");
        for (const float parityRoughness : {.02f, .25f, .5f, .75f, 1.0f})
        {
            material.SetRoughness(parityRoughness);
            const auto gpu = frame();
            require(cpuRenderer.Render(32,32,camera,lighting,std::span(&command,1),{},{},{},{},
                PostProcessDebugView::None,true,&scene,std::nullopt,{},true), "CPU-prefilter IBL render failed");
            const auto image = device.ReadTextureRgbaFloat(cpuRenderer.GetColorTexture());
            const auto center = (16*32+16)*4;
            const glm::vec3 cpu(image[center], image[center+1], image[center+2]);
            if (glm::length(gpu - cpu) > .01f + .01f * glm::length(cpu))
                throw std::runtime_error("GPU and CPU capture prefilters differ at roughness " + std::to_string(parityRoughness) +
                    ": " + std::to_string(gpu.r) + "," + std::to_string(gpu.b) + " vs " + std::to_string(cpu.r) + "," + std::to_string(cpu.b));
        }
        material.SetRoughness(1);
    }
    // White furnace: a white metal inside a uniform environment reflects all of it at every roughness. Single
    // scattering alone reflects under half at roughness 1 (EnvironmentBRDF.slang multipleScatteringResponse).
    texture->SetCubemapPixels(faces({1,1,1}));
    for (const float furnaceRoughness : {.3f, .6f, 1.0f})
    {
        material.SetRoughness(furnaceRoughness);
        const auto furnace = frame();
        if (std::abs(furnace.g - 1.0f) > .06f)
            throw std::runtime_error("White furnace loses or gains energy at roughness " +
                                     std::to_string(furnaceRoughness) + ": " + std::to_string(furnace.g));
    }
    texture->SetCubemapPixels(directionalFaces);
    material.SetRoughness(.02f);
    material.SetAlphaMode(AlphaMode::Blend);
    require(frame().b > .9f, "Transparent surfaces lost local IBL");
    material.SetAlphaMode(AlphaMode::Opaque);
    // Non-power-of-two authored captures must remain aligned through the mip chain.
    std::vector<float> oddPixels(33 * 33 * 24, 0);
    for (std::size_t i = 0; i < oddPixels.size(); i += 4) { oddPixels[i+2] = 2; oddPixels[i+3] = 1; }
    std::unique_ptr<Texture> odd(Texture::CpuColorCubemap(33, oddPixels));
    volume.environmentMapTexture = odd.get();
    scene.ClearIblCaptureVolumes(); scene.AddIblCaptureVolume(volume);
    require(frame().b > 1.0f, "Non-power-of-two IBL upload failed");
    // More captures than the old four bound slots, and more than a frame holds: 40 small captures far from the camera
    // sort ahead of the one that covers the receiver (smaller volumes are more specific). The renderer keeps the 32
    // nearest, so the covering capture lands in a layer past the first four of the capture array, and at 16 texels in
    // a 32-texel slot it is read from its slot's corner.
    std::unique_ptr<Texture> greenTexture(Texture::CpuColorCubemap(16, std::vector<float>(16 * 16 * 24, 0.0f)));
    {
        std::vector<float> green(16 * 16 * 24);
        for (std::size_t i = 0; i < green.size(); i += 4) { green[i+1] = 2; green[i+3] = 1; }
        require(greenTexture->SetCubemapPixels(green), "Cannot fill the small capture");
    }
    scene.ClearIblCaptureVolumes();
    auto far = volume;
    far.environmentMapTexture = texture;
    far.size = {0.5f, 0.5f, 0.5f};
    for (int index = 0; index < 40; ++index)
    {
        far.origin = {50.0f + index, 0.0f, 0.0f};
        scene.AddIblCaptureVolume(far);
    }
    auto covering = volume;
    covering.environmentMapTexture = greenTexture.get();
    covering.origin = {-2,-2,-2}; covering.size = {4,4,4};
    scene.AddIblCaptureVolume(covering);
    require(scene.GetIblCaptureVolumes().size() == 41 && scene.GetIblCaptureVolumes().back().environmentMapTexture == greenTexture.get(),
            "A scene does not hold more than four captures, most specific first");
    const auto many = frame();
    if (!(many.g > 1.5f && many.r < .05f && many.b < .05f))
        throw std::runtime_error("The covering capture behind 40 others is not selected or not read from its layer: " +
                                 std::to_string(many.r) + "," + std::to_string(many.g) + "," + std::to_string(many.b));
    // Reflection previews name captures by scene index: the covering capture (scene index 40) is resident in a later
    // slot, and the farthest small capture (scene index 39) is beyond the 32 nearest, so it previews as rejected.
    command.probeDebug = {2,40};
    const auto residentPreview = frame();
    require(residentPreview.g > 1.5f && residentPreview.r < .05f, "A reflection preview does not map its scene index to its slot");
    command.probeDebug = {2,39};
    const auto evictedPreview = frame();
    require(evictedPreview.r > .95f && evictedPreview.g < .04f, "A capture beyond the resident set does not preview as rejected");
    command.probeDebug = {0,0};
    lighting.localIblEnabled = false;
    require(glm::length(frame()) < .01f, "Capture pass includes local IBL feedback");
    lighting.localIblEnabled = true;
    scene.ClearIblCaptureVolumes();
    material.SetMetallic(0);
    material.SetRoughness(1);
    scene::BakedProbeVolume grid;
    grid.origin = {-2,-2,-2}; grid.size = {4,4,4}; grid.resolution = {2,2,2};
    grid.irradiance.assign(8, glm::vec3(0,3,0));
    grid.positions.resize(8);
    grid.sphericalHarmonics.resize(8);
    grid.visibility.resize(8);
    for (int i = 0; i < 8; ++i) {
        grid.positions[i] = glm::vec4(-1+2*(i%2),-1+2*(i/2%2),-1+2*(i/4),1);
        grid.sphericalHarmonics[i][0] = glm::vec3(0,3,0)/0.282095f;
        grid.visibility[i].fill(10);
    }
    scene.SetBakedProbeVolume(grid);
    const auto green = frame();
    require(green.g > .8f && green.r < .01f && green.b < .01f, "RHI does not sample the diffuse probe grid");
    material.SetMetallic(1);
    require(glm::length(frame()) < .01f, "A pure metal receives diffuse probe irradiance");
    material.SetMetallic(0);
    // The receiver lies inside a long rotated grid, then outside its narrow
    // axis while still inside its world AABB. Lookup must use grid coordinates.
    auto *rotatedComponent=scene.GetAmbientLightVolumes().front();
    auto *rotatedOwner=rotatedComponent->GetOwner();
    rotatedOwner->SetRotation({0,0,45}); rotatedComponent->SetSize({4,.5f,4});
    auto oriented=grid;
    const auto orientedLayout=rotatedComponent->GetGridLayout();
    oriented.origin=orientedLayout.origin; oriented.size=orientedLayout.size; oriented.gridBasis=orientedLayout.gridBasis;
    for (int i=0;i<8;++i) oriented.positions[i]=glm::vec4(oriented.GridToWorld((glm::vec3(i%2,i/2%2,i/4)+.5f)/2.0f),1);
    scene.SetBakedProbeVolume(oriented);
    require(frame().g>.8f,"Rotated diffuse volume does not light its interior");
    rotatedOwner->SetPosition({.9f,-.9f,0});
    const auto shiftedLayout=rotatedComponent->GetGridLayout();
    oriented.origin=shiftedLayout.origin;
    for (auto &position:oriented.positions) position+=glm::vec4(.9f,-.9f,0,0);
    rotatedComponent->SetBakedVolume(oriented);
    require(glm::length(frame())<.01f,"Rotated diffuse volume lights points outside its oriented box");
    rotatedOwner->SetRotation({0,0,0}); rotatedOwner->SetPosition({0,0,0});
    scene.SetBakedProbeVolume(grid);
    command.probeDebug = {1,0};
    const auto diffusePreview = frame();
    require(std::abs(diffusePreview.g - 3.0f/3.14159265f) < .02f, "Diffuse preview does not evaluate the selected probe's stored SH");
    command.probeDebug = {0,0};
    // A planar receiver must stay lit between the coarse octahedral rays.
    // The old minimum-of-four depths carved repeating dark lobes into this plane.
    const auto constantGrid = grid;
    grid.visibilityNormals.resize(8);
    for (auto &position : grid.positions) position.w = 0;
    grid.positions[7] = glm::vec4(0,0,1,1);
    const auto planeDepths = [&](float planeZ) {
        for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) {
            const glm::vec2 oct = (glm::vec2(x,y) + .5f) / 4.0f - 1.0f;
            glm::vec3 direction(oct, 1 - std::abs(oct.x) - std::abs(oct.y));
            if (direction.z < 0) {
                direction.x = (1 - std::abs(oct.y)) * (oct.x >= 0 ? 1 : -1);
                direction.y = (1 - std::abs(oct.x)) * (oct.y >= 0 ? 1 : -1);
            }
            direction = glm::normalize(direction);
            grid.visibility[7][x+y*8] = direction.z < 0 ? (planeZ-1)/direction.z : 100;
            grid.visibilityNormals[7][x+y*8] = direction.z < 0 ? glm::vec3(0,0,1) : glm::vec3(0);
        }
        scene.SetBakedProbeVolume(grid);
    };
    // From here the probes light the quad's +z side. Clip space stays world space, but the camera moves to that side: the quad
    // is two-sided, and from z = 0 it shows, and shades, its back, which faces away from the probe.
    camera = CameraData{glm::translate(glm::mat4(1), glm::vec3(0, 0, -2)), glm::translate(glm::mat4(1), glm::vec3(0, 0, 2))};
    for (const auto offset : {glm::vec2(0), glm::vec2(.7f,-.7f), glm::vec2(-.7f,.7f)}) {
        grid.positions[7] = glm::vec4(offset,1,1);
        planeDepths(.5f);
        frame();
        const auto planeImage = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        for (int y = 1; y < 31; ++y) for (int x = 1; x < 31; ++x)
            if (std::abs(planeImage[(y*32+x)*4+1] - green.g) >= .02f)
                throw std::runtime_error("Coarse probe visibility imprints a pattern on an unobstructed plane: " +
                    std::to_string(x) + "," + std::to_string(y) + " offset " + std::to_string(offset.x) + "," +
                    std::to_string(offset.y) + " green " + std::to_string(planeImage[(y*32+x)*4+1]) +
                    " expected " + std::to_string(green.g));
    }
    grid.positions[7] = glm::vec4(0,0,1,1);
    planeDepths(.8f);
    require(glm::length(frame()) < .01f, "Reconstructed probe visibility leaks through a planar wall");
    // A centimetre-wide slot must not be crossed by a bias derived from a 2m cell.
    grid.positions[7] = glm::vec4(0,0,.505f,1);
    for (int y=0;y<8;++y) for (int x=0;x<8;++x) {
        const glm::vec2 oct=(glm::vec2(x,y)+.5f)/4.0f-1.0f;
        glm::vec3 direction(oct,1-std::abs(oct.x)-std::abs(oct.y));
        if (direction.z<0) {
            direction.x=(1-std::abs(oct.y))*(oct.x>=0 ? 1 : -1);
            direction.y=(1-std::abs(oct.x))*(oct.y>=0 ? 1 : -1);
        }
        direction=glm::normalize(direction);
        grid.visibility[7][x+y*8]=std::abs(direction.z)>1e-6f ? .005f/std::abs(direction.z) : 100;
        grid.visibilityNormals[7][x+y*8]=std::abs(direction.z)>1e-6f ? glm::vec3(0,0,direction.z<0 ? 1 : -1) : glm::vec3(0);
    }
    scene.SetBakedProbeVolume(grid);
    require(frame().g>.8f,"Ambient probe bias or extended hit planes black out a narrow slot");
    // Samples on the other side of a thin receiver wall used to contribute
    // their minimum normal weight even though they cannot light its front.
    grid=constantGrid;
    for (auto &position:grid.positions) position.z=.49f;
    scene.SetBakedProbeVolume(grid);
    require(glm::length(frame())<.01f,"Ambient probes behind a receiver illuminate through its back face");
    grid = constantGrid;
    // Revision updates must replace already resident SH/visibility, not reuse stale data.
    for (auto &depth : grid.visibility) depth.fill(.01f);
    scene.SetBakedProbeVolume(grid);
    require(glm::length(frame()) < .01f, "Diffuse probes leak through their visibility walls");
    for (auto &depth : grid.visibility) depth.fill(10);
    for (auto &position : grid.positions) position.w = 0;
    scene.SetBakedProbeVolume(grid);
    require(glm::length(frame()) < .01f, "Invalid solid-cell probes contribute light");
    require(scene::SceneBaker::GenerateReflectionProbeLayout(grid).empty(), "Automatic reflections use solid cells");
    for (auto &position : grid.positions) position.w = 1;
    for (auto &sh : grid.sphericalHarmonics) {
        sh[0] = glm::vec3(0,1,0)/0.282095f;
        sh[2] = glm::vec3(0,1,0)/0.488603f;
    }
    scene.SetBakedProbeVolume(grid);
    require(frame().g < green.g*.85f && frame().g > green.g*.5f, "Probe SH ignores the surface normal");
    const auto layout = scene::SceneBaker::GenerateReflectionProbeLayout(grid,100);
    // At most one capture per valid probe (8 here), and never more than asked for or than a scene holds.
    require(!layout.empty() && layout.size() <= std::min<std::size_t>(8, scene::kMaxIblCaptureVolumes),
            "Automatic reflection placement exceeds its probes or the scene's capture budget");
    require(scene::SceneBaker::GenerateReflectionProbeLayout(grid,2).size() <= 2, "Automatic reflection placement exceeds the count asked for");
    for (const auto &capture : layout)
        require(glm::all(glm::greaterThan(capture.size,glm::vec3(0))) &&
            glm::all(glm::greaterThanEqual(capture.position-capture.size*.5f,grid.origin)) &&
            glm::all(glm::lessThanEqual(capture.position+capture.size*.5f,grid.origin+grid.size)), "Generated reflection leaves the grid bounds");
    std::string serialized, error;
    grid.visibilityNormals.resize(8);
    grid.visibilityNormals[0][63] = glm::vec3(0,0,1);
    scene.SetBakedProbeVolume(grid);
    require(scene::SceneSerializer::SaveToString(scene, serialized, &error), "Cannot serialize directional probes");
    auto loaded = scene::SceneSerializer::LoadFromString(serialized,&error);
    require(loaded && loaded->GetBakedProbeVolume().HasDirectionalData() &&
        glm::length(loaded->GetBakedProbeVolume().sphericalHarmonics[0][2]-grid.sphericalHarmonics[0][2]) < .001f &&
        loaded->GetBakedProbeVolume().visibility[0][63] == 10 &&
        loaded->GetBakedProbeVolume().visibilityNormals.size() == 8 &&
        loaded->GetBakedProbeVolume().visibilityNormals[0][63] == glm::vec3(0,0,1), "Directional probe persistence loses SH or visibility");
    require(loaded->GetAmbientLightVolumes().size()==1 && serialized.find("PROBE_DIRECTIONAL\t")==std::string::npos,
        "Baked lighting is not owned exclusively by an entity component");
    scene::Scene emptyScene;
    std::string legacy;
    require(scene::SceneSerializer::SaveToString(emptyScene,legacy,&error),"Cannot prepare legacy scene");
    legacy+="\nPROBE\t-1,-1,-1\t2,2,2\t1,1,1\nPROBE_SAMPLE\t0,3,0\n";
    auto migrated=scene::SceneSerializer::LoadFromString(legacy,&error);
    require(migrated && migrated->GetAmbientLightVolumes().size()==1 && migrated->HasBakedProbeVolume(),
        "Legacy scene-level lighting was not migrated to an ambient component");
    auto *componentVolume=scene.GetAmbientLightVolumes().front();
    const auto revision=scene.GetBakedProbeRevision();
    componentVolume->SetEnabled(false);
    require(!scene.HasBakedProbeVolume() && glm::length(frame())<.01f && scene.GetBakedProbeRevision()!=revision,
        "Disabling the ambient component leaves its baked lighting resident");
    componentVolume->SetEnabled(true);
    componentVolume->GetOwner()->SetPosition({10,0,0});
    require(!scene.HasBakedProbeVolume() && glm::length(frame())<.01f,"Moving a baked volume silently reuses stale geometry lighting");
    componentVolume->GetOwner()->SetPosition(grid.origin+grid.size*.5f);
    // A detailed volume wins in overlapping space and removal restores the coarse volume.
    auto detailEntity=std::make_unique<scene::Entity>();
    auto *detail=detailEntity->CreateComponent<scene::AmbientLightVolumeComponent>();
    auto detailGrid=constantGrid; detailGrid.origin={-1,-1,-1}; detailGrid.size={2,2,2};
    for (int i=0;i<8;++i) {
        detailGrid.positions[i]=glm::vec4(-.5f+(i%2),-.5f+(i/2%2),-.5f+(i/4),1);
        detailGrid.sphericalHarmonics[i][0]=glm::vec3(3,0,0)/.282095f;
    }
    detail->SetSize(detailGrid.size); detail->SetBakedVolume(detailGrid); detail->SetBlendDistance(0);
    auto *detailOwner=scene.AddEntity(std::move(detailEntity));
    const auto detailLight=frame();
    require(detailLight.r>.8f && detailLight.g<.01f,"Overlapping ambient volumes ignore the smaller component");
    componentVolume->SetPriority(1);
    const auto coarseLight=frame();
    require(coarseLight.g>.3f && coarseLight.r<.01f,"Ambient volume priority does not outrank volume size");
    componentVolume->SetPriority(0);
    // The receiver is 0.5m inside the detail volume's nearest face: a 1m blend gives each volume half.
    detail->SetBlendDistance(1);
    const auto blended=frame();
    if (!(std::abs(blended.r-detailLight.r*.5f)<.03f && std::abs(blended.g-coarseLight.g*.5f)<.03f))
        throw std::runtime_error("Nested ambient volumes do not fade over their blend distance: " +
            std::to_string(blended.r) + "," + std::to_string(blended.g));
    detail->SetBlendDistance(0);
    // The smaller volume is packed first, so its probes start the atlas.
    command.probeDebug={1,0};
    const auto detailPreview=frame();
    require(std::abs(detailPreview.r-3.0f/3.14159265f)<.02f && detailPreview.g<.01f,
        "Debug spheres use the wrong volume's atlas indices");
    command.probeDebug={0,0};
    require(scene::SceneSerializer::SaveToString(scene,serialized,&error),"Cannot save multiple ambient components");
    loaded=scene::SceneSerializer::LoadFromString(serialized,&error);
    require(loaded && loaded->GetBakedProbeVolumes().size()==2,"Multiple ambient component bakes do not survive loading");
    scene.RemoveEntity(detailOwner);
    require(frame().g>.1f && frame().r<.01f,"Removing an ambient component leaves stale atlas indices");
    lighting.localIblEnabled = false;
    require(glm::length(frame()) < .01f, "Capture pass includes diffuse grid feedback");
    lighting.localIblEnabled = true;
    scene.ClearBakedProbeVolume();
    require(glm::length(frame()) < .01f, "Cleared grid remains resident in RHI lighting");
    renderer.Shutdown();
}

// Baked environment lighting (docs/BAKED_ENVIRONMENT_LIGHTING.md) through both the forward path and the deferred probe
// resolve: a live-sky volume follows the current sky, its sky visibility occludes sky reflections, and captures
// relight from the volume's irradiance.
inline void CheckBakedEnvironmentRendering(PlutoGE::render::rhi::IRenderDevice &device,
                                           PlutoGE::render::BasicRendererShaderPackage shaders,
                                           const std::function<float(PlutoGE::render::rhi::TextureHandle)> &centerAlpha8)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); };
    Material material({.castsShadow=false, .twoSided=true});
    material.SetMetallic(0); material.SetRoughness(1);
    MeshConfig config;
    config.data.vertices = {{{-1,-1,.5f},{0,0,1},{0,0},{1,0,0,1}},
        {{3,-1,.5f},{0,0,1},{0,0},{1,0,0,1}}, {{-1,3,.5f},{0,0,1},{0,0},{1,0,0,1}}};
    config.data.indices = {0,1,2};
    Mesh mesh(config);
    RenderCommand command; command.mesh = &mesh; command.material = &material; command.castsShadow = false;
    command.worldBounds = command.previousWorldBounds = mesh.GetBounds();
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize baked environment renderer");
    BasicLighting lighting; lighting.shadowsEnabled = false; lighting.directionalIntensity = 0;
    CameraData camera{glm::mat4(1),glm::mat4(1)};
    std::vector<BasicPostProcessEffect> atmosphere;
    scene::Scene scene;
    const auto frame = [&] {
        require(renderer.Render(32,32,camera,lighting,std::span(&command,1),{},{},atmosphere,{},
            PostProcessDebugView::None,true,&scene,std::nullopt,{},true), "Baked environment render failed");
        const auto image = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        require(image.size() == 32*32*4, "Baked environment readback dimensions differ");
        const auto center = (16*32+16)*4;
        return glm::vec3(image[center],image[center+1],image[center+2]);
    };
    // Unlit SH: every probe's light is the live sky through its visibility.
    scene::BakedProbeVolume grid;
    grid.origin = {-2,-2,-2}; grid.size = {4,4,4}; grid.resolution = {2,2,2};
    grid.irradiance.assign(8, glm::vec3(0));
    grid.positions.resize(8); grid.sphericalHarmonics.resize(8); grid.visibility.resize(8);
    for (int i = 0; i < 8; ++i) {
        grid.positions[i] = glm::vec4(-1+2*(i%2),-1+2*(i/2%2),-1+2*(i/4),1);
        grid.visibility[i].fill(10);
    }
    grid.skyVisibility.assign(8, glm::vec4(0,0,0,1));
    grid.skyIrradianceScale = 3.14159265f;
    const auto setGrid = [&](const scene::BakedProbeVolume &volume, float reflectionOcclusion) {
        scene.SetBakedProbeVolume(volume);
        scene.GetAmbientLightVolumes().front()->SetReflectionOcclusion(reflectionOcclusion);
    };
    // Without a physical sky the live sky is the flat ambient radiance.
    const auto paths = {BasicPostProcessInput::None, BasicPostProcessInput::Indirect | BasicPostProcessInput::Albedo};
    std::vector<glm::vec3> pathResults;
    for (const auto inputs : paths)
    {
        const std::string path = inputs == BasicPostProcessInput::None ? " (forward)" : " (deferred)";
        lighting.requiredGeometryInputs = inputs;
        material.SetMetallic(0); material.SetRoughness(1);
        atmosphere.clear();
        scene.ClearIblCaptureVolumes();
        lighting.ambientIntensity = 1;
        setGrid(grid, 1);
        const auto open = frame();
        require(open.g > .5f, "A live-sky volume does not receive the current sky" + path);
        if (inputs != BasicPostProcessInput::None)
        {
            // Normal alpha 0 marks the pixel the geometry pass deferred to the probe resolve.
            require(centerAlpha8(renderer.GetNormalTexture()) < .5f, "The deferred probe resolve did not run");
        }
        lighting.ambientIntensity = 2;
        const auto brighter = frame();
        require(std::abs(brighter.g - open.g*2) < .03f*open.g, "A live-sky volume does not follow the sky's brightness" + path);
        lighting.ambientIntensity = 1;
        auto enclosed = grid; enclosed.skyVisibility.assign(8, glm::vec4(0));
        setGrid(enclosed, 1);
        require(glm::length(frame()) < .01f, "Probes that see no sky receive live sky light" + path);
        auto baked = grid; baked.skyIrradianceScale = 0;
        setGrid(baked, 1);
        require(glm::length(frame()) < .01f, "A baked-sky volume adds the live sky" + path);
        pathResults.push_back(open);

        // Sky reflections: a smooth metal mirrors the physical sky only where the probes see it.
        PhysicalSkySettings sky;
        const auto celestial = ResolveCelestialState(sky, glm::normalize(glm::vec3(.3f,.8f,-.2f)));
        BasicPostProcessEffect skyEffect{BasicPostProcessEffectType::PhysicalSky};
        skyEffect.exposure = sky.exposure;
        skyEffect.parameters = PackPhysicalSkyParameters(sky, celestial);
        skyEffect.worldToLocal = glm::mat4(celestial.worldToCelestial);
        atmosphere = {skyEffect};
        lighting.skyIrradiance = ProjectPhysicalSkyIrradiance(sky, celestial);
        material.SetMetallic(1); material.SetRoughness(.05f);
        setGrid(baked, 1);
        const auto skyReflection = frame();
        require(skyReflection.b > .01f, "The sky reflection test sees no sky" + path);
        setGrid(enclosed, 1);
        const auto occluded = frame();
        require(glm::length(occluded) < .05f*glm::length(skyReflection), "Sky reflections leak into a volume that sees no sky" + path);
        setGrid(enclosed, 0);
        require(glm::length(frame() - skyReflection) < .02f*glm::length(skyReflection),
                "Reflection occlusion strength 0 still occludes" + path);
        setGrid(enclosed, .5f);
        require(std::abs(glm::length(frame()) - .5f*glm::length(skyReflection)) < .05f*glm::length(skyReflection),
                "Half reflection occlusion does not halve the sky reflection" + path);
        atmosphere.clear();
        lighting.skyIrradiance.reset();

        // Capture relighting: a capture of uniform radiance 2 has irradiance 2pi; a volume with half that
        // halves its reflection, unless the capture opts out.
        std::vector<float> faces(32*32*24);
        for (std::size_t i = 0; i < faces.size(); i += 4) { faces[i] = faces[i+1] = faces[i+2] = 2; faces[i+3] = 1; }
        std::unique_ptr<Texture> captureTexture(Texture::CpuColorCubemap(32, faces));
        scene::IblCaptureVolume capture;
        capture.origin = {-2,-2,-2}; capture.size = {4,4,4}; capture.blendDistance = 0;
        capture.environmentMapTexture = captureTexture.get();
        capture.relightFromAmbient = false;
        auto halfLit = baked;
        for (auto &sh : halfLit.sphericalHarmonics) sh[0] = glm::vec3(3.14159265f/.282095f);
        setGrid(halfLit, 1);
        scene.AddIblCaptureVolume(capture);
        const auto unrelit = frame();
        require(unrelit.g > 1.f, "The capture relighting test sees no capture" + path);
        scene.ClearIblCaptureVolumes();
        capture.relightFromAmbient = true;
        scene.AddIblCaptureVolume(capture);
        const auto relit = frame();
        require(std::abs(relit.g - unrelit.g*.5f) < .05f*unrelit.g,
                "A capture does not relight from the ambient volume: " + std::to_string(relit.g) + " of " +
                std::to_string(unrelit.g) + path);
        scene.ClearIblCaptureVolumes();
    }
    require(glm::length(pathResults[0] - pathResults[1]) < .02f*glm::length(pathResults[0]),
            "The deferred probe resolve and the forward path disagree on live sky light");
    lighting.requiredGeometryInputs = BasicPostProcessInput::None;
    scene.ClearBakedProbeVolume();
    renderer.Shutdown();
}

// Realtime reflection captures (RealtimeReflectionCaptures.h): a smooth metal pane reflects an emitter the camera does
// not see, through a capture re-rendered every frame. The capture sits behind the pane, so it sees the emitter only
// with the pane's entity excluded; it follows the emitter's colour on the next frame; and it leaves diffuse light alone
// (reflections only).
inline void CheckRealtimeReflectionCaptures(PlutoGE::render::rhi::IRenderDevice &device,
                                           PlutoGE::render::BasicRendererShaderPackage shaders)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); };
    Material paneMaterial({.castsShadow = false, .twoSided = true});
    paneMaterial.SetMetallic(1); paneMaterial.SetRoughness(0.05f);
    MeshConfig paneConfig;
    paneConfig.data.vertices = {{{-1,-1,.5f},{0,0,1},{0,0},{1,0,0,1}},
        {{3,-1,.5f},{0,0,1},{0,0},{1,0,0,1}}, {{-1,3,.5f},{0,0,1},{0,0},{1,0,0,1}}};
    paneConfig.data.indices = {0,1,2};
    Mesh pane(paneConfig);
    // Behind the camera's clip volume, facing the pane.
    Material emitterMaterial({.castsShadow = false, .twoSided = true});
    emitterMaterial.SetColor({0, 0, 0, 1});
    emitterMaterial.SetEmission({0, 2, 0});
    MeshConfig emitterConfig;
    emitterConfig.data.vertices = {{{-20,-20,-5},{0,0,1},{0,0},{1,0,0,1}},
        {{40,-20,-5},{0,0,1},{0,0},{1,0,0,1}}, {{-20,40,-5},{0,0,1},{0,0},{1,0,0,1}}};
    emitterConfig.data.indices = {0,1,2};
    Mesh emitter(emitterConfig);
    constexpr std::uint32_t PaneEntity = 7, EmitterEntity = 8;
    std::array<RenderCommand, 2> commands{};
    commands[0].mesh = &pane; commands[0].material = &paneMaterial; commands[0].ownerEntity = PaneEntity;
    commands[1].mesh = &emitter; commands[1].material = &emitterMaterial; commands[1].ownerEntity = EmitterEntity;
    for (auto &command : commands)
    {
        command.castsShadow = false;
        command.worldBounds = command.previousWorldBounds = command.mesh->GetBounds();
    }
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize the realtime capture renderer");
    BasicLighting lighting; lighting.shadowsEnabled = false; lighting.directionalIntensity = 0; lighting.ambientIntensity = 0;
    CameraData camera{glm::mat4(1), glm::mat4(1)};
    scene::Scene scene;
    scene::IblCaptureVolume capture;
    capture.origin = {-2, -2, -1}; capture.size = {4, 4, 4}; capture.blendDistance = 0;
    capture.relightFromAmbient = false;
    capture.infiniteProjection = true;
    capture.realtime = scene::IblCaptureVolume::Realtime{.source = &capture, .center = {0, 0, 1}, .resolution = 32,
                                                         .farPlane = 20, .facesPerFrame = 6,
                                                         .excludedEntities = {PaneEntity}};
    const auto frame = [&] {
        require(renderer.Render(32, 32, camera, lighting, std::span(commands), std::span(commands), {}, {}, {},
            PostProcessDebugView::None, true, &scene, std::nullopt, {}, true), "Realtime capture render failed");
        const auto image = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        require(image.size() == 32*32*4, "Realtime capture readback dimensions differ");
        const auto center = (16*32+16)*4;
        return glm::vec3(image[center], image[center+1], image[center+2]);
    };
    const auto withCapture = [&](const scene::IblCaptureVolume &volume) {
        scene.ClearIblCaptureVolumes();
        scene.AddIblCaptureVolume(volume);
        return frame();
    };

    scene.ClearIblCaptureVolumes();
    const auto plain = frame();
    const auto reflected = withCapture(capture);
    std::cout << "Realtime capture: pane " << plain.g << " -> " << reflected.g << "\n";
    require(reflected.g > plain.g + 0.5f && reflected.g > 4.0f * reflected.r,
            "A smooth pane did not reflect the off-screen emitter through a realtime capture");

    auto unexcluded = capture;
    unexcluded.realtime->excludedEntities.clear();
    const auto blocked = withCapture(unexcluded);
    require(blocked.g < 0.5f * reflected.g, "A realtime capture did not leave its excluded entity out");

    emitterMaterial.SetEmission({2, 0, 0});
    const auto recoloured = withCapture(capture);
    require(recoloured.r > 4.0f * recoloured.g && recoloured.r > 0.5f * reflected.g,
            "A realtime capture did not follow the scene's change on the next frame");
    emitterMaterial.SetEmission({0, 2, 0});

    // Reflections only: a rough dielectric's diffuse ambient is unchanged under the capture.
    paneMaterial.SetMetallic(0); paneMaterial.SetRoughness(1); paneMaterial.SetColor({1, 1, 1, 1});
    lighting.ambientIntensity = 1;
    scene.ClearIblCaptureVolumes();
    const auto diffuse = frame();
    const auto diffuseCaptured = withCapture(capture);
    require(diffuse.g > 0.1f && std::abs(diffuseCaptured.r - diffuse.r) < 0.1f * diffuse.r,
            "A realtime capture replaced diffuse light: " + std::to_string(diffuse.r) + " -> " +
            std::to_string(diffuseCaptured.r));
    scene.ClearIblCaptureVolumes();
    renderer.Shutdown();
    std::cout << "Realtime reflection captures: off-screen reflection, exclusion, live update and diffuse passed\n";
}
