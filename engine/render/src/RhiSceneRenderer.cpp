#include "PlutoGE/render/RhiOcean.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/TaskPool.h"
#include "PlutoGE/render/RhiSceneRenderer.h"
#include "PlutoGE/render/TextureSourceIndex.h"
#include "PlutoGE/render/HeightFog.h"

#include "BasicDrawBatching.h"
#include "reflections/BakedCapturePrefilter.h"
#include "reflections/RealtimeReflectionCaptures.h"
#include "CanonicalGeometry.h"
#include "PreparedMeshUpload.h"
#include "DirectionalShadowCascades.h"
#include "DirectionalShadowReach.h"
#include "PlutoGE/render/VirtualShadowConfig.h"
#include "ParticleDrawOrder.h"
#include "ParticleStreak.h"
#include "ParticleViewShaping.h"
#include "ParticleVisibility.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"
#include "PlutoGE/render/RenderTexture.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/CameraTagFilter.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "RhiDetailGrass.h"
#include "SunOcclusionBuilder.h"
#include "RhiDrawPreparationCache.h"
#include "Shadowmask.h"
#include "PlutoGE/render/VctSceneSelection.h"
#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/DdgiPacket.h"
#include "RhiSkinning.h"
#include "RhiGpuSkinning.h"
#include "SkinningLodLayout.h"
#include "IblPrefilter.h"
#include "AmbientProbeVisibilitySummary.h"
#include "rhi/NormalMipmaps.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <iostream>
#include "RhiTextureCompression.h"
#include "RhiTextureStreaming.h"
#include "PlutoGE/render/rhi/FormatInfo.h"

#include <atomic>
#include <limits>
#include <chrono>
#include <cmath>
#include <numeric>
#include <tuple>
#include <utility>

namespace PlutoGE::render
{
    namespace
    {
        // BasicDraw::foliageCrown for a command: its crown is the mesh's bounding sphere, the same for every LOD and
        // submesh, so a tree's leaves and its impostor's cards shade around one centre.
        glm::vec4 FoliageCrown(const RenderCommand &command)
        {
            const float strength = std::isfinite(command.foliageCrownNormals)
                ? std::clamp(command.foliageCrownNormals, 0.0f, 1.0f) : 0.0f;
            if (strength <= 0.0f || !command.mesh) return glm::vec4(0.0f);
            return glm::vec4(command.mesh->GetBounds().center, strength);
        }

        // BasicDraw::foliageCrownVerticalScale: the upright ellipsoid about the crown's centre that holds the mesh's
        // submesh boxes, (horizontal / vertical semi-axis)^2. 1 (a sphere) when the submeshes carry no boxes.
        float FoliageCrownVerticalScale(const RenderCommand &command)
        {
            if (!command.mesh) return 1.0f;
            const glm::vec3 center = command.mesh->GetBounds().center;
            glm::vec3 reach{0.0f};
            for (std::size_t index = 0; index < command.mesh->GetSubmeshCount(); ++index)
            {
                const auto &submesh = command.mesh->GetSubmesh(index);
                if (!submesh.hasBoundsExtents) continue;
                reach = glm::max(reach, glm::max(glm::abs(submesh.boundsMin - center), glm::abs(submesh.boundsMax - center)));
            }
            const float horizontal = (std::max)(reach.x, reach.z);
            if (!(horizontal > 0.0f) || !(reach.y > 0.0f)) return 1.0f;
            const float ratio = horizontal / reach.y;
            return std::clamp(ratio * ratio, 1.0f / 64.0f, 64.0f);
        }

        // Whether a sampling site can take a block-compressed copy of a texture (RhiTextureCompression).
        enum class TextureUse : std::uint8_t
        {
            // The site reads the exact RGBA8 texels.
            Exact,
            // A standard material slot whose meaning the cache kind states.
            Compressible,
        };

        std::atomic_uint64_t g_nextUpscalerContextId{1};

        // An ambient volume's live sky scale and reflection occlusion strength, as
        // AmbientProbeSampling.slang reads them (AmbientProbeVolumeParameters).
        glm::vec2 AmbientVolumeSky(const scene::BakedProbeVolume &volume)
        {
            return {volume.HasLiveSky() ? volume.skyIrradianceScale : 0.0f,
                    volume.HasSkyVisibility() ? std::clamp(volume.reflectionOcclusion, 0.0f, 1.0f) : 0.0f};
        }

        // DDGI's lighting and reflection views replace the image; its probe view draws over the scene.
        bool IsDdgiTerminalView(const BasicPostProcessEffect &effect)
        {
            return DdgiViewReplacesImage(DecodeDdgiPacket(effect).debugView);
        }

        float Halton(std::uint64_t index, std::uint32_t base)
        {
            float result = 0.0f;
            float fraction = 1.0f;
            while (index != 0)
            {
                fraction /= static_cast<float>(base);
                result += fraction * static_cast<float>(index % base);
                index /= base;
            }
            return result;
        }

        std::array<float, 16> RowMajor(const glm::mat4 &matrix)
        {
            std::array<float, 16> result{};
            for (std::size_t row = 0; row < 4; ++row)
                for (std::size_t column = 0; column < 4; ++column)
                    result[row * 4 + column] = matrix[column][row];
            return result;
        }

        // The largest axis scale of a transform: a sphere of radius r it transforms fits in one of radius r * scale.
        float MaxAxisScale(const glm::mat4 &model)
        {
            return std::sqrt(std::max({glm::dot(glm::vec3(model[0]), glm::vec3(model[0])),
                                       glm::dot(glm::vec3(model[1]), glm::vec3(model[1])),
                                       glm::dot(glm::vec3(model[2]), glm::vec3(model[2]))}));
        }

        // BasicDraw::maxInstanceRadius of a rigid command: its geometry's bounding radius under its largest instance.
        float MaxInstanceRadius(const RenderCommand &command)
        {
            if (!command.mesh)
                return -1.0f;
            const float local = command.submeshIndex < command.mesh->GetSubmeshCount()
                ? command.mesh->GetSubmesh(command.submeshIndex).bounds.radius : command.mesh->GetBounds().radius;
            if (!(local > 0.0f))
                return -1.0f;
            float scale = 0.0f;
            if (command.instanceModels && !command.instanceModels->empty())
                for (const auto &model : *command.instanceModels)
                    scale = std::max(scale, MaxAxisScale(model));
            else
                scale = MaxAxisScale(command.model);
            // Swaying geometry reaches beyond its rest bounds by at most the wind's bound (FoliageWind.h).
            return (local + FoliageWindMaxDisplacement(command.foliageWind)) * scale;
        }

        // The whole mesh's triangles at each of `lodCount` LODs (a submesh without one keeps its coarsest), so every
        // submesh of a model changes detail at the same size.
        std::vector<float> MeshTrianglesPerLod(const Mesh &mesh, std::size_t lodCount)
        {
            std::vector<float> triangles(lodCount, 0.0f);
            for (std::size_t part = 0; part < mesh.GetSubmeshCount(); ++part)
            {
                const auto partLods = mesh.GetSubmeshLodCount(part);
                if (partLods == 0) continue;
                for (std::size_t lod = 0; lod < lodCount; ++lod)
                    triangles[lod] += static_cast<float>(mesh.GetSubmeshLodRange(part, std::min(lod, partLods - 1)).indexCount / 3);
            }
            return triangles;
        }

        // RenderCommand::maxShadowDistance: whether any of the command's casters lies within its producer's shadow
        // distance of the camera. Whole commands (foliage cells) are kept or dropped; the bound is conservative.
        bool WithinShadowDistance(const RenderCommand &command, const glm::vec3 &camera)
        {
            if (!(command.maxShadowDistance > 0.0f) || command.maxShadowDistance == std::numeric_limits<float>::max())
                return true;
            const float reach = command.maxShadowDistance + std::max(command.worldBounds.radius, 0.0f);
            const glm::vec3 offset = command.worldBounds.center - camera;
            if (glm::dot(offset, offset) <= reach * reach)
                return true;
            // Displacing graphs move vertices outside the bounds (ShadowPass applies the same exemption).
            const auto *graph = command.material ? command.material->ReadConfig().shaderGraphProgram.get() : nullptr;
            return graph && graph->data.header.z > 0;
        }
    }

    RhiSceneRenderer::RhiSceneRenderer() : m_cascadeRetention(std::make_unique<DirectionalShadowCascadeRetention>()) {}
    RhiSceneRenderer::~RhiSceneRenderer() = default;
    bool RhiSceneRenderer::Initialize(rhi::IRenderDevice &device, const BasicRendererShaderPackage &shaders)
    {
        Shutdown();
        auto renderer = std::make_unique<BasicRenderer>();
        if (!renderer->Initialize(device, shaders))
            return false;
        renderer->SetSubmissionLabel(m_submissionLabel);
        renderer->SetDisplayHeadroom(m_displayHeadroom);
        renderer->SetGpuInstanceCulling(m_gpuInstanceCulling);
        renderer->SetGpuInstanceBatching(m_gpuInstanceBatching);
        renderer->SetPipelineStandIns(PipelineStandInsEnabled());
        m_device = &device;
        // Weak ownership prevents cached resources outliving their device. All
        // renderers are initialized and used on the rendering thread.
        static std::unordered_map<rhi::IRenderDevice *, std::weak_ptr<TextureCache>> caches;
        std::erase_if(caches, [](const auto &entry) { return entry.second.expired(); });
        m_textureCache = caches[&device].lock();
        if (!m_textureCache)
            caches[&device] = m_textureCache = std::make_shared<TextureCache>();
        if (!m_textureCache->compression)
            m_textureCache->compression = std::make_shared<RhiTextureCompression>(device, m_textureCompressionSettings);
        if (!m_textureCache->streaming)
            m_textureCache->streaming = std::make_shared<RhiTextureStreaming>(m_textureStreamingSettings);
        *m_preparedResidency = 0;
        m_textureCache->preparedResidency.push_back(m_preparedResidency);
        m_renderer = std::move(renderer);
        if (auto prefilter = std::make_unique<BakedCapturePrefilter>(device, shaders.reflectionCapturePrefilter); prefilter->IsValid())
            m_bakedCapturePrefilter = std::move(prefilter);
        m_upscalerContextId = g_nextUpscalerContextId.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void RhiSceneRenderer::SetTextureCompression(const TextureCompressionSettings &settings)
    {
        const bool toggled = settings.enabled != m_textureCompressionSettings.enabled;
        m_textureCompressionSettings = settings;
        if (!m_textureCache || !m_device)
            return;
        // Uploads made under the old setting stay valid until re-read; toggling re-reads them all.
        if (toggled)
            InvalidateAssetCache();
        m_textureCache->compression = std::make_shared<RhiTextureCompression>(*m_device, m_textureCompressionSettings);
    }

    void RhiSceneRenderer::SetRenderingSettings(const RenderingSettings &settings)
    {
        m_renderingSettings = settings;
        // The project decides whether textures stream and their budget; the environment variables still override it.
        auto streaming = m_textureStreamingSettings;
        streaming.enabled = settings.textureStreaming;
        streaming.budgetBytes = std::uint64_t{settings.textureStreamingBudgetMB} << 20;
        SetTextureStreaming(TextureStreamingSettings::FromEnvironment(streaming));
    }

    void RhiSceneRenderer::SetTextureStreaming(const TextureStreamingSettings &settings)
    {
        m_textureStreamingSettings = settings;
        if (!m_textureCache || (m_textureCache->streaming && m_textureCache->streaming->Settings() == settings))
            return;
        const bool toggled = !m_textureCache->streaming || m_textureCache->streaming->Enabled() != settings.enabled;
        if (!toggled)
        {
            // Same textures, new budget or bias: they keep their registrations and loads in flight.
            m_textureCache->streaming->SetSettings(settings);
            return;
        }
        m_textureCache->streaming = std::make_shared<RhiTextureStreaming>(settings);
        // Turning streaming on or off re-uploads material textures: on, so they register as streamed; off, so they
        // return to the levels the resolution policy gives. Retired, not destroyed (TextureCache::retired).
        auto &cache = *m_textureCache;
        for (auto *uploads : {&cache.srgb, &cache.linear, &cache.normal})
            std::erase_if(*uploads, [&](auto &item) {
                if (item.second.keepUncompressed || !rhi::IsBlockCompressed(item.second.format))
                    return false;
                cache.retired.push_back({std::move(item.second.texture), cache.residencyRevision + 1});
                return true;
            });
        ++cache.residencyRevision;
    }

    void RhiSceneRenderer::SetDynamicResolution(const DynamicResolutionSettings &settings)
    {
        if (settings == m_dynamicResolutionSettings && (m_dynamicResolution || !settings.enabled))
            return;
        m_dynamicResolutionSettings = settings;
        SetDynamicResolutionPolicy(settings.enabled ? std::make_unique<DynamicResolutionController>(settings) : nullptr);
    }

    void RhiSceneRenderer::SetDynamicResolutionPolicy(std::unique_ptr<IDynamicResolutionPolicy> policy)
    {
        m_dynamicResolution = std::move(policy);
        m_dynamicResolutionFrames.clear();
        m_dynamicResolutionObservation = 0;
    }

    float RhiSceneRenderer::UpdateDynamicResolution()
    {
        if (!m_dynamicResolution || !m_device)
            return 1.0f;
        // Each completed submission is observed once, at the scale it was prepared with: the latest frame recorded
        // as pending at or before that submission.
        const auto timing = m_device->GetTimingStats(m_submissionLabel);
        if (timing.hasGpuResult && timing.gpuObservationId > m_dynamicResolutionObservation)
        {
            m_dynamicResolutionObservation = timing.gpuObservationId;
            float renderedScale = 0.0f;
            while (!m_dynamicResolutionFrames.empty() && m_dynamicResolutionFrames.front().first <= timing.gpuObservationId)
            {
                renderedScale = m_dynamicResolutionFrames.front().second;
                m_dynamicResolutionFrames.pop_front();
            }
            if (renderedScale > 0.0f)
                (void)m_dynamicResolution->Observe(timing.frameGpuMs, renderedScale);
        }
        const float scale = std::clamp(m_dynamicResolution->Scale(), 0.1f, 1.0f);
        constexpr std::size_t kTrackedFrames = 16;
        if (m_dynamicResolutionFrames.size() == kTrackedFrames)
            m_dynamicResolutionFrames.pop_front();
        m_dynamicResolutionFrames.emplace_back(m_device->PendingSubmission(), scale);
        return scale;
    }

    void RhiSceneRenderer::SetGpuInstanceCulling(bool enabled)
    {
        m_gpuInstanceCulling = enabled;
        if (m_renderer)
            m_renderer->SetGpuInstanceCulling(enabled);
    }

    void RhiSceneRenderer::SetGpuInstanceBatching(bool enabled)
    {
        m_gpuInstanceBatching = enabled;
        if (m_renderer)
            m_renderer->SetGpuInstanceBatching(enabled);
    }

    void RhiSceneRenderer::SetOutlines(std::span<const OutlineLayer> layers)
    {
        // Reuses the layers' entity storage across frames; Prepare looks owners up by binary search.
        std::size_t count = 0;
        for (const auto &layer : layers)
        {
            if (count == MaxOutlineLayers)
                break;
            if (layer.entities.empty())
                continue;
            if (count == m_outlineLayers.size())
                m_outlineLayers.emplace_back();
            auto &stored = m_outlineLayers[count++];
            stored.style = layer.style;
            stored.entities.assign(layer.entities.begin(), layer.entities.end());
            std::erase(stored.entities, 0u);
            std::ranges::sort(stored.entities);
            stored.entities.erase(std::unique(stored.entities.begin(), stored.entities.end()), stored.entities.end());
        }
        m_outlineLayers.resize(count);
    }

    void RhiSceneRenderer::SetSubmissionLabel(std::string label)
    {
        m_submissionLabel = std::move(label);
        if (m_renderer)
            m_renderer->SetSubmissionLabel(m_submissionLabel);
    }

    void RhiSceneRenderer::ReuseSkinningForFrame(const RhiSceneRenderer &source)
    {
        if (this == &source || !m_device || m_device != source.m_device || source.m_skinningFrame == 0)
            throw std::invalid_argument("Skinning reuse requires a rendered source on the same device");
        m_skinningCache = source.m_skinningCache;
        m_borrowedSkinningCache = true;
        m_reusedSkinningFrame = std::pair{source.m_skinningFrame, source.m_skinningHistoryEpoch};
    }

    void RhiSceneRenderer::ApplyTextureResolution(const TextureResolutionPolicy &policy)
    {
        if (!m_textureCache || m_textureCache->resolution == policy)
            return;
        auto &cache = *m_textureCache;
        cache.resolution = policy;
        // Retired, not destroyed: renderers sharing the device may still hold them (TextureCache::retired).
        for (auto *uploads : {&cache.srgb, &cache.linear, &cache.normal})
            std::erase_if(*uploads, [&](auto &item) {
                if (item.second.keepUncompressed)
                    return false;
                cache.retired.push_back({std::move(item.second.texture), cache.residencyRevision + 1});
                return true;
            });
        ++cache.residencyRevision;
    }

    void RhiSceneRenderer::InvalidateAssetCache()
    {
        if (m_normalMipJob.valid())
            m_normalMipJob.wait();
        m_normalMipJob = {};
        m_pendingNormalSource = nullptr;
        if (m_textureCache)
        {
            m_textureCache->srgb.clear();
            m_textureCache->linear.clear();
            m_textureCache->normal.clear();
            m_textureCache->means.clear();
            m_textureCache->versions.clear();
            ++m_textureCache->residencyRevision;
            m_impostors.clear();
        }
        if (m_drawPreparation)
            m_drawPreparation->Reset();
        m_iblCaptures.clear();
        m_diffuseProbeAtlas = {};
        m_diffuseProbeScene = nullptr;
        m_adaptiveProbeIndex = {};
        m_adaptiveProbeData = {};
        m_adaptiveProbeSource.reset();
        m_meshes.clear();
        m_skinningCache = std::make_shared<SkinningCache>();
        m_reusedSkinningFrame.reset();
        m_borrowedSkinningCache = false;
    }

    void RhiSceneRenderer::UploadAdaptiveProbeVolume(const scene::Scene *scene, BasicLighting &lighting)
    {
        lighting.adaptiveProbeIndex = {};
        lighting.adaptiveProbeData = {};
        lighting.adaptiveProbe = {};
        const auto *component = scene ? scene->GetActiveAdaptiveProbeVolume() : nullptr;
        if (!component)
            return;
        const auto &volume = component->GetBakedVolume();
        if (volume != m_adaptiveProbeSource)
        {
            m_adaptiveProbeSource = volume;
            m_adaptiveProbeIndex = {};
            m_adaptiveProbeData = {};
            m_adaptiveProbeFailed = true;
            // Index words and probes go in rows of at most 4096 (AdaptiveProbeSampling.slang), within the 16384 rows
            // every Vulkan device samples.
            constexpr std::uint32_t RowWidth = 4096, MaxRows = 16384;
            const auto index = scene::BuildAdaptiveProbeIndex(*volume);
            const std::size_t probes = volume->ProbeCount();
            const std::size_t indexRows = (index.words.size() + RowWidth - 1) / RowWidth;
            const std::uint32_t dataWidth = static_cast<std::uint32_t>(std::min<std::size_t>(probes, RowWidth));
            const std::size_t dataRows = dataWidth ? (probes + dataWidth - 1) / dataWidth * scene::kAdaptiveProbeTexels : 0;
            if (index.words.empty() || probes == 0 || indexRows > MaxRows || dataRows > MaxRows)
            {
                std::cerr << "Adaptive probe volume of " << probes
                          << " probes does not fit the renderer's textures; it is not drawn.\n";
                return;
            }
            const std::uint32_t indexWidth = static_cast<std::uint32_t>(std::min<std::size_t>(index.words.size(), RowWidth));
            std::vector<std::uint32_t> words(index.words);
            words.resize(indexRows * indexWidth, 0xFFFFFFFFu);
            rhi::TextureDescriptor indexDescriptor{indexWidth, static_cast<std::uint32_t>(indexRows), rhi::Format::R32Uint,
                                                   rhi::TextureUsage::Sampled, "Adaptive probe volume index"};
            // A probe's texels form a column: x = probe % width, y = probe / width * texels + texel.
            constexpr std::size_t Texels = scene::kAdaptiveProbeTexels;
            std::vector<std::uint16_t> texels(static_cast<std::size_t>(dataWidth) * dataRows * 4, 0);
            for (std::size_t probe = 0; probe < probes; ++probe)
                for (std::size_t texel = 0; texel < Texels; ++texel)
                {
                    const std::size_t row = probe / dataWidth * Texels + texel;
                    std::copy_n(volume->probeTexels.begin() + static_cast<std::ptrdiff_t>((probe * Texels + texel) * 4), 4,
                                texels.begin() + static_cast<std::ptrdiff_t>((row * dataWidth + probe % dataWidth) * 4));
                }
            // Without baked sky visibility the probes read as open sky (share 1, no gradient), so fog keeps the frame's
            // sky light (FogAmbientVolumes.slang). Surfaces ignore it: their live sky and occlusion lanes are 0 then.
            if (!volume->hasSkyVisibility)
                for (std::size_t probe = 0; probe < probes; ++probe)
                    for (std::size_t texel = 0; texel < 4; ++texel)
                    {
                        const std::size_t row = probe / dataWidth * Texels + texel;
                        texels[(row * dataWidth + probe % dataWidth) * 4 + 3] = texel == 0 ? 0x3C00 : 0; // half 1, 0
                    }
            rhi::TextureDescriptor dataDescriptor{dataWidth, static_cast<std::uint32_t>(dataRows),
                                                  rhi::Format::R16G16B16A16Float, rhi::TextureUsage::Sampled,
                                                  "Adaptive probe volume data"};
            m_adaptiveProbeIndex = rhi::Texture(*m_device, m_device->CreateTexture(indexDescriptor,
                                                                                    std::as_bytes(std::span(words))));
            m_adaptiveProbeData = rhi::Texture(*m_device, m_device->CreateTexture(dataDescriptor,
                                                                                   std::as_bytes(std::span(texels))));
            m_adaptiveProbeLanes[0] = glm::vec4(volume->origin, volume->spacing);
            m_adaptiveProbeLanes[1] = glm::vec4(glm::vec3(volume->topResolution), static_cast<float>(volume->TopLattice()));
            m_adaptiveProbeLanes[2] = glm::vec4(std::bit_cast<float>(dataWidth), std::bit_cast<float>(index.bricksBase),
                                                0.0f, 0.0f);
            m_adaptiveProbeFailed = false;
        }
        if (m_adaptiveProbeFailed || !m_adaptiveProbeIndex || !m_adaptiveProbeData)
            return;
        lighting.adaptiveProbeIndex = m_adaptiveProbeIndex.Get();
        lighting.adaptiveProbeData = m_adaptiveProbeData.Get();
        lighting.adaptiveProbe = m_adaptiveProbeLanes;
        // As AmbientVolumeSky: the live sky only where the bake left it out, reflection occlusion only with visibility.
        lighting.adaptiveProbe[2].z = volume->hasSkyVisibility && volume->skyIrradianceScale > 0.0f
            ? volume->skyIrradianceScale : 0.0f;
        lighting.adaptiveProbe[2].w = volume->hasSkyVisibility
            ? std::clamp(component->GetReflectionOcclusion(), 0.0f, 1.0f) : 0.0f;
        lighting.adaptiveProbe[3] = glm::vec4(volume->size, std::max(component->GetBlendDistance(), 0.0f));
        lighting.diffuseProbeReflections = lighting.diffuseProbeReflections || lighting.adaptiveProbe[2].w > 0.0f;
    }

    void RhiSceneRenderer::Shutdown()
    {
        m_drawPreparation.reset();
        m_realtimeReflectionCaptures.reset();
        m_bakedCapturePrefilter.reset();
        m_skinningExecutor.reset();
        m_particleDraws.clear();
        m_orderedParticleDraws.clear();
        m_particleInstanceKeys.clear();
        m_sortedParticles.clear();
        if (m_device && m_upscalerContextId != 0)
            m_device->ReleaseTemporalUpscalerContext(m_upscalerContextId);
        m_iblCaptures.clear();
        m_diffuseProbeAtlas = {};
        m_diffuseProbeScene = nullptr;
        m_adaptiveProbeIndex = {};
        m_adaptiveProbeData = {};
        m_adaptiveProbeSource.reset();
        m_meshes.clear();
        m_skinningCache = std::make_shared<SkinningCache>();
        m_reusedSkinningFrame.reset();
        m_borrowedSkinningCache = false;
        m_textureCache.reset();
        m_impostors.clear();
        // The worker owns its pixels and never touches scene or GPU objects.
        m_normalMipJob = {};
        m_pendingNormalSource = nullptr;
        if (m_renderer)
            m_renderer->Shutdown();
        m_renderer.reset();
        m_device = nullptr;
        m_sceneCommandCount = 0;
        m_drawCount = 0;
        m_temporalFrameIndex = 0;
        m_previousTemporalJitterNdc = glm::vec2(0.0f);
        m_previousUpscalerViewProjection = glm::mat4(1.0f);
        m_previousRenderSize = {};
        m_previousOutputSize = {};
        m_previousMaximumRenderSize = {};
        m_dynamicResolutionFrames.clear();
        m_dynamicResolutionObservation = 0;
        m_upscalerHistoryValid = false;
        m_upscalerStatus = {};
        m_upscalerContextId = 0;
    }

    void RhiSceneRenderer::UploadLightmapAtlas(const scene::Scene *scene, BasicLighting &lighting)
    {
        auto &baked = lighting.bakedLighting;
        const auto *component = scene && baked.active ? scene->GetBakedLighting() : nullptr;
        if (!component || !component->IsActive())
        {
            baked.active = false;
            baked.atlas = {};
            return;
        }
        // Every page resident now, the scene's and its loaded streamed sections' (BakedLightingComponent::
        // GetResidency), in one texture array: no binding per page or layer (LightmapSampling.slang
        // lightmapLayerCoordinate). Sections streaming in and out rewrite only their own slots.
        const auto &residency = component->GetResidency();
        if (!residency.IsValid())
        {
            // Nothing resident (every lightmapped draw is in a section not loaded): no draw samples the atlas.
            baked.atlas = {};
            return;
        }
        const std::uint32_t layerCount = static_cast<std::uint32_t>(residency.layers.size());
        const bool changed = !m_lightmapAtlas || m_lightmapScene != scene || m_lightmapRevision != component->GetResidencyRevision();
        if (changed)
        {
            const bool sameShape = m_lightmapAtlas && m_lightmapScene == scene && m_lightmapSize == glm::uvec2(residency.width, residency.height) &&
                                   m_lightmapLayers == residency.layers;
            // Keep the texture while it holds every slot and at most twice as many: a section streaming out does not
            // re-create it, a large one does.
            const std::size_t slots = residency.slots.size();
            bool rebuilt = !(sameShape && m_lightmapSlotSerials.size() >= slots && m_lightmapSlotSerials.size() <= std::max<std::size_t>(slots * 2, 1));
            // Changed slots are written from here on, a band per frame for sections' (WriteLightmapSlots).
            m_lightmapSlotsPending = true;
            if (rebuilt && m_lightmapRowWrites)
            {
                // Grown (a section streamed in) or shrunk: a new texture with room to spare, every slot written into it
                // again. Slots the old texture held completely are in use, so they are written whole this frame; the
                // new ones, which nothing reads yet, a band at a time.
                m_lightmapHeldSerials = sameShape ? std::move(m_lightmapSlotSerials) : std::vector<std::uint64_t>{};
                const std::size_t capacity = std::min<std::size_t>(std::bit_ceil(std::max<std::size_t>(slots, 1)),
                                                                   LightmapUploadLedger::kSlots);
                m_lightmapSlotSerials.assign(std::max(capacity, slots), 0);
                rhi::TextureDescriptor descriptor;
                descriptor.width = residency.width;
                descriptor.height = residency.height;
                descriptor.arrayLayers = layerCount * static_cast<std::uint32_t>(m_lightmapSlotSerials.size());
                descriptor.format = rhi::Format::R16G16B16A16Float;
                // No mips: charts are padded for bilinear reads at full resolution only.
                descriptor.mipLevels = 1;
                descriptor.debugName = "Lightmap atlas";
                m_lightmapAtlas = rhi::Texture(*m_device, m_device->CreateTexture(descriptor));
                m_lightmapSize = {residency.width, residency.height};
                m_lightmapLayers = residency.layers;
                m_lightmapUpload = {};
            }
            else if (rebuilt)
            {
                // A backend that cannot write slots in place: every slot in the new texture's initial data.
                std::vector<std::uint16_t> texels;
                texels.reserve(residency.SliceValues() * layerCount * slots);
                m_lightmapSlotSerials.assign(slots, 0);
                for (std::uint32_t slot = 0; slot < slots; ++slot)
                {
                    const auto slotTexels = StackLightmapSlot(residency, slot);
                    texels.insert(texels.end(), slotTexels.begin(), slotTexels.end());
                    m_lightmapSlotSerials[slot] = residency.slots[slot].serial;
                }
                rhi::TextureDescriptor descriptor;
                descriptor.width = residency.width;
                descriptor.height = residency.height;
                descriptor.arrayLayers = layerCount * static_cast<std::uint32_t>(slots);
                descriptor.format = rhi::Format::R16G16B16A16Float;
                descriptor.mipLevels = 1;
                descriptor.debugName = "Lightmap atlas";
                m_lightmapAtlas = rhi::Texture(*m_device, m_device->CreateTexture(descriptor, std::as_bytes(std::span(texels))));
                m_lightmapSize = {residency.width, residency.height};
                m_lightmapLayers = residency.layers;
                m_lightmapUpload = {};
                m_lightmapSlotsPending = false;
                // Created with every slot's texels: frames from now on read them (the upload is ordered before them).
                if (residency.uploads)
                    for (std::uint32_t slot = 0; slot < slots; ++slot)
                        residency.uploads->MarkUploaded(slot, residency.slots[slot].serial);
            }
            m_lightmapLayerCount = layerCount;
            m_lightmapSkyVisibilityLayer = residency.LayerIndex(LightmapEncoding::SkyVisibility);
            m_lightmapDirectionalityLayer = residency.LayerIndex(LightmapEncoding::Directionality);
            m_lightmapScene = scene;
            m_lightmapRevision = component->GetResidencyRevision();
        }
        if (m_lightmapSlotsPending && !WriteLightmapSlots(residency))
        {
            // The backend cannot write slots in place: the texture is re-created with every slot next frame (this
            // one keeps the old texture bound; draws reading a changed slot are a frame late).
            m_lightmapRowWrites = false;
            m_lightmapSlotSerials.clear();
            m_lightmapRevision = 0;
            m_lightmapSlotsPending = false;
        }
        baked.atlas = m_lightmapAtlas.Get();
        baked.layerCount = m_lightmapLayerCount;
        baked.skyVisibilityLayer = m_lightmapSkyVisibilityLayer;
        baked.directionalityLayer = m_lightmapDirectionalityLayer;
    }

    // Writes the slots whose pages changed, without waiting for the GPU (WriteTextureLayerRows): frames already submitted
    // read the old texels, later ones the new. The scene's own pages are written whole at once, since their draws
    // already use them; a streamed section's a band of rows per frame (about 16 MB), so a large section does not stall
    // the frame it loads in. Its draws use the slot only once it is complete: the ledger tells the scene, which loads the
    // section's entities, or gives them their rects, then (BakedLightingComponent::IsSectionUploaded). False when the
    // backend cannot write rows of an array.
    void RhiSceneRenderer::SelectResidentCaptures(const scene::Scene *scene, const CameraData &cameraData,
                                                  const BasicLighting &lighting)
    {
        // The captures nearest the camera (distance to their boxes, 0 inside) among those with faces to show, at most
        // as many as a frame holds, kept in the scene's order: most specific first, the order the shaders blend them
        // in. Chosen before draws are built so that reflection previews can name a capture by its scene index.
        m_residentCaptures.clear();
        m_residentCaptureIndices.clear();
        ++m_captureFrame;
        // Baked atlases outlive their residency for a while, so a capture at the edge of the set does not rebuild each
        // time it returns; their source texture's end frees them at once.
        std::erase_if(m_iblCaptures, [&](const auto &entry) {
            return entry.second.version.lifetime.expired() || m_captureFrame - entry.second.lastResident > CaptureRetainFrames;
        });
        if (!scene || !lighting.localIblEnabled) return;
        const auto &sceneCaptures = scene->GetIblCaptureVolumes();
        const glm::vec3 viewer(glm::inverse(cameraData.view)[3]);
        std::vector<std::pair<float, std::size_t>> nearest;
        nearest.reserve(sceneCaptures.size());
        for (std::size_t candidate = 0; candidate < sceneCaptures.size(); ++candidate)
        {
            const auto &capture = sceneCaptures[candidate];
            if (!capture.IsValid()) continue;
            if (capture.realtime)
            {
                // Rendered by RealtimeReflectionCaptures before this frame; absent until every face exists.
                if (!m_realtimeReflectionCaptures || !m_realtimeReflectionCaptures->Find(capture.realtime->source)) continue;
            }
            else
            {
                const auto *source = capture.environmentMapTexture;
                const int resolution = source ? source->GetWidth() : 0;
                if (resolution <= 0 || source->GetHeight() != resolution ||
                    source->GetCubemapPixels().size() != static_cast<std::size_t>(resolution) * resolution * 24) continue;
            }
            nearest.emplace_back(glm::distance(viewer, glm::clamp(viewer, capture.origin, capture.origin + capture.size)), candidate);
        }
        constexpr std::size_t kResident = PLUTO_MAX_IBL_CAPTURES;
        if (nearest.size() > kResident)
        {
            std::ranges::nth_element(nearest, nearest.begin() + kResident);
            nearest.resize(kResident);
        }
        std::ranges::sort(nearest, {}, &std::pair<float, std::size_t>::second);
        m_residentCaptureIndices.assign(sceneCaptures.size(), -1);
        for (const auto &[distance, candidate] : nearest)
        {
            m_residentCaptureIndices[candidate] = static_cast<int>(m_residentCaptures.size());
            m_residentCaptures.push_back(candidate);
            if (const auto *source = sceneCaptures[candidate].environmentMapTexture; source && !sceneCaptures[candidate].realtime)
                m_iblCaptures[source].lastResident = m_captureFrame;
        }
    }

    bool RhiSceneRenderer::IsBakedCaptureCurrent(const CachedIblCapture &cached, const Texture &source) const
    {
        return cached.atlas && cached.version.identity == source.GetIdentity() &&
               cached.version.revision == source.GetContentRevision() && !cached.version.lifetime.expired();
    }

    bool RhiSceneRenderer::BuildBakedCapture(const Texture &sourceTexture, CachedIblCapture &cached, rhi::ICommandContext *commands)
    {
        const auto *source = &sourceTexture;
        const auto pixels = source->GetCubemapPixels();
        const int resolution = source->GetWidth();
        if (resolution <= 0 || source->GetHeight() != resolution ||
            pixels.size() != static_cast<std::size_t>(resolution) * resolution * 24)
            return false;
        cached.irradiance = {};
        double totalWeight = 0;
        const int step = std::max(resolution / 64, 1);
        for (int face = 0; face < 6; ++face)
            for (int y = 0; y < resolution; y += step)
                for (int x = 0; x < resolution; x += step)
                {
                    const int blockWidth = std::min(step, resolution - x);
                    const int blockHeight = std::min(step, resolution - y);
                    const float u = (x + blockWidth * 0.5f) * 2.0f / resolution - 1.0f;
                    const float v = (y + blockHeight * 0.5f) * 2.0f / resolution - 1.0f;
                    const glm::vec3 directions[] = {{1,-v,-u},{-1,-v,u},{u,1,v},{u,-1,-v},{u,-v,1},{-u,-v,-1}};
                    const auto d = glm::normalize(directions[face]);
                    const float weight = static_cast<float>(blockWidth * blockHeight) / std::pow(1 + u*u + v*v, 1.5f);
                    totalWeight += weight;
                    const auto offset = ((static_cast<std::size_t>(face) * resolution + y + blockHeight / 2) * resolution + x + blockWidth / 2) * 4;
                    const glm::vec3 color = glm::max(glm::vec3(pixels[offset], pixels[offset+1], pixels[offset+2]), glm::vec3(0));
                    const float basis[] = {0.282095f, 0.488603f*d.y, 0.488603f*d.z, 0.488603f*d.x,
                        1.092548f*d.x*d.y, 1.092548f*d.y*d.z, 0.315392f*(3*d.z*d.z-1),
                        1.092548f*d.x*d.z, 0.546274f*(d.x*d.x-d.y*d.y)};
                    for (int coefficient = 0; coefficient < 9; ++coefficient)
                        cached.irradiance[coefficient] += glm::vec4(color * (basis[coefficient] * weight), 0);
                }
        for (int coefficient = 0; coefficient < 9; ++coefficient)
            cached.irradiance[coefficient] *= static_cast<float>(12.566370614359 / totalWeight) *
                (coefficient == 0 ? 3.14159265f : coefficient < 4 ? 2.0943951f : 0.78539816f);
        rhi::TextureDescriptor descriptor;
        unsigned atlasResolution = 1;
        while (atlasResolution < static_cast<unsigned>(resolution)) atlasResolution *= 2;
        descriptor.width = atlasResolution * 2;
        descriptor.height = atlasResolution * 6;
        descriptor.format = rhi::Format::R32G32B32A32Float;
        descriptor.debugName = "Local IBL GGX roughness atlas";
        descriptor.mipLevels = 1;
        // Each face must start on a mip-aligned boundary, including authored non-power-of-two captures.
        std::vector<float> resampled;
        std::span<const float> atlasPixels = pixels;
        if (atlasResolution != static_cast<unsigned>(resolution))
        {
            resampled.resize(static_cast<std::size_t>(atlasResolution) * atlasResolution * 24);
            for (unsigned face = 0; face < 6; ++face)
                for (unsigned y = 0; y < atlasResolution; ++y)
                    for (unsigned x = 0; x < atlasResolution; ++x)
                    {
                        const float sx = (x + 0.5f) * resolution / atlasResolution - 0.5f;
                        const float sy = (y + 0.5f) * resolution / atlasResolution - 0.5f;
                        const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
                        const float tx = sx - x0, ty = sy - y0;
                        const auto sample = [&](int px, int py, unsigned c) {
                            return pixels[((static_cast<std::size_t>(face) * resolution + std::clamp(py, 0, resolution-1)) * resolution + std::clamp(px, 0, resolution-1)) * 4 + c];
                        };
                        for (unsigned c = 0; c < 4; ++c)
                            resampled[((static_cast<std::size_t>(face) * atlasResolution + y) * atlasResolution + x) * 4 + c] =
                                glm::mix(glm::mix(sample(x0,y0,c), sample(x0+1,y0,c), tx),
                                         glm::mix(sample(x0,y0+1,c), sample(x0+1,y0+1,c), tx), ty);
                    }
            atlasPixels = resampled;
        }
        if (commands && m_bakedCapturePrefilter)
        {
            // RGBA16F, half the CPU atlas' memory; the GPU pass and BuildIblPrefilterAtlas agree (--ibl-only).
            auto atlas = m_bakedCapturePrefilter->Prefilter(*commands, atlasPixels, atlasResolution);
            if (!atlas)
                return false;
            cached.atlas = std::move(atlas);
        }
        else
        {
            const auto filtered = BuildIblPrefilterAtlas(atlasPixels, atlasResolution);
            cached.atlas = rhi::Texture(*m_device, m_device->CreateTexture(descriptor, std::as_bytes(std::span(filtered))));
        }
        cached.resolution = atlasResolution;
        cached.serial = ++m_captureSerial;
        cached.version = {source->GetLifetimeToken(), source->GetIdentity(), source->GetContentRevision()};
        return true;
    }

    bool RhiSceneRenderer::WriteLightmapSlots(const LightmapResidency &residency)
    {
        constexpr std::size_t kBandBytes = std::size_t(16) << 20;
        const std::uint32_t layerCount = static_cast<std::uint32_t>(residency.layers.size());
        const std::size_t rowBytes = std::size_t(residency.width) * 4u * sizeof(std::uint16_t);
        std::size_t budget = kBandBytes;
        for (std::uint32_t slot = 0; slot < residency.slots.size() && slot < m_lightmapSlotSerials.size(); ++slot)
        {
            const auto &resident = residency.slots[slot];
            if (m_lightmapSlotSerials[slot] == resident.serial)
                continue;
            if (!resident.atlas)
            {
                // A free slot: no rect points into it, whatever it still holds.
                m_lightmapSlotSerials[slot] = resident.serial;
                continue;
            }
            const bool whole = slot < residency.ownSlots ||
                               (slot < m_lightmapHeldSerials.size() && m_lightmapHeldSerials[slot] == resident.serial);
            if (!whole && budget == 0)
                return true;
            auto &upload = m_lightmapUpload;
            if (upload.slot != slot || upload.serial != resident.serial)
                upload = {slot, resident.serial, 0, 0};
            while (upload.layer < layerCount && (whole || budget > 0))
            {
                const std::uint32_t rows = whole ? residency.height - upload.row
                    : std::min<std::uint32_t>(residency.height - upload.row,
                                              static_cast<std::uint32_t>(std::max<std::size_t>(1, budget / rowBytes)));
                m_lightmapRows.resize(std::size_t(residency.width) * 4u * rows);
                LightmapSlotRows(residency, slot, upload.layer, upload.row, rows, m_lightmapRows.data());
                if (!m_device->WriteTextureLayerRows(m_lightmapAtlas.Get(), slot * layerCount + upload.layer, upload.row, rows,
                                                     std::as_bytes(std::span(m_lightmapRows))))
                    return false;
                // Slots in use are written whole whatever the budget; it paces only the streamed bands.
                if (!whole)
                    budget -= std::min(budget, rows * rowBytes);
                upload.row += rows;
                if (upload.row == residency.height)
                {
                    upload.row = 0;
                    ++upload.layer;
                }
            }
            if (upload.layer < layerCount)
                return true; // out of budget mid-slot: next frame carries on
            m_lightmapSlotSerials[slot] = resident.serial;
            upload = {};
            if (residency.uploads)
                residency.uploads->MarkUploaded(slot, resident.serial);
        }
        m_lightmapSlotsPending = false;
        m_lightmapHeldSerials.clear();
        if (m_lightmapRows.capacity() > (std::size_t(4) << 20))
            std::vector<std::uint16_t>{}.swap(m_lightmapRows);
        return true;
    }

    std::optional<RhiSceneRenderer::PreparedFrame> RhiSceneRenderer::PrepareView(std::uint32_t width, std::uint32_t height, const CameraData &cameraData,
                                  const BasicLighting &sourceLighting, RenderCommandView commands,
                                  RenderCommandView shadowCommands,
                                  std::span<IPostProcessEffect *const> postProcessEffects,
                                  std::span<const BasicPostProcessEffect> atmosphereEffects,
                                  const TexturePixelReader &texturePixelReader, PostProcessDebugView debugView,
                                  bool submit, const scene::Scene *scene,
                                  std::optional<std::span<scene::Light *const>> lights,
                                  const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve, bool linearOutput,
                                  std::optional<glm::vec2> sharedClipJitter,
                                  BasicRenderer::RecordingMode recordingMode)
    {
        // Shadow-only commands cast shadows (and stay in GI's scene list) but no camera pass draws them. Without a
        // separate shadow list the camera's list is the shadow list, so keep it whole for shadows first.
        if (shadowCommands.empty())
            shadowCommands = commands;
        commands = m_cameraCommands.Select(commands);
        BasicLighting effectiveLighting = sourceLighting;
        m_graphicsQuality.Apply(effectiveLighting);
        m_renderingSettings.Apply(effectiveLighting);
        const auto &lighting = effectiveLighting;
        // A tag-filtered view supplies its own lights; otherwise every scene light applies.
        std::vector<scene::Light *> allSceneLights;
        if (!lights && scene)
            allSceneLights = scene->GetLights();
        const std::span<scene::Light *const> sceneLights = lights ? *lights : std::span<scene::Light *const>(allSceneLights);
        const bool hasSceneLights = scene || lights;
        core::CpuScope renderScope("RHI.Scene", core::CpuCategory::Rendering);
        core::CpuScope translationScope("Command translation", core::CpuCategory::Rendering);
        const auto totalStart = std::chrono::steady_clock::now();
        const auto millisecondsBetween = [](const auto start, const auto end)
        {
            return std::chrono::duration<float, std::milli>(end - start).count();
        };
        m_timingStats = {};
        // Consumed by this Render only, including early exits.
        const auto reusedShadowReceivers = std::exchange(m_reusedShadowReceivers, {});
        const bool reuseDirectionalShadows = reusedShadowReceivers && lighting.shadowsEnabled &&
            lighting.shadowMethod == ShadowMethod::Virtual && reusedShadowReceivers.MatchesLight(lighting.directionalDirection);
        if (!m_renderer || !m_device || width == 0 || height == 0)
            return std::nullopt;
        m_renderer->SetTransparentBackground(m_transparentBackground);
        if (reuseDirectionalShadows)
            m_renderer->ReuseDirectionalShadowsForFrame(reusedShadowReceivers);
        const rhi::Extent2D outputSize{width, height};
        const bool temporalUpscalerRequested = m_upscalerOptions.technology != rhi::TemporalUpscaler::None;
        const bool orthographic = std::abs(cameraData.projection[3][3]) > 0.5f;
        auto upscalerSupport = temporalUpscalerRequested
                                   ? m_device->GetTemporalUpscalerSupport(m_upscalerOptions.technology)
                                   : rhi::TemporalUpscalerSupport{};
        if (upscalerSupport.supported && orthographic &&
            !rhi::SupportsOrthographicProjection(m_upscalerOptions.technology))
            upscalerSupport = {false, "FSR 3.1 does not support orthographic cameras; rendering at native resolution"};
        const bool useTemporalUpscaler = temporalUpscalerRequested && upscalerSupport.supported;
        // The size before dynamic resolution; the scale only ever lowers it.
        // Views resolved by native TAA render at the quality tier's Render Scale, which TAA upsamples to the output.
        const bool nativeTaa = !useTemporalUpscaler && std::ranges::any_of(postProcessEffects, [](const auto *effect)
            { return effect && effect->IsEnabled() && effect->GetTypeName() == "TAA"; });
        const float renderScale = nativeTaa && !linearOutput ? m_graphicsQuality.RenderScale() : 1.0f;
        const rhi::Extent2D maximumRenderSize = useTemporalUpscaler
            ? m_device->GetOptimalRenderSize(m_upscalerOptions, outputSize)
            : renderScale < 1.0f ? rhi::Extent2D{ScaledRenderExtent(outputSize.width, renderScale, 2),
                                                 ScaledRenderExtent(outputSize.height, renderScale, 2)}
                                 : outputSize;
        if (maximumRenderSize.width == 0 || maximumRenderSize.height == 0)
            return std::nullopt;
        const float dynamicScale = UpdateDynamicResolution();
        const rhi::Extent2D renderSize{ScaledRenderExtent(maximumRenderSize.width, dynamicScale, 2),
                                       ScaledRenderExtent(maximumRenderSize.height, dynamicScale, 2)};
        m_timingStats.dynamicResolutionScale = dynamicScale;
        m_timingStats.renderWidth = renderSize.width;
        m_timingStats.renderHeight = renderSize.height;
        m_timingStats.outputWidth = outputSize.width;
        m_timingStats.outputHeight = outputSize.height;
        m_upscalerStatus = {
            .options = m_upscalerOptions,
            .renderSize = renderSize,
            .outputSize = outputSize,
            .requested = temporalUpscalerRequested,
            .active = false,
            .reason = useTemporalUpscaler ? std::string{} : upscalerSupport.reason,
        };
        const bool projectionChanged = orthographic != m_previousUpscalerOrthographic;
        m_previousUpscalerOrthographic = orthographic;
        // A temporal upscaler keeps its output-resolution history while dynamic resolution moves the render size
        // below the same maximum; everything else at render resolution restarts. Without an upscaler any render
        // size change restarts every history, as a resize always has.
        const bool renderSizeChanged = renderSize != m_previousRenderSize;
        const bool resolutionChanged = maximumRenderSize != m_previousMaximumRenderSize ||
            outputSize != m_previousOutputSize || projectionChanged || (renderSizeChanged && !useTemporalUpscaler);
        m_previousMaximumRenderSize = maximumRenderSize;
        if (resolutionChanged)
            ResetTemporalHistory();
        else if (renderSizeChanged)
            m_renderer->ResetTemporalHistory();
        auto effectiveUpscaler = m_upscalerOptions;
        if (!useTemporalUpscaler)
            effectiveUpscaler.technology = rhi::TemporalUpscaler::None;
        m_renderer->SetTemporalUpscalerOptions(effectiveUpscaler);
        if (!m_renderer->Resize(renderSize.width, renderSize.height, outputSize.width, outputSize.height))
            return std::nullopt;
        width = renderSize.width;
        height = renderSize.height;
        m_timingStats.translationPreparationMs = millisecondsBetween(totalStart, std::chrono::steady_clock::now());

        m_sceneCommandCount = commands.size();
        if (m_reusedSkinningFrame)
        {
            std::tie(m_skinningFrame, m_skinningHistoryEpoch) = *m_reusedSkinningFrame;
            m_reusedSkinningFrame.reset();
        }
        else
        {
            if (m_borrowedSkinningCache)
            {
                m_skinningCache = std::make_shared<SkinningCache>();
                m_borrowedSkinningCache = false;
            }
            ++m_skinningFrame;
        }
        auto &m_skinnedMeshes = m_skinningCache->meshes;
        std::erase_if(m_skinningCache->shadowBounds, [](const auto &entry) { return entry.second.lifetime.expired(); });
        if (!m_drawPreparation)
            m_drawPreparation = std::make_unique<RhiDrawPreparationCache>();
        auto &preparation = *m_drawPreparation;
        ++m_preparationFrame;
        preparation.BeginFrame(m_preparationFrame);
        std::erase_if(m_meshes, [&](const auto &entry) {
            if (!entry.second.lifetime.expired() && entry.second.contentRevision == entry.first->GetContentRevision()) return false;
            preparation.InvalidateMesh(entry.first);
            return true;
        });
        std::erase_if(preparation.materials,
                      [&](const auto &entry) { return entry.second.frame + 2 < m_preparationFrame; });
        // Retain offscreen poses briefly, but do not accumulate destroyed
        // animators indefinitely in scenes that spawn disposable characters.
        for (auto model = m_skinnedMeshes.begin(); model != m_skinnedMeshes.end(); )
        {
            std::erase_if(model->second, [&](const auto &entry) { return entry.second.lifetime.expired() || m_skinningFrame - entry.second.lastFrame > 120; });
            if (model->second.empty()) model = m_skinnedMeshes.erase(model);
            else ++model;
        }

        if (m_pendingTextureResolution)
        {
            ApplyTextureResolution(*m_pendingTextureResolution);
            m_pendingTextureResolution.reset();
        }
        // Revisions are checked without reading texture pixels. Remove expired
        // keys before dereferencing them; identity also handles address reuse.
        m_textureCache->terrainLayers.Collect();
        // A texture changed only by region updates (painted weight maps) is patched in place: its handles, and the
        // materials prepared with them, stay valid. Normal maps keep CPU-built mips, so they are re-uploaded whole.
        const auto patchUploaded = [&](const Texture &source, std::uint64_t revision) {
            if (m_textureCache->normal.contains(&source))
                return false;
            const auto rect = source.GetChangedRectSince(revision);
            if (!rect)
                return false;
            if (rect->Empty())
                return true;
            const auto acquired = source.AcquireRgba8Pixels();
            if (!acquired || acquired->size() != static_cast<std::size_t>(source.GetWidth()) * source.GetHeight() * 4)
                return false;
            const auto &pixels = *acquired;
            const std::size_t row = static_cast<std::size_t>(rect->width) * 4;
            std::vector<std::byte> region(row * rect->height);
            for (int y = 0; y < rect->height; ++y)
                std::memcpy(region.data() + y * row,
                            pixels.data() + (static_cast<std::size_t>(rect->y + y) * source.GetWidth() + rect->x) * 4, row);
            const rhi::TextureRegion target{static_cast<std::uint32_t>(rect->x), static_cast<std::uint32_t>(rect->y),
                                            static_cast<std::uint32_t>(rect->width), static_cast<std::uint32_t>(rect->height)};
            // An upload without its largest levels (TextureResolutionPolicy) is not at the source's size: upload it again.
            for (auto *cache : {&m_textureCache->srgb, &m_textureCache->linear})
                if (const auto found = cache->find(&source); found != cache->end() && found->second.droppedLevels > 0)
                    return false;
            for (auto *cache : {&m_textureCache->srgb, &m_textureCache->linear})
                if (const auto found = cache->find(&source); found != cache->end() && !m_device->UpdateTexture(found->second.Get(), target, region))
                    return false;
            return true;
        };
        std::erase_if(m_textureCache->versions, [&](auto &item) {
            const auto *source = item.first;
            auto &version = item.second;
            if (!version.lifetime.expired() && version.identity == source->GetIdentity())
            {
                if (version.revision == source->GetContentRevision())
                    return false;
                if (patchUploaded(*source, version.revision))
                {
                    version.revision = source->GetContentRevision();
                    return false;
                }
            }
            m_textureCache->srgb.erase(source); m_textureCache->linear.erase(source); m_textureCache->normal.erase(source);
            m_textureCache->means.erase(source);
            ++m_textureCache->residencyRevision;
            return true;
        });
        // Material uploads take the device's texture resolution (TextureResolutionPolicy); exact uses keep every level.
        const auto dropMaterialLevels = [&](MipChain chain) {
            const auto drop = m_textureCache->resolution.LevelsToDrop(chain.width, chain.height, chain.levels);
            return DropMipLevels(std::move(chain), drop);
        };
        const auto dropLevelsFor = [&](TextureUse use, MipChain chain) {
            return use == TextureUse::Compressible ? dropMaterialLevels(std::move(chain)) : chain;
        };
        if (m_normalMipJob.valid() &&
            m_normalMipJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto pixels = m_normalMipJob.get();
            const auto uploadStart = std::chrono::steady_clock::now();
            core::CpuScope uploadScope("Prepared normal texture upload", core::CpuCategory::Rendering);
            // Another view may have finished this image while our CPU job ran.
            // Never upload a duplicate, or publish work for an invalidated source.
            if (!m_pendingNormalLifetime.expired() &&
                m_pendingNormalSource->GetContentRevision() == m_pendingNormalRevision &&
                !m_textureCache->normal.contains(m_pendingNormalSource))
            {
                ++m_timingStats.textureUploadCount;
                const auto fullLevels = rhi::FullMipLevelCount(m_pendingNormalWidth, m_pendingNormalHeight);
                const auto chain = dropMaterialLevels({rhi::Format::R8G8B8A8Unorm, m_pendingNormalWidth,
                    m_pendingNormalHeight, fullLevels, std::move(pixels)});
                rhi::Texture uploaded(*m_device, m_device->CreateTexture(
                    {chain.width, chain.height, rhi::Format::R8G8B8A8Unorm,
                     rhi::TextureUsage::Sampled, "Scene normal", false, 1, false, 0, true, true}, chain.data));
                if (uploaded)
                {
                    m_textureCache->normal.emplace(m_pendingNormalSource,
                        CachedTexture{std::move(uploaded), rhi::Format::R8G8B8A8Unorm, false, false, fullLevels - chain.levels});
                    ++m_textureCache->residencyRevision;
                }
            }
            m_timingStats.textureUploadMs += millisecondsBetween(uploadStart, std::chrono::steady_clock::now());
            m_pendingNormalSource = nullptr;
        }
        const auto textureCacheFor = [&](TextureCacheKind kind) -> std::unordered_map<const Texture *, CachedTexture> & {
            switch (kind)
            {
            case TextureCacheKind::Srgb:
                return m_textureCache->srgb;
            case TextureCacheKind::Normal:
                return m_textureCache->normal;
            case TextureCacheKind::Linear:
            default:
                return m_textureCache->linear;
            }
        };
        // Compressed chains are only material uploads, so they take the device's resolution: the stored chain (encoded
        // now, cached on disk or cooked) keeps every level, and the upload leaves the largest out.
        // `levelsToDrop` overrides the resolution policy (texture streaming chooses its own levels).
        const auto createCompressedTexture = [&](const EncodedTexture &encoded, const char *debugName,
                                                 std::optional<std::uint32_t> levelsToDrop = std::nullopt) -> std::optional<CachedTexture> {
            const auto drop = levelsToDrop
                ? std::min(*levelsToDrop, encoded.mipLevels > 0 ? encoded.mipLevels - 1 : 0u)
                : m_textureCache->resolution.LevelsToDrop(encoded.width, encoded.height, encoded.mipLevels);
            MipChain dropped;
            if (drop > 0)
                dropped = DropMipLevels({encoded.format, encoded.width, encoded.height, encoded.mipLevels, encoded.data}, drop);
            const bool reduced = drop > 0 && dropped.levels + drop == encoded.mipLevels;
            rhi::TextureDescriptor descriptor{reduced ? dropped.width : encoded.width, reduced ? dropped.height : encoded.height,
                                              encoded.format, rhi::TextureUsage::Sampled, debugName};
            descriptor.mipLevels = reduced ? dropped.levels : encoded.mipLevels;
            descriptor.mipmapsProvided = true;
            try
            {
                rhi::Texture texture(*m_device, m_device->CreateTexture(descriptor, reduced ? dropped.data : encoded.data));
                if (texture)
                    return CachedTexture{std::move(texture), encoded.format, false, false, reduced ? drop : 0u};
            }
            catch (const std::exception &)
            {
                // The device refused the chain; the texture keeps its RGBA8 upload.
            }
            return std::nullopt;
        };
        // A compressed upload made from a stored chain streams its levels from then on (RhiTextureStreaming).
        const auto registerStreamed = [&](const Texture &source, TextureCacheKind kind,
                                          const RhiTextureCompression::StoredLocation &location,
                                          const EncodedTexture &encoded, const CachedTexture &upload) {
            if (m_textureCache->streaming && m_textureCache->streaming->Enabled())
                m_textureCache->streaming->Register(source, kind, location, encoded.mipLevels, upload.droppedLevels,
                    m_textureCache->resolution.LevelsToDrop(encoded.width, encoded.height, encoded.mipLevels));
        };
        // An upload no longer needs its source's CPU pixels once compression is settled: queued with its own copy, done,
        // or not wanted. The texture's owner may then release them (TexturePixelRetention::ReleaseAfterUpload).
        const auto settle = [](const Texture &source, const CachedTexture &entry) {
            if (entry.compressionDecided || entry.keepUncompressed || rhi::IsBlockCompressed(entry.format))
                source.MarkUploaded();
        };
        // Retire, rather than destroy, an upload this Prepare replaces (TextureCache::retired).
        {
            auto &observers = m_textureCache->preparedResidency;
            std::erase_if(observers, [](const auto &observer) { return observer.expired(); });
            std::uint64_t everyRenderer = std::numeric_limits<std::uint64_t>::max();
            for (const auto &observer : observers)
                everyRenderer = std::min(everyRenderer, *observer.lock());
            std::erase_if(m_textureCache->retired, [&](TextureCache::RetiredTexture &retired) {
                if (!retired.releaseSubmission && everyRenderer >= retired.residency)
                    retired.releaseSubmission = m_device->PendingSubmission();
                return retired.releaseSubmission && m_device->CompletedSubmission() >= *retired.releaseSubmission &&
                       everyRenderer != std::numeric_limits<std::uint64_t>::max();
            });
        }
        // The residency revision that supersedes the texture: renderers re-prepare once they have seen it.
        const auto retire = [&](CachedTexture &cached) {
            m_textureCache->retired.push_back({std::move(cached.texture), m_textureCache->residencyRevision + 1});
        };
        // Finished background encodes replace the RGBA8 upload of the revision they were encoded from. Materials
        // sampling them re-prepare through the residency revision, like any other texture change.
        if (m_textureCache->compression)
        {
            for (auto &done : m_textureCache->compression->TakeCompleted())
            {
                const auto version = m_textureCache->versions.find(done.source);
                if (done.lifetime.expired() || version == m_textureCache->versions.end() ||
                    version->second.identity != done.identity || version->second.revision != done.revision)
                    continue;
                auto &cache = textureCacheFor(done.kind);
                const auto existing = cache.find(done.source);
                if (existing != cache.end() &&
                    (existing->second.keepUncompressed || rhi::IsBlockCompressed(existing->second.format)))
                    continue;
                if (auto compressed = createCompressedTexture(done.texture, "Compressed material texture"))
                {
                    if (existing != cache.end())
                        retire(existing->second);
                    const auto &stored = cache.insert_or_assign(done.source, std::move(*compressed)).first->second;
                    settle(*done.source, stored);
                    if (const auto location = m_textureCache->compression->FindIndexed(*done.source, done.kind))
                        registerStreamed(*done.source, done.kind, *location, done.texture, stored);
                    ++m_textureCache->residencyRevision;
                    ++m_timingStats.compressedTextureUploads;
                }
            }
            m_timingStats.pendingTextureCompressions = m_textureCache->compression->Pending();
        }
        // Texture streaming: swap in uploads whose reload at new levels finished, and start the next selection's.
        if (m_textureCache->streaming && m_textureCache->streaming->Enabled() && m_textureCache->compression)
        {
            const auto current = [&](TextureCacheKind kind, const Texture *source) -> std::optional<std::uint32_t> {
                auto &uploads = textureCacheFor(kind);
                const auto found = uploads.find(source);
                if (found == uploads.end() || found->second.keepUncompressed || !rhi::IsBlockCompressed(found->second.format))
                    return std::nullopt;
                return found->second.droppedLevels;
            };
            for (auto &change : m_textureCache->streaming->Update(std::chrono::steady_clock::now(),
                                                                  m_textureCache->compression, *m_device, current))
            {
                auto &uploads = textureCacheFor(change.kind);
                const auto existing = uploads.find(change.source);
                if (existing == uploads.end())
                    continue;
                if (auto streamed = createCompressedTexture(change.texture, "Streamed material texture", change.droppedLevels))
                {
                    retire(existing->second);
                    existing->second = std::move(*streamed);
                    ++m_timingStats.streamedTextureChanges;
                }
            }
            // One revision for every swap: materials sampling them re-prepare once.
            if (m_timingStats.streamedTextureChanges > 0)
                ++m_textureCache->residencyRevision;
            const auto stats = m_textureCache->streaming->GetStats();
            m_timingStats.streamedTextures = stats.textures;
            m_timingStats.streamedTextureBytes = stats.residentBytes;
            m_timingStats.textureStreamingBudgetBytes = stats.budgetBytes;
            m_timingStats.pendingTextureStreams = stats.pending;
        }
        // The material prepareMaterial is preparing: uploadTexture lists its streamed textures there.
        std::vector<std::pair<const Texture *, std::uint8_t>> *materialStreamUses = nullptr;
        // `use` says whether this sampling site can take a block-compressed copy. Sites that need the exact texels
        // (shader graphs with arbitrary data, impostor atlases, painted weight maps) keep the texture RGBA8.
        const auto uploadTexture = [&](const Texture *source, rhi::Format format, TextureCacheKind kind,
                                       const char *debugName, TextureUse use = TextureUse::Exact) -> rhi::TextureHandle
        {
            auto &cache = textureCacheFor(kind);
            const bool normalMap = kind == TextureCacheKind::Normal;
            if (!source || source->GetWidth() <= 0 || source->GetHeight() <= 0)
                return {};
            if (materialStreamUses && use == TextureUse::Compressible)
                materialStreamUses->emplace_back(source, static_cast<std::uint8_t>(kind));
            m_textureCache->versions.try_emplace(source, TextureVersion{source->GetLifetimeToken(), source->GetIdentity(), source->GetContentRevision()});
            // Render textures are drawn on the GPU; republishing bumps their
            // revision, which re-prepares the materials that sample them.
            if (const auto *renderTexture = dynamic_cast<const RenderTexture *>(source))
                return renderTexture->GetGpuTexture(*m_device);
            if (!texturePixelReader)
                return {};
            if (const auto cached = cache.find(source); cached != cache.end())
            {
                auto &entry = cached->second;
                if (use == TextureUse::Compressible || (!rhi::IsBlockCompressed(entry.format) && entry.droppedLevels == 0))
                {
                    entry.keepUncompressed |= use == TextureUse::Exact;
                    // An encode the pending budget deferred is queued once earlier ones have finished.
                    if (use == TextureUse::Compressible && !entry.compressionDecided && !entry.keepUncompressed &&
                        !rhi::IsBlockCompressed(entry.format) && m_textureCache->compression &&
                        !m_textureCache->compression->IsPending(*source, kind) &&
                        m_textureCache->compression->HasCapacityFor(*source))
                    {
                        auto pixels = texturePixelReader(*source);
                        const auto format = m_textureCache->compression->SelectFormat(*source, kind, pixels);
                        entry.compressionDecided =
                            !format || m_textureCache->compression->Request(*source, kind, *format, std::move(pixels));
                    }
                    settle(*source, entry);
                    return entry.Get();
                }
                // An exact use needs the full-resolution RGBA8 texels: replace a compressed or reduced upload and keep it
                // uncompressed.
                retire(entry);
                cache.erase(cached);
                ++m_textureCache->residencyRevision;
            }
            // A file texture compressed before (this session, an earlier one, or the game's cook): upload the stored chain
            // without reading pixels. Its texture may not even have decoded them (TextureManager and TextureSourceIndex).
            if (use == TextureUse::Compressible && m_textureCache->compression)
                if (const auto location = m_textureCache->compression->FindIndexed(*source, kind))
                    if (const auto encoded = m_textureCache->compression->LoadStored(*location))
                        if (auto compressed = createCompressedTexture(*encoded, debugName))
                        {
                            m_textureCache->means[source] = {location->means.raw, location->means.srgb};
                            ++m_timingStats.textureUploadCount;
                            ++m_timingStats.compressedTextureUploads;
                            const auto &stored = cache.insert_or_assign(source, std::move(*compressed)).first->second;
                            settle(*source, stored);
                            registerStreamed(*source, kind, *location, *encoded, stored);
                            return stored.Get();
                        }
            if (normalMap && m_normalMipJob.valid())
                return {};
            core::CpuScope readScope("Texture pixel read", core::CpuCategory::Rendering);
            const auto readStart = std::chrono::steady_clock::now();
            auto pixels = texturePixelReader(*source);
            m_timingStats.textureReadMs += millisecondsBetween(readStart, std::chrono::steady_clock::now());
            readScope.End();
            const auto expectedSize = static_cast<std::size_t>(source->GetWidth()) * source->GetHeight() * 4;
            if (pixels.size() != expectedSize)
                return {};
            if (!m_textureCache->means.contains(source))
            {
                const auto means = ComputeTextureMeans(pixels);
                m_textureCache->means[source] = {means.raw, means.srgb};
            }
            const bool keepUncompressed = use == TextureUse::Exact;
            // Whether compression is settled for this upload (see CachedTexture::compressionDecided).
            bool compressionDecided = true;
            std::optional<rhi::Format> compressedFormat;
            if (!keepUncompressed && m_textureCache->compression)
                compressedFormat = m_textureCache->compression->SelectFormat(*source, kind, pixels);
            if (compressedFormat && m_immediateTextureUploads)
            {
                // Immediate uploads never show an interim texture, so encode (or load the cached encode) now.
                core::CpuScope encodeScope("Texture block compression", core::CpuCategory::Rendering);
                const auto encodeStart = std::chrono::steady_clock::now();
                auto encoded = m_textureCache->compression->EncodeNow(*source, kind, *compressedFormat, pixels);
                auto compressed = encoded ? createCompressedTexture(*encoded, debugName) : std::nullopt;
                m_timingStats.textureUploadMs += millisecondsBetween(encodeStart, std::chrono::steady_clock::now());
                if (compressed)
                {
                    ++m_timingStats.textureUploadCount;
                    ++m_timingStats.compressedTextureUploads;
                    const auto &stored = cache.insert_or_assign(source, std::move(*compressed)).first->second;
                    settle(*source, stored);
                    if (const auto location = m_textureCache->compression->FindIndexed(*source, kind))
                        registerStreamed(*source, kind, *location, *encoded, stored);
                    return stored.Get();
                }
            }
            else if (compressedFormat)
                compressionDecided = m_textureCache->compression->Request(*source, kind, *compressedFormat, pixels);
            if (normalMap && m_immediateTextureUploads)
            {
                const auto width = static_cast<std::uint32_t>(source->GetWidth());
                const auto height = static_cast<std::uint32_t>(source->GetHeight());
                const auto levels = 1u + static_cast<unsigned>(std::floor(std::log2(std::max(width, height))));
                const auto chain = dropLevelsFor(use, {format, width, height, levels,
                                                       rhi::BuildNormalMipmaps(pixels, width, height, levels)});
                rhi::Texture uploaded(*m_device,
                                      m_device->CreateTexture({chain.width, chain.height, format, rhi::TextureUsage::Sampled,
                                                               debugName, false, 1, false, 0, true, true},
                                                              chain.data));
                if (!uploaded)
                    return {};
                const auto &stored = cache.emplace(source, CachedTexture{std::move(uploaded), format, keepUncompressed,
                                                                         compressionDecided, levels - chain.levels}).first->second;
                settle(*source, stored);
                return stored.Get();
            }
            if (normalMap)
            {
                const auto width = static_cast<std::uint32_t>(source->GetWidth());
                const auto height = static_cast<std::uint32_t>(source->GetHeight());
                m_pendingNormalSource = source;
                m_pendingNormalLifetime = source->GetLifetimeToken();
                m_pendingNormalRevision = source->GetContentRevision();
                m_pendingNormalWidth = width;
                m_pendingNormalHeight = height;
                m_normalMipJob = std::async(std::launch::async,
                    [pixels = std::move(pixels), width, height]() {
                        const auto levels = 1u + static_cast<unsigned>(std::floor(std::log2(std::max(width, height))));
                        return rhi::BuildNormalMipmaps(pixels, width, height, levels);
                    });
                return {};
            }
            core::CpuScope uploadScope("Texture creation and mipmaps", core::CpuCategory::Rendering);
            const auto uploadStart = std::chrono::steady_clock::now();
            ++m_timingStats.textureUploadCount;
            auto uploadWidth = static_cast<std::uint32_t>(source->GetWidth());
            auto uploadHeight = static_cast<std::uint32_t>(source->GetHeight());
            const auto drop = use == TextureUse::Compressible
                ? m_textureCache->resolution.LevelsToDrop(uploadWidth, uploadHeight, rhi::FullMipLevelCount(uploadWidth, uploadHeight))
                : 0u;
            if (drop > 0)
                pixels = DownsampleRgba8(std::move(pixels), uploadWidth, uploadHeight, drop, format == rhi::Format::R8G8B8A8Srgb);
            rhi::Texture uploaded(*m_device, m_device->CreateTexture(
                                                 {uploadWidth, uploadHeight,
                                                  format, rhi::TextureUsage::Sampled, debugName, false, 1, false, 0, normalMap},
                                                 pixels));
            m_timingStats.textureUploadMs += millisecondsBetween(uploadStart, std::chrono::steady_clock::now());
            if (!uploaded)
                return {};
            const auto &stored = cache.emplace(source, CachedTexture{std::move(uploaded), format, keepUncompressed,
                                                                     compressionDecided, drop}).first->second;
            settle(*source, stored);
            return stored.Get();
        };

        // A terrain's layers: its weight maps (ordinary linear textures) and the device's layer arrays. Null when
        // the material has no layers or they cannot be read yet; the terrain then draws with its plain material.
        const auto prepareTerrainLayers = [&](const MaterialConfig &material) -> std::shared_ptr<const BasicTerrainLayers> {
            const auto *set = material.terrainLayers.get();
            if (!set || set->layers.empty() || !texturePixelReader)
                return nullptr;
            // Layer textures re-prepare this material when they change, like its other textures.
            for (const auto &layer : set->layers)
                for (const auto *texture : {layer.albedoMap, layer.normalMap, layer.roughnessMap, layer.heightMap})
                    if (texture)
                        m_textureCache->versions.try_emplace(texture, TextureVersion{texture->GetLifetimeToken(),
                            texture->GetIdentity(), texture->GetContentRevision()});
            auto arrays = m_textureCache->terrainLayers.Prepare(*m_device, *set, texturePixelReader);
            if (!arrays)
                return nullptr;
            auto terrain = std::make_shared<BasicTerrainLayers>();
            for (std::size_t index = 0; index < set->weightMaps.size(); ++index)
                terrain->weights[index] = uploadTexture(set->weightMaps[index], rhi::Format::R8G8B8A8Unorm,
                                                        TextureCacheKind::Linear, "Terrain weights");
            terrain->albedo = arrays->albedo.Get();
            terrain->normal = arrays->normal.Get();
            terrain->layerCount = arrays->layers;
            terrain->heightBlend = set->heightBlend;
            terrain->vertexLayers = set->weights == TerrainLayerWeights::VertexLayer;
            terrain->triplanar = set->projection == TerrainLayerProjection::Triplanar;
            terrain->triplanarSharpness = set->triplanarSharpness;
            // The fade band ends at the detail distance, so nothing past it pays for the layers.
            terrain->detailFade = std::max(set->detailDistance, 0.0f) * 0.25f;
            terrain->detailDistance = std::max(set->detailDistance, 0.0f) - terrain->detailFade;
            for (std::uint32_t index = 0; index < arrays->layers; ++index)
            {
                const auto &layer = set->layers[index];
                terrain->tiling[index] = glm::vec4(1.0f / std::max(layer.tileSize, 0.001f), layer.normalStrength,
                                                   layer.roughness, layer.metallic);
                terrain->tint[index] = glm::vec4(layer.tint, layer.antiTiling ? 1.0f : 0.0f);
                terrain->farRoughness[index / 4][index % 4] = std::clamp(layer.meanRoughness, 0.04f, 1.0f);
            }
            // Ground cover past the grass (weight maps only: vertex layers have no painted weights to grow on).
            if (set->weights == TerrainLayerWeights::Maps)
                terrain->SetGroundCover(set->groundCover);
            terrain->owner = std::move(arrays);
            return terrain;
        };

        // Direct config edits are legal. Validate each distinct material once
        // per frame, then use its revision for every list and batching key.
        const auto prepareMaterial = [&](const Material *source) -> const RhiDrawPreparationCache::MaterialEntry & {
            auto &entry = preparation.materials[source];
            if (entry.frame == m_preparationFrame)
                return entry;
            const auto sourceRevision = source->GetRevision();
            if (sourceRevision && entry.sourceIdentity == source->GetIdentity() &&
                entry.sourceRevision == sourceRevision && entry.textureResidencyRevision == m_textureCache->residencyRevision &&
                !m_normalMipJob.valid())
            {
                entry.frame = m_preparationFrame;
                return entry;
            }
            entry.streamedTextures.clear();
            materialStreamUses = &entry.streamedTextures;
            struct StreamUseScope
            {
                std::vector<std::pair<const Texture *, std::uint8_t>> *&uses;
                ~StreamUseScope() { uses = nullptr; }
            } streamUseScope{materialStreamUses};
            BasicDraw draw;
            const auto &material = source->ReadConfig();
            draw.baseColor = material.color;
            draw.uvScale = material.uvScale;
            draw.metallic = material.metallic;
            draw.roughness = material.roughness;
            draw.emission = material.emission;
            draw.emissionTexCoord = material.emissionTexCoord;
            draw.emissionChannelMask = material.emissionChannelMask;
            draw.emissionChannels = material.emissionChannels;
            draw.emissionTexture = material.emissionChannelMask
                ? uploadTexture(material.emissionTexture, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear, "Emission masks",
                                TextureUse::Compressible)
                : uploadTexture(material.emissionTexture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Scene emission",
                                TextureUse::Compressible);
            draw.subsurface = material.subsurface;
            draw.subsurfaceColor = material.subsurfaceColor;
            draw.subsurfaceRadius = material.subsurfaceRadius;
            draw.diffuseTransmission = std::clamp(material.diffuseTransmission, 0.0f, 1.0f);
            draw.diffuseTransmissionColor = glm::clamp(material.diffuseTransmissionColor, glm::vec3(0.0f), glm::vec3(1.0f));
            draw.diffuseTransmissionAlbedoTint = std::clamp(material.diffuseTransmissionAlbedoTint, 0.0f, 1.0f);
            draw.surfaceType = static_cast<std::uint32_t>(material.surfaceType);
            draw.transmission = material.transmission;
            draw.ior = material.ior;
            draw.thickness = material.thickness;
            draw.attenuationColor = material.attenuationColor;
            draw.attenuationDistance = material.attenuationDistance;
            draw.twoSided = material.twoSided;
            draw.seeThrough = material.seeThrough && material.alphaMode == AlphaMode::Blend &&
                material.surfaceType != MaterialSurfaceType::Glass;
            draw.outlineWidth = material.outline.enabled ? material.outline.width : 0.0f;
            draw.outlineColor = material.outline.color;
            draw.shaderGraphProgram = material.shaderGraphProgram;
            draw.graphPassOrder = material.graphPassOrder;
            draw.graphSamplers = material.graphSamplers;
            for (size_t i = 0; i < draw.graphTextures.size(); ++i)
                draw.graphTextures[i] = uploadTexture(material.graphTextures[i], rhi::Format::R8G8B8A8Unorm,
                                                      TextureCacheKind::Linear, "Graph texture");
            const bool transparent =
                material.surfaceType == MaterialSurfaceType::Glass || material.alphaMode == AlphaMode::Blend;
            draw.contributesToGi = !transparent;
            draw.castsShadow = material.castsShadow && !transparent;
            draw.alphaCutoff = material.alphaCutoff;
            draw.alphaMode = static_cast<std::uint32_t>(material.alphaMode);
            draw.metallicChannel = static_cast<std::uint32_t>(material.metallicTextureChannel);
            draw.roughnessChannel = static_cast<std::uint32_t>(material.roughnessTextureChannel);
            draw.flipNormalY = material.flipNormalY;
            draw.baseColorTexture =
                uploadTexture(material.albedoTexture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Scene albedo",
                              TextureUse::Compressible);
            draw.normalTexture = uploadTexture(material.normalTexture, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Normal,
                                               "Scene normal", TextureUse::Compressible);
            if (const auto normal = draw.normalTexture ? m_textureCache->normal.find(material.normalTexture)
                                                       : m_textureCache->normal.end();
                normal != m_textureCache->normal.end())
                draw.normalEncoding = NormalEncodingFor(normal->second.format);
            draw.metallicTexture =
                uploadTexture(material.metallicTexture, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear, "Scene metallic",
                              TextureUse::Compressible);
            draw.roughnessTexture = uploadTexture(material.roughnessTexture, rhi::Format::R8G8B8A8Unorm,
                                                  TextureCacheKind::Linear, "Scene roughness", TextureUse::Compressible);
            const auto setSurfaceTexture = [&](BasicSurfaceTexture slot, Texture *texture, TextureChannel channel,
                                               const char *label, bool srgb = false)
            {
                const auto index = static_cast<std::size_t>(slot);
                draw.surfaceTextures[index] = srgb
                    ? uploadTexture(texture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, label, TextureUse::Compressible)
                    : uploadTexture(texture, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear, label,
                                    TextureUse::Compressible);
                draw.surfaceTextureChannels[index] = static_cast<std::uint32_t>(channel);
            };
            setSurfaceTexture(BasicSurfaceTexture::Occlusion, material.occlusionTexture,
                              material.occlusionTextureChannel, "Scene occlusion");
            draw.occlusionStrength = std::clamp(material.occlusionStrength, 0.0f, 1.0f);
            setSurfaceTexture(BasicSurfaceTexture::ClearCoat, material.clearCoatTexture,
                              material.clearCoatTextureChannel, "Scene clear coat");
            setSurfaceTexture(BasicSurfaceTexture::ClearCoatRoughness, material.clearCoatRoughnessTexture,
                              material.clearCoatRoughnessTextureChannel, "Scene clear coat roughness");
            setSurfaceTexture(BasicSurfaceTexture::SheenColor, material.sheenColorTexture, TextureChannel::Red,
                              "Scene sheen colour", true);
            setSurfaceTexture(BasicSurfaceTexture::SheenRoughness, material.sheenRoughnessTexture,
                              material.sheenRoughnessTextureChannel, "Scene sheen roughness");
            setSurfaceTexture(BasicSurfaceTexture::DiffuseTransmission, material.diffuseTransmissionTexture,
                              material.diffuseTransmissionTextureChannel, "Scene diffuse transmission");
            draw.clearCoat = std::clamp(material.clearCoat, 0.0f, 1.0f);
            draw.clearCoatRoughness = std::clamp(material.clearCoatRoughness, 0.0f, 1.0f);
            draw.anisotropy = std::clamp(material.anisotropy, 0.0f, 1.0f);
            draw.anisotropyRotation = material.anisotropyRotation;
            draw.sheenColor = glm::clamp(material.sheenColor, glm::vec3(0.0f), glm::vec3(1.0f));
            draw.sheenRoughness = std::clamp(material.sheenRoughness, 0.0f, 1.0f);
            draw.terrainLayers = prepareTerrainLayers(material);
            // Means for consumers that do not sample textures. Imported metal/roughness materials keep a metallic
            // factor of 1 and the real metalness in the texture, so the factors alone make every surface a black
            // metal to them.
            {
                const auto mean = [&](const Texture *texture) -> const TextureCache::Mean * {
                    const auto found = texture ? m_textureCache->means.find(texture) : m_textureCache->means.end();
                    return found != m_textureCache->means.end() ? &found->second : nullptr;
                };
                const auto *albedo = mean(material.albedoTexture);
                const auto *metallic = mean(material.metallicTexture);
                if ((!material.albedoTexture || albedo) && (!material.metallicTexture || metallic))
                {
                    const float metalness = material.metallic *
                        (metallic ? metallic->raw[std::min<std::size_t>(draw.metallicChannel, 3)] : 1.0f);
                    draw.meanDiffuse = glm::vec3(material.color) * (albedo ? glm::vec3(albedo->srgb) : glm::vec3(1.0f)) *
                                       (1.0f - std::clamp(metalness, 0.0f, 1.0f));
                    draw.meanCoverage = material.color.a * (albedo ? albedo->srgb.a : 1.0f);
                    draw.meanMetalness = std::clamp(metalness, 0.0f, 1.0f);
                }
                const auto *emission = mean(material.emissionTexture);
                if (!material.emissionChannelMask && (!material.emissionTexture || emission))
                    draw.meanEmission = material.emission * (emission ? glm::vec3(emission->srgb) : glm::vec3(1.0f));
            }
            if (entry.revision == 0 || !SameBasicDrawSurface(entry.draw, draw))
            {
                entry.revision = preparation.NextRevision();
                draw.preparedMaterialHash = BasicMaterialBatchHash(draw);
            }
            else
                draw.preparedMaterialHash = entry.draw.preparedMaterialHash;
            entry.draw = std::move(draw);
            entry.sourceIdentity = source->GetIdentity();
            const bool pendingTexture = (material.albedoTexture && !entry.draw.baseColorTexture) ||
                (material.normalTexture && !entry.draw.normalTexture) || (material.metallicTexture && !entry.draw.metallicTexture) ||
                (material.roughnessTexture && !entry.draw.roughnessTexture) || (material.emissionTexture && !entry.draw.emissionTexture) ||
                (material.occlusionTexture && !entry.draw.surfaceTextures[static_cast<std::size_t>(BasicSurfaceTexture::Occlusion)]) ||
                (material.clearCoatTexture && !entry.draw.surfaceTextures[static_cast<std::size_t>(BasicSurfaceTexture::ClearCoat)]) ||
                (material.clearCoatRoughnessTexture &&
                 !entry.draw.surfaceTextures[static_cast<std::size_t>(BasicSurfaceTexture::ClearCoatRoughness)]) ||
                (material.sheenColorTexture && !entry.draw.surfaceTextures[static_cast<std::size_t>(BasicSurfaceTexture::SheenColor)]) ||
                (material.sheenRoughnessTexture &&
                 !entry.draw.surfaceTextures[static_cast<std::size_t>(BasicSurfaceTexture::SheenRoughness)]);
            bool pendingTerrain = material.terrainLayers && !material.terrainLayers->layers.empty() && !entry.draw.terrainLayers;
            for (std::size_t index = 0; !pendingTerrain && entry.draw.terrainLayers && index < kTerrainWeightMaps; ++index)
                pendingTerrain = material.terrainLayers->weightMaps[index] && !entry.draw.terrainLayers->weights[index];
            bool pendingGraphTexture = false;
            for (std::size_t i = 0; i < material.graphTextures.size(); ++i)
                pendingGraphTexture |= material.graphTextures[i] && !entry.draw.graphTextures[i];
            entry.sourceRevision = pendingTexture || pendingGraphTexture || pendingTerrain ? 0 : sourceRevision;
            entry.textureResidencyRevision = m_textureCache->residencyRevision;
            entry.frame = m_preparationFrame;
            return entry;
        };

        const bool localShadows = lighting.localShadowsEnabled && (hasSceneLights
            ? std::ranges::any_of(sceneLights, [](const auto *light) {
                return light && light->type != scene::LightType::Directional && light->type != scene::LightType::Rect &&
                       light->castsShadows;
            })
            : std::ranges::any_of(lighting.spotLights, [](const auto &spot) { return spot.light.castsShadows; }) ||
              std::ranges::any_of(lighting.pointLights, [](const auto &light) { return light.castsShadows; }));
        // A borrowed directional VSM already contains this frame's casters.
        const bool prepareShadowCasters = (lighting.shadowsEnabled && !reuseDirectionalShadows) || localShadows;
        // Skinned casters pay a full deformation before any shadow culling.
        // Drop those that cannot shadow a receiver in this view. Local lights
        // have their own reach, so any local shadow keeps the full list.
        // Rigid casters normally stay listed so VSM pages cached for them stay
        // valid as the camera moves; a scene with more caster chunks than the
        // VSM accepts (a whole large map) would lose directional shadows
        // entirely, so there rigid casters out of reach are dropped as well.
        // Producers' own shadow distances (RenderCommand::maxShadowDistance, foliage layers) apply to every shadow
        // first, so they also count against the VSM's capacity: a scene of short-shadowed foliage fits it.
        RenderCommandView directionalShadowCommands = shadowCommands;
        if (prepareShadowCasters)
        {
            const glm::vec3 cameraPosition = glm::vec3(glm::inverse(cameraData.view)[3]);
            const auto beyondShadowDistance = [&](const RenderCommand &command)
            { return !WithinShadowDistance(command, cameraPosition); };
            const auto chunks = [](const RenderCommand &command) -> std::size_t
            {
                return command.instanceModels && !command.instanceModels->empty()
                    ? (command.instanceModels->size() + 63) / 64 : 1;
            };
            std::optional<DirectionalShadowReach> reach;
            bool cullRigid = false;
            if (!localShadows)
            {
                std::size_t casterChunks = 0;
                for (const auto &command : shadowCommands)
                    if (!beyondShadowDistance(command)) casterChunks += chunks(command);
                cullRigid = casterChunks > PLUTO_VSM_MAX_DRAW_CHUNKS;
                const float shadowDistance = std::max(lighting.shadowDistance > 0.0f
                    ? std::min(cameraData.farPlane, lighting.shadowDistance) : cameraData.farPlane, 8.0f);
                const float casterDistance = lighting.shadowCasterDistance > 0.0f ? lighting.shadowCasterDistance : shadowDistance;
                reach = DirectionalShadowReach::Create(cameraPosition, cameraData.projection, lighting.directionalDirection,
                                                       shadowDistance, casterDistance);
            }
            const auto skinned = [](const RenderCommand &command)
            { return command.jointMatrices && !command.jointMatrices->empty(); };
            const auto outOfReach = [&](const RenderCommand &command)
            {
                return reach && (cullRigid || skinned(command)) &&
                    !reach->Contains(command.worldBounds.center, command.worldBounds.radius);
            };
            if (std::ranges::any_of(shadowCommands, [&](const RenderCommand &command)
                    { return beyondShadowDistance(command) || outOfReach(command); }))
            {
                m_directionalShadowCommands.clear();
                m_directionalShadowCommands.reserve(shadowCommands.size());
                for (const auto &command : shadowCommands)
                {
                    if (beyondShadowDistance(command))
                        ++m_timingStats.shadowCastersBeyondShadowDistance;
                    else if (outOfReach(command))
                        ++(skinned(command) ? m_timingStats.skinnedShadowCastersOutOfReach
                                            : m_timingStats.rigidShadowCastersOutOfReach);
                    else
                        m_directionalShadowCommands.push_back(&command);
                }
                directionalShadowCommands = m_directionalShadowCommands;
            }
        }
        // Still more casters in reach than the VSM accepts: shade this frame with
        // cascaded shadow maps (no chunk limit) rather than no directional shadows.
        bool virtualShadowCapacityFallback = false;
        if (prepareShadowCasters && lighting.shadowsEnabled && lighting.shadowMethod == ShadowMethod::Virtual)
        {
            std::size_t casterChunks = 0;
            for (const auto &command : directionalShadowCommands)
                casterChunks += command.instanceModels && !command.instanceModels->empty()
                    ? (command.instanceModels->size() + 63) / 64 : 1;
            if (casterChunks > PLUTO_VSM_MAX_DRAW_CHUNKS)
            {
                effectiveLighting.shadowMethod = ShadowMethod::Cascaded;
                virtualShadowCapacityFallback = true;
            }
        }
        auto &pendingSkinning = m_pendingSkinning;
        auto &skinningJobs = m_skinningJobs;
        pendingSkinning.clear();
        skinningJobs.clear();
        const auto collectSkinning = [&](RenderCommandView sources, bool shadowOnly)
        {
            for (const auto &command : sources)
            {
                if (!command.mesh || !command.jointMatrices || command.jointMatrices->empty() ||
                    (shadowOnly && (!command.castsShadow ||
                        (command.material && !prepareMaterial(command.material).draw.castsShadow)))) continue;
                const auto &source = command.mesh->GetMeshData();
                if (source.vertices.empty() || source.indices.empty()) continue;
                auto &entry = m_skinnedMeshes[command.mesh][command.jointMatrices];
                // A pose deforms once per frame, for the finest LOD any of its
                // visible or shadow draws selects. Out-of-range submeshes draw
                // the whole index buffer.
                const std::uint32_t level = command.submeshIndex < command.mesh->GetSubmeshCount()
                    ? (shadowOnly ? SelectShadowCasterLod(command) : command.lodIndex) : 0u;
                if (entry.lastFrame == m_skinningFrame)
                {
                    // Already deformed this frame by an earlier list or by a
                    // view sharing this frame. A finer LOD deforms only the
                    // layout slots that deformation skipped.
                    if (entry.gpuSource && entry.mesh.IsValid() &&
                        entry.gpuSource->layout.VertexCount(level) > entry.deformedVertexCount)
                    {
                        if (entry.growthFrame != m_skinningFrame)
                        {
                            entry.growthFrame = m_skinningFrame;
                            entry.requiredLevel = level;
                            m_skinningGrowth.push_back(&entry);
                        }
                        else
                            entry.requiredLevel = std::min(entry.requiredLevel, level);
                    }
                    continue;
                }
                if (entry.queuedFrame == m_skinningFrame)
                {
                    entry.requiredLevel = std::min(entry.requiredLevel, level);
                    continue;
                }
                entry.requiredLevel = level;
                entry.lifetime = command.mesh->GetLifetimeToken();
                const bool topologyChanged = entry.sourceVertexCount != source.vertices.size() || entry.mesh.GetIndexCount() != source.indices.size() ||
                    entry.contentRevision != command.mesh->GetContentRevision();
                const bool changed = entry.pose != *command.jointMatrices || topologyChanged ||
                    entry.contentRevision != command.mesh->GetContentRevision();
                const bool hasHistory = entry.lastFrame + 1 == m_skinningFrame && entry.historyEpoch == m_skinningHistoryEpoch;
                const bool deform = changed || !entry.mesh.IsValid();
                const bool upload = deform || entry.wasMoving || !hasHistory;
                if (!entry.shadowBounds || topologyChanged || entry.shadowBounds->GetJointCount() != command.jointMatrices->size())
                {
                    auto &cached = m_skinningCache->shadowBounds[command.mesh];
                    if (!cached.bounds || cached.lifetime.expired() || cached.contentRevision != command.mesh->GetContentRevision() ||
                        cached.bounds->GetJointCount() != command.jointMatrices->size())
                    {
                        cached.bounds = std::make_shared<RhiSkinnedShadowBounds>();
                        cached.gpuSource.reset();
                        cached.bounds->Build(source.vertices, source.indices, command.jointMatrices->size());
                        cached.contentRevision = command.mesh->GetContentRevision();
                        cached.lifetime = command.mesh->GetLifetimeToken();
                    }
                    entry.shadowBounds = cached.bounds;
                    if (m_renderer->SupportsGpuSkinning())
                    {
                        if (!cached.gpuSource) cached.gpuSource = m_renderer->CreateGpuSkinningSource(*command.mesh);
                        entry.gpuSource = cached.gpuSource;
                    }
                    entry.shadowClusters.clear();
                }
                const auto jobIndex = skinningJobs.size();
                if (deform && !entry.gpuSource)
                    skinningJobs.push_back({source.vertices, *command.jointMatrices,
                        hasHistory ? std::span<const BasicVertex>(*entry.vertices) : std::span<const BasicVertex>{}, entry.vertices.get()});
                else if (upload && !entry.gpuSource)
                    for (auto &vertex : *entry.vertices)
                        vertex.previousPosition = {vertex.position[0], vertex.position[1], vertex.position[2], 1};
                pendingSkinning.push_back({&entry, command.mesh, command.jointMatrices, changed, topologyChanged, upload, hasHistory,
                    deform && !entry.gpuSource ? jobIndex : std::numeric_limits<std::size_t>::max()});
                // Claim this mesh/pose once across all submeshes and pass lists.
                // No draw consumes it until flushSkinning has joined and uploaded.
                entry.queuedFrame = m_skinningFrame;
            }
        };
        const auto flushSkinning = [&]
        {
            // Newly covered slots hold an older pose, so their history restarts;
            // slots already deformed this frame keep theirs.
            for (auto *entry : m_skinningGrowth)
            {
                const auto end = entry->gpuSource->layout.VertexCount(entry->requiredLevel);
                if (end <= entry->deformedVertexCount) continue;
                m_renderer->UpdateGpuSkinnedMesh(entry->mesh, entry->pose, entry->deformedVertexCount, end, false, false,
                                                 entry->shadowClusters);
                m_timingStats.skinningVertexCount += end - entry->deformedVertexCount;
                entry->deformedVertexCount = end;
                entry->deformedLevel = entry->gpuSource->layout.FinestLevelWithin(end);
            }
            m_skinningGrowth.clear();
            if (pendingSkinning.empty()) return;
            const auto start = std::chrono::steady_clock::now();
            // A GPU-skinned mesh needs preparation when its pose must be uploaded or its deformed prefix grows.
            const auto needsGpuPreparation = [](const auto &pending)
            {
                const auto &entry = *pending.entry;
                if (!entry.gpuSource) return false;
                const bool recreate = !entry.mesh.IsValid() || pending.topologyChanged;
                return pending.upload || recreate || entry.gpuSource->layout.VertexCount(entry.requiredLevel) > entry.deformedVertexCount;
            };
            {
                // Refitting shadow bounds is the costly CPU part of that preparation and touches only its own entry
                // (each mesh/pose is claimed once per frame), so meshes refit across the task pool. Device and
                // renderer updates below stay on this thread.
                auto &refits = m_skinningRefits;
                refits.clear();
                for (std::size_t index = 0; index < pendingSkinning.size(); ++index)
                    if (needsGpuPreparation(pendingSkinning[index])) refits.push_back(index);
                const auto refit = [&](std::size_t index)
                {
                    const auto &pending = pendingSkinning[refits[index]];
                    auto &entry = *pending.entry;
                    entry.shadowBounds->Refit(*pending.pose, entry.shadowClusters);
                    const auto bounds = MergeShadowGeometryClusters(entry.shadowClusters);
                    entry.boundsCenter = bounds.center;
                    entry.boundsExtents = bounds.extents;
                    entry.boundsRadius = glm::all(glm::greaterThanEqual(bounds.extents, glm::vec3(0))) ? glm::length(bounds.extents) : -1;
                };
                core::CpuScope refitScope("Skeletal shadow bounds refit", core::CpuCategory::Rendering);
                if (refits.size() > 1) core::TaskPool::Shared().Run(refits.size(), refit);
                else if (!refits.empty()) refit(0);
            }
            if (!skinningJobs.empty())
            {
                core::CpuScope skinScope("Skeletal vertex deformation", core::CpuCategory::Rendering);
                std::size_t vertices = 0;
                for (const auto &job : skinningJobs) vertices += job.source.size();
                if (!m_skinningExecutor && vertices >= RhiSkinningExecutor::MinimumParallelVertices)
                    m_skinningExecutor = std::make_unique<RhiSkinningExecutor>();
                if (m_skinningExecutor)
                {
                    m_skinningExecutor->DeformBatch(skinningJobs);
                    const auto &work = m_skinningExecutor->stats;
                    m_timingStats.skinningParticipants = std::max(m_timingStats.skinningParticipants, work.participants);
                    m_timingStats.skinningDispatchMs += work.dispatchMs;
                    m_timingStats.skinningCallerMs += work.callerMs;
                    m_timingStats.skinningWaitMs += work.waitMs;
                    m_timingStats.skinningMergeMs += work.mergeMs;
                }
                else
                    for (auto &job : skinningJobs)
                        job.bounds = SkinRhiVerticesInto(job.source, job.joints, job.previous, *job.output);
                m_timingStats.skinningDeformationMs += millisecondsBetween(start, std::chrono::steady_clock::now());
            }
            for (const auto &pending : pendingSkinning)
            {
                auto &entry = *pending.entry;
                if (entry.gpuSource)
                {
                    const auto &layout = entry.gpuSource->layout;
                    const bool recreate = !entry.mesh.IsValid() || pending.topologyChanged;
                    const auto vertexCount = layout.VertexCount(entry.requiredLevel);
                    // Slots beyond the last deformed prefix hold an older pose:
                    // deform them even when the pose is unchanged.
                    const bool grows = recreate || vertexCount > entry.deformedVertexCount;
                    if (needsGpuPreparation(pending))
                    {
                        // Shadow clusters and bounds were refit above.
                        core::CpuScope gpuScope("Skeletal GPU preparation", core::CpuCategory::Rendering);
                        if (recreate)
                        {
                            entry.mesh = m_renderer->CreateGpuSkinnedMesh(entry.gpuSource, entry.shadowClusters);
                            ++m_timingStats.meshUploadCount;
                        }
                        // History lives in the output itself; newly covered slots
                        // and a changed palette size restart it at this pose.
                        const bool hasHistory = pending.hasHistory && !grows && entry.pose.size() == pending.pose->size();
                        m_renderer->UpdateGpuSkinnedMesh(entry.mesh, *pending.pose, 0, vertexCount, hasHistory,
                                                         pending.changed, entry.shadowClusters);
                        entry.deformedVertexCount = vertexCount;
                        entry.deformedLevel = layout.FinestLevelWithin(vertexCount);
                        if (pending.changed)
                        {
                            ++m_timingStats.skinningUpdateCount;
                            m_timingStats.skinningVertexCount += vertexCount;
                        }
                    }
                    const bool movingHistory = pending.changed && pending.hasHistory && !pending.topologyChanged &&
                                               entry.pose.size() == pending.pose->size();
                    entry.pose = *pending.pose;
                    entry.sourceVertexCount = pending.mesh->GetMeshData().vertices.size();
                    entry.contentRevision = pending.mesh->GetContentRevision();
                    entry.wasMoving = movingHistory;
                    entry.lastFrame = m_skinningFrame;
                    entry.historyEpoch = m_skinningHistoryEpoch;
                    continue;
                }
                if (pending.jobIndex != std::numeric_limits<std::size_t>::max())
                {
                    const auto &job = skinningJobs[pending.jobIndex];
                    entry.boundsCenter = job.bounds.center;
                    entry.boundsExtents = job.bounds.extents;
                    entry.boundsRadius = job.bounds.radius;
                    entry.pose = *pending.pose;
                    ++m_timingStats.skinningUpdateCount;
                    m_timingStats.skinningVertexCount += job.source.size();
                }
                if (pending.upload)
                {
                    core::CpuScope uploadScope("Skeletal vertex upload", core::CpuCategory::Rendering);
                    const auto uploadStart = std::chrono::steady_clock::now();
                    if (!entry.mesh.IsValid() || pending.topologyChanged)
                    {
                        entry.mesh = m_renderer->CreateMesh({*entry.vertices, pending.mesh->GetMeshData().indices});
                        ++m_timingStats.meshUploadCount;
                    }
                    else
                    {
                        if (pending.changed)
                        {
                            core::CpuScope boundsScope("Skeletal shadow bounds refit", core::CpuCategory::Rendering);
                            entry.shadowBounds->Refit(*pending.pose, entry.shadowClusters);
                        }
                        m_renderer->UpdateSharedMeshVertices(entry.mesh, entry.vertices, pending.changed, entry.shadowClusters);
                    }
                    m_timingStats.skinningUploadMs += millisecondsBetween(uploadStart, std::chrono::steady_clock::now());
                }
                entry.contentRevision = pending.mesh->GetContentRevision();
                entry.sourceVertexCount = pending.mesh->GetMeshData().vertices.size();
                entry.wasMoving = pending.changed;
                // Commit history only after a successful upload. A recoverable
                // upload failure must force history reset on the next frame.
                entry.lastFrame = m_skinningFrame;
                entry.historyEpoch = m_skinningHistoryEpoch;
            }
            m_timingStats.meshUploadMs += millisecondsBetween(start, std::chrono::steady_clock::now());
            pendingSkinning.clear();
            skinningJobs.clear();
        };
        collectSkinning(commands, false);
        if (prepareShadowCasters) collectSkinning(directionalShadowCommands, true);
        flushSkinning();

        // A producer's impostor with its atlases uploaded; cached by the albedo atlas (producer impostor objects come and
        // go with their components, asset textures stay).
        const auto prepareImpostor = [&](const MeshImpostor &source) -> std::shared_ptr<const BasicImpostor>
        {
            auto &cached = m_impostors[{source.albedo, source.parameters.maxScreenRadiusPixels}];
            if (!cached || cached->parameters != source.parameters)
            {
                auto impostor = std::make_shared<BasicImpostor>();
                impostor->parameters = source.parameters;
                impostor->albedo = uploadTexture(source.albedo, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Impostor albedo");
                impostor->normalDepth = uploadTexture(source.normalDepth, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear,
                                                      "Impostor normal and depth");
                if (!impostor->albedo || !impostor->normalDepth) return nullptr;
                if (source.surface)
                    impostor->surface = uploadTexture(source.surface, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear,
                                                      "Impostor surface maps");
                cached = std::move(impostor);
            }
            return cached;
        };
        const auto appendDraws = [&](RenderCommandView sourceCommands,
                                     RhiDrawPreparationCache::List &cache, bool shadowOnly, bool giOnly = false) {
            // GI may introduce a pose absent from the visible/shadow lists.
            // Visible and shadow poses were already collected together above.
            if (giOnly)
            {
                collectSkinning(sourceCommands, shadowOnly);
                flushSkinning();
            }
            // Lists arrive sorted by material, and a material prepares once per frame, so consecutive commands reuse
            // the last revision instead of looking it up again (the unchanged check visits every command).
            const Material *lastMaterial = nullptr;
            std::uint64_t lastRevision = 0;
            const auto materialRevision = [&](const RenderCommand &command) {
                if (!command.material) return std::uint64_t{0};
                if (command.material != lastMaterial)
                {
                    lastMaterial = command.material;
                    lastRevision = prepareMaterial(command.material).revision;
                }
                return lastRevision;
            };
            // The LOD each list draws: the camera's for the visible list, the shared caster policy for shadows (which
            // may be coarser than the view), and a camera-independent one for GI's scene, so its packets (and the
            // ray-traced scene built over them) stay fixed as the camera moves.
            const auto listLod = [&](const RenderCommand &command) -> std::uint32_t {
                return giOnly ? SelectGiSceneLod(command) : shadowOnly ? SelectShadowCasterLod(command) : command.lodIndex;
            };
            bool unchanged = cache.entries.size() == sourceCommands.size();
            for (size_t i = 0; i < sourceCommands.size() && unchanged; ++i)
                unchanged = cache.entries[i].Matches(sourceCommands[i], materialRevision(sourceCommands[i]),
                                                     listLod(sourceCommands[i]));
            if (unchanged)
            {
                m_timingStats.reusedDrawPackets += sourceCommands.size();
                return false;
            }
            bool patch = cache.entries.size() == sourceCommands.size() && cache.draws.size() == sourceCommands.size();
            for (std::size_t i = 0; patch && i < sourceCommands.size(); ++i)
                patch = cache.entries[i].input.sourceObject == sourceCommands[i].sourceObject &&
                    cache.entries[i].input.mesh == sourceCommands[i].mesh &&
                    cache.entries[i].input.material == sourceCommands[i].material &&
                    cache.entries[i].input.submeshIndex == sourceCommands[i].submeshIndex;
            cache.Reconcile(sourceCommands, materialRevision, listLod);
            auto &destination = cache.draws;
            if (!patch) destination.clear();
            destination.reserve(sourceCommands.size());
            for (size_t i = 0; i < sourceCommands.size(); ++i)
            {
                const auto &command = sourceCommands[i];
                const auto revision = materialRevision(command);
                auto &entry = cache.entries[i];
                const auto lod = listLod(command);
                if (entry.Matches(command, revision, lod))
                {
                    if (entry.emitted && !patch)
                        destination.push_back(*entry.draw);
                    ++m_timingStats.reusedDrawPackets;
                    continue;
                }
                entry.valid = false;
                entry.emitted = false;
                if (!command.mesh ||
                    (shadowOnly && (!command.castsShadow ||
                                    (command.material && !prepareMaterial(command.material).draw.castsShadow))))
                {
                    entry.Store(command, revision, lod, nullptr);
                    continue;
                }
                // Small emissive submeshes must not disappear from the GI source with simplified geometry.
                const bool emissiveGi = giOnly && lod != 0 && command.material &&
                    glm::any(glm::greaterThan(command.material->ReadConfig().emission, glm::vec3(0.0f)));
                std::uint32_t drawLod = emissiveGi ? 0u : lod;
                if (const auto *shared = preparation.FindRetained(command, revision, drawLod, emissiveGi, shadowOnly, m_preparationFrame))
                {
                    entry = *shared;
                    entry.lod = lod;
                    if (patch) destination[i] = *entry.draw; else destination.push_back(*entry.draw);
                    ++m_timingStats.reusedDrawPackets;
                    ++m_timingStats.sharedDrawPacketHits;
                    continue;
                }
                BasicMesh *renderMesh = nullptr;
                CachedMesh *rigidMesh = nullptr;
                SkinnedMesh *deformed = nullptr;
                if (command.jointMatrices && !command.jointMatrices->empty())
                {
                    auto &entry = m_skinnedMeshes[command.mesh][command.jointMatrices];
                    deformed = &entry;
                    if (!entry.mesh.IsValid()) continue;
                    renderMesh = &entry.mesh;
                    // Never read layout slots the last partial deformation skipped.
                    if (entry.gpuSource && command.submeshIndex < command.mesh->GetSubmeshCount())
                        drawLod = std::max(drawLod, MinimumSkinnedDrawLod(*command.mesh, command.submeshIndex, entry.deformedLevel));
                }
                else
                {
                    auto mesh = m_meshes.find(command.mesh);
                    if (mesh == m_meshes.end())
                    {
                        core::CpuScope meshScope("Mesh conversion and upload", core::CpuCategory::Rendering);
                        const auto &source = command.mesh->GetMeshData();
                        if (source.vertices.empty() || source.indices.empty())
                            continue;
                        const auto meshStart = std::chrono::steady_clock::now();
                        ++m_timingStats.meshUploadCount;
                        // A producer that built the mesh on a worker prepared this there (PrepareMeshUpload); otherwise it
                        // is prepared now, split across the pool (a streamed terrain tile takes milliseconds).
                        auto prepared = command.mesh->TakePreparedUpload();
                        if (!prepared || prepared->contentRevision != command.mesh->GetContentRevision())
                            prepared = std::make_shared<PreparedMeshUpload>(BuildMeshUpload(*command.mesh, &core::TaskPool::Shared()));
                        else
                            ++m_timingStats.preparedMeshUploads;
                        mesh = m_meshes
                                   .emplace(command.mesh, CachedMesh{command.mesh->GetLifetimeToken(),
                                                                     m_renderer->CreateMesh(prepared->vertices, std::move(prepared->packed.indices),
                                                                                            std::move(prepared->shadowClusters)),
                                                                     std::move(prepared->packed.firstIndices), {}, command.mesh->GetContentRevision()})
                                   .first;
                        mesh->second.closedSubmeshes = std::move(prepared->closedSubmeshes);
                        m_timingStats.meshUploadMs += millisecondsBetween(meshStart, std::chrono::steady_clock::now());
                    }
                    renderMesh = &mesh->second.mesh;
                    rigidMesh = &mesh->second;
                }

                std::uint32_t firstIndex = 0;
                std::uint32_t indexCount = static_cast<std::uint32_t>(command.mesh->GetMeshData().indices.size());
                if (command.submeshIndex < command.mesh->GetSubmeshCount())
                {
                    const auto range = command.mesh->GetSubmeshLodRange(command.submeshIndex, drawLod);
                    firstIndex = range.indexOffset;
                    indexCount = range.indexCount;
                }
                // An empty submesh draws nothing. Emitting it would draw the rest of the index buffer: BasicDraw reads
                // an index count of 0 as "to the end of the mesh".
                if (indexCount == 0)
                {
                    entry.Store(command, revision, lod, nullptr);
                    continue;
                }
                if (rigidMesh)
                    if (const auto canonical = rigidMesh->canonicalGeometry.find(GeometryRangeKey({firstIndex, indexCount}));
                        canonical != rigidMesh->canonicalGeometry.end())
                        firstIndex = canonical->second;
                BasicDraw draw = command.material ? prepareMaterial(command.material).draw : BasicDraw{};
                draw.mesh = renderMesh;
                draw.model = command.model;
                draw.probeDebug = command.probeDebug;
                // Reflection previews name a capture by its scene index; the shaders index the captures resident this
                // frame (SelectResidentCaptures). A capture that is not resident previews as rejected.
                if (command.probeDebug.x > 1.5f && command.probeDebug.x < 2.5f)
                {
                    const auto sceneIndex = static_cast<std::size_t>(std::max(command.probeDebug.y, 0.0f));
                    const int resident = sceneIndex < m_residentCaptureIndices.size() ? m_residentCaptureIndices[sceneIndex] : -1;
                    draw.probeDebug.y = resident >= 0 ? static_cast<float>(resident) : static_cast<float>(PLUTO_MAX_IBL_CAPTURES);
                }
                draw.lightmap = command.lightmap;
                if (command.probeDebug.x > 0) draw.contributesToGi = false;
                draw.castsShadow = draw.castsShadow && command.castsShadow;
                draw.closedSurface = rigidMesh && command.submeshIndex < rigidMesh->closedSubmeshes.size() &&
                                     rigidMesh->closedSubmeshes[command.submeshIndex] != 0;
                draw.lightChannels = command.lightChannels == 0 ? std::uint8_t(1) : command.lightChannels;
                draw.receivesDecals = command.receivesDecals;
                draw.staticGeometry = command.isStatic;
                draw.hasMoved = command.hasMoved;
                draw.foliageWind = command.foliageWind;
                // Only leaves lean on the crown: two-sided and alpha-masked. Imported trees often mark their trunks and
                // branches two-sided too; on the crown's axis a trunk's crown direction is straight up or down, so its
                // lower half faced the ground and went black. Impostor cards copy the leaves' draw (their owner).
                if (draw.twoSided && draw.alphaMode == static_cast<std::uint32_t>(AlphaMode::Mask))
                    draw.foliageCrown = FoliageCrown(command);
                if (draw.foliageCrown.w > 0.0f) draw.foliageCrownVerticalScale = FoliageCrownVerticalScale(command);
                draw.shadowBoundsCenter = command.worldBounds.center;
                draw.shadowBoundsRadius = command.worldBounds.radius;
                draw.firstIndex = firstIndex;
                draw.indexCount = indexCount;
                if (!deformed && (!command.jointMatrices || command.jointMatrices->empty()) &&
                    !command.instanceModels && command.submeshIndex < command.mesh->GetSubmeshCount())
                {
                    const auto &submesh = command.mesh->GetSubmesh(command.submeshIndex);
                    if (submesh.hasBoundsExtents)
                        OcclusionCulling::SetRigidBounds(draw, submesh.boundsMin, submesh.boundsMax);
                    else
                    {
                        // Imported ranges lacking an AABB can still use the
                        // conservative CPU geometry bounds retained by BasicMesh.
                        const auto available = firstIndex < renderMesh->GetIndexCount() ? renderMesh->GetIndexCount() - firstIndex : 0;
                        const auto count = std::min(indexCount ? indexCount : available, available);
                        auto [cached, inserted] = rigidMesh->localBounds.try_emplace(GeometryRangeKey({firstIndex, count}));
                        if (inserted)
                            cached->second = MergeShadowGeometryClusters(SelectShadowGeometryClusters(renderMesh->GetShadowClusters(), firstIndex, count));
                        const auto &bounds = cached->second;
                        if (glm::all(glm::greaterThanEqual(bounds.extents, glm::vec3(0))))
                            OcclusionCulling::SetRigidBounds(draw, bounds.center - bounds.extents, bounds.center + bounds.extents);
                    }
                }
                if (deformed)
                {
                    OcclusionCulling::SetLocalBounds(draw, deformed->boundsCenter - deformed->boundsExtents,
                                                    deformed->boundsCenter + deformed->boundsExtents);
                    draw.shadowBoundsCenter = glm::vec3(command.model * glm::vec4(deformed->boundsCenter, 1));
                    draw.shadowBoundsRadius = deformed->boundsRadius * std::max({glm::length(glm::vec3(command.model[0])), glm::length(glm::vec3(command.model[1])), glm::length(glm::vec3(command.model[2]))});
                }
                const std::size_t lodCount = command.submeshIndex < command.mesh->GetSubmeshCount()
                                                 ? command.mesh->GetSubmeshLodCount(command.submeshIndex)
                                                 : 1u;
                draw.normalizedLod = lodCount > 1
                                         ? static_cast<float>(drawLod) /
                                               static_cast<float>(lodCount - 1)
                                         : 0.0f;
                // Scene imports commonly leave rigid architectural submeshes marked non-static.
                // VCT content signatures already invalidate moved rigid draws, so the Static flag
                // is a caching hint rather than a requirement for contributing to GI. Skinned
                // geometry remains excluded until the voxelizer supports joint transforms.
                draw.contributesToGi = draw.contributesToGi && (!command.jointMatrices || command.jointMatrices->empty());
                if (!deformed && command.submeshIndex < command.mesh->GetSubmeshCount())
                {
                    const auto &local = command.mesh->GetSubmesh(command.submeshIndex).bounds;
                    if (local.radius > 0.0f)
                        draw.localBoundingSphere = glm::vec4(local.center, local.radius);
                }
                if (draw.shaderGraphProgram && draw.shaderGraphProgram->data.header.z > 0)
                {
                    draw.shadowBoundsRadius = -1.0f;
                    draw.localBoundingSphere.w = -1.0f;
                }
                draw.previousModel = command.previousModel;
                draw.instanceModels = command.instanceModels;
                draw.previousInstanceModels = command.previousInstanceModels;
                draw.maxInstanceRadius = deformed ? draw.shadowBoundsRadius : MaxInstanceRadius(command);
                // A LOD range as the draws address it: identical ranges share one canonical copy.
                const auto canonicalFirst = [&](const Submesh::LodRange &range)
                {
                    const auto canonical = rigidMesh->canonicalGeometry.find(GeometryRangeKey({range.indexOffset, range.indexCount}));
                    return canonical != rigidMesh->canonicalGeometry.end() ? canonical->second : range.indexOffset;
                };
                // Instanced casters (foliage cells) take one LOD for a whole cell, and draw it into every clipmap level
                // of virtual shadow maps, whose coarse levels cannot resolve it; their chain lets those levels draw
                // coarser LODs. Shared packets move between the visible and shadow lists, so every list's draws carry
                // it, and only virtual shadow maps read it.
                if (rigidMesh && !emissiveGi && lodCount > 1 && command.instanceModels && command.instanceModels->size() > 1)
                {
                    auto &chain = rigidMesh->shadowCasterLods[command.submeshIndex];
                    if (!chain)
                    {
                        auto built = std::make_shared<ShadowCasterLodChain>();
                        built->boundsRadius = command.mesh->GetBounds().radius;
                        const auto triangles = MeshTrianglesPerLod(*command.mesh, lodCount);
                        for (std::size_t lod = 0; lod < lodCount; ++lod)
                        {
                            const auto range = command.mesh->GetSubmeshLodRange(command.submeshIndex, lod);
                            built->lods.push_back({canonicalFirst(range), range.indexCount, triangles[lod]});
                        }
                        chain = std::move(built);
                    }
                    draw.shadowCasterLods = chain;
                    draw.shadowCasterLod = static_cast<std::uint32_t>(std::min<std::size_t>(drawLod, lodCount - 1));
                }
                // Camera passes pick each instance chunk's LOD (foliage clusters span many LODs' distances).
                if (rigidMesh && !shadowOnly && !emissiveGi && lodCount > 1 && command.instanceModels &&
                    command.instanceModels->size() > 1)
                {
                    // A mesh with an impostor hands instances below the impostor's size to it (ImpostorDraws.h).
                    const float impostorBelow = command.impostor && command.impostor->parameters.Valid()
                        ? command.impostor->parameters.maxScreenRadiusPixels : 0.0f;
                    const float distanceScale = SanitizeLodDistanceScale(command.lodDistanceScale);
                    auto &chain = rigidMesh->instanceLods[{command.submeshIndex, command.GetMinLodIndex(),
                                                           impostorBelow > 0.0f, distanceScale}];
                    if (!chain)
                    {
                        auto built = std::make_shared<BasicInstanceLodChain>();
                        built->boundsCenter = command.mesh->GetBounds().center;
                        built->boundsRadius = command.mesh->GetBounds().radius;
                        built->minimumLod = command.GetMinLodIndex();
                        built->distanceScale = distanceScale;
                        // Trees in a field switch detail across a zone, not along a ring (and their impostors with them).
                        built->switchSpread = BasicInstanceLodChain::SceneSwitchSpread;
                        built->minScreenRadiusPixels = impostorBelow;
                        const auto &submesh = command.mesh->GetSubmesh(command.submeshIndex);
                        for (std::size_t lod = 0; lod < lodCount; ++lod)
                        {
                            const auto range = command.mesh->GetSubmeshLodRange(command.submeshIndex, lod);
                            built->lods.push_back({canonicalFirst(range), range.indexCount,
                                                   lod < submesh.lods.size() ? submesh.lods[lod].maxScreenRadiusPixels
                                                                             : std::numeric_limits<float>::max()});
                        }
                        built->ApplyTriangleDensity(MeshTrianglesPerLod(*command.mesh, lodCount));
                        chain = std::move(built);
                    }
                    draw.instanceLods = chain;
                    draw.instanceDrawDistance = command.maxDrawDistance;
                    if (impostorBelow > 0.0f && command.impostorOwner)
                        draw.spawnsImpostor = prepareImpostor(*command.impostor);
                }
                draw.preparationRevision = Cacheable(command) ? preparation.NextRevision() : 0;
                if (!command.material)
                    draw.preparedMaterialHash = BasicMaterialBatchHash(draw);
                entry.Store(command, revision, lod, &draw);
                preparation.Retain(entry, drawLod, emissiveGi, shadowOnly, m_preparationFrame);
                if (patch) destination[i] = std::move(draw); else destination.push_back(std::move(draw));
                ++m_timingStats.rebuiltDrawPackets;
            }
            if (patch && std::ranges::any_of(cache.entries, [](const auto &entry) { return !entry.emitted; }))
            {
                destination.clear();
                for (const auto &entry : cache.entries) if (entry.emitted) destination.push_back(*entry.draw);
            }
            return true;
        };
        const auto visibleStart = std::chrono::steady_clock::now();
        core::CpuScope visibleScope("Visible packet preparation", core::CpuCategory::Rendering);
        const bool visibleChanged = appendDraws(commands, preparation.visible, false);
        // Texture streaming demand: how many texels each visible draw wants of its material's textures.
        if (m_textureCache->streaming && m_textureCache->streaming->Enabled())
        {
            auto &streaming = *m_textureCache->streaming;
            const auto now = std::chrono::steady_clock::now();
            const glm::vec3 eye = glm::vec3(glm::inverse(cameraData.view)[3]);
            const bool orthographic = cameraData.projection[3][3] == 1.0f;
            // Output pixels per radian at the view's centre (perspective), or per world unit (orthographic).
            const float pixelsPerUnit = 0.5f * static_cast<float>(height) * std::abs(cameraData.projection[1][1]);
            const float bias = streaming.Settings().demandBias;
            for (const auto &command : commands)
            {
                if (!command.material || !command.mesh)
                    continue;
                const auto found = preparation.materials.find(command.material);
                if (found == preparation.materials.end() || found->second.streamedTextures.empty())
                    continue;
                const glm::vec2 uvScale = glm::abs(found->second.draw.uvScale);
                const float repeat = streaming.MeshUvRepeat(*command.mesh) * std::max(uvScale.x, uvScale.y);
                // Without bounds nothing says how small the draw is: it wants everything.
                const float texels = !(command.worldBounds.radius > 0.0f) ? 1.0e9f
                    : orthographic ? 2.0f * command.worldBounds.radius * pixelsPerUnit / std::max(repeat, 1.0e-3f) * bias
                    : StreamingDemandTexels(command.worldBounds.radius, glm::distance(eye, command.worldBounds.center),
                                            pixelsPerUnit, repeat, bias);
                for (const auto &[texture, kind] : found->second.streamedTextures)
                    streaming.NoteDemand(texture, static_cast<TextureCacheKind>(kind), texels, now);
            }
        }
        visibleScope.End();
        const auto batchingStart = std::chrono::steady_clock::now();
        m_timingStats.visiblePreparationMs = millisecondsBetween(visibleStart, batchingStart);
        core::CpuScope batchingScope("Opaque packet batching", core::CpuCategory::Rendering);
        if (visibleChanged)
        {
            const auto nextRevision = [&] { return preparation.NextRevision(); };
            const auto batches = preparation.opaqueBatches.Update(preparation.visible.draws, preparation.batched, nextRevision);
            m_timingStats.reusedOpaqueBatchGroups = batches.reused;
            m_timingStats.rebuiltOpaqueBatchGroups = batches.rebuilt;
            m_timingStats.rebuiltOpaqueBatchDraws = batches.rebuiltDraws;
        }
        auto &draws = preparation.batched;
        batchingScope.End();
        // Outlined commands keep their own unbatched packets, one list per layer: batching would merge them with
        // instances of the same mesh and material that are not outlined, or are outlined in another style.
        std::array<BasicOutlineLayer, MaxOutlineLayers> outlineLayers{};
        std::size_t outlineLayerCount = 0;
        for (std::size_t layer = 0; layer < MaxOutlineLayers; ++layer)
        {
            auto &list = preparation.outlines[layer];
            if (layer >= m_outlineLayers.size())
            {
                if (!list.entries.empty())
                    list = {};
                continue;
            }
            const auto &entities = m_outlineLayers[layer].entities;
            m_outlineCommands.clear();
            for (const auto &command : commands)
                if (command.ownerEntity && std::ranges::binary_search(entities, command.ownerEntity))
                    m_outlineCommands.push_back(&command);
            appendDraws(RenderCommandView(m_outlineCommands), list, false);
            if (!list.draws.empty())
                outlineLayers[outlineLayerCount++] = {m_outlineLayers[layer].style, list.draws};
        }
        const auto shadowStart = std::chrono::steady_clock::now();
        m_timingStats.batchingMs = millisecondsBetween(batchingStart, shadowStart);
        core::CpuScope shadowPacketScope("Shadow packet preparation", core::CpuCategory::Rendering);
        if (prepareShadowCasters)
            appendDraws(directionalShadowCommands, preparation.shadows, true);
        else
            preparation.shadows = {};
        auto &shadowDraws = preparation.shadows.draws;
        shadowPacketScope.End();
        m_timingStats.shadowPreparationMs = millisecondsBetween(shadowStart, std::chrono::steady_clock::now());
        translationScope.End();
        const auto translationEnd = std::chrono::steady_clock::now();
        core::CpuScope setupScope("Scene setup", core::CpuCategory::Rendering);
        m_timingStats.commandTranslationMs = millisecondsBetween(totalStart, translationEnd);
        m_timingStats.visibleDrawCount = draws.size();
        m_timingStats.visibleInstanceCount = std::accumulate(
            draws.begin(), draws.end(), std::size_t{0}, [](std::size_t count, const BasicDraw &draw)
            {
                return count + (draw.instanceModels && !draw.instanceModels->empty()
                                    ? draw.instanceModels->size() : 1u);
            });
        m_timingStats.shadowCandidateCount = shadowDraws.size();

        // Visibility is transient. Evicting resources that are merely outside
        // the current camera frustum makes camera rotation synchronously rebuild
        // meshes, texture mip chains, staging buffers, and Vulkan submissions.
        // Retain the scene cache for the renderer lifetime; Shutdown is the
        // explicit ownership boundary used on project/backend changes.

        m_drawCount = draws.size();
        glm::mat4 projection = cameraData.projection;
        // CameraData uses GLM's negative-one-to-one clip depth; Vulkan uses
        // zero-to-one.
        if (m_device->UsesZeroToOneClipDepth())
        {
            glm::mat4 depthRangeConversion(1.0f);
            depthRangeConversion[2][2] = 0.5f;
            depthRangeConversion[3][2] = 0.5f;
            projection = depthRangeConversion * projection;
        }
        // Keep the camera projection itself immutable. Temporal jitter is a
        // translation in homogeneous clip space, not an intrinsic change to
        // the perspective projection. Retaining this matrix also avoids
        // reconstructing the unjittered form with projection-layout-specific
        // element edits below.
        const glm::mat4 unjitteredProjection = projection;
        if (hasSceneLights)
        {
            effectiveLighting.pointLights.clear();
            effectiveLighting.spotLights.clear();
            effectiveLighting.rectLights.clear();
            // The renderer shades a limited number of local lights and gives a few of them shadow maps, in list order:
            // list the most important first rather than in scene order.
            std::vector<const scene::Light *> localSceneLights;
            std::vector<LocalLightCandidate> candidates;
            for (const auto *light : sceneLights)
            {
                if (!light || light->EffectiveIntensity() <= 0 || light->GetRange() <= 0 || light->type == scene::LightType::Directional)
                    continue;
                // Baked lights reach surfaces only through lightmaps and ambient volumes.
                if (effectiveLighting.bakedLighting.active && light->bakeMode == LightBakeMode::Baked)
                    continue;
                const auto type = light->type == scene::LightType::Point ? LocalLightCandidate::Type::Point
                                : light->type == scene::LightType::Spot ? LocalLightCandidate::Type::Spot
                                                                       : LocalLightCandidate::Type::Rect;
                localSceneLights.push_back(light);
                candidates.push_back({reinterpret_cast<std::uintptr_t>(light), type, light->position, light->GetRange(),
                                      light->EffectiveIntensity(),
                                      lighting.localShadowsEnabled && light->castsShadows && type != LocalLightCandidate::Type::Rect});
            }
            const auto lightOrder = m_localLightSelector.Order(candidates, glm::vec3(glm::inverse(cameraData.view)[3]),
                                                               cameraData.projection * cameraData.view);
            effectiveLighting.shadedLocalLights = m_localLightSelector.ShadedCounts();
            effectiveLighting.droppedLocalLights = m_localLightSelector.DroppedCount();
            for (const auto index : lightOrder)
            {
                const auto *light = localSceneLights[index];
                BasicPointLight local{light->position, light->GetRange(), light->color,
                                      light->EffectiveIntensity(), lighting.localShadowsEnabled && light->castsShadows};
                local.reachesView = m_localLightSelector.ReachesView(index);
                local.sourceRadius = light->sourceRadius;
                local.sourceLength = light->type == scene::LightType::Point ? light->sourceLength : 0.0f;
                local.sourceAxis = light->direction;
                local.contactShadowLength = m_graphicsQuality.AllowsContactShadows() ? light->contactShadowLength : 0.0f;
                local.tracedShadows = lighting.localShadowsEnabled && light->tracedShadows && m_graphicsQuality.AllowsTracedShadows();
                local.volumetricScattering = light->volumetricScattering;
                local.lightChannels = light->lightChannels == 0 ? std::uint8_t(1) : light->lightChannels;
                if (light->type == scene::LightType::Spot && light->cookie)
                {
                    local.cookie = uploadTexture(light->cookie, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Light cookie");
                    local.cookieRight = light->right;
                }
                // Nadir along the light's forward axis (a spot's beam), horizontal 0 along its x axis.
                if (light->type != scene::LightType::Rect)
                    local.profile = {light->profile, light->direction, light->right};
                if (light->type == scene::LightType::Point)
                    effectiveLighting.pointLights.push_back(local);
                else if (light->type == scene::LightType::Spot)
                    effectiveLighting.spotLights.push_back({local, light->direction, light->spotCone});
                else if (light->type == scene::LightType::Rect)
                {
                    local.castsShadows = false;
                    local.sourceRadius = 0.0f;
                    effectiveLighting.rectLights.push_back(
                        {local, light->direction, light->right, light->sourceWidth, light->sourceHeight});
                }
            }
        }
        if (scene || !effectiveLighting.localIblEnabled) effectiveLighting.iblCaptures = {};
        if (scene || !effectiveLighting.localIblEnabled)
        {
            effectiveLighting.diffuseProbeAtlas = {};
            effectiveLighting.diffuseProbeHitPointRow = effectiveLighting.diffuseProbeSummaryRow = 0;
            effectiveLighting.diffuseProbeVolumesPrepared = false;
            effectiveLighting.diffuseProbeReflections = false;
        }
        UploadLightmapAtlas(scene, effectiveLighting);
        // One scene walk: HasBakedProbeVolume() would collect the same volumes again.
        auto volumes = scene && effectiveLighting.localIblEnabled
            ? scene->GetBakedProbeVolumes() : decltype(scene->GetBakedProbeVolumes()){};
        if (!volumes.empty()) {
            if (volumes.size()>PLUTO_AMBIENT_PROBE_VOLUMES) volumes.resize(PLUTO_AMBIENT_PROBE_VOLUMES);
            std::size_t count=volumes.size();
            for (auto *volume:volumes) count+=volume->irradiance.size();
            const unsigned width=static_cast<unsigned>(std::min<std::size_t>(count,1024));
            if (!m_diffuseProbeAtlas || m_diffuseProbeScene != scene || m_diffuseProbeRevision != scene->GetBakedProbeRevision()) {
                const unsigned pages=static_cast<unsigned>((count+width-1)/width);
                // Keep optional acceleration within a portable 4096-row / 64 MiB
                // ceiling. Large authored volumes retain their original atlas and
                // exact shader fallback instead of growing without bound.
                const bool prepareHits = pages * (PLUTO_AMBIENT_PROBE_ROWS + PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS) <= 4096;
                const bool prepareSummary = pages * (PLUTO_AMBIENT_PROBE_ROWS + PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS + PLUTO_AMBIENT_PROBE_SUMMARY_ROWS) <= 4096;
                m_diffuseProbeHitPointRow = prepareHits ? static_cast<int>(pages * PLUTO_AMBIENT_PROBE_ROWS) : 0;
                m_diffuseProbeSummaryRow = prepareSummary ? static_cast<int>(pages * (PLUTO_AMBIENT_PROBE_ROWS + PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS)) : 0;
                const unsigned atlasRows = pages * (PLUTO_AMBIENT_PROBE_ROWS +
                    (prepareHits ? PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS : 0) +
                    (prepareSummary ? PLUTO_AMBIENT_PROBE_SUMMARY_ROWS : 0));
                std::vector<glm::vec4> pixels(static_cast<std::size_t>(width)*atlasRows);
                const auto at=[&](std::size_t index,int row)->glm::vec4 & { return pixels[(index/width*PLUTO_AMBIENT_PROBE_ROWS+row)*width+index%width]; };
                std::size_t base=volumes.size();
                for (std::size_t v=0;v<volumes.size();++v) {
                    const auto &volume=*volumes[v];
                    at(v,0)=glm::vec4(volume.origin,volume.blendDistance); at(v,1)=glm::vec4(volume.size,0);
                    at(v,2)=glm::vec4(glm::vec3(volume.resolution),static_cast<float>(base));
                    const auto inverseBasis=glm::inverse(volume.gridBasis);
                    for (int axis=0;axis<3;++axis) at(v,3+axis)=glm::vec4(inverseBasis[0][axis],inverseBasis[1][axis],inverseBasis[2][axis],0);
                    const auto sky=AmbientVolumeSky(volume);
                    at(v,3).w=sky.x; at(v,4).w=sky.y;
                    const bool directional=volume.HasDirectionalData();
                    const bool normals=directional && volume.visibilityNormals.size()==volume.irradiance.size();
                    const bool skyVisibility=volume.HasSkyVisibility();
                    for (std::size_t i=0;i<volume.irradiance.size();++i) {
                        const int x=static_cast<int>(i%volume.resolution.x), y=static_cast<int>(i/volume.resolution.x%volume.resolution.y), z=static_cast<int>(i/(volume.resolution.x*volume.resolution.y));
                        at(base+i,0)=directional ? volume.positions[i] : glm::vec4(volume.GridToWorld((glm::vec3(x,y,z)+.5f)/glm::vec3(volume.resolution)),1);
                        for (int c=0;c<9;++c) at(base+i,1+c)=glm::vec4(directional ? volume.sphericalHarmonics[i][c] : c==0 ? volume.irradiance[i]/.282095f : glm::vec3(0),0);
                        at(base+i,1).w=normals ? 1.0f : 0.0f;
                        // Sky visibility in the spare .w of SH rows 2-5 (AmbientProbeSampling.slang
                        // evaluateProbeLighting): share, then gradient. Without it: fully open.
                        const glm::vec4 visible=skyVisibility ? volume.skyVisibility[i] : glm::vec4(0,0,0,1);
                        at(base+i,2).w=visible.w; at(base+i,3).w=visible.x; at(base+i,4).w=visible.y; at(base+i,5).w=visible.z;
                        // The Mixed sun's baked visibility in SH row 6's .w (AmbientProbeSampling.slang
                        // probeSunVisibility, for shadowmask). Without it: lit, as before shadowmask.
                        at(base+i,6).w=volume.HasSunVisibility() ? volume.sunVisibility[i] : 1.0f;
                        for (int t=0;t<PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS;++t)
                        {
                            const float depth = directional ? volume.visibility[i][t] : glm::length(volume.size);
                            const glm::vec3 normal = normals ? volume.visibilityNormals[i][t] : glm::vec3(0);
                            at(base+i,10+t)=glm::vec4(depth, normal);
                            if (!prepareHits) continue;
                            const glm::vec2 oct = (glm::vec2(t % 8, t / 8) + .5f) / 4.0f - 1.0f;
                            glm::vec3 ray(oct, 1.0f - std::abs(oct.x) - std::abs(oct.y));
                            if (ray.z < 0)
                                ray = glm::vec3((1.0f-std::abs(oct.y))*(oct.x>=0 ? 1.0f : -1.0f),
                                                (1.0f-std::abs(oct.x))*(oct.y>=0 ? 1.0f : -1.0f), ray.z);
                            const glm::vec3 point = glm::normalize(ray) * depth;
                            const std::size_t index = base+i;
                            const std::size_t row = m_diffuseProbeHitPointRow + index/width*
                                PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS + t;
                            pixels[row*width + index%width] = glm::vec4(point, glm::dot(normal, point));
                        }
                        if (normals && prepareSummary)
                        {
                            const std::size_t index = base+i;
                            const auto hit = [&](int t) {
                                return pixels[(m_diffuseProbeHitPointRow + index/width*PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS + t)*width + index%width];
                            };
                            for (int y = -1; y < 8; ++y) for (int x = -1; x < 8; ++x)
                            {
                                const auto summary = SummarizeProbeVisibilityCell(x,y,
                                    [&](int t) { return at(index,10+t); }, hit);
                                const std::size_t row = m_diffuseProbeSummaryRow + index/width*PLUTO_AMBIENT_PROBE_SUMMARY_ROWS +
                                    ((y+1)*9 + x+1)*2;
                                pixels[row*width + index%width] = summary.plane;
                                pixels[(row+1)*width + index%width] = summary.bounds;
                            }
                        }
                    }
                    base+=volume.irradiance.size();
                }
                rhi::TextureDescriptor descriptor;
                descriptor.width=width; descriptor.height=atlasRows;
                descriptor.format=rhi::Format::R32G32B32A32Float;
                descriptor.debugName="Ambient light volumes: metadata, SH and surface visibility";
                m_diffuseProbeAtlas=rhi::Texture(*m_device,m_device->CreateTexture(descriptor,std::as_bytes(std::span(pixels))));
                m_diffuseProbeScene=scene; m_diffuseProbeRevision=scene->GetBakedProbeRevision();
            }
            effectiveLighting.diffuseProbeAtlas=m_diffuseProbeAtlas.Get();
            effectiveLighting.diffuseProbeVolumeCount=static_cast<int>(volumes.size());
            effectiveLighting.diffuseProbeAtlasWidth=static_cast<int>(width);
            effectiveLighting.diffuseProbeHitPointRow = m_diffuseProbeHitPointRow;
            effectiveLighting.diffuseProbeSummaryRow = m_diffuseProbeSummaryRow;
            effectiveLighting.diffuseProbeVolumesPrepared = true;
            std::size_t base = volumes.size();
            for (std::size_t v = 0; v < volumes.size(); ++v)
            {
                const auto &volume = *volumes[v];
                auto &parameters = effectiveLighting.diffuseProbeVolumes[v];
                parameters.origin = glm::vec4(volume.origin, volume.blendDistance);
                parameters.size = glm::vec4(volume.size,
                    volume.HasDirectionalData() && volume.visibilityNormals.size() == volume.irradiance.size() ? 1.0f : 0.0f);
                parameters.resolutionBase = glm::vec4(glm::vec3(volume.resolution), static_cast<float>(base));
                const auto inverseBasis = glm::inverse(volume.gridBasis);
                for (int axis = 0; axis < 3; ++axis)
                    parameters.worldToGridRows[axis] = glm::vec4(inverseBasis[0][axis], inverseBasis[1][axis], inverseBasis[2][axis], 0);
                const auto sky = AmbientVolumeSky(volume);
                parameters.worldToGridRows[0].w = sky.x;
                parameters.worldToGridRows[1].w = sky.y;
                // Fog reads the probes' sky visibility only where it was baked (FogAmbientVolumes.slang).
                parameters.worldToGridRows[2].w = volume.HasSkyVisibility() ? 1.0f : 0.0f;
                effectiveLighting.diffuseProbeReflections = effectiveLighting.diffuseProbeReflections || sky.y > 0.0f;
                base += volume.irradiance.size();
            }
        }
        UploadAdaptiveProbeVolume(effectiveLighting.localIblEnabled ? scene : nullptr, effectiveLighting);
        if (scene && effectiveLighting.localIblEnabled)
        {
            const auto &sceneCaptures = scene->GetIblCaptureVolumes();
            std::size_t index = 0;
            for (const std::size_t candidate : m_residentCaptures)
            {
                const auto &capture = sceneCaptures[candidate];
                if (capture.realtime)
                {
                    // Rendered by RealtimeReflectionCaptures before this frame; absent until every face exists.
                    const auto atlas = m_realtimeReflectionCaptures
                        ? m_realtimeReflectionCaptures->Find(capture.realtime->source) : std::nullopt;
                    if (!atlas) continue;
                    effectiveLighting.iblCaptures[index++] = {.atlas = atlas->texture, .origin = capture.origin,
                        .size = capture.size, .intensity = capture.intensity, .blendDistance = capture.blendDistance,
                        .resolution = atlas->resolution, .relightFromAmbient = false,
                        .infiniteProjection = capture.infiniteProjection, .specularOnly = true, .revision = atlas->revision};
                    continue;
                }
                const auto *source = capture.environmentMapTexture;
                auto &cached = m_iblCaptures[source];
                // Prepare prefilters stale captures on the GPU when it can; what it could not is built here, on the CPU.
                if (!IsBakedCaptureCurrent(cached, *source) && !BuildBakedCapture(*source, cached, nullptr)) continue;
                effectiveLighting.iblCaptures[index++] = {cached.atlas.Get(), capture.origin, capture.size,
                    capture.intensity, capture.blendDistance, static_cast<float>(cached.resolution), cached.irradiance,
                    capture.relightFromAmbient, capture.infiniteProjection, false, cached.serial};
                effectiveLighting.diffuseProbeReflections = effectiveLighting.diffuseProbeReflections ||
                    (capture.relightFromAmbient && (!volumes.empty() || effectiveLighting.HasAdaptiveProbeVolume()));
            }
        }
        // Camera-relative lighting consumers (surface cascade selection,
        // volumetric fog, and voxel injection) must use the camera passed to
        // this render call. Do not rely on every frontend duplicating it into
        // BasicLighting correctly.
        effectiveLighting.cameraPosition = glm::vec3(glm::inverse(cameraData.view)[3]);
        effectiveLighting.view = cameraData.view;
        // The physical-sky pass is also the source of the directional
        // environment seen by opaque materials. Keeping this transfer here
        // makes every RHI caller (editor, runtime, and tests) use one contract.
        if (const auto sky = std::ranges::find_if(atmosphereEffects, [](const BasicPostProcessEffect &effect)
                                                  { return effect.type == BasicPostProcessEffectType::PhysicalSky; });
            sky != atmosphereEffects.end())
        {
            effectiveLighting.physicalSkyEnabled = true;
            effectiveLighting.physicalSkyExposure = sky->exposure;
            effectiveLighting.physicalSkyParameters = sky->parameters;
            effectiveLighting.physicalSkyAtmosphere =
                m_graphicsQuality.AllowsPhysicallyBasedSky() ? sky->atmosphere : glm::vec4(0.0f);
        }
        if (effectiveLighting.shadowsEnabled)
        {
            const float shadowDistance = effectiveLighting.shadowDistance > 0.0f
                                             ? std::min(cameraData.farPlane, effectiveLighting.shadowDistance)
                                             : cameraData.farPlane;
            const float casterDistance = effectiveLighting.shadowCasterDistance > 0.0f
                                             ? effectiveLighting.shadowCasterDistance
                                             : shadowDistance;
            effectiveLighting.shadowDistance = shadowDistance;
            effectiveLighting.shadowCasterDistance = casterDistance;
            if (effectiveLighting.shadowMethod == ShadowMethod::Cascaded)
            {
                const std::uint32_t cascadeCount = std::clamp(effectiveLighting.shadowCascadeCount, 1u, 4u);
                const float cameraNear = std::max(cameraData.nearPlane, 0.01f);
                for (std::uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
                {
                    const float splitFactor = static_cast<float>(cascade + 1u) / static_cast<float>(cascadeCount);
                    const float logarithmic = cameraNear * std::pow(shadowDistance / cameraNear, splitFactor);
                    const float uniform = cameraNear + (shadowDistance - cameraNear) * splitFactor;
                    effectiveLighting.shadowCascadeSplits[cascade] = glm::mix(
                        uniform, logarithmic, std::clamp(effectiveLighting.shadowSplitLambda, 0.0f, 1.0f));
                }
                if (cascadeCount > 1 && effectiveLighting.shadowNearCascadeDistance > cameraNear)
                {
                    const float nearCascadeEnd = std::clamp(
                        effectiveLighting.shadowNearCascadeDistance,
                        cameraNear + 0.01f,
                        shadowDistance - 0.01f * static_cast<float>(cascadeCount - 1));
                    effectiveLighting.shadowCascadeSplits[0] = nearCascadeEnd;
                    // Treat the explicitly-sized near cascade as a fixed first
                    // partition, then redistribute the remaining range. Merely
                    // replacing split zero can leave split one almost coincident
                    // with it for high logarithmic lambdas (for example 8.00 and
                    // 8.08), producing a visibly degenerate shadow projection.
                    for (std::uint32_t cascade = 1; cascade < cascadeCount; ++cascade)
                    {
                        const float factor = static_cast<float>(cascade) /
                                             static_cast<float>(cascadeCount - 1);
                        const float logarithmic = nearCascadeEnd *
                            std::pow(shadowDistance / nearCascadeEnd, factor);
                        const float uniform = nearCascadeEnd +
                            (shadowDistance - nearCascadeEnd) * factor;
                        effectiveLighting.shadowCascadeSplits[cascade] = glm::mix(
                            uniform, logarithmic,
                            std::clamp(effectiveLighting.shadowSplitLambda, 0.0f, 1.0f));
                    }
                }
                for (std::uint32_t cascade = 1; cascade < cascadeCount; ++cascade)
                    effectiveLighting.shadowCascadeSplits[cascade] = std::max(
                        effectiveLighting.shadowCascadeSplits[cascade],
                        effectiveLighting.shadowCascadeSplits[cascade - 1] + 0.01f);
                effectiveLighting.shadowCascadeSplits[cascadeCount - 1] = shadowDistance;

                if (!m_renderingSettings.retainShadowCascades)
                    m_cascadeRetention->Reset();
                for (std::uint32_t cascade = 0; cascade < cascadeCount; ++cascade)
                {
                    const float cascadeNear = cascade == 0 ? cameraNear
                                                           : effectiveLighting.shadowCascadeSplits[cascade - 1];
                    auto projection = BuildDirectionalShadowProjection(
                        cameraData, effectiveLighting, cascadeNear,
                        effectiveLighting.shadowCascadeSplits[cascade], casterDistance,
                        std::clamp(static_cast<std::uint32_t>(std::lround(
                                       effectiveLighting.shadowResolution * std::pow(
                                                                                std::clamp(effectiveLighting.shadowCascadeResolutionFalloff, 0.25f, 1.0f),
                                                                                static_cast<float>(cascade)))),
                                   256u, 8192u));
                    if (m_renderingSettings.retainShadowCascades && m_cascadeRetention->Retain(cascade, projection))
                        ++m_timingStats.retainedShadowCascades;
                    effectiveLighting.shadowMatrices[cascade] = projection.matrix;
                    effectiveLighting.shadowCascadeMetrics[cascade] = {
                        projection.worldTexelSize, projection.depthRange, 0.0f, 0.0f};
                }
                effectiveLighting.shadowFlipY = true;
                if (!m_device->UsesZeroToOneClipDepth())
                {
                    effectiveLighting.shadowDepthScale = 0.5f;
                    effectiveLighting.shadowDepthBias = 0.5f;
                }
            }
        }
        std::vector<BasicPostProcessEffect> basicEffects(atmosphereEffects.begin(), atmosphereEffects.end());
        if (scene && m_sceneEffectsEnabled)
        {
            auto oceans = CollectRhiOceans(*scene, effectiveLighting, cameraData.tagFilter);
            basicEffects.insert(basicEffects.end(), std::make_move_iterator(oceans.begin()), std::make_move_iterator(oceans.end()));
        }
        for (const auto *effect : postProcessEffects)
        {
            if (!effect || !effect->IsEnabled())
                continue;
            if (auto adapted = AdaptPostProcessEffect(*effect, cameraData.nearPlane, cameraData.farPlane))
            {
                basicEffects.push_back(std::move(*adapted));
            }
        }
        // One fog medium per view: the scene's height fog (docs/FOG.md). Fog volumes in reach of the camera get a fog
        // pass even without height fog.
        const bool fogVolumesInView = !effectiveLighting.fogVolumes.empty() &&
            !SelectFogVolumes(effectiveLighting.fogVolumes, effectiveLighting.cameraPosition,
                              cameraData.projection * cameraData.view, HeightFogSettings::kMaxVolumetricDistance, 1).empty();
        ResolveFogEffects(basicEffects, fogVolumesInView);
        std::erase_if(basicEffects, [&](const auto &effect) { return !m_graphicsQuality.Allows(effect.type); });
        // Realtime GI: Off While Baked. Lightmapped surfaces already ignore DDGI and SSGI, which still cost their full
        // update and trace; ambient volumes light moving and unlightmapped surfaces, fog and glass instead.
        if (effectiveLighting.bakedLighting.active && effectiveLighting.bakedLighting.realtimeGiOff)
            m_timingStats.realtimeGiSkippedForBake = std::erase_if(basicEffects, [](const auto &effect) {
                return effect.type == BasicPostProcessEffectType::DDGI || effect.type == BasicPostProcessEffectType::SSGI;
            }) > 0;
        // A Scene Composite without a debug view only copies the scene (SceneComposite.slang): leave it out, and with
        // it the normal, material and motion targets it would otherwise make the geometry pass write.
        std::erase_if(basicEffects, [](const auto &effect) {
            return effect.type == BasicPostProcessEffectType::SceneComposite && effect.quality == 0u;
        });
        // The tier's fog ceilings: the fog's steps and trace resolution, and its froxel grid.
        for (auto &effect : basicEffects)
            m_graphicsQuality.Apply(effect);
        m_renderer->SetFogFroxelDetail(m_graphicsQuality.FogFroxelDetail());
        m_renderer->SetMaterialSampling(m_graphicsQuality.GetMaterialSampling());
        // Whether static casters can leave the sun's realtime shadow maps depends on what else reads them.
        PlanShadowmask(effectiveLighting, basicEffects);
        m_timingStats.shadowmask = effectiveLighting.bakedLighting.shadowmask;
        m_timingStats.shadowmaskStaticCastersKept = effectiveLighting.bakedLighting.shadowmask
            ? StaticShadowCastersNeeded(effectiveLighting, basicEffects) : nullptr;
        for (auto &effect : basicEffects)
            // Atmosphere packets own lane 5 (sky night parameters, the cloud light source).
            if (HasInput(InputsFor(effect.type), BasicPostProcessInput::Depth) &&
                effect.type != BasicPostProcessEffectType::PhysicalSky &&
                effect.type != BasicPostProcessEffectType::VolumetricCloud)
            {
                effect.parameters[5].z = cameraData.nearPlane;
                effect.parameters[5].w = cameraData.farPlane;
            }
        std::stable_sort(basicEffects.begin(), basicEffects.end(), [](const auto &lhs, const auto &rhs)
                         { return StageFor(lhs.type) < StageFor(rhs.type); });
        // Raw diagnostic views must not be adapted or tone-mapped as scene color.
        // Doing so allows auto exposure to flatten AO/indirect buffers to grey.
        const auto terminalDiagnostic = std::find_if(basicEffects.begin(), basicEffects.end(), [](const auto &effect)
                                                     { return (effect.type == BasicPostProcessEffectType::SSAO && effect.parameters[1].y > 0.5f) ||
                                                              (effect.type == BasicPostProcessEffectType::SSGI && effect.parameters[1].z > 0.5f) ||
                                                              (effect.type == BasicPostProcessEffectType::DDGI && IsDdgiTerminalView(effect)) ||
                                                              (effect.type == BasicPostProcessEffectType::SceneComposite && effect.quality != 0u); });
        if (terminalDiagnostic != basicEffects.end())
        {
            const bool displayIndirect = terminalDiagnostic->type == BasicPostProcessEffectType::SSGI ||
                terminalDiagnostic->type == BasicPostProcessEffectType::DDGI;
            basicEffects.erase(terminalDiagnostic + 1, basicEffects.end());
            if (displayIndirect)
            {
                // Indirect lighting is HDR scene radiance, not a normalized
                // diagnostic colour. A fixed display transform makes faint GI
                // visible without auto exposure concealing on/off differences.
                BasicPostProcessEffect display{BasicPostProcessEffectType::ToneMapping};
                display.exposure = 1.0f;
                display.gamma = 2.2f;
                basicEffects.push_back(display);
            }
        }
        const auto taa = std::find_if(basicEffects.begin(), basicEffects.end(), [](const auto &effect)
                                      { return effect.type == BasicPostProcessEffectType::TAA; });
        glm::vec2 jitterPixels(0.0f);
        if (useTemporalUpscaler || taa != basicEffects.end())
        {
            // AMD's temporal sequence length grows with the square of the
            // upscaling ratio (18/23/32/72 samples for the standard modes).
            // Reusing a short sequence at 3x visibly repeats the camera offset.
            const float upscaleRatio = useTemporalUpscaler
                                           ? static_cast<float>(outputSize.width) /
                                                 static_cast<float>(std::max(renderSize.width, 1u))
                                           : std::sqrt(2.0f);
            const std::uint64_t jitterPhaseCount = static_cast<std::uint64_t>(
                std::max(1l, std::lround(8.0f * upscaleRatio * upscaleRatio)));
            const std::uint64_t sample = m_temporalFrameIndex++ % jitterPhaseCount + 1u;
            // FSR/DLSS replace native TAA and require their full subpixel
            // sequence. Native TAA controls must not disable, shrink, or
            // replace that sequence with the four-pixel diagnostic pattern.
            const bool useNativeTaaJitter = !useTemporalUpscaler && taa != basicEffects.end();
            const bool jitterDebug = useNativeTaaJitter && taa->parameters[3].x > 0.5f;
            const float strength = useNativeTaaJitter
                                       ? std::clamp(taa->parameters[1].w, 0.0f, 2.0f)
                                       : 1.0f;
            if (jitterDebug)
            {
                const float direction = (m_temporalFrameIndex & 1u) == 0u ? -1.0f : 1.0f;
                jitterPixels = glm::vec2(direction * 4.0f, -direction * 4.0f);
            }
            else
            {
                jitterPixels = glm::vec2(Halton(sample, 2u) - 0.5f,
                                         Halton(sample, 3u) - 0.5f) * strength;
            }
            const glm::vec2 jitterNdc = jitterPixels *
                                        glm::vec2(2.0f / static_cast<float>(width),
                                                  2.0f / static_cast<float>(height));
            if (taa != basicEffects.end())
                taa->parameters[2] = {jitterNdc * 0.5f, m_previousTemporalJitterNdc * 0.5f};
            // BasicRenderer applies this offset directly to SV_Position. The
            // camera matrix remains unjittered for stable motion vectors and
            // SDK metadata; the former matrix-edit path did not affect the
            // rasterized geometry on the active Vulkan shader path.
            m_previousTemporalJitterNdc = jitterNdc;
        }
        else
        {
            m_temporalFrameIndex = 0;
            m_previousTemporalJitterNdc = glm::vec2(0.0f);
        }
        const glm::mat4 currentUnjitteredViewProjection = unjitteredProjection * cameraData.view;
        rhi::TemporalUpscalerFrame upscalerFrame{};
        if (useTemporalUpscaler)
        {
            const glm::mat4 clipToPrevious = m_upscalerHistoryValid
                ? m_previousUpscalerViewProjection * glm::inverse(currentUnjitteredViewProjection)
                : glm::mat4(1.0f);
            const glm::mat4 inverseView = glm::inverse(cameraData.view);
            const glm::vec3 cameraPosition(inverseView[3]);
            const glm::vec3 cameraRight = glm::normalize(glm::vec3(inverseView[0]));
            const glm::vec3 cameraUp = glm::normalize(glm::vec3(inverseView[1]));
            const glm::vec3 cameraForward = -glm::normalize(glm::vec3(inverseView[2]));
            upscalerFrame.renderSize = renderSize;
            upscalerFrame.outputSize = outputSize;
            upscalerFrame.jitterPixels = {jitterPixels.x, jitterPixels.y};
            // BasicLit writes signed motion in normalized UV units.
            upscalerFrame.motionVectorScale = {1.0f, 1.0f};
            upscalerFrame.cameraViewToClip = RowMajor(unjitteredProjection);
            upscalerFrame.clipToCameraView = RowMajor(glm::inverse(unjitteredProjection));
            upscalerFrame.clipToPreviousClip = RowMajor(clipToPrevious);
            upscalerFrame.previousClipToClip = RowMajor(glm::inverse(clipToPrevious));
            upscalerFrame.cameraPosition = {cameraPosition.x, cameraPosition.y, cameraPosition.z};
            upscalerFrame.cameraRight = {cameraRight.x, cameraRight.y, cameraRight.z};
            upscalerFrame.cameraUp = {cameraUp.x, cameraUp.y, cameraUp.z};
            upscalerFrame.cameraForward = {cameraForward.x, cameraForward.y, cameraForward.z};
            upscalerFrame.orthographicProjection = orthographic;
            upscalerFrame.orthographicViewWidth = orthographic ? 2.0f / std::abs(unjitteredProjection[0][0]) : 0.0f;
            upscalerFrame.orthographicViewHeight = orthographic ? 2.0f / std::abs(unjitteredProjection[1][1]) : 0.0f;
            upscalerFrame.cameraNear = cameraData.nearPlane;
            upscalerFrame.cameraFar = cameraData.farPlane;
            upscalerFrame.cameraVerticalFovRadians =
                2.0f * std::atan(1.0f / std::max(std::abs(unjitteredProjection[1][1]), 0.0001f));
            upscalerFrame.cameraAspectRatio = static_cast<float>(width) / static_cast<float>(height);
            upscalerFrame.contextId = m_upscalerContextId;
            upscalerFrame.frameIndex = m_temporalFrameIndex;
            upscalerFrame.resetHistory = !m_upscalerHistoryValid || resolutionChanged;
            upscalerFrame.maxRenderSize = maximumRenderSize;
            // BasicRenderer generates velocity from unjittered current and
            // previous transforms, so SDK-side jitter cancellation must stay
            // disabled.
            upscalerFrame.motionVectorsJittered = false;
        }
        setupScope.End();
        const auto setupEnd = std::chrono::steady_clock::now();
        core::CpuScope recordingPreparationScope("Recording preparation", core::CpuCategory::Rendering);
        m_timingStats.sceneSetupMs = millisecondsBetween(translationEnd, setupEnd);
        auto &giDraws = preparation.gi.draws;
        if (std::ranges::any_of(basicEffects, [](const auto &effect)
            { return effect.type == BasicPostProcessEffectType::DDGI; }))
        {
            // shadowCommands is the frontend's unculled scene list. GI needs
            // its materials and non-shadow-casting surfaces as well.
            const auto sceneCommands = shadowCommands.empty() ? commands : shadowCommands;
            core::CpuScope giScope("GI packet preparation", core::CpuCategory::Rendering);
            const auto start = std::chrono::steady_clock::now();
            const auto excluded = SelectVctScene(sceneCommands, preparation.giSource);
            m_timingStats.giExcludedMeshes = excluded.meshes;
            m_timingStats.giExcludedLargeMeshes = excluded.large;
            // The scene list's order follows the camera's LODs (the frontend sorts by draw state), but GI's packets are
            // retained by list position at camera-independent LODs. Keep them in an order of their own, or every LOD
            // change elsewhere re-prepares the GI scene and rebuilds the ray-traced scene over it.
            std::ranges::stable_sort(preparation.giSource, [](const RenderCommand *a, const RenderCommand *b) {
                return std::tie(a->material, a->mesh, a->submeshIndex, a->ownerEntity) <
                       std::tie(b->material, b->mesh, b->submeshIndex, b->ownerEntity);
            });
            appendDraws(preparation.giSource, preparation.gi, false, true);
            m_timingStats.giPreparationMs = millisecondsBetween(start, std::chrono::steady_clock::now());
        }
        else
        {
            preparation.gi = {};
            m_timingStats.giExcludedMeshes = m_timingStats.giExcludedLargeMeshes = 0;
        }
        std::size_t particleDrawCount = 0;
        m_particleInstanceKeys.clear();
        const auto acquireParticleDraw = [&]() -> BasicParticleDraw &
        {
            if (particleDrawCount == m_particleDraws.size())
                m_particleDraws.emplace_back();
            auto &draw = m_particleDraws[particleDrawCount++];
            draw.vertices.clear();
            draw.instances.clear();
            draw.parameters = {};
            draw.texture = {};
            return draw;
        };
        if (scene && m_particleEffectsEnabled)
        {
            core::CpuScope particleScope("Particle render preparation", core::CpuCategory::Rendering);
            const auto inverseView = glm::inverse(cameraData.view);
            const auto inverseProjection = glm::inverse(cameraData.projection);
            const auto particleViewProjection = projection * cameraData.view;
            const ParticleVisibility visibility(cameraData.projection * cameraData.view);
            const glm::vec3 right = glm::normalize(glm::vec3(inverseView[0]));
            const glm::vec3 forward = -glm::normalize(glm::vec3(inverseView[2]));
            const auto hash = [](float seed) {
                const float value = std::sin(seed) * 43758.5453123f;
                return value - std::floor(value);
            };
            for (const auto *system : scene->GetParticleSystemComponents())
            {
                if (!system || !system->IsEnabled() || !system->GetOwner() || !system->GetOwner()->IsActiveInHierarchy() ||
                    (cameraData.tagFilter && !cameraData.tagFilter->Accepts(system->GetOwner())))
                    continue;
                if (system->GetParticleCount() == 0 && !system->GetTrailsEnabled())
                    continue;
                // How this view shapes the system's particles (ParticleViewShaping.h): a camera volume is wrapped
                // around the camera and fades toward its faces; any system can fade near the camera, keep a minimum
                // screen size and thin out in wet weather.
                const bool cameraVolume = system->GetSimulationSpace() == scene::ParticleSimulationSpace::CameraVolume;
                const auto &volume = system->GetCameraVolume();
                const auto &viewFade = system->GetViewFade();
                const float weatherVisibility =
                    ParticleWeatherVisibility(effectiveLighting.weather, system->GetWetWeatherFade());
                if (weatherVisibility <= 0.0f && !system->GetTrailsEnabled())
                    continue;
                const auto drawnPosition = [&](const scene::ParticleCpuData &particle)
                {
                    return cameraVolume ? WrapIntoCameraVolume(particle.position, effectiveLighting.cameraPosition, volume.size)
                                        : particle.position;
                };
                const auto viewOpacity = [&](const glm::vec3 &position)
                {
                    const glm::vec3 offset = position - effectiveLighting.cameraPosition;
                    float opacity = weatherVisibility * CameraNearFade(glm::length(offset), viewFade.nearDistance);
                    if (cameraVolume)
                        opacity *= CameraVolumeEdgeFade(offset, volume.size, volume.edgeFade);
                    return opacity;
                };
                // Cull live billboards before sorting, material lookup, and light
                // selection. Scratch capacity survives across emitters and frames.
                auto &sorted = m_sortedParticles;
                sorted.clear();
                for (const auto &particle : system->GetCpuParticles())
                {
                    if (!particle.active || particle.age >= particle.lifetime)
                        continue;
                    const glm::vec3 position = drawnPosition(particle);
                    if (viewOpacity(position) <= 0.0f)
                        continue;
                    // A minimum screen size can widen a particle by a few pixels; the cull keeps half a metre spare
                    // for it rather than projecting every particle twice.
                    const float maximumSize = std::max(system->GetSizeOverLifetimeEnabled()
                        ? std::max(std::abs(particle.size), std::abs(system->GetEndSize())) : std::abs(particle.size),
                        viewFade.minScreenSize > 0.0f ? 0.5f : 0.0f);
                    if (visibility.IsVisible(position, maximumSize * 0.707107f +
                                                 ParticleStreakLength(particle.velocity, system->GetVelocityStretch())))
                        sorted.emplace_back(&particle, glm::dot(position - effectiveLighting.cameraPosition, forward));
                }
                if (sorted.empty() && !system->GetTrailsEnabled())
                    continue;
                std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
                auto &draw = acquireParticleDraw();
                const auto drawIndex = static_cast<std::uint32_t>(particleDrawCount - 1);
                auto &parameters = draw.parameters;
                parameters.viewProjection = particleViewProjection;
                parameters.inverseProjection = inverseProjection;
                parameters.view = cameraData.view;
                auto &v = parameters.values;
                v[0] = glm::vec4(1);
                const auto bindMaterial = [&](BasicParticleDraw &packet, const std::string &reference) {
                    if (reference.empty())
                        return;
                    auto *material = core::Engine::GetInstance().GetAssetManager().LoadMaterialAsset(reference);
                    if (!material)
                        return;
                    const auto &config = material->ReadConfig();
                    packet.parameters.values[0] = config.color;
                    packet.texture = uploadTexture(config.albedoTexture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb,
                                                   "Particle albedo");
                    packet.parameters.values[1] = {config.emission, packet.texture ? 1.0f : 0.0f};
                };
                bindMaterial(draw, system->GetMaterialAssetReference());
                v[2] = {static_cast<float>(system->GetRenderShape()), static_cast<float>(system->GetRenderMode()),
                        system->GetSoftParticlesEnabled() ? 1.0f : 0.0f, system->GetSoftParticleDistance()};
                v[3] = {system->GetFlipbookColumns(), system->GetFlipbookRows(), system->GetFlipbookFramesPerSecond(),
                        system->GetFlipbookLooping() ? 1.0f : 0.0f};
                // Lane 4.y selects the lighting model (assets::ParticleLighting): 0 unlit, 1 smoke, 2 scattering.
                v[4] = {system->GetFlipbookRandomStart() ? 1.0f : 0.0f, static_cast<float>(system->GetLighting()),
                        system->GetSmokeLightingStrength(), system->GetSmokeAmbient()};
                v[5] = {glm::mat3(cameraData.view) * -effectiveLighting.directionalDirection, 0};
                v[6] = {effectiveLighting.directionalColor * effectiveLighting.directionalIntensity, 0};
                v[7] = {system->GetVolumeDensity(), system->GetVolumeNoiseStrength(), system->GetVolumeNoiseFrequency(),
                        system->GetVolumeEdgeSoftness()};
                v[8].x = system->GetVolumeSelfShadow();
                // Scattering (Particles.slang scatteringLighting); BasicRenderer adds the terrain shadow grid in lane 29.
                const auto &scattering = system->GetScattering();
                v[28] = {scattering.anisotropy, scattering.sunStrength, scattering.ambientStrength,
                         scattering.sunShadows ? 1.0f : 0.0f};
                std::vector<const scene::Light *> smokeLights;
                if (system->GetLighting() == assets::ParticleLighting::Smoke)
                    for (const auto *light : sceneLights)
                        if (light && light->type != scene::LightType::Directional && light->GetRange() > 0 && light->EffectiveIntensity() > 0)
                            smokeLights.push_back(light);
                const auto emitterPosition = system->GetOwner()->GetWorldPosition();
                const auto lightScore = [&](const scene::Light *light)
                {
                    return light->EffectiveIntensity() * LocalLightAttenuation(glm::length(light->position - emitterPosition), light->GetRange());
                };
                std::stable_sort(smokeLights.begin(), smokeLights.end(), [&](const auto *a, const auto *b)
                    { return lightScore(a) > lightScore(b); });
                const auto localCount = std::min<std::size_t>(smokeLights.size(), 4);
                v[8].y = static_cast<float>(localCount);
                for (std::size_t light = 0; light < localCount; ++light)
                {
                    const auto &local = *smokeLights[light];
                    v[9 + light] = {glm::vec3(cameraData.view * glm::vec4(local.position, 1)), local.GetRange()};
                    // Smoke has no profile table: a profiled light lights it with the profile's mean.
                    v[13 + light] = {local.color * local.UnshapedIntensity(), static_cast<float>(local.type)};
                    const auto cone = local.spotCone.Cosines();
                    v[17 + light] = {glm::mat3(cameraData.view) * local.direction, cone.x};
                    v[22][light] = cone.y;
                }
                constexpr glm::vec2 corners[] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f},
                                                 {-0.5f, 0.5f},  {0.5f, -0.5f}, {0.5f, 0.5f}};
                // Stretched particles are streak quads (vertices), drawn after the merged billboards in this
                // emitter's own back-to-front order.
                const float stretch = system->GetVelocityStretch();
                const glm::vec3 up = glm::normalize(glm::vec3(inverseView[1]));
                if (stretch > 0.0f)
                    draw.vertices.reserve(sorted.size() * 6);
                else
                    draw.instances.reserve(sorted.size());
                const float viewportHeight = static_cast<float>(renderSize.height);
                for (const auto &entry : sorted)
                {
                    const auto *particle = entry.first;
                    const glm::vec3 position = drawnPosition(*particle);
                    const float age = glm::clamp(particle->age / std::max(particle->lifetime, 0.0001f), 0.0f, 1.0f);
                    const float simulatedSize = system->GetSizeOverLifetimeEnabled()
                                                    ? glm::mix(particle->size, system->GetEndSize(), age)
                                                    : particle->size;
                    // entry.second is the particle's depth along the view.
                    const auto fit = FitParticleToScreen(
                        simulatedSize, ParticlePixelsPerMetre(cameraData.projection, viewportHeight, entry.second),
                        viewFade.minScreenSize);
                    const float size = fit.size;
                    glm::vec4 color = particle->color;
                    if (system->GetColorOverLifetimeEnabled())
                        color = glm::mix(color, system->GetEndColor(), age);
                    else
                        color.a *= 1.0f - age;
                    if (system->GetFadeInFraction() > 0)
                        color.a *= glm::smoothstep(0.0f, system->GetFadeInFraction(), age);
                    if (system->GetFadeOutFraction() > 0)
                        color.a *= 1.0f - glm::smoothstep(1.0f - system->GetFadeOutFraction(), 1.0f, age);
                    color.a *= fit.opacity * viewOpacity(position);
                    const float angle =
                        glm::radians(system->GetStartRotation() +
                                     (hash(particle->seed + 23) * 2 - 1) * system->GetStartRotationVariation()) +
                        glm::radians(system->GetRotationSpeed()) *
                            (1 + (hash(particle->seed + 24) * 2 - 1) * system->GetRotationSpeedVariation()) *
                            particle->age;
                    // Mass-conserving volumes thin with the cube of their growth;
                    // optical depth through the centre then falls with its square.
                    const float growth = particle->size > 0.0f ? simulatedSize / particle->size : 1.0f;
                    const float densityScale = system->GetVolumeConserveMass() && growth > 0.0f
                        ? 1.0f / (growth * growth * growth) : 1.0f;
                    if (stretch > 0.0f)
                    {
                        AppendParticleStreak(draw.vertices, position, particle->velocity, stretch, size,
                                             effectiveLighting.cameraPosition, right, up, color,
                                             {particle->age, densityScale, hash(particle->seed), size});
                        continue;
                    }
                    m_particleInstanceKeys.push_back({entry.second, drawIndex, static_cast<std::uint32_t>(draw.instances.size())});
                    draw.instances.push_back({glm::vec4(position, angle), color,
                        {particle->age, densityScale, hash(particle->seed), size}});
                }
                if (system->GetTrailsEnabled())
                {
                    auto &trail = acquireParticleDraw();
                    trail.parameters.viewProjection = particleViewProjection;
                    trail.parameters.inverseProjection = inverseProjection;
                    trail.parameters.view = cameraData.view;
                    trail.parameters.values[0] = glm::vec4(1);
                    trail.parameters.values[21].x = 1;
                    trail.parameters.values[2].x = 1;
                    trail.parameters.values[3] = {1, 1, 0, 0};
                    bindMaterial(trail, system->GetTrailMaterialAssetReference());
                    std::vector<scene::ParticleTrailRenderSegment> segments;
                    system->BuildTrailRenderSegments(segments);
                    for (const auto &segment : segments)
                    {
                        const auto direction = segment.end - segment.start;
                        if (glm::length(direction) <= 0.0001f || segment.width <= 0 ||
                            !visibility.IsVisible((segment.start + segment.end) * 0.5f,
                                (glm::length(direction) + segment.width) * 0.5f))
                            continue;
                        auto side = glm::cross(forward, glm::normalize(direction));
                        side = glm::length(side) > 0.0001f ? glm::normalize(side) : right;
                        side *= segment.width * 0.5f;
                        const glm::vec3 positions[] = {segment.start - side, segment.start + side, segment.end - side,
                                                       segment.end - side,   segment.start + side, segment.end + side};
                        for (int vertex = 0; vertex < 6; ++vertex)
                            trail.vertices.push_back({positions[vertex],
                                                      segment.color,
                                                      corners[vertex] + 0.5f,
                                                      {0, 1, 0, segment.width},
                                                      segment.start});
                    }
                }
            }
        }
        // Emitters were prepared independently; blend all billboards in one
        // back-to-front order so overlapping plumes composite correctly.
        const auto orderedParticleDrawCount = OrderParticleDraws(
            std::span<const BasicParticleDraw>(m_particleDraws.data(), particleDrawCount),
            m_particleInstanceKeys, m_orderedParticleDraws);
        if (const auto ssr = std::ranges::find_if(basicEffects, [](const auto &effect) { return effect.type == BasicPostProcessEffectType::SSR; }); ssr != basicEffects.end())
        {
            m_timingStats.ssrSteps = std::clamp(ssr->quality, 8u, 128u);
            m_timingStats.ssrRefinementSteps = static_cast<unsigned>(std::clamp(ssr->parameters[1].w, 0.0f, 8.0f));
            const bool full = ssr->parameters[4].w > .5f;
            m_timingStats.ssrTraceSize = full ? renderSize : rhi::Extent2D{(renderSize.width + 1) / 2, (renderSize.height + 1) / 2};
        }
        std::vector<BasicDecalDraw> decals;
        if (scene && m_sceneEffectsEnabled && scene == core::Engine::GetInstance().GetScene())
        {
            const float decalDistance = m_graphicsQuality.DecalDistance();
            for (const auto &command : core::Engine::GetInstance().GetRenderScene().GetDecalCommands())
            {
                if (!command.material || command.tint.a <= 0 || std::abs(glm::determinant(command.model)) < 0.000001f)
                    continue;
                // The quality's decal distance, to the projector box's nearest reach (its centre less its half
                // diagonal).
                if (std::isfinite(decalDistance))
                {
                    const float reach = 0.5f * glm::length(glm::vec3(glm::length(glm::vec3(command.model[0])),
                        glm::length(glm::vec3(command.model[1])), glm::length(glm::vec3(command.model[2]))));
                    if (glm::length(glm::vec3(command.model[3]) - effectiveLighting.cameraPosition) - reach > decalDistance)
                        continue;
                }
                const auto &config = command.material->ReadConfig();
                BasicDecalDraw draw;
                draw.parameters.inverseModel = glm::inverse(command.model);
                draw.parameters.color = config.color * command.tint;
                draw.parameters.projectorNormal = {glm::normalize(glm::vec3(command.model[2])), command.normalCutoff};
                draw.parameters.material = {config.uvScale, static_cast<float>(config.alphaMode),
                    config.alphaCutoff / std::max(config.color.a, 0.000001f)};
                draw.texture = uploadTexture(config.albedoTexture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Decal albedo");
                // An unresolved textured decal must not become a solid square.
                if (config.albedoTexture && !draw.texture)
                    continue;
                // The decal buffer's writes (DecalBufferConfig.h). A normal needs the material's normal texture: without
                // one the flag would only flatten the receiver's own normal map, so it is dropped.
                std::uint32_t decalFlags = 0;
                if (command.affectsAlbedo)
                    decalFlags |= PLUTO_DECAL_AFFECTS_ALBEDO;
                if (command.affectsNormal && config.normalTexture)
                {
                    draw.normalTexture = uploadTexture(config.normalTexture, rhi::Format::R8G8B8A8Unorm,
                        TextureCacheKind::Normal, "Decal normal");
                    if (draw.normalTexture)
                        decalFlags |= PLUTO_DECAL_AFFECTS_NORMAL | PLUTO_DECAL_NORMAL_TEXTURE;
                }
                if (command.affectsSurface)
                    decalFlags |= PLUTO_DECAL_AFFECTS_SURFACE;
                draw.parameters.surface = {config.roughness, config.metallic, command.normalStrength,
                    static_cast<float>(decalFlags)};
                decals.push_back(draw);
            }
        }
        // Detail grass: the scene's grass layers as fields over their terrains' maps (RhiDetailGrass.h). Scene-wide, like
        // particles: secondary views leave it to the main one.
        std::vector<BasicDetailGrassField> detailGrass;
        if (scene && m_sceneEffectsEnabled && m_renderer->DetailGrassAvailable())
        {
            core::CpuScope grassScope("Detail grass preparation", core::CpuCategory::Rendering);
            RhiDetailGrassResolvers resolvers;
            resolvers.texture = [&](const Texture *texture, bool srgb)
            {
                return srgb ? uploadTexture(texture, rhi::Format::R8G8B8A8Srgb, TextureCacheKind::Srgb, "Detail grass ground",
                                            TextureUse::Compressible)
                            : uploadTexture(texture, rhi::Format::R8G8B8A8Unorm, TextureCacheKind::Linear, "Terrain weights");
            };
            resolvers.material = [&](const Material *material)
            { return std::make_shared<const BasicDraw>(prepareMaterial(material).draw); };
            detailGrass = CollectRhiDetailGrass(*scene, cameraData.tagFilter, resolvers);
            for (auto &field : detailGrass)
                m_graphicsQuality.Apply(field.layer);
        }
        // Terrain ground cover fades in where this view's grass fades out; a view without grass shows it everywhere.
        effectiveLighting.groundCoverDistanceScale =
            scene && m_sceneEffectsEnabled && m_renderer->DetailGrassAvailable()
                ? (m_graphicsQuality.enabled ? m_graphicsQuality.grassDistance : 1.0f) : 0.0f;
        // Sun occlusion past the shadow maps' reach (SunOcclusion.h): the terrain layer for volumetric fog and for
        // surfaces' distant shadows and impostor ground shading, the canopy layer for surfaces. Distant shadows continue
        // the sun's shadows, so surfaces ask for them only when it casts some.
        SunOcclusionLayers sunOcclusion;
        if (scene && effectiveLighting.directionalIntensity > 0.0f)
        {
            const auto distant = effectiveLighting.distantShadows.Sanitized();
            const bool surfaces = effectiveLighting.shadowsEnabled;
            const bool fog = std::ranges::any_of(basicEffects, [](const BasicPostProcessEffect &effect)
                                                 { return effect.type == BasicPostProcessEffectType::VolumetricFog; });
            SunOcclusionRequest request;
            request.directionToSun = -effectiveLighting.directionalDirection;
            request.settings = distant;
            request.horizons = surfaces && distant.terrainSkyOcclusion > 0.0f;
            request.terrain = fog || request.horizons || (surfaces && (distant.terrain || distant.impostorGroundShading > 0.0f));
            request.canopy = surfaces && distant.canopy;
            request.shadowDistance = effectiveLighting.shadowDistance > 0.0f ? effectiveLighting.shadowDistance
                                                                             : std::numeric_limits<float>::max();
            if (request.terrain || request.canopy)
            {
                if (!m_sunOcclusion)
                    m_sunOcclusion = std::make_shared<SunOcclusionBuilder>();
                sunOcclusion = m_sunOcclusion->Update(*scene, request);
            }
        }
        // Every material this frame draws was prepared at the current residency (TextureCache::retired).
        *m_preparedResidency = m_textureCache->residencyRevision;
        PreparedFrame frame;
        frame.viewProjection = projection * cameraData.view;
        frame.lighting = effectiveLighting;
        frame.draws = preparation.impostors.Expand(draws, visibleChanged, [&] { return preparation.NextRevision(); });
        m_timingStats.impostorDrawCount = preparation.impostors.Count();
        frame.shadowDraws = shadowDraws;
        frame.giDraws = giDraws;
        frame.outlines = outlineLayers;
        frame.outlineCount = outlineLayerCount;
        frame.particles = std::span<const BasicParticleDraw>(m_orderedParticleDraws.data(), orderedParticleDrawCount);
        frame.effects = std::move(basicEffects);
        frame.decals = std::move(decals);
        frame.detailGrass = std::move(detailGrass);
        frame.sunOcclusion = std::move(sunOcclusion);
        frame.debugView = debugView;
        frame.useTemporalUpscaler = useTemporalUpscaler;
        if (useTemporalUpscaler) frame.upscalerFrame = upscalerFrame;
        frame.unjitteredViewProjection = currentUnjitteredViewProjection;
        frame.submit = submit;
        frame.beforeTemporalResolve = beforeTemporalResolve;
        frame.linearOutput = linearOutput;
        frame.sharedClipJitter = sharedClipJitter;
        frame.recordingMode = recordingMode;
        frame.renderSize = renderSize;
        frame.outputSize = outputSize;
        frame.virtualShadowCapacityFallback = virtualShadowCapacityFallback;
        frame.clock = ScopedShaderGraphClock::Current();
        const auto preparedEnd = std::chrono::steady_clock::now();
        frame.recordingSetupMs = millisecondsBetween(setupEnd, preparedEnd);
        frame.preparationMs = millisecondsBetween(totalStart, preparedEnd);
        return frame;
    }

    void RhiSceneRenderer::Record(PreparedFrame &frame)
    {
        const auto millisecondsBetween = [](const auto start, const auto end)
        {
            return std::chrono::duration<float, std::milli>(end - start).count();
        };
        core::CpuScope recordingScope("Render recording", core::CpuCategory::Rendering);
        const ScopedShaderGraphClock clock(frame.clock);
        const auto recordStart = std::chrono::steady_clock::now();
        m_renderer->SetOutlines(std::span(frame.outlines).first(frame.outlineCount));
        m_renderer->SetDetailGrass(frame.detailGrass);
        m_renderer->SetSunOcclusion(frame.sunOcclusion);
        m_renderer->Render(frame.viewProjection, frame.lighting, frame.draws, frame.effects, frame.shadowDraws, frame.debugView,
                           frame.upscalerFrame ? &*frame.upscalerFrame : nullptr,
                           frame.useTemporalUpscaler ? &frame.unjitteredViewProjection : nullptr, frame.submit, frame.giDraws,
                           frame.particles, frame.beforeTemporalResolve, frame.linearOutput, frame.sharedClipJitter,
                           frame.decals, frame.recordingMode);
        m_upscalerStatus.active = frame.useTemporalUpscaler && m_renderer->WasTemporalUpscalerEvaluated();
        m_upscalerStatus.nativeInput = m_upscalerStatus.active &&
                                       m_upscalerOptions.quality != rhi::UpscalerQuality::Dlaa &&
                                       frame.renderSize == frame.outputSize;
        if (frame.useTemporalUpscaler && !m_upscalerStatus.active)
        {
            m_upscalerStatus.reason =
                m_device->GetTemporalUpscalerFailureReason(m_upscalerOptions.technology);
            if (m_upscalerStatus.reason.empty())
                m_upscalerStatus.reason = "Temporal upscaler evaluation did not complete";
        }
        if (m_upscalerStatus.active)
        {
            m_previousUpscalerViewProjection = frame.unjitteredViewProjection;
            m_upscalerHistoryValid = true;
        }
        else
        {
            m_upscalerHistoryValid = false;
        }
        // Resolution tracking also owns the native TAA jitter lifecycle. Do
        // not clear it merely because an external temporal upscaler is absent:
        // doing so marks every native-TAA frame as a resize and restarts the
        // Halton sequence at sample one forever.
        m_previousRenderSize = frame.renderSize;
        m_previousOutputSize = frame.outputSize;
        const auto &frameStats = m_renderer->GetFrameStats();
        const auto &rendererTiming = m_renderer->GetTimingStats();
        m_timingStats.beginFrameMs = rendererTiming.beginFrameMs;
        m_timingStats.shadowRecordingMs = rendererTiming.shadowRecordingMs;
        m_timingStats.instancePreparationMs = rendererTiming.instancePreparationMs;
        m_timingStats.instanceBinningMs = rendererTiming.instanceBinningMs;
        m_timingStats.geometryRecordingMs = rendererTiming.geometryRecordingMs;
        m_timingStats.parallelRecording = rendererTiming.parallelRecording;
        m_timingStats.postProcessRecordingMs = rendererTiming.postProcessRecordingMs;
        m_timingStats.cameraCompositionMs = rendererTiming.cameraCompositionMs;
        m_timingStats.temporalUpscalerMs = rendererTiming.temporalUpscalerMs;
        m_timingStats.submitMs = rendererTiming.submitMs;
        m_timingStats.recordedGeometryDepthDrawCount = frameStats.geometryDepthDraws;
        m_timingStats.geometryColorOutputs = frameStats.geometryColorOutputs;
        m_timingStats.geometryParameterCreates = frameStats.geometryParameterCreates;
        m_timingStats.geometryParameterReuses = frameStats.geometryParameterReuses;
        m_timingStats.recordedGeometryDrawCount = frameStats.geometryDraws;
        m_timingStats.recordedGeometryInstanceCount = frameStats.geometryInstances;
        m_timingStats.viewCulledInstanceCount = frameStats.viewCulledInstances;
        m_timingStats.glassPanes = frameStats.glassPanes;
        m_timingStats.glassSnapshots = frameStats.glassSnapshots;
        m_timingStats.glassDepthSnapshots = frameStats.glassDepthSnapshots;
        m_timingStats.fogScatteringVolume = frameStats.fogScatteringVolume;
        m_timingStats.glassSnapshotReuseHits = frameStats.glassSnapshotReuseHits;
        m_timingStats.glassBoundsCpuMs = frameStats.glassBoundsCpuMs;
        m_timingStats.glassGroupingCpuMs = frameStats.glassGroupingCpuMs;
        m_timingStats.glassDamageCpuMs = frameStats.glassDamageCpuMs;
        m_timingStats.glassCopyRecordingCpuMs = frameStats.glassCopyRecordingCpuMs;
        m_timingStats.glassDrawRecordingCpuMs = frameStats.glassDrawRecordingCpuMs;
        m_timingStats.glassFullFootprints = frameStats.glassFullFootprints;
        m_timingStats.glassSnapshotPixels = frameStats.glassSnapshotPixels;
        m_timingStats.glassBoundsReasons = frameStats.glassBoundsReasons;
        m_timingStats.glassGroupBoundaries = frameStats.glassGroupBoundaries;
        m_timingStats.pointShadowFaceUpdates = frameStats.pointShadowFaceUpdates;
        m_timingStats.pointShadowStaticFaceUpdates = frameStats.pointShadowStaticFaceUpdates;
        m_timingStats.pointShadowFaceHits = frameStats.pointShadowFaceHits;
        m_timingStats.pointShadowObjectUploads = frameStats.pointShadowObjectUploads;
        m_timingStats.pointShadowMaterialUploads = frameStats.pointShadowMaterialUploads;
        m_timingStats.pointShadowInvalidations = frameStats.pointShadowInvalidations;
        m_timingStats.pointShadowAtlasUpdates = frameStats.pointShadowAtlasUpdates;
        m_timingStats.pointShadowAtlasCacheHits = frameStats.pointShadowAtlasCacheHits;
        m_timingStats.pointShadowDraws = frameStats.pointShadowDraws;
        m_timingStats.materialPreparations = frameStats.materialPreparations;
        m_timingStats.materialPreparationHits = frameStats.materialPreparationHits;
        m_timingStats.graphSpecializedDraws = frameStats.graphSpecializedDraws;
        m_timingStats.graphInterpretedDraws = frameStats.graphInterpretedDraws;
        m_timingStats.geometryTriangles = frameStats.geometryTriangles;
        m_timingStats.gpuSkinningDispatches = frameStats.gpuSkinningDispatches;
        m_timingStats.gpuSkinningVertices = frameStats.gpuSkinningVertices;
        m_timingStats.gpuSkinningPaletteBytes = frameStats.gpuSkinningPaletteBytes;
        m_timingStats.renderSize = frame.renderSize;
        m_timingStats.outputSize = frame.outputSize;
        m_timingStats.geometryDiagnosticMode = frameStats.geometryDiagnosticMode;
        m_timingStats.directionalShadowSoftness = frame.lighting.shadowSoftness;
        m_timingStats.recordedShadowDrawCount = frameStats.ShadowDraws();
        m_timingStats.recordedShadowInstanceCount = frameStats.shadowInstances;
        m_timingStats.shadowObjectUploadCount = frameStats.shadowObjectUploads;
        m_timingStats.shadowCascadeUpdateCount = frameStats.shadowCascadeUpdates;
        m_timingStats.shadowFaceCulledDrawCount = frameStats.shadowFaceCulledDraws;
        m_timingStats.positionStreamShadowDrawCount = frameStats.positionStreamShadowDraws;
        m_timingStats.gpuDrivenDrawCount = frameStats.gpuDrivenDraws;
        m_timingStats.gpuDrivenBatchCount = frameStats.gpuDrivenBatches;
        m_timingStats.gpuDrivenCountBatchCount = frameStats.gpuDrivenCountBatches;
        m_timingStats.gpuDrivenCompactedCommands = frameStats.gpuDrivenCompactedCommands;
        m_timingStats.gpuDrivenVisibleCommands = frameStats.gpuDrivenVisibleCommands;
        m_timingStats.gpuDrivenCompactionValid = frameStats.gpuDrivenCompactionValid;
        m_timingStats.gpuDrivenCommandCount = frameStats.gpuDrivenCommands;
        m_timingStats.gpuDrivenClusteredDrawCount = frameStats.gpuDrivenClusteredDraws;
        m_timingStats.gpuDrivenClustersTested = frameStats.gpuDrivenClustersTested;
        m_timingStats.ddgiReflectionTraceTexels = frameStats.ddgiReflectionTraceTexels;
        m_timingStats.ddgiReflectionTraceSkipped = frameStats.ddgiReflectionTraceSkipped;
        m_timingStats.fusedPostPassCount = frameStats.fusedPostPasses;
        m_timingStats.computeTaaResolveCount = frameStats.computeTaaResolves;
        m_timingStats.taaUpsampledResolveCount = frameStats.taaUpsampledResolves;
        m_timingStats.shadowCascadeCacheHitCount = frameStats.shadowCascadeCacheHits;
        m_timingStats.shadowCascadeTargetCount = frameStats.shadowCascadeTargets;
        m_timingStats.shadowCastersBelowTexelSize = frameStats.shadowCastersBelowTexelSize;
        m_timingStats.rayTracedInstances = frameStats.rayTracedInstances;
        m_timingStats.rayTracedSkippedInstances = frameStats.rayTracedSkippedInstances;
        m_timingStats.rayTracedOutOfRangeInstances = frameStats.rayTracedOutOfRangeInstances;
        m_timingStats.rayTracedSceneRebuilt = frameStats.rayTracedSceneRebuilt;
        m_timingStats.rayTracedReflectionStatus = frameStats.rayTracedReflectionStatus;
        m_timingStats.lightVisibilitySlots = frameStats.lightVisibilitySlots;
        m_timingStats.tracedShadowLights = frameStats.tracedShadowLights;
        m_timingStats.shadedLocalLights = frameStats.shadedLocalLights;
        m_timingStats.droppedLocalLights = frameStats.droppedLocalLights;
        m_timingStats.overflowedLightCookies = frameStats.overflowedLightCookies;
        m_timingStats.localShadowMaps = frameStats.localShadowMaps;
        m_timingStats.droppedLocalShadows = frameStats.droppedLocalShadows;
        m_timingStats.rayTracedMovingInstances = frameStats.rayTracedMovingInstances;
        m_timingStats.lightOcclusionSource = frameStats.lightOcclusionSource ? frameStats.lightOcclusionSource : "";
        m_timingStats.occlusion = frameStats.occlusion;
        m_timingStats.occlusionActive = frameStats.occlusionActive;
        m_timingStats.instanceCulling = frameStats.gpuBinnedDraws != 0 ? frameStats.instanceCulling : InstanceCullingStats{};
        m_timingStats.gpuBinnedDraws = frameStats.gpuBinnedDraws;
        m_timingStats.gpuBinnedBatches = frameStats.gpuBinnedBatches;
        m_timingStats.occlusionMode = frame.lighting.occlusionMode;
        m_timingStats.virtualShadows = frameStats.virtualShadows;
        m_timingStats.virtualShadowsActive = frameStats.virtualShadowsActive;
        m_timingStats.directionalShadowStatus = frame.virtualShadowCapacityFallback
            ? "Cascaded shadow maps (fallback: more casters in reach than VSM accepts)"
            : frameStats.directionalShadowStatus;
        m_timingStats.recordedShadowDrawsByCascade = frameStats.shadowDrawsByCascade;
        m_timingStats.deferredProbePixels = frameStats.deferredProbePixels;
        m_timingStats.realtimeShadowPixels = frameStats.realtimeShadowPixels;
        m_timingStats.deferredCaptures = frameStats.deferredCaptures;
        m_timingStats.deferredCapturePixels = frameStats.deferredCapturePixels;
        m_timingStats.directionalShadowMaskOnly = frameStats.directionalShadowMaskOnly;
        m_drawCount = frameStats.geometryDraws;
        const auto renderEnd = std::chrono::steady_clock::now();
        m_timingStats.renderRecordingMs = frame.recordingSetupMs + millisecondsBetween(recordStart, renderEnd);
        m_timingStats.totalMs = frame.preparationMs + millisecondsBetween(recordStart, renderEnd);
    }

    std::optional<RhiSceneRenderer::PreparedFrame> RhiSceneRenderer::Prepare(
        std::uint32_t width, std::uint32_t height, const CameraData &cameraData, const BasicLighting &lighting,
        RenderCommandView commands, RenderCommandView shadowCommands,
        std::span<IPostProcessEffect *const> postProcessEffects, std::span<const BasicPostProcessEffect> atmosphereEffects,
        const TexturePixelReader &texturePixelReader, PostProcessDebugView debugView, bool submit, const scene::Scene *scene,
        std::optional<std::span<scene::Light *const>> lights,
        const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve, bool linearOutput,
        std::optional<glm::vec2> sharedClipJitter, BasicRenderer::RecordingMode recordingMode)
    {
        // Realtime reflection captures first, in the same recording, so this frame's surfaces reflect this frame's
        // faces. Only a view that begins the recording renders them (overlays and nested views do not). They are
        // recorded here rather than by Record because each face is prepared and recorded in turn by one nested renderer.
        bool capturesBegan = false;
        if (m_device && m_realtimeReflectionCapturesEnabled && scene && lighting.localIblEnabled &&
            recordingMode == BasicRenderer::RecordingMode::Begin &&
            RealtimeReflectionCaptures::Any(scene->GetIblCaptureVolumes()))
        {
            if (!m_realtimeReflectionCaptures)
                m_realtimeReflectionCaptures = std::make_unique<RealtimeReflectionCaptures>(*m_device);
            auto &context = m_device->GetImmediateContext();
            context.BeginFrame(m_submissionLabel);
            capturesBegan = true;
            recordingMode = BasicRenderer::RecordingMode::Append;
            m_realtimeReflectionCaptures->Update(context, *scene, scene->GetIblCaptureVolumes(),
                                                 shadowCommands.empty() ? commands : shadowCommands, lighting,
                                                 atmosphereEffects, texturePixelReader);
        }
        // Then the captures this frame holds, and the GPU prefilter of baked ones whose atlas is missing or stale, in the
        // same recording ahead of the frame's copies into its capture array.
        SelectResidentCaptures(scene, cameraData, lighting);
        if (m_bakedCapturePrefilter && scene)
        {
            bool prefiltering = false;
            for (const std::size_t candidate : m_residentCaptures)
            {
                const auto &capture = scene->GetIblCaptureVolumes()[candidate];
                if (capture.realtime)
                    continue;
                auto &cached = m_iblCaptures[capture.environmentMapTexture];
                if (IsBakedCaptureCurrent(cached, *capture.environmentMapTexture))
                    continue;
                auto &context = m_device->GetImmediateContext();
                if (!prefiltering)
                {
                    if (recordingMode == BasicRenderer::RecordingMode::Begin)
                    {
                        context.BeginFrame(m_submissionLabel);
                        capturesBegan = true;
                        recordingMode = BasicRenderer::RecordingMode::Append;
                        m_bakedCapturePrefilter->BeginFrame();
                    }
                    context.BeginGpuScope("Baked reflection capture prefilter");
                    prefiltering = true;
                }
                BuildBakedCapture(*capture.environmentMapTexture, cached, &context);
            }
            if (prefiltering)
                m_device->GetImmediateContext().EndGpuScope();
        }
        auto frame = PrepareView(width, height, cameraData, lighting, commands, shadowCommands, postProcessEffects,
                                 atmosphereEffects, texturePixelReader, debugView, submit, scene, lights,
                                 beforeTemporalResolve, linearOutput, sharedClipJitter, recordingMode);
        // Without a frame to record, nothing else would end the recording the captures began.
        if (!frame && capturesBegan)
            m_device->GetImmediateContext().Submit();
        return frame;
    }

    void RhiSceneRenderer::SetAsyncComputeEnabled(bool enabled) noexcept
    {
        if (m_renderer)
            m_renderer->SetAsyncComputeEnabled(enabled);
    }

    bool RhiSceneRenderer::Render(std::uint32_t width, std::uint32_t height, const CameraData &cameraData,
                                  const BasicLighting &lighting, RenderCommandView commands,
                                  RenderCommandView shadowCommands,
                                  std::span<IPostProcessEffect *const> postProcessEffects,
                                  std::span<const BasicPostProcessEffect> atmosphereEffects,
                                  const TexturePixelReader &texturePixelReader, PostProcessDebugView debugView,
                                  bool submit, const scene::Scene *scene,
                                  std::optional<std::span<scene::Light *const>> lights,
                                  const BasicRenderer::BeforeTemporalResolve &beforeTemporalResolve, bool linearOutput,
                                  std::optional<glm::vec2> sharedClipJitter,
                                  BasicRenderer::RecordingMode recordingMode)
    {
        auto frame = Prepare(width, height, cameraData, lighting, commands, shadowCommands, postProcessEffects,
                             atmosphereEffects, texturePixelReader, debugView, submit, scene, lights, beforeTemporalResolve,
                             linearOutput, sharedClipJitter, recordingMode);
        if (!frame)
            return false;
        Record(*frame);
        return true;
    }

    rhi::TextureHandle RhiSceneRenderer::GetColorTexture() const noexcept
    {
        return m_renderer ? m_renderer->GetColorTexture() : rhi::TextureHandle{};
    }

    const glm::mat4 &RhiSceneRenderer::GetInverseViewProjection() const noexcept { return m_renderer->GetInverseViewProjection(); }
    const glm::mat4 &RhiSceneRenderer::GetPreviousViewProjection() const noexcept { return m_renderer->GetPreviousViewProjection(); }

    rhi::TextureHandle RhiSceneRenderer::GetDepthTexture() const noexcept { return m_renderer ? m_renderer->GetDepthTexture() : rhi::TextureHandle{}; }
    rhi::TextureHandle RhiSceneRenderer::GetNormalTexture() const noexcept { return m_renderer ? m_renderer->GetNormalTexture() : rhi::TextureHandle{}; }
    rhi::TextureHandle RhiSceneRenderer::GetMaterialTexture() const noexcept { return m_renderer ? m_renderer->GetMaterialTexture() : rhi::TextureHandle{}; }
    rhi::TextureHandle RhiSceneRenderer::GetMotionTexture() const noexcept { return m_renderer ? m_renderer->GetMotionTexture() : rhi::TextureHandle{}; }
    rhi::TextureHandle RhiSceneRenderer::GetCoverageTexture() const noexcept { return m_renderer ? m_renderer->GetCoverageTexture() : rhi::TextureHandle{}; }
}
