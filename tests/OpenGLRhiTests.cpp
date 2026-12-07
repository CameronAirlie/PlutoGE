#include <glad/glad.h>
#include "SsaoRenderingChecks.h"
#include "ContactShadowRenderingChecks.h"
#include "AreaLightRenderingChecks.h"
#include "MaterialOcclusionRenderingChecks.h"
#include "SurfaceWetnessChecks.h"
#include "TwoSidedShadingChecks.h"
#include "FoliageTransmissionChecks.h"
#include "SurfaceLayerRenderingChecks.h"
#include "RectLightRenderingChecks.h"
#include "RayTracingChecks.h"
#include "IblRenderingChecks.h"
#include "FogRenderingChecks.h"
#include "FogAmbientVolumeChecks.h"
#include "FogMediaChecks.h"
#include "DistantShadowChecks.h"
#include "CloudShadowChecks.h"
#include "CloudTemporalChecks.h"
#include "InstanceLodChecks.h"
#include "FoliageWindRenderingChecks.h"
#include "DetailGrassRenderingChecks.h"
#include "ImpostorChecks.h"
#include "GpuInstanceCullingChecks.h"
#include "GpuInstanceBatchingChecks.h"
#include "CloudTransformChecks.h"
#include "OcclusionRenderingChecks.h"
#include "GeometryDiagnosticChecks.h"
#include "LightmapDebugViewChecks.h"
#include "SkyQuadratureChecks.h"
#include "NightSkyChecks.h"
#include "ShaderGraphRenderingChecks.h"
#include "SourceTextureRefreshRenderingChecks.h"
#include "OutlineRenderingChecks.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "RenderOptimizationChecks.h"
#include "MeshReplacementRenderingChecks.h"
#include "OpaqueBatchingChecks.h"
#include "TemporalMotionRenderingChecks.h"
#include "CameraStackRenderingChecks.h"
#include "SceneOutlineRenderingChecks.h"
#include "SkinningRenderingChecks.h"
#include "GpuSkinningChecks.h"
#include "GlassRenderingChecks.h"
#include "TransparencyDepthRenderingChecks.h"
#include "EmissionTextureRenderingChecks.h"
#include "TerrainLayerRenderingChecks.h"
#include "ParticlePointRenderingChecks.h"
#include "ParticleScatteringRenderingChecks.h"
#include "DecalRenderingChecks.h"
#include "SeeThroughRenderingChecks.h"
#include "PlutoGE/platform/Window.h"
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/rhi/Resource.h"
#include "PlutoGE/render/rhi/opengl/OpenGLDevice.h"
#include "ShadowFilteringChecks.h"
#include "OpaqueShadowBatchingChecks.h"
#include "LightClusterChecks.h"
#include "SsrRenderingChecks.h"
#include "TextureMipRenderingChecks.h"
#include "CompressedTextureRenderingChecks.h"
#include "RenderScaleChecks.h"
#include "VsmOnlyRenderingChecks.h"
#include "DisabledEffectRenderingChecks.h"
#include "VsmMembershipChecks.h"
#include "VirtualShadowStaticLayerChecks.h"
#include "VctWorldCacheRenderingChecks.h"
#include "GlobalIlluminationRenderingChecks.h"
#include "LightOcclusionRenderingChecks.h"
#include "VctPublicationChecks.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <string_view>

#include <glm/gtc/matrix_transform.hpp>
#include <span>

namespace
{
    template <typename T, std::size_t Size>
    std::span<const std::byte> Bytes(const std::array<T, Size> &values)
    {
        return std::as_bytes(std::span(values));
    }

    std::string ReadText(const char *name)
    {
        auto path=std::filesystem::path(PLUTO_RHI_TEST_SHADER_DIR)/name;
        if (const char *reference=std::getenv("PLUTO_TEST_SHADER_REFERENCE"); reference && std::filesystem::exists(std::filesystem::path(reference)/name))
            path=std::filesystem::path(reference)/name;
        std::ifstream input(path, std::ios::binary);
        std::ostringstream contents;
        contents << input.rdbuf();
        return contents.str();
    }
}

int main(int argc, char **argv) try
{
    using namespace PlutoGE;
    using namespace render::rhi;

    platform::Window window;
    if (!window.Create({.title = "PlutoGE OpenGL RHI Test", .width = 64, .height = 64, .resizable = false, .visible = false}))
        return 1;
    if (!window.EnsureOpenGLContextCurrent(true))
        return 2;

    {
        opengl::OpenGLDevice device;
        if (device.GetApi() != GraphicsApi::OpenGL)
            return 3;
        if (argc > 1 && std::string_view(argv[1]) == "--prepared-normal-mips")
        {
            std::vector<std::byte> packed(16, std::byte{0});
            packed.resize(20, std::byte{128});
            TextureDescriptor descriptor{2, 2, Format::R8G8B8A8Unorm,
                TextureUsage::Sampled, "Prepared mip upload", false, 1, false, 0, true, true};
            Texture texture(device, device.CreateTexture(descriptor, packed));
            std::array<std::byte, 4> mip{};
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture.Get())));
            glGetTexImage(GL_TEXTURE_2D, 1, GL_RGBA, GL_UNSIGNED_BYTE, mip.data());
            for (auto value : mip)
                if (value != std::byte{128}) return 4;
            packed.pop_back();
            try { Texture invalid(device, device.CreateTexture(descriptor, packed)); }
            catch (const std::invalid_argument &) { return 0; }
            return 5;
        }

        constexpr std::array<float, 18> vertices = {
             0.0f,  0.8f, 0.5f, 1.0f, 0.1f, 0.1f,
            -0.8f, -0.8f, 0.5f, 0.1f, 1.0f, 0.1f,
             0.8f, -0.8f, 0.5f, 0.1f, 0.1f, 1.0f,
        };
        constexpr std::array<std::uint32_t, 3> indices = {0, 1, 2};

        Buffer vertexBuffer(device, device.CreateBuffer({.size = sizeof(vertices), .usage = BufferUsage::Vertex, .debugName = "Test triangle vertices"}, Bytes(vertices)));
        Buffer indexBuffer(device, device.CreateBuffer({.size = sizeof(indices), .usage = BufferUsage::Index, .debugName = "Test triangle indices"}, Bytes(indices)));
        Texture color(device, device.CreateTexture({.width = 64, .height = 64, .format = Format::R8G8B8A8Unorm, .usage = TextureUsage::ColorAttachment, .debugName = "Test color"}));
        Texture auxiliaryColor(device, device.CreateTexture({.width = 64, .height = 64, .format = Format::R8G8B8A8Unorm, .usage = TextureUsage::ColorAttachment, .debugName = "Test auxiliary color"}));
        Texture depth(device, device.CreateTexture({.width = 64, .height = 64, .format = Format::D32Float, .usage = TextureUsage::DepthStencilAttachment, .debugName = "Test depth"}));

        GraphicsPipelineDescriptor pipelineDescriptor;
        pipelineDescriptor.vertexShader.glsl = R"(#version 430 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 color;
out vec3 vertexColor;
void main() { gl_Position = vec4(position, 1.0); vertexColor = color; })";
        pipelineDescriptor.fragmentShader.glsl = R"(#version 430 core
in vec3 vertexColor;
layout(location=0) out vec4 outputColor;
layout(location=1) out vec4 auxiliaryColor;
void main() { outputColor = vec4(vertexColor, 1.0); auxiliaryColor = vec4(1.0 - vertexColor, 1.0); })";
        pipelineDescriptor.colorFormats = {Format::R8G8B8A8Unorm, Format::R8G8B8A8Unorm};
        pipelineDescriptor.vertexLayout = {
            .stride = 6 * sizeof(float),
            .attributes = {{0, Format::R32G32B32Float, 0}, {1, Format::R32G32B32Float, 3 * sizeof(float)}},
        };
        pipelineDescriptor.debugName = "RHI test pipeline";
        GraphicsPipeline pipeline(device, device.CreateGraphicsPipeline(pipelineDescriptor));

        auto &commands = device.GetImmediateContext();
        RenderingInfo renderingInfo;
        renderingInfo.colorAttachments = {color.Get(), auxiliaryColor.Get()};
        renderingInfo.depthAttachment = depth.Get();
        renderingInfo.width = 64;
        renderingInfo.height = 64;
        renderingInfo.clearColorValue[3] = 1.0f;
        commands.BeginRendering(renderingInfo);
        commands.BindPipeline(pipeline.Get());
        commands.BindVertexBuffer(vertexBuffer.Get());
        commands.BindIndexBuffer(indexBuffer.Get());
        commands.DrawIndexed(3);
        commands.EndRendering();

        std::array<unsigned char, 4> centerPixel{};
        glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, centerPixel.data());
        if (const GLenum error = glGetError(); error != GL_NO_ERROR)
        {
            std::cerr << "OpenGL error after RHI draw: " << error << '\n';
            return 4;
        }
        if (centerPixel[0] <= 10 && centerPixel[1] <= 10 && centerPixel[2] <= 10)
        {
            std::cerr << "RHI draw produced a blank center pixel\n";
            return 5;
        }
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        centerPixel.fill(0);
        glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, centerPixel.data());
        if (glGetError() != GL_NO_ERROR || (centerPixel[0] <= 10 && centerPixel[1] <= 10 && centerPixel[2] <= 10))
        {
            std::cerr << "OpenGL RHI second color attachment was not written\n";
            return 11;
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        render::BasicRenderer basicRenderer;
        render::BasicRendererShaderPackage shaders;
        shaders.skyQuadrature = { { .glsl = ReadText("SkyQuadrature.vertex.glsl") }, { .glsl = ReadText("SkyQuadrature.fragment.glsl") } };
        shaders.cloudShadow = { { .glsl = ReadText("CloudShadow.vertex.glsl") }, { .glsl = ReadText("CloudShadow.fragment.glsl") } };
        shaders.cloudTemporal = { { .glsl = ReadText("CloudTemporal.vertex.glsl") }, { .glsl = ReadText("CloudTemporal.fragment.glsl") } };
        shaders.ssrStages[0] = {{.glsl = ReadText("SSRTrace.vertex.glsl")}, {.glsl = ReadText("SSRTrace.fragment.glsl")}};
        shaders.ssrStages[1] = {{.glsl = ReadText("SSRResolve.vertex.glsl")}, {.glsl = ReadText("SSRResolve.fragment.glsl")}};
        shaders.ssrStages[2] = {{.glsl = ReadText("SSRFilter.vertex.glsl")}, {.glsl = ReadText("SSRFilter.fragment.glsl")}};
        shaders.ssrStages[3] = {{.glsl = ReadText("SSRTraceReduced.vertex.glsl")}, {.glsl = ReadText("SSRTraceReduced.fragment.glsl")}};
        shaders.ssrStages[4] = {{.glsl = ReadText("SSRFilterVertical.vertex.glsl")}, {.glsl = ReadText("SSRFilterVertical.fragment.glsl")}};
        shaders.ssrTrace.glsl = ReadText("SSRStochasticTrace.compute.glsl");
        shaders.ssrReuse = {{.glsl = ReadText("SSRReuse.vertex.glsl")}, {.glsl = ReadText("SSRReuse.fragment.glsl")}};
        shaders.ssrTemporal = {{.glsl = ReadText("SSRTemporal.vertex.glsl")}, {.glsl = ReadText("SSRTemporal.fragment.glsl")}};
        shaders.ssrComposite = {{.glsl = ReadText("SSRComposite.vertex.glsl")}, {.glsl = ReadText("SSRComposite.fragment.glsl")}};
        LoadRenderOptimizationShaders(shaders);
        shaders.particles.vertexShader.glsl = ReadText("Particles.vertex.glsl");
        shaders.particleInstancedVertex.glsl = ReadText("ParticlesInstanced.vertex.glsl");
        shaders.decals = { { .glsl = ReadText("Decals.vertex.glsl") }, { .glsl = ReadText("Decals.fragment.glsl") } };
        shaders.decalSnapshot = { { .glsl = ReadText("DecalSnapshot.vertex.glsl") }, { .glsl = ReadText("DecalSnapshot.fragment.glsl") } };
        shaders.particles.fragmentShader.glsl = ReadText("Particles.fragment.glsl");
        shaders.vertex.glsl = ReadText("BasicLit.vertex.glsl");
        shaders.instancedVertex.glsl = ReadText("BasicLitInstanced.vertex.glsl");
        shaders.fragment.glsl = ReadText("BasicLit.fragment.glsl");
        shaders.transparentFragment.glsl = ReadText("Glass.fragment.glsl");
        shaders.particleBoundaryFragment.glsl = ReadText("ParticleBoundary.fragment.glsl");
        shaders.glassSceneCopy.vertex.glsl = ReadText("GlassSceneCopy.vertex.glsl");
        shaders.glassSceneCopy.fragment.glsl = ReadText("GlassSceneCopy.fragment.glsl");
        shaders.glassColorCopy.vertex.glsl = ReadText("GlassColorCopy.vertex.glsl");
        shaders.glassColorCopy.fragment.glsl = ReadText("GlassColorCopy.fragment.glsl");
        shaders.glassDepthCopy.vertex.glsl = ReadText("GlassDepthCopy.vertex.glsl");
        shaders.glassDepthCopy.fragment.glsl = ReadText("GlassDepthCopy.fragment.glsl");

        shaders.shadowVertex.glsl = ReadText("DirectionalShadow.vertex.glsl");
        shaders.shadowInstancedVertex.glsl = ReadText("DirectionalShadowInstanced.vertex.glsl");
        shaders.shadowFragment.glsl = ReadText("DirectionalShadow.fragment.glsl");
        shaders.maskedShadowFragment.glsl = ReadText("DirectionalShadowMasked.fragment.glsl");
        shaders.displayOutput.vertex.glsl = ReadText("DisplayOutput.vertex.glsl");
        shaders.displayOutput.fragment.glsl = ReadText("DisplayOutput.fragment.glsl");
        shaders.outline = {{.glsl = ReadText("SelectionOutline.vertex.glsl")}, {.glsl = ReadText("SelectionOutline.fragment.glsl")}};
        shaders.backgroundMotion = {{.glsl = ReadText("BackgroundMotion.vertex.glsl")}, {.glsl = ReadText("BackgroundMotion.fragment.glsl")}};
        shaders.upscalerSharpening = {{.glsl = ReadText("UpscalerSharpening.vertex.glsl")}, {.glsl = ReadText("UpscalerSharpening.fragment.glsl")}};
        shaders.occlusion.vertex.glsl = ReadText("OcclusionDepth.vertex.glsl");
        shaders.occlusion.fragment.glsl = ReadText("OcclusionDepth.fragment.glsl");
        shaders.occlusion.reduce.glsl = ReadText("OcclusionReduce.compute.glsl");
        shaders.occlusion.test.glsl = ReadText("OcclusionTest.compute.glsl");
        shaders.lightClusterCulling.glsl = ReadText("LightClusterCulling.compute.glsl");
        const std::array<const char *, 7> vsmCompute{"VSMReset", "VSMRequest", "VSMAllocate", "VSMSignature", "VSMBudget", "VSMBin", "VSMPublish"};
        for (std::size_t index = 0; index < vsmCompute.size(); ++index)
            shaders.virtualShadows.compute[index].glsl = ReadText((std::string(vsmCompute[index]) + ".compute.glsl").c_str());
        const auto &vsmRaster = render::VirtualShadowShaders::RasterModules;
        for (std::size_t index = 0; index < vsmRaster.size(); ++index)
        {
            shaders.virtualShadows.raster[index * 2].glsl = ReadText((std::string(vsmRaster[index]) + ".vertex.glsl").c_str());
            shaders.virtualShadows.raster[index * 2 + 1].glsl = ReadText((std::string(vsmRaster[index]) + ".fragment.glsl").c_str());
        }
        const auto loadPostProcess = [&](render::BasicPostProcessEffectType type, const char *module)
        {
            auto &shader = shaders.postProcess[static_cast<std::size_t>(type)];
            shader.vertex.glsl = ReadText((std::string(module) + ".vertex.glsl").c_str());
            shader.fragment.glsl = ReadText((std::string(module) + ".fragment.glsl").c_str());
        };
        loadPostProcess(render::BasicPostProcessEffectType::TAA, "TAA");
        const auto fullscreen = [&](const char *module) -> render::BasicPostProcessShaderPackage
        {
            return {{.glsl = ReadText((std::string(module) + ".vertex.glsl").c_str())},
                    {.glsl = ReadText((std::string(module) + ".fragment.glsl").c_str())}};
        };
        shaders.ssgiTrace.glsl = ReadText("SSGITrace.compute.glsl");
        shaders.ssgiFilter = fullscreen("SSGIFilter");
        shaders.ssgiTemporal = fullscreen("SSGITemporal");
        shaders.ssgiComposite = fullscreen("SSGIComposite");
        shaders.ddgi = {.trace = {.glsl = ReadText("DDGIVoxelTrace.compute.glsl")},
                        .visibility = {.glsl = ReadText("DDGIVoxelVisibility.compute.glsl")},
                        .reset = {.glsl = ReadText("DDGIProbeReset.compute.glsl")},
                        .state = {.glsl = ReadText("DDGIProbeState.compute.glsl")},
                        .blendIrradiance = {.glsl = ReadText("DDGIBlendIrradiance.compute.glsl")},
                        .blendDistance = {.glsl = ReadText("DDGIBlendDistance.compute.glsl")},
                        .apply = fullscreen("DDGIApply"), .probes = fullscreen("DDGIProbes"),
                        .gather = fullscreen("DDGIGather"), .upsampledApply = fullscreen("DDGIUpsampledApply")};
        loadPostProcess(render::BasicPostProcessEffectType::SSR, "SSR");
        loadPostProcess(render::BasicPostProcessEffectType::VolumetricFog, "VolumetricFog");
        shaders.volumetricTrace[0].vertex.glsl = ReadText("VolumetricFogTrace.vertex.glsl");
        shaders.volumetricTrace[0].fragment.glsl = ReadText("VolumetricFogTrace.fragment.glsl");
        shaders.fogFroxels = fullscreen("VolumetricFogFroxels");
        shaders.fogFroxelMarch = {fullscreen("VolumetricFogFroxelApply"), fullscreen("VolumetricFogFroxelTrace")};
        shaders.fogMedia.march = {fullscreen("VolumetricFogMedia"), fullscreen("VolumetricFogTraceMedia")};
        shaders.fogMedia.froxels = fullscreen("VolumetricFogFroxelsMedia");
        shaders.fogMedia.froxelMarch = {fullscreen("VolumetricFogFroxelApplyMedia"), fullscreen("VolumetricFogFroxelTraceMedia")};
        shaders.fogScattering = fullscreen("VolumetricFogScattering");
        shaders.fogMedia.scattering = fullscreen("VolumetricFogScatteringMedia");
        shaders.volumetricComposite.vertex.glsl = ReadText("VolumetricComposite.vertex.glsl");
        shaders.volumetricComposite.fragment.glsl = ReadText("VolumetricComposite.fragment.glsl");
        loadPostProcess(render::BasicPostProcessEffectType::ToneMapping, "ToneMapping");
        loadPostProcess(render::BasicPostProcessEffectType::GammaCorrection, "GammaCorrection");
        loadPostProcess(render::BasicPostProcessEffectType::FXAA, "FXAA");
        loadPostProcess(render::BasicPostProcessEffectType::ColorGrading, "ColorGrading");
        loadPostProcess(render::BasicPostProcessEffectType::ChromaticAberration, "ChromaticAberration");
        loadPostProcess(render::BasicPostProcessEffectType::LensFlare, "LensFlare");
        loadPostProcess(render::BasicPostProcessEffectType::MotionBlur, "MotionBlur");
        loadPostProcess(render::BasicPostProcessEffectType::PhysicalSky, "PhysicalSky");
        loadPostProcess(render::BasicPostProcessEffectType::VolumetricCloud, "VolumetricCloud");
        shaders.indirectFragments[0].glsl = ReadText("BasicLitIndirect.fragment.glsl");
        shaders.indirectFragments[1].glsl = ReadText("BasicLitStandardIndirect.fragment.glsl");
        shaders.detailGrass.generate.glsl = ReadText("DetailGrassGenerate.compute.glsl");
        shaders.detailGrass.vertex.glsl = ReadText("BasicLitGrass.vertex.glsl");
        shaders.detailGrass.colorVertex.glsl = ReadText("BasicLitGrassColor.vertex.glsl");
        shaders.detailGrass.fragment.glsl = ReadText("BasicLitGrass.fragment.glsl");
        shaders.detailGrass.coverageFragment.glsl = ReadText("BasicLitGrassCoverage.fragment.glsl");
        shaders.detailGrass.indirectFragment.glsl = ReadText("BasicLitGrassIndirect.fragment.glsl");
        shaders.detailGrass.compactFragments[0].glsl = ReadText("BasicLitGrassColor.fragment.glsl");
        shaders.detailGrass.compactFragments[1].glsl = ReadText("BasicLitGrassColorMotion.fragment.glsl");
        shaders.ssaoDenoise.vertex.glsl=ReadText("SSAODenoise.vertex.glsl");
        shaders.ssaoDenoise.fragment.glsl=ReadText("SSAODenoise.fragment.glsl");
        shaders.ssaoUpsample.vertex.glsl=ReadText("SSAOUpsample.vertex.glsl");
        shaders.ssaoUpsample.fragment.glsl=ReadText("SSAOUpsample.fragment.glsl");
        shaders.lightVisibility = {.contact = {.glsl = ReadText("LightVisibility.compute.glsl")},
                                   .voxel = {.glsl = ReadText("LightVisibilityVoxel.compute.glsl")}};
        shaders.screenSpaceGuide.glsl = ReadText("ScreenSpaceGuide.compute.glsl");
        shaders.screenSpaceGuideHierarchy.glsl = ReadText("ScreenSpaceGuideHierarchy.compute.glsl");
        constexpr std::array<const char *,3> ssaoModules{"SSAO","SSAOResolve","SSAOHorizon"};
        for (std::size_t index=0;index<ssaoModules.size();++index)
        {
            shaders.ssao[index].vertex.glsl = ReadText((std::string(ssaoModules[index])+".vertex.glsl").c_str());
            shaders.ssao[index].fragment.glsl = ReadText((std::string(ssaoModules[index])+".fragment.glsl").c_str());
        }
        constexpr std::array<const char *, 4> bloomModules{
            "BloomPrefilter", "BloomDownsample", "BloomUpsample", "BloomComposite"};
        for (std::size_t index = 0; index < bloomModules.size(); ++index)
        {
            shaders.bloom[index].vertex.glsl = ReadText((std::string(bloomModules[index]) + ".vertex.glsl").c_str());
            shaders.bloom[index].fragment.glsl = ReadText((std::string(bloomModules[index]) + ".fragment.glsl").c_str());
        }
        shaders.vctCompute[0].glsl = ReadText("VCTResolve.compute.glsl");
        shaders.vctCompute[1].glsl = ReadText("VCTDirectionalMip.compute.glsl");
        shaders.vctCompute[2].glsl = ReadText("VCTProbeUpdate.compute.glsl");
        shaders.vctCompute[4].glsl = ReadText("VCTRelight.compute.glsl");
        shaders.vctCompute[3].glsl = ReadText("VCTBounceUpdate.compute.glsl");
        shaders.vctVoxelization.vertexShader.glsl = ReadText("VCTVoxelize.vertex.glsl");
        shaders.vctVoxelization.geometryShader.glsl = ReadText("VCTVoxelize.geometry.glsl");
        shaders.vctVoxelization.fragmentShader.glsl = ReadText("VCTVoxelize.fragment.glsl");
        constexpr std::array<const char *, 2> vctModules{"VCTConeTrace", "VCTTemporal"};
        for (std::size_t index = 0; index < vctModules.size(); ++index)
        {
            shaders.vctPostProcess[index].vertex.glsl = ReadText((std::string(vctModules[index]) + ".vertex.glsl").c_str());
            shaders.vctPostProcess[index].fragment.glsl = ReadText((std::string(vctModules[index]) + ".fragment.glsl").c_str());
        }
        if (argc > 1 && std::string_view(argv[1]) == "--source-texture-refresh")
        {
            const auto readGl = [&](auto texture, unsigned width, unsigned height)
            {
                std::vector<std::byte> pixels(width * height * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            CheckSourceTextureRefreshRendering(device, shaders, readGl);
            CheckTextureResolutionRendering(device, shaders, readGl);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--mesh-replacement")
        {
            CheckMeshReplacementRendering(device, shaders);
            return 0;
        }
        try
        {
            // This focused path does not use VSM. Keep unrelated compute binding
            // limits on older OpenGL drivers from blocking particle/point checks.
            if (argc > 1 && (std::string_view(argv[1]) == "--shader-graphs" ||
                             std::string_view(argv[1]) == "--outline" ||
                             std::string_view(argv[1]) == "--screen-outline" ||
                             std::string_view(argv[1]) == "--temporal-motion" ||
                             std::string_view(argv[1]) == "--particles-points-only" ||
                             std::string_view(argv[1]) == "--decals-only" ||
                             std::string_view(argv[1]) == "--transparency-only" ||
                             std::string_view(argv[1]) == "--glass-only" ||
                             std::string_view(argv[1]) == "--opaque-batching" ||
                             std::string_view(argv[1]) == "--render-optimizations"))
                shaders.virtualShadows = {};
            if (argc > 3 && std::string_view(argv[3]) == "--reference-stages") shaders.ssrStages = {};
            if (!basicRenderer.Initialize(device, shaders) || !basicRenderer.Resize(96, 64))
                return 6;
        }
        catch (const std::exception &error)
        {
            std::cerr << "BasicRenderer initialization failed: " << error.what() << '\n';
            return 6;
        }

        if (argc > 1 && std::string_view(argv[1]) == "--ssao-only")
        {
            CheckSsaoRendering(basicRenderer,device);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssgi-only")
        {
            CheckSsgiRendering(basicRenderer, device);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-leakage")
        {
            CheckDdgiLeakage(basicRenderer, device, true);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--foliage-transmission")
        {
            CheckFoliageDirectTransmission(basicRenderer, device);
            CheckFoliageCrownNormals(basicRenderer, device);
            CheckFoliageCanopyGi(basicRenderer, device, PlutoGE::render::DdgiRaySource::Voxels);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--traced-shadows")
        {
            if (!CheckTracedLightShadows(basicRenderer, device, PlutoGE::render::DdgiRaySource::Voxels))
                return 1;
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ddgi-only")
        {
            CheckDdgiRendering(basicRenderer, device);
            CheckDdgiProbeReactivation(basicRenderer, device);
            CheckDdgiLeakage(basicRenderer, device);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ibl-only")
        {
            CheckIblRendering(device, shaders);
            // The deferred probe resolve is exercised only here; other checks keep the forward path.
            auto resolveShaders = shaders;
            for (auto [package, name] : {std::pair{&resolveShaders.diffuseProbeTrace, "DiffuseProbeTrace"},
                                         std::pair{&resolveShaders.diffuseProbeComposite, "DiffuseProbeComposite"},
                                         std::pair{&resolveShaders.diffuseProbeTraceReflections, "DiffuseProbeTraceReflections"},
                                         std::pair{&resolveShaders.diffuseProbeCompositeReflections, "DiffuseProbeCompositeReflections"}})
                *package = {{.glsl = ReadText((std::string(name) + ".vertex.glsl").c_str())},
                            {.glsl = ReadText((std::string(name) + ".fragment.glsl").c_str())}};
            CheckBakedEnvironmentRendering(device, resolveShaders, [&](render::rhi::TextureHandle texture) {
                std::vector<unsigned char> pixels(32 * 32 * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels[(16 * 32 + 16) * 4 + 3] / 255.0f; });
            return 0;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--transparency-only" ||
                         std::string_view(argv[1]) == "--glass-only"))
        {
            const auto read = [&](render::rhi::TextureHandle texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            CheckGlassRendering(basicRenderer, read);
            if (std::string_view(argv[1]) == "--glass-only") return glGetError() == GL_NO_ERROR ? 0 : 1;
            CheckTransparencyDepth(basicRenderer, device, read);
            CheckEmissionTexture(basicRenderer, device, read);
            if (glGetError() != GL_NO_ERROR) return 1;
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--terrain-layers")
        {
            const auto load = [](const char *module, const char *stage) {
                return render::rhi::GraphicsPipelineDescriptor::ShaderCode{.glsl = ReadText((std::string(module) + "." + stage + ".glsl").c_str())};
            };
            shaders.terrain = {
                .vertices = {load("BasicLitTerrain", "vertex"), load("BasicLitTerrainInstanced", "vertex")},
                .colorVertices = {load("BasicLitTerrainColor", "vertex"), load("BasicLitTerrainColorInstanced", "vertex")},
                .fragment = load("BasicLitTerrain", "fragment"),
                .coverageFragment = load("BasicLitTerrainCoverage", "fragment"),
                .indirectFragment = load("BasicLitTerrainIndirect", "fragment"),
                .compactFragments = {load("BasicLitTerrainColor", "fragment"), load("BasicLitTerrainColorMotion", "fragment")}};
            if (!shaders.terrain.Available() || !basicRenderer.Initialize(device, shaders) || !basicRenderer.Resize(96, 64))
            {
                std::cerr << "Terrain layer shaders failed to initialize\n";
                return 1;
            }
            CheckTerrainLayers(basicRenderer, device, [&](render::rhi::TextureHandle texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--geometry-diagnostics")
        {
            CheckGeometryDiagnostics(basicRenderer, device, [&](auto texture) {
                std::vector<std::byte> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, false); // OpenGL RHI does not implement GPU timestamp scopes.
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--occlusion")
        {
            CheckOcclusionRendering(basicRenderer, [&](auto texture) {
                std::vector<std::byte> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vct-publication")
        {
            CheckVctIncrementalPublication(basicRenderer, [&](auto texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vct-world-cache")
        {
            CheckVctWorldCacheRendering(basicRenderer, [&](auto texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--vct-secondary")
        {
            try {
                CheckVctSecondaryBounce(basicRenderer, [&](auto texture) {
                    std::vector<unsigned char> pixels(basicRenderer.GetWidth()*basicRenderer.GetHeight()*4);
                    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                    glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                    return pixels;
                });
            } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--shader-graphs")
        {
            CheckShaderGraphRendering(basicRenderer, device, [&](auto texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth()*basicRenderer.GetHeight()*4);
                glBindTexture(GL_TEXTURE_2D,static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--outline")
        {
            auto graph = render::CreateDefaultShaderGraph();
            const auto originalHash = render::HashShaderGraph(graph);
            graph.outline.enabled = true;
            if (render::HashShaderGraph(graph) == originalHash) throw std::runtime_error("Outline not hashed");
            const auto enabledHash = render::HashShaderGraph(graph);
            graph.outline.width += .1f;
            if (render::HashShaderGraph(graph) == enabledHash) throw std::runtime_error("Outline width not hashed");
            const auto widthHash = render::HashShaderGraph(graph);
            graph.outline.color.r = 1.0f;
            if (render::HashShaderGraph(graph) == widthHash) throw std::runtime_error("Outline colour not hashed");
            CheckOutlineRendering(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--render-optimizations")
        {
            CheckRenderOptimizations(basicRenderer, device, shaders, [&](auto texture) {
                GLint width = 0, height = 0;
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<unsigned char> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--opaque-batching")
        {
            try {
                CheckOpaqueBatching(basicRenderer, [&](auto texture) {
                    std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                    return pixels;
                });
            } catch (const std::exception &error) { std::cerr << error.what() << std::endl; return 1; }
            return 0;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--skinning" || std::string_view(argv[1]) == "--gpu-skinning"))
        {
            if (std::string_view(argv[1]) == "--gpu-skinning")
            {
                shaders.skinning.glsl = ReadText("GpuSkinning.compute.glsl");
                CheckGpuSkinning(device,shaders.skinning,[] { glFinish(); });
            }
            CheckSkinningRendering(device, shaders, [&](auto texture)
            {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                int width = 0, height = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<unsigned char> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && (std::string_view(argv[1]) == "--screen-outline" || std::string_view(argv[1]) == "--scene-outline"))
        {
            const auto readPixels = [&](render::rhi::TextureHandle texture)
            {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                int width = 0, height = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<std::byte> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            if (std::string_view(argv[1]) == "--screen-outline")
                CheckScreenOutlineRendering(basicRenderer, readPixels);
            else
                CheckSceneOutlineRendering(device, shaders, readPixels);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--camera-stack")
        {
            const auto readGlTexture = [&](render::rhi::TextureHandle texture)
            {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                int width = 0, height = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<std::byte> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            CheckShadowOnlyCommands(device, shaders, readGlTexture);
            CheckCameraStackComposite(device, shaders, [&](auto texture)
            {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                int width = 0, height = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<std::byte> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--disabled-effects")
        {
            // OpenGL may not report GPU scopes; the image must still be unchanged.
            CheckDisabledPostProcessEffects(device, shaders, [&](render::rhi::TextureHandle texture)
            {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                int width = 0, height = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
                glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
                std::vector<std::byte> pixels(width * height * 4);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, false);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--temporal-motion")
        {
            CheckTemporalMotionRendering(basicRenderer, device, false, [&](auto texture) {
                std::vector<std::byte> pixels(basicRenderer.GetOutputWidth() * basicRenderer.GetOutputHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            CheckBackgroundMotion(basicRenderer, [&](auto texture) {
                std::vector<std::byte> pixels(basicRenderer.GetOutputWidth() * basicRenderer.GetOutputHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            CheckUpscalerSharpening(device, shaders, [&](auto texture) { return device.ReadTextureRgbaFloat(texture); });
            CheckTaaSharpening(basicRenderer, [&](auto texture) {
                std::vector<std::byte> pixels(basicRenderer.GetOutputWidth() * basicRenderer.GetOutputHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        // Scattering particles sample the sun's virtual shadow maps, so this mode keeps them (unlike the points mode).
        if (argc > 1 && std::string_view(argv[1]) == "--particle-scattering")
        {
            try
            {
                CheckParticleScattering(basicRenderer, [&](render::rhi::TextureHandle texture) {
                    std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                    return pixels;
                });
            }
            catch (const std::exception &error)
            {
                std::cerr << error.what() << std::endl;
                return 1;
            }
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--particles-points-only")
        {
            try
            {
            CheckParticlePointRendering(basicRenderer, [&](render::rhi::TextureHandle texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            }
            catch (const std::exception &error)
            {
                std::cerr << error.what() << std::endl;
                return 1;
            }
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--see-through-only")
        {
            CheckSeeThroughRendering(basicRenderer, [&](auto texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--decals-only")
        {
            CheckDecalRendering(basicRenderer, device, [&](auto texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string(argv[1]) == "--vsm-membership")
        {
            CheckVsmMembership(basicRenderer, [&](auto texture) {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string(argv[1]) == "--vsm-static-layer")
        {
            CheckVirtualShadowStaticLayer(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(64 * 64 * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string(argv[1]) == "--vsm-reuse")
        {
            const auto readPixels = [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(64 * 64 * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            CheckVsmReceiverReuse(basicRenderer, device, shaders, readPixels);
            CheckVsmCoverageDepthPlanning(basicRenderer, readPixels);
            return glGetError() == GL_NO_ERROR ? 0 : 1;
        }
        if (argc > 1 && std::string(argv[1]) == "--vsm-only")
        {
            CheckVsmOnlyRendering(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-transforms")
        {
            CheckCloudTransforms(device, shaders,
                {{.glsl = ReadText("CloudTransformReference.vertex.glsl")}, {.glsl = ReadText("CloudTransformReference.fragment.glsl")}},
                {{.glsl = ReadText("CloudTransformTraceReference.vertex.glsl")}, {.glsl = ReadText("CloudTransformTraceReference.fragment.glsl")}},
                [&](auto texture) {
                    std::vector<unsigned char> pixels(97 * 65 * 4);
                    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                    return pixels;
                });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--night-sky")
        {
            CheckNightSky(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--instance-lods")
        {
            CheckInstanceLods(basicRenderer);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--foliage-wind")
        {
            CheckFoliageWind(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<std::uint8_t> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, false);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--detail-grass")
        {
            CheckDetailGrass(basicRenderer, device, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--gpu-instance-culling")
        {
            CheckGpuInstanceCulling(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--gpu-instance-batching")
        {
            // OpenGL has no indirect first instances: every binned draw stays a batch of its own, and the image agrees.
            CheckGpuInstanceBatching(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, false);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--impostors")
        {
            CheckImpostors(basicRenderer, device, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-temporal")
        {
            CheckCloudTemporal(device, shaders, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(64 * 48 * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--cloud-shadows")
        {
            CheckCloudShadows(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-ambient-volumes")
        {
            CheckFogAmbientVolumes(basicRenderer, device, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-media")
        {
            CheckFogMedia(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--distant-shadows")
        {
            CheckDistantCanopySky(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--fog-only")
        {
            CheckFogRendering(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string(argv[1]) == "--sky-quadrature")
        {
            CheckSkyQuadrature(device, shaders, [&](auto texture, auto width, auto height) {
                std::vector<std::byte> pixels(width * height * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            });
            return 0;
        }
        if (argc > 1 && std::string(argv[1]) == "--ssr-only")
        {
            const auto readPixels = [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            };
            CheckSsrStageSpecialisation(basicRenderer, device, shaders, readPixels);
            CheckSsrAdaptiveRays(basicRenderer, readPixels);
            CheckSsrRendering(basicRenderer, readPixels, nullptr, false, false, &device, SsrTechnique::Stochastic);
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--ssr-project-snapshots")
        {
            basicRenderer.Resize(603, 346);
            std::ofstream snapshots;
            if (argc > 2)
            {
                snapshots.open(argv[2], std::ios::binary);
                if (!snapshots) throw std::runtime_error("Cannot open SSR snapshot output");
            }
            CheckSsrRendering(basicRenderer, [&](render::rhi::TextureHandle texture)
            {
                std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                if (snapshots.is_open()) snapshots.write(reinterpret_cast<const char *>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
                return pixels;
            }, nullptr, true, false, &device);
            return 0;
        }

        if (argc > 1 && std::string_view(argv[1]) == "--opaque-shadow-batching")
        {
            CheckOpaqueShadowBatching(basicRenderer, device, [&](auto texture) {
                std::vector<unsigned char> pixels(128 * 96 * 4);
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                return pixels;
            }, false); // OpenGL RHI does not expose GPU scope timing.
            return 0;
        }
        CheckTextureMipRendering(basicRenderer, device, [&](render::rhi::TextureHandle texture) {
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            GLint width = 0, height = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
            std::vector<std::byte> pixels(width * height * 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--texture-mips") return 0;
        CheckCompressedTextureRendering(basicRenderer, device, [&](render::rhi::TextureHandle texture) {
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            GLint width = 0, height = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
            std::vector<std::byte> pixels(width * height * 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--compressed-textures") return 0;
        CheckRenderScaleOutput(basicRenderer, device, [&](render::rhi::TextureHandle texture) {
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            GLint width = 0, height = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
            std::vector<std::byte> pixels(width * height * 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--render-scale") return 0;
        CheckShadowFiltering(basicRenderer, [&](render::rhi::TextureHandle texture)
        {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        CheckLightClusters(basicRenderer, [&](auto texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--light-clusters")
            return 0;
        CheckContactShadows(basicRenderer, [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return std::vector<std::uint8_t>(pixels.begin(), pixels.end());
        });
        if (argc > 1 && std::string_view(argv[1]) == "--contact-shadows")
            return 0;
        CheckAreaLights(basicRenderer, [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--area-lights")
            return 0;
        const auto readOpenGLPixels = [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        CheckLightmapDebugViews(basicRenderer, device, readOpenGLPixels);
        if (argc > 1 && std::string_view(argv[1]) == "--lightmap-debug-views")
            return 0;
        CheckMaterialOcclusion(basicRenderer, device, readOpenGLPixels);
        CheckTwoSidedShading(basicRenderer, readOpenGLPixels);
        if (argc > 1 && std::string_view(argv[1]) == "--material-occlusion")
            return 0;
        CheckSurfaceWetness(basicRenderer, [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--surface-wetness")
            return 0;
        CheckSurfaceLayers(basicRenderer, [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--surface-layers")
            return 0;
        CheckRectLights(basicRenderer, [&](render::rhi::TextureHandle texture) {
            std::vector<unsigned char> pixels(basicRenderer.GetWidth() * basicRenderer.GetHeight() * 4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        });
        if (argc > 1 && std::string_view(argv[1]) == "--rect-lights")
            return 0;
        CheckRayTracing(device, {});
        if (argc > 1 && std::string_view(argv[1]) == "--ray-tracing")
            return 0;
        if (argc > 1 && std::string_view(argv[1]) == "--shadows-only")
            return 0;

        // Particle points and glass run in their own modes (--particles-points-only, --transparency-only).

        constexpr std::array<render::BasicVertex, 8> cubeVertices = {{
            {{{-0.5f, -0.5f, -0.5f}}, {{-0.577f, -0.577f, -0.577f}}, {{0.0f, 0.0f}}},
            {{{ 0.5f, -0.5f, -0.5f}}, {{ 0.577f, -0.577f, -0.577f}}, {{1.0f, 0.0f}}},
            {{{ 0.5f,  0.5f, -0.5f}}, {{ 0.577f,  0.577f, -0.577f}}, {{1.0f, 1.0f}}},
            {{{-0.5f,  0.5f, -0.5f}}, {{-0.577f,  0.577f, -0.577f}}, {{0.0f, 1.0f}}},
            {{{-0.5f, -0.5f,  0.5f}}, {{-0.577f, -0.577f,  0.577f}}, {{0.0f, 0.0f}}},
            {{{ 0.5f, -0.5f,  0.5f}}, {{ 0.577f, -0.577f,  0.577f}}, {{1.0f, 0.0f}}},
            {{{ 0.5f,  0.5f,  0.5f}}, {{ 0.577f,  0.577f,  0.577f}}, {{1.0f, 1.0f}}},
            {{{-0.5f,  0.5f,  0.5f}}, {{-0.577f,  0.577f,  0.577f}}, {{0.0f, 1.0f}}},
        }};
        constexpr std::array<std::uint32_t, 36> cubeIndices = {
            0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
            0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5,
            3, 7, 6, 3, 6, 2, 0, 1, 5, 0, 5, 4,
        };
        auto cube = basicRenderer.CreateMesh({cubeVertices, cubeIndices});

        glm::mat4 projection(0.0f);
        constexpr float nearPlane = 0.1f;
        constexpr float farPlane = 100.0f;
        const float aspect = 96.0f / 64.0f;
        const float focalLength = 1.0f / glm::tan(glm::radians(50.0f) * 0.5f);
        projection[0][0] = focalLength / aspect;
        projection[1][1] = focalLength;
        projection[2][2] = nearPlane / (farPlane - nearPlane);
        projection[2][3] = -1.0f;
        projection[3][2] = farPlane * nearPlane / (farPlane - nearPlane);
        const glm::mat4 view = glm::lookAtRH(glm::vec3(2.5f, 1.8f, 3.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0));
        const auto instances = std::make_shared<const std::vector<glm::mat4>>(
            std::vector<glm::mat4>{glm::mat4(1.0f),
                glm::translate(glm::mat4(1.0f), glm::vec3(0.75f, 0.0f, 0.0f))});
        const std::array draws = {render::BasicDraw{.mesh = &cube, .instanceModels = instances}};
        // Model the shared editor context after a clipped ImGui draw. The RHI
        // render pass must establish its own raster state rather than inherit
        // a zero-area UI scissor.
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 0, 0);
        basicRenderer.Render(projection * view, draws);
        if (basicRenderer.GetFrameStats().geometryDraws != 1 ||
            basicRenderer.GetFrameStats().geometryInstances != 2)
        {
            std::cerr << "OpenGL BasicRenderer did not batch geometry instances\n";
            return 12;
        }

        centerPixel.fill(0);
        glReadPixels(48, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, centerPixel.data());
        if (const GLenum error = glGetError(); error != GL_NO_ERROR)
        {
            std::cerr << "OpenGL error after BasicRenderer draw: " << error << '\n';
            return 7;
        }
        if (centerPixel[0] < 20 && centerPixel[1] < 20 && centerPixel[2] < 20)
        {
            std::cerr << "BasicRenderer cube produced a blank center pixel\n";
            return 8;
        }
        auto colorGrading = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::ColorGrading};
        colorGrading.parameters[0] = {0.0f, 1.05f, 1.05f, 0.04f};
        colorGrading.parameters[1] = {0.0f, 0.05f, 0.0f, 1.0f};
        colorGrading.parameters[2] = {1.0f, 0.0f, 0.1f, 0.01f};
        auto chromaticAberration = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::ChromaticAberration};
        chromaticAberration.parameters[0].x = 0.003f;
        auto bloom = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::Bloom};
        bloom.quality = 4;
        bloom.parameters[0] = {0.35f, 0.8f, 0.5f, 1.0f};
        auto lensFlare = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::LensFlare};
        lensFlare.parameters[0] = {0.2f, 0.8f, 1.0f, 0.55f};
        auto motionBlur = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::MotionBlur};
        motionBlur.parameters[0] = {1.0f, 0.5f, 20.0f, 0.35f};
        motionBlur.parameters[1].x = 1.0f;
        const std::array postEffects{
            bloom,
            lensFlare,
            motionBlur,
            render::BasicPostProcessEffect{render::BasicPostProcessEffectType::ToneMapping, 1.0f, 2.2f},
            render::BasicPostProcessEffect{render::BasicPostProcessEffectType::GammaCorrection, 1.0f, 2.2f},
            render::BasicPostProcessEffect{render::BasicPostProcessEffectType::FXAA, 1.0f, 2.2f, 1},
            colorGrading,
            chromaticAberration,
        };
        basicRenderer.Render(projection * view, render::BasicLighting{}, draws, postEffects);
        centerPixel.fill(0);
        glReadPixels(48, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, centerPixel.data());
        if (glGetError() != GL_NO_ERROR ||
            (centerPixel[0] < 20 && centerPixel[1] < 20 && centerPixel[2] < 20))
        {
            std::cerr << "Backend-neutral OpenGL post-process chain produced a blank image\n";
            return 10;
        }

        render::BasicLighting atmosphereLighting;
        atmosphereLighting.cameraPosition = {0.0f, 1.0f, 5.0f};
        atmosphereLighting.view = glm::lookAtRH(atmosphereLighting.cameraPosition,
                                                glm::vec3(0.0f, 2.0f, 0.0f),
                                                glm::vec3(0.0f, 1.0f, 0.0f));
        atmosphereLighting.directionalDirection = glm::normalize(glm::vec3(-0.25f, -0.8f, -0.4f));
        atmosphereLighting.directionalIntensity = 5.0f;

        render::BasicPostProcessEffect physicalSky{render::BasicPostProcessEffectType::PhysicalSky};
        physicalSky.parameters[0] = {0.25f, 0.8f, 0.4f, 1.0f};
        physicalSky.parameters[1] = {1.0f, 0.95f, 0.85f, 1.0f};
        physicalSky.parameters[2] = {0.6f, 0.7f, 1.0f, 0.76f};
        physicalSky.parameters[3] = {0.08f, 0.09f, 0.1f, 1.0f};
        physicalSky.parameters[4] = {5.0f, 0.27f, 0.08f, 0.35f};
        physicalSky.parameters[5] = {0.15f, 0.26f, 0.0f, 0.0f};

        const glm::mat4 atmosphereProjection = glm::perspectiveRH_ZO(
            glm::radians(60.0f), aspect, farPlane, nearPlane);
        basicRenderer.Render(atmosphereProjection * atmosphereLighting.view,
                             atmosphereLighting, {}, std::span(&physicalSky, 1));
        std::array<unsigned char, 4> skyTop{}, skyBottom{};
        glReadPixels(48, 56, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, skyTop.data());
        glReadPixels(48, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, skyBottom.data());
        const int skyDifference = std::abs(int(skyTop[0]) - int(skyBottom[0])) +
                                  std::abs(int(skyTop[1]) - int(skyBottom[1])) +
                                  std::abs(int(skyTop[2]) - int(skyBottom[2]));
        if (glGetError() != GL_NO_ERROR || skyDifference < 8)
        {
            std::cerr << "OpenGL physical sky did not produce a directional gradient: top="
                      << int(skyTop[0]) << ',' << int(skyTop[1]) << ',' << int(skyTop[2])
                      << " bottom=" << int(skyBottom[0]) << ',' << int(skyBottom[1]) << ','
                      << int(skyBottom[2]) << '\n';
            return 13;
        }
        std::array<unsigned char, 96u * 64u * 4u> clearSkyPixels{};
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, clearSkyPixels.data());

        // With the sun below the horizon, background radiance must fall even
        // when direct lighting has already been attenuated to zero.
        auto nightSky = physicalSky;
        nightSky.parameters[0] = {0.25f, -0.8f, 0.4f, 1.0f};
        auto nightLighting = atmosphereLighting;
        nightLighting.directionalDirection = -glm::normalize(glm::vec3(nightSky.parameters[0]));
        nightLighting.directionalIntensity = 0.0f;
        basicRenderer.Render(atmosphereProjection * nightLighting.view,
                             nightLighting, {}, std::span(&nightSky, 1));
        std::array<unsigned char, 96u * 64u * 4u> nightSkyPixels{};
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, nightSkyPixels.data());
        unsigned int dayBrightness = 0, nightBrightness = 0;
        for (std::size_t pixel = 0; pixel < clearSkyPixels.size(); pixel += 4)
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                dayBrightness += clearSkyPixels[pixel + channel];
                nightBrightness += nightSkyPixels[pixel + channel];
            }
        if (glGetError() != GL_NO_ERROR || nightBrightness >= dayBrightness / 4)
        {
            std::cerr << "Physical sky stays too bright at night: day=" << dayBrightness
                      << " night=" << nightBrightness << '\n';
            return 13;
        }

        render::BasicPostProcessEffect cloud{render::BasicPostProcessEffectType::VolumetricCloud};
        cloud.quality = 32u | (4u << 8u);
        cloud.parameters[0] = {1.0f, 1.0f, 1.0f, 0.65f};
        cloud.parameters[1] = {0.0f, 0.0f, 0.0f, 0.6f};
        cloud.parameters[2] = {0.25f, 0.8f, 0.4f, 0.035f};
        cloud.parameters[3] = {1.0f, 0.95f, 0.85f, 5.0f};
        cloud.parameters[4] = {0.95f, 0.35f, 0.3f, 0.08f};
        cloud.parameters[5] = {0.18f, 0.25f, 0.3f, 0.0f};
        cloud.parameters[6].w = 0.3f; // RGB ambient: lanes 4.z, 5.z, 6.w
        const glm::mat4 cloudTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 4.0f, 0.0f)) *
                                         glm::scale(glm::mat4(1.0f), glm::vec3(20.0f, 5.0f, 20.0f));
        cloud.worldToLocal = glm::inverse(cloudTransform);
        const std::array atmosphereEffects{physicalSky, cloud};
        basicRenderer.Render(atmosphereProjection * atmosphereLighting.view,
                             atmosphereLighting, {}, atmosphereEffects);
        std::array<unsigned char, 96u * 64u * 4u> cloudyPixels{};
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, cloudyPixels.data());
        std::uint64_t cloudDifference = 0;
        for (std::size_t pixel = 0; pixel < cloudyPixels.size(); pixel += 4)
            for (std::size_t channel = 0; channel < 3; ++channel)
                cloudDifference += static_cast<std::uint64_t>(
                    std::abs(int(cloudyPixels[pixel + channel]) - int(clearSkyPixels[pixel + channel])));
        if (glGetError() != GL_NO_ERROR || cloudDifference < 100)
        {
            std::cerr << "OpenGL volumetric cloud did not change the sky image; total difference="
                      << cloudDifference << '\n';
            return 14;
        }

        auto moonlitCloud = cloud;
        moonlitCloud.parameters[0].w = 0.95f;
        moonlitCloud.parameters[1].w = 2.0f;
        moonlitCloud.parameters[5].y = 0.0f;
        moonlitCloud.parameters[2] = {0.25f, 0.8f, 0.4f, cloud.parameters[2].w};
        moonlitCloud.parameters[3] = {0.55f, 0.65f, 1.0f, 0.8f};
        std::array moonlitEffects{nightSky, moonlitCloud};
        basicRenderer.Render(atmosphereProjection * nightLighting.view,
                             nightLighting, {}, moonlitEffects);
        std::array<unsigned char, 96u * 64u * 4u> moonlitPixels{}, unlitPixels{};
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, moonlitPixels.data());
        moonlitEffects[1].parameters[3].w = 0.0f;
        basicRenderer.Render(atmosphereProjection * nightLighting.view,
                             nightLighting, {}, moonlitEffects);
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, unlitPixels.data());
        unsigned int moonlitBrightness = 0, unlitBrightness = 0;
        for (std::size_t pixel = 0; pixel < moonlitPixels.size(); pixel += 4)
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                moonlitBrightness += moonlitPixels[pixel + channel];
                unlitBrightness += unlitPixels[pixel + channel];
            }
        if (glGetError() != GL_NO_ERROR || moonlitBrightness <= unlitBrightness + 100)
        {
            std::cerr << "Moonlight did not illuminate the cloud volume: moonlit="
                      << moonlitBrightness << " unlit=" << unlitBrightness << '\n';
            return 14;
        }

        const glm::mat4 displacedCloudTransform =
            glm::translate(glm::mat4(1.0f), glm::vec3(10000.0f, 4.0f, 0.0f)) *
            glm::scale(glm::mat4(1.0f), glm::vec3(20.0f, 5.0f, 20.0f));
        cloud.worldToLocal = glm::inverse(displacedCloudTransform);
        const std::array displacedAtmosphereEffects{physicalSky, cloud};
        basicRenderer.Render(atmosphereProjection * atmosphereLighting.view,
                             atmosphereLighting, {}, displacedAtmosphereEffects);
        std::array<unsigned char, 96u * 64u * 4u> displacedCloudPixels{};
        glReadPixels(0, 0, 96, 64, GL_RGBA, GL_UNSIGNED_BYTE, displacedCloudPixels.data());
        std::uint64_t displacedDifference = 0;
        for (std::size_t pixel = 0; pixel < displacedCloudPixels.size(); pixel += 4)
            for (std::size_t channel = 0; channel < 3; ++channel)
                displacedDifference += static_cast<std::uint64_t>(
                    std::abs(int(displacedCloudPixels[pixel + channel]) - int(clearSkyPixels[pixel + channel])));
        if (glGetError() != GL_NO_ERROR || displacedDifference > 24)
        {
            std::cerr << "OpenGL volumetric cloud escaped its translated bounds; total difference="
                      << displacedDifference << '\n';
            return 15;
        }
        auto vctgi = render::BasicPostProcessEffect{render::BasicPostProcessEffectType::VCTGI};
        vctgi.quality = 3;
        vctgi.parameters[0] = {16.0f, 1.0f, 0.5f, 32.0f};
        vctgi.parameters[1] = {0.1f, 0.9f, 0.05f, 0.8f};
        vctgi.parameters[2] = {32.0f, 1.0f, 1.0f, 1.0f};
        vctgi.parameters[3].w = 256.0f;
        vctgi.parameters[4] = {1.0f, 48.0f, 256.0f, 0.0f};
        try
        {
            for (int frame = 0; frame < 72; ++frame)
            basicRenderer.Render(projection * view, render::BasicLighting{}, draws,
                                 std::span(&vctgi, 1));
        }
        catch (const std::exception &error)
        {
            std::cerr << "OpenGL VCTGI execution failed: " << error.what() << '\n';
            return 12;
        }
        if (const GLenum error = glGetError(); error != GL_NO_ERROR)
        {
            std::cerr << "OpenGL VCTGI execution produced error: " << error << '\n';
            return 12;
        }


        auto swapchain = device.CreateSwapchain({
            .nativeWindow = window.GetWindow(),
            .width = 64,
            .height = 64,
            .vSync = false,
        });
        if (!swapchain || swapchain->IsVSyncEnabled() ||
            !swapchain->SetVSyncEnabled(true) || !swapchain->IsVSyncEnabled() ||
            !swapchain->SetVSyncEnabled(false) || swapchain->IsVSyncEnabled() ||
            swapchain->GetFormat() != Format::R8G8B8A8Srgb ||
            !swapchain->Resize(96, 64) || swapchain->GetWidth() != 96 || swapchain->GetHeight() != 64 ||
            !swapchain->Present(basicRenderer.GetColorTexture()))
        {
            std::cerr << "OpenGL swapchain failed to present an RHI texture\n";
            return 9;
        }
    }

    window.Close();
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << error.what() << std::endl;
    return 1;
}
