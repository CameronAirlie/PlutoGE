#include "SurfaceCacheScene.h"

#include "../raytracing/RayTracedSurface.h"
#include "../raytracing/RayTracingScene.h"
#include "PlutoGE/render/SurfaceCacheConfig.h"

#include <glm/gtc/matrix_inverse.hpp>

#include <array>

namespace PlutoGE::render
{
    namespace
    {
        // SurfaceCacheCapture.slang bindings.
        constexpr std::uint32_t CaptureUniformSlot = 0, BaseColorSlot = 1, EmissionSlot = 2;

        // Mirrors SurfaceCacheCardCapture in SurfaceCacheCapture.slang.
        struct alignas(16) SurfaceCacheCardCapture
        {
            glm::mat4 normalMatrix{1.0f};
            glm::vec4 boxMin{0.0f};
            glm::vec4 boxSize{1.0f};
            glm::uvec4 face{0u};
            glm::vec4 albedoFactor{0.0f};
            glm::vec4 emissionFactor{0.0f};
            glm::vec4 meanAlbedo{0.0f};
            glm::vec4 meanEmission{0.0f};
            glm::vec4 uvScaleAlpha{1.0f, 1.0f, 0.0f, 1.0f};
        };

        SurfaceCacheCardCapture CardCapture(const BasicDraw &draw, const SurfaceCacheObject &object, int face)
        {
            const auto axes = FaceAxes(face);
            const auto wanted = RayTracedTexturesOf(draw);
            // The hit-surface record with placeholder indices: its factors are what the textures are scaled by.
            const auto surface = MakeRayTracedInstance(
                draw, {1, 1, 0}, {wanted.baseColor ? 0u : rhi::InvalidBindlessIndex, wanted.emission ? 0u : rhi::InvalidBindlessIndex});
            SurfaceCacheCardCapture capture;
            capture.normalMatrix = glm::mat4(glm::inverseTranspose(glm::mat3(object.model)));
            capture.boxMin = glm::vec4(object.boxMin, 0.0f);
            capture.boxSize = glm::vec4(object.boxSize, 0.0f);
            capture.face = {std::uint32_t(axes.normal), std::uint32_t(axes.u), std::uint32_t(axes.v), axes.sign > 0.0f ? 1u : 0u};
            capture.albedoFactor = glm::vec4(glm::vec3(surface.albedoFactor), wanted.baseColor ? 1.0f : 0.0f);
            capture.emissionFactor = glm::vec4(glm::vec3(surface.emissionFactor), wanted.emission ? 1.0f : 0.0f);
            capture.meanAlbedo = glm::vec4(glm::vec3(surface.albedo), draw.alphaCutoff);
            capture.meanEmission = glm::vec4(glm::vec3(surface.emission), draw.emissionTexCoord == 1 ? 1.0f : 0.0f);
            const bool masked = draw.alphaMode == 1 && draw.baseColorTexture;
            capture.uvScaleAlpha = {draw.uvScale, masked ? 1.0f : 0.0f, draw.baseColor.a};
            return capture;
        }
    }

    bool SurfaceCacheScene::Initialize(rhi::IRenderDevice &device, const Shaders &shaders, const Settings &settings)
    {
        Shutdown();
        if (shaders.captureVertex.spirv.empty() || shaders.captureFragment.spirv.empty())
            return false;
        rhi::GraphicsPipelineDescriptor descriptor;
        descriptor.vertexShader = shaders.captureVertex;
        descriptor.fragmentShader = shaders.captureFragment;
        descriptor.colorFormats = {rhi::Format::R8G8B8A8Srgb, rhi::Format::R8G8B8A8Unorm, rhi::Format::R8G8B8A8Unorm};
        descriptor.depthFormat = rhi::Format::D32Float;
        descriptor.resourceBindings = {
            {CaptureUniformSlot, 0, 0, rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::AllGraphics},
            {BaseColorSlot, 0, 1, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
            {EmissionSlot, 0, 2, rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment},
        };
        descriptor.vertexLayout = {
            .stride = sizeof(BasicVertex),
            .attributes = {
                {0, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, position))},
                {1, rhi::Format::R32G32B32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, normal))},
                {2, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv))},
                {5, rhi::Format::R32G32Float, static_cast<std::uint32_t>(offsetof(BasicVertex, uv2))},
            },
        };
        // Cards see both sides: the nearest surface to a face is its surface, whichever way its triangles wind.
        descriptor.cullMode = rhi::CullMode::None;
        descriptor.depthCompare = rhi::CompareOperation::Less;
        descriptor.debugName = "Surface cache capture";
        m_capturePipeline = rhi::GraphicsPipeline(device, device.CreateGraphicsPipeline(descriptor));
        if (!m_capturePipeline)
            return false;

        rhi::SamplerDescriptor sampler;
        sampler.mipFiltering = true;
        sampler.debugName = "Surface cache capture";
        m_sampler = rhi::Sampler(device, device.CreateSampler(sampler));
        const auto pixel = [&](std::array<std::uint8_t, 4> value, const char *name)
        {
            rhi::TextureDescriptor texture{1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, name};
            texture.mipLevels = 1;
            return rhi::Texture(device, device.CreateTexture(texture, std::as_bytes(std::span(value))));
        };
        m_white = pixel({255, 255, 255, 255}, "Surface cache white");
        m_black = pixel({0, 0, 0, 0}, "Surface cache black");
        m_uniforms.Initialize(device, "Surface cache card capture");
        m_device = &device;
        m_shaders = shaders;
        m_settings = settings;
        m_residency.Reset(settings.residency);
        if (!m_sampler || !m_white || !m_black || !CreateAtlas())
        {
            Shutdown();
            return false;
        }
        return true;
    }

    void SurfaceCacheScene::Shutdown()
    {
        m_capturePipeline.Reset();
        m_albedo.Reset();
        m_normal.Reset();
        m_emission.Reset();
        m_depth.Reset();
        m_white.Reset();
        m_black.Reset();
        m_sampler.Reset();
        m_uniforms.Reset();
        m_objects.clear();
        m_captured.clear();
        m_residency.Reset(m_settings.residency);
        m_stats = {};
        m_device = nullptr;
    }

    bool SurfaceCacheScene::CreateAtlas()
    {
        const auto size = m_settings.residency.atlasSize;
        const auto layer = [&](rhi::Format format, rhi::TextureUsage usage, const char *name)
        {
            rhi::TextureDescriptor descriptor{size, size, format, usage, name, true};
            descriptor.mipLevels = 1;
            return rhi::Texture(*m_device, m_device->CreateTexture(descriptor));
        };
        m_albedo = layer(rhi::Format::R8G8B8A8Srgb, rhi::TextureUsage::ColorAttachment, "Surface cache albedo");
        m_normal = layer(rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::ColorAttachment, "Surface cache normal");
        m_emission = layer(rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::ColorAttachment, "Surface cache emission");
        m_depth = layer(rhi::Format::D32Float, rhi::TextureUsage::DepthStencilAttachment, "Surface cache depth");
        ++m_atlasGeneration;
        return m_albedo && m_normal && m_emission && m_depth;
    }

    void SurfaceCacheScene::SetSettings(const Settings &settings)
    {
        if (settings == m_settings)
            return;
        const bool restart = settings.residency != m_settings.residency;
        m_settings = settings;
        if (!m_device || !restart)
            return;
        // Card sizes and the atlas belong together: start over.
        m_residency.Reset(settings.residency);
        if (!CreateAtlas())
            Shutdown();
    }

    void SurfaceCacheScene::Update(rhi::ICommandContext &commands, std::span<const BasicDraw> draws, glm::vec3 camera)
    {
        m_stats = {};
        if (!Available())
            return;
        CollectSurfaceCacheObjects(draws, {camera, m_settings.minimumRadius, m_settings.range}, m_objects);
        m_residency.BeginFrame();
        for (const auto &object : m_objects)
            (void)m_residency.RequestCards({object.key, WorldBoxSize(object.boxMin, object.boxMin + object.boxSize, object.model),
                                            object.distance, object.revision});
        Capture(commands, draws);
        m_stats.residency = m_residency.FrameStats();
        m_residency.EndFrame();
        m_stats.objects = m_objects.size();
        m_stats.resident = m_residency.Objects().size();
    }

    void SurfaceCacheScene::Capture(rhi::ICommandContext &commands, std::span<const BasicDraw> draws)
    {
        // Cards are read after every request, as a repack may have moved them since.
        struct Job
        {
            const SurfaceCacheObject *object;
            int face;
            AtlasRect card;
            rhi::BufferHandle uniforms;
        };
        std::vector<Job> jobs;
        m_captured.clear();
        m_uniforms.BeginFrame();
        for (const auto &object : m_objects)
        {
            const auto *resident = m_residency.Find(object.key);
            if (!resident || resident->captureDirty == 0)
                continue;
            for (int face = 0; face < PLUTO_SURFACE_CACHE_FACES; ++face)
            {
                if ((resident->captureDirty & (1u << face)) == 0 || !resident->cards[face].Valid())
                    continue;
                if (jobs.size() == m_settings.capturesPerFrame)
                {
                    ++m_stats.pendingCards;
                    continue;
                }
                // Uniform updates are recorded before rendering begins.
                jobs.push_back({&object, face, resident->cards[face],
                                m_uniforms.Push(CardCapture(draws[object.draw], object, face))});
            }
        }
        if (jobs.empty())
            return;

        commands.BeginGpuScope("RHI Surface Cache / Capture");
        rhi::RenderingInfo info;
        info.colorAttachments = {m_albedo.Get(), m_normal.Get(), m_emission.Get()};
        info.depthAttachment = m_depth.Get();
        info.width = info.height = m_settings.residency.atlasSize;
        info.clearColor = info.clearDepth = false;
        commands.BeginRendering(info);
        commands.BindPipeline(m_capturePipeline.Get());
        for (const auto &job : jobs)
        {
            const auto &draw = draws[job.object->draw];
            const rhi::Scissor whole{job.card.x, job.card.y, job.card.width, job.card.height};
            for (std::uint32_t attachment = 0; attachment < 3; ++attachment)
                commands.ClearColorRegion(whole, attachment, {0.0f, 0.0f, 0.0f, 0.0f});
            commands.ClearDepthRegion(whole, 1.0f);
            // The padding stays cleared, so bilinear reads at a card's edge blend into nothing rather than a neighbour.
            const float width = float(job.card.width - PLUTO_SURFACE_CACHE_CARD_PADDING);
            const float height = float(job.card.height - PLUTO_SURFACE_CACHE_CARD_PADDING);
            commands.SetViewport({float(job.card.x), float(job.card.y), width, height, 0.0f, 1.0f});
            commands.SetScissor({job.card.x, job.card.y, std::uint32_t(width), std::uint32_t(height)});
            const auto wanted = RayTracedTexturesOf(draw);
            commands.BindUniformBuffer(CaptureUniformSlot, job.uniforms);
            commands.BindTexture(BaseColorSlot, draw.baseColorTexture ? draw.baseColorTexture : m_white.Get(), m_sampler.Get());
            commands.BindTexture(EmissionSlot, wanted.emission ? wanted.emission : m_black.Get(), m_sampler.Get());
            const auto &mesh = *draw.mesh;
            commands.BindVertexBuffer(mesh.VertexBuffer());
            commands.BindIndexBuffer(mesh.IndexBuffer(), rhi::Format::R32Uint, std::size_t(mesh.BaseIndex()) * sizeof(std::uint32_t));
            const auto [firstIndex, indexCount] = RayTracingScene::TracedRange(draw, RayTracedGeometryDetail::AsDrawn);
            commands.DrawIndexed(indexCount - indexCount % 3, firstIndex);
            m_residency.MarkCaptured(job.object->key, static_cast<CardResidency::FaceMask>(1u << job.face));
            m_captured.push_back({job.object->key, static_cast<std::uint8_t>(job.face)});
            ++m_stats.capturedCards;
        }
        commands.EndRendering();
        commands.EndGpuScope();
    }
}
