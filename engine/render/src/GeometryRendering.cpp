#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/ShaderGraphCodegen.h"
#include "PlutoGE/render/ShaderGraphVariants.h"
#include "GpuDrivenOpaque.h"
#include <cmath>
#include <algorithm>
#include "FoliageWindDraws.h"
#include "SurfaceFeatures.h"
#include "TranslucencyFeatures.h"
#include "DeferredSurfaceLighting.h"
#include "Shadowmask.h"

namespace PlutoGE::render
{
    namespace
    {
        // The specialised BasicLit fragment for a graph draw, or null to keep the interpreter.
        bool GraphVariantsApply(const ShaderGraphVariantCache *variants, const BasicDraw &draw)
        {
            return variants && draw.shaderGraphProgram;
        }

        // A graph the interpreter evaluates (an empty program is free to interpret and never specialised).
        bool EvaluatesGraph(const BasicDraw &draw)
        {
            return draw.shaderGraphProgram && draw.shaderGraphProgram->data.header.x > 0;
        }

        ShaderGraphVariantCache::Code GraphFragmentVariant(ShaderGraphVariantCache *variants,
            const BasicDraw &draw, GeometryOutputLayout layout, bool coverage)
        {
            if (!GraphVariantsApply(variants, draw)) return {};
            const auto shading = layout == GeometryOutputLayout::Color ? ShaderGraphVariantStage::Color
                : layout == GeometryOutputLayout::ColorMotion ? ShaderGraphVariantStage::ColorMotion
                : layout == GeometryOutputLayout::SurfaceIndirect ? ShaderGraphVariantStage::IndirectSurface
                : ShaderGraphVariantStage::Surface;
            auto code = variants->Find(*draw.shaderGraphProgram, coverage ? ShaderGraphVariantStage::Coverage : shading);
            // Coverage and shading must discard identical fragments, so a draw
            // that can discard switches both passes in the same frame.
            if (code && draw.alphaMode != 0 &&
                !variants->Find(*draw.shaderGraphProgram, coverage ? shading : ShaderGraphVariantStage::Coverage))
                return {};
            return code;
        }

        // The specialised Glass.slang translucency fragment for a graph draw, or null to keep the interpreter.
        // Blended draws write no depth and have no coverage pass, so the variant can switch in on its own.
        ShaderGraphVariantCache::Code TransparentGraphFragmentVariant(ShaderGraphVariantCache *variants, const BasicDraw &draw)
        {
            if (!GraphVariantsApply(variants, draw)) return {};
            return variants->Find(*draw.shaderGraphProgram, ShaderGraphVariantStage::Transparent);
        }

        // The terrain layer bindings (TerrainLayers.slang): weight maps and layer arrays in texture slots 3..6, the
        // per-layer parameters in uniform slot 4. They are only declared by terrain pipelines.
        void AddTerrainLayerBindings(rhi::GraphicsPipelineDescriptor &descriptor)
        {
            for (std::uint32_t index = 0; index < 4; ++index)
                descriptor.resourceBindings.push_back({BasicRenderer::TerrainTextureSlot + index, 1, 20 + index,
                    rhi::ResourceBindingType::SampledTexture, rhi::ShaderStageMask::Fragment});
            descriptor.resourceBindings.push_back({BasicRenderer::TerrainParameterSlot, 1, 25,
                rhi::ResourceBindingType::UniformBuffer, rhi::ShaderStageMask::Fragment});
        }

        // The colour targets a shading (not depth-only) pipeline writes for `layout`, from the full set the
        // base descriptor declares.
        void ApplyGeometryOutputs(rhi::GraphicsPipelineDescriptor &descriptor, GeometryOutputLayout layout)
        {
            if (layout < GeometryOutputLayout::Surface)
            {
                descriptor.colorFormats = {rhi::Format::R16G16B16A16Float};
                if (layout == GeometryOutputLayout::ColorMotion) descriptor.colorFormats.push_back(BasicRenderer::MotionVectorFormat);
                return;
            }
            const auto outputs = layout == GeometryOutputLayout::Surface || layout == GeometryOutputLayout::SurfaceIndirect ? 5u
                : layout == GeometryOutputLayout::SurfaceAllIndirect ? 6u
                : layout == GeometryOutputLayout::SurfaceReflections ? 7u : 8u;
            descriptor.colorFormats.resize(outputs);
            if (layout == GeometryOutputLayout::SurfaceIndirect) descriptor.colorFormats[4] = rhi::Format::R16G16B16A16Float;
        }
    }

    bool BasicBindlessShaderPackage::Available() const noexcept
    {
        const auto present = [](const auto &code) { return !code.spirv.empty(); };
        return present(vertex) && present(colorVertex) && present(visibility) &&
               std::ranges::all_of(fragments, present);
    }

    void BasicRenderer::EnsureGeometryTargets(GeometryOutputLayout layout)
    {
        const auto ensure = [&](rhi::Texture &target, rhi::Format format, const char *name)
        {
            if (!target) target = rhi::Texture(*m_device, m_device->CreateTexture(
                {m_width, m_height, format, rhi::TextureUsage::ColorAttachment, name, true}));
        };
        if (layout != GeometryOutputLayout::Color) ensure(m_motionTarget, MotionVectorFormat, "G-buffer motion");
        if (layout >= GeometryOutputLayout::Surface)
        {
            ensure(m_normalTarget, rhi::Format::R8G8B8A8Unorm, "G-buffer normals");
            ensure(m_materialTarget, rhi::Format::R8G8B8A8Unorm, "G-buffer material");
            if (layout != GeometryOutputLayout::SurfaceIndirect)
                ensure(m_albedoTarget, rhi::Format::R8G8B8A8Unorm, "G-buffer albedo");
        }
        if (layout >= GeometryOutputLayout::SurfaceIndirect) ensure(m_indirectTarget, rhi::Format::R16G16B16A16Float, "G-buffer indirect lighting");
        if (layout >= GeometryOutputLayout::SurfaceReflections) ensure(m_environmentSpecularTarget, rhi::Format::R16G16B16A16Float, "G-buffer environmental specular");
        if (layout == GeometryOutputLayout::Diagnostics) ensure(m_debugTarget, rhi::Format::R16G16B16A16Float, "G-buffer debug");
    }

    BasicRenderer::DepthResources BasicRenderer::GeometryDepthResources(const BasicDraw &draw, bool instanced) const
    {
        const auto available = [](const auto &code) { return !code.spirv.empty(); };
        // Opaque fragment graphs cannot change depth or coverage, so without
        // vertex deformation they rasterize exactly like a standard surface.
        // Graph alpha and vertex offsets need the graph-aware coverage shader.
        // Graph coverage needs the full layout (its fragment evaluation can use lighting), so graph draws that
        // cannot use material-free depth take it.
        if (draw.shaderGraphProgram && (draw.alphaMode != 0 || DeformsVertices(draw)))
            return DepthResources::Full;
        // Detail grass places its clumps in its own vertex stages, which only its full pipelines carry.
        if (draw.detailGrass)
            return DepthResources::Full;
        // Material-free depth has no material constants, so it cannot apply wind; the standard coverage shaders
        // share the shaded pass's vertex transform (BasicLit transformSurfaceVertex) and so match its depth.
        const auto &opaque = m_opaqueDepth[instanced ? 1 : 0];
        if (draw.alphaMode == 0 && !HasFoliageWind(draw) && available(opaque.vertex) && available(opaque.fragment))
            return DepthResources::Opaque;
        return available(m_standardFragment) && available(m_standardColorVertices[instanced ? 1 : 0])
            ? DepthResources::Alpha : DepthResources::Full;
    }

    rhi::CullMode BasicRenderer::GeometryCullMode(const BasicDraw &draw) const
    {
        auto cull = draw.outlinePass ? rhi::CullMode::Front : rhi::CullMode::None;
        if (!draw.outlinePass && m_materialCulling && !draw.twoSided && draw.alphaMode < 2)
        {
            // Mixed-winding instance batches and graph deformation are conservative
            // fallbacks. Rigid mirrored models invert which face is front-facing.
            // Decided by the draw's own instances, not the vertex input: one object read through the instanced
            // input (an object-stream entry) keeps its culling.
            const bool multipleInstances = draw.instanceModels && draw.instanceModels->size() > 1;
            if (!multipleInstances && !GraphDeformsVertices(draw))
            {
                const auto &model = draw.instanceModels && draw.instanceModels->size() == 1
                    ? draw.instanceModels->front() : draw.model;
                const float determinant = glm::determinant(glm::mat3(model));
                if (std::isfinite(determinant) && std::abs(determinant) > 1.e-12f)
                    cull = determinant < 0 ? rhi::CullMode::Front : rhi::CullMode::Back;
            }
        }
        return cull;
    }

    namespace
    {
        // GeometryPipelineKey::state's optimisation constants: shadow mask (13), deferred local lights (14), prepassed
        // coverage (15), shadow mask only (17) and deferred captures (18). The rest is pipeline state.
        constexpr unsigned GeometryOptimisationBits = (1u << 13) | (1u << 14) | (1u << 15) | (1u << 17) | (1u << 18);

        // Templates over BasicRenderer::GeometryPipelineKey, which only the renderer names.
        template <typename Key>
        PipelineVariantTraits GeometryVariantTraits(const Key &key) noexcept
        {
            return {.state = key.state & ~GeometryOptimisationBits, .structure = key.graphStructure,
                    .features = key.features, .optimisations = key.state & GeometryOptimisationBits};
        }

        // Transparent keys: sidedness and see-through (bits 0-1), translucency features above them.
        template <typename Key>
        PipelineVariantTraits TransparentVariantTraits(const Key &key) noexcept
        {
            return {.state = key.state & 3u, .structure = key.graphStructure,
                    .features = key.features | (std::uint64_t(key.state >> 2) << 32)};
        }

        // Bindless keys: layout, culling and prepass (bits 0-5), optimisation constants (6-9), surface features above.
        PipelineVariantTraits BindlessVariantTraits(std::uint64_t key) noexcept
        {
            return {.state = key & 0x3Fu, .features = key >> 32, .optimisations = static_cast<std::uint32_t>((key >> 6) & 0xFu)};
        }
    }

    rhi::PipelineHandle BasicRenderer::GeometryPipeline(const BasicDraw &draw, bool instanced,
        GeometryOutputLayout layout, bool depthOnly, bool prepassed, bool prepareStandIn)
    {
        // Terrain layers use their own standard-material variant; without its shaders they draw as standard.
        const bool terrain = draw.terrainLayers && m_terrainShaders.Available();
        // Impostor cards: their own vertex stages (one card per instance, no vertex input) with the standard fragments.
        const bool impostor = draw.impostor && m_impostorShaders.Available();
        // Detail grass clumps: their own vertex stages (from the generated clumps) and the BasicLitGrass fragments.
        const bool grass = draw.detailGrass && m_detailGrassShaders.Available();
        const bool standard = terrain || grass || (!draw.shaderGraphProgram &&
            !m_standardFragment.spirv.empty());
        const auto cull = GeometryCullMode(draw);
        const auto depthResources = depthOnly ? GeometryDepthResources(draw, instanced) : DepthResources::Full;
        // Material-free depth shaders evaluate no graph; every other graph
        // pipeline replaces an interpreter fragment entry point.
        const auto graphFragment = standard || (depthOnly && depthResources != DepthResources::Full)
            ? ShaderGraphVariantCache::Code{}
            : GraphFragmentVariant(m_graphVariants.get(), draw, layout, depthOnly);
        // Shading pipelines specialise to the lighting paths in use; depth-only ones keep the general shader.
        // A stand-in being prepared is the general variant: every feature and no optimisation constant.
        const std::uint32_t features = depthOnly || prepareStandIn ? AllSurfaceFeatures
                                                 : DrawSurfaceFeatures(m_surfaceFeatures, draw, SurfaceDrawContext{.lightmapSkyVisibility = m_surfaceLightmapSkyVisibility});
        // A prepassed shading pipeline's fragments are the coverage depth's, so it can read the frame's shadow mask.
        const bool shadowMask = !depthOnly && !prepareStandIn && prepassed && m_shadowMaskActive;
        // The frame's deferred local-light pass lights this draw (its layout always has the G-buffer it reads).
        const bool deferredLocalLights = !depthOnly && !prepareStandIn && m_deferredLocalLightsActive && standard &&
            DeferredLocalLightEligible(draw) && layout >= GeometryOutputLayout::Surface &&
            layout != GeometryOutputLayout::SurfaceIndirect;
        // A prepassed masked surface: its prepass ran the same alpha test through the same vertex transform
        // (GeometryDepthResources: standard coverage, or the graph's own coverage variant for a fragment graph), so an
        // equal depth test selects exactly its covered fragments and the shading pass drops the discard, letting
        // depth be tested before shading (kSurfacePrepassedCoverage). Without it a masked graph shades every texel of
        // its holes before discarding them: a stadium net paid its full lit graph over the whole shell.
        const bool prepassedCoverage = !depthOnly && !prepareStandIn && prepassed && m_prepassedCoverage && draw.alphaMode == 1 &&
            !GraphDeformsVertices(draw) && !impostor;
        const bool shadowMaskOnly = shadowMask && ShadowMaskOnly(draw);
        const bool deferredCaptures = !depthOnly && !prepareStandIn && standard && !terrain && !impostor && !grass &&
            DefersCaptures(draw, features, shadowMaskOnly, layout);
        const GeometryPipelineKey key{
            static_cast<unsigned>(layout) | (unsigned(instanced) << 3) | (unsigned(standard) << 4) |
                (unsigned(cull) << 5) | (unsigned(depthOnly) << 7) | (unsigned(prepassed) << 8) | (unsigned(depthResources) << 9) |
                (unsigned(terrain) << 11) | (unsigned(impostor) << 12) | (unsigned(shadowMask) << 13) |
                (unsigned(deferredLocalLights) << 14) | (unsigned(prepassedCoverage) << 15) | (unsigned(grass) << 16) |
                (unsigned(shadowMaskOnly) << 17) | (unsigned(deferredCaptures) << 18),
            features, graphFragment ? ShaderGraphStructureHash(*draw.shaderGraphProgram) : 0};
        if (!standard && !prepareStandIn && EvaluatesGraph(draw) && !(depthOnly && depthResources != DepthResources::Full))
            ++(graphFragment ? m_frameStats.graphSpecializedDraws : m_frameStats.graphInterpretedDraws);
        const bool standIns = m_pipelineStandIns;
        const auto select = [&](rhi::PipelineHandle wanted)
        {
            return standIns && !prepareStandIn
                ? m_geometryStandIns.Select(*m_device, m_geometryPipelines, key, wanted, GeometryVariantTraits<GeometryPipelineKey>) : wanted;
        };
        if (const auto found = m_geometryPipelines.find(key); found != m_geometryPipelines.end())
            return select(found->second.Get());
        auto descriptor = m_geometryDescriptors[instanced ? 1 : 0];
        descriptor.cullMode = cull;
        const auto &standardVertex = m_standardVertices[instanced ? 1 : 0];
        if (standard && !standardVertex.spirv.empty())
            descriptor.vertexShader = standardVertex;
        const auto &colorVertex = (standard ? m_standardColorVertices : m_colorVertices)[instanced ? 1 : 0];
        if ((depthOnly || layout == GeometryOutputLayout::Color) &&
            !colorVertex.spirv.empty()) descriptor.vertexShader = colorVertex;
        if (depthOnly)
        {
            descriptor.colorFormats.clear();
            descriptor.colorFormat = rhi::Format::Undefined;
            descriptor.fragmentShader = m_coverageFragments[standard ? 1 : 0];
            if (depthResources != DepthResources::Full)
            {
                if (depthResources == DepthResources::Opaque)
                {
                    descriptor.vertexShader = m_opaqueDepth[instanced ? 1 : 0].vertex;
                    descriptor.fragmentShader = m_opaqueDepth[instanced ? 1 : 0].fragment;
                }
                // The standard coverage shader only consumes camera, object,
                // material constants and base alpha. Graph coverage retains the
                // full layout because its fragment evaluation can use lighting.
                // Instanced depth shaders read instances through either path (BasicLit.slang instanceObject). The
                // surface vertex stages also read the distant shadow layers (SurfaceSunOcclusion.slang distantSunLayers).
                std::erase_if(descriptor.resourceBindings, [depthResources](const auto &binding) {
                    if (binding.type == rhi::ResourceBindingType::SampledTexture &&
                        (binding.slot == SurfaceTerrainOcclusionSlot || binding.slot == SurfaceCanopyOcclusionSlot))
                        return false;
                    return !((binding.type == rhi::ResourceBindingType::StorageBuffer &&
                              (binding.slot == InstanceRecordSlot || binding.slot == InstanceIndexSlot)) ||
                        (binding.type == rhi::ResourceBindingType::UniformBuffer &&
                        (binding.slot == 0 || binding.slot == 16 || binding.slot == 17 || binding.slot == InstanceStorageSlot ||
                            (depthResources == DepthResources::Alpha && binding.slot == 8))) ||
                        (depthResources == DepthResources::Alpha && binding.type == rhi::ResourceBindingType::SampledTexture && binding.slot == 9));
                });
            }
        }
        else
        {
            ApplyGeometryOutputs(descriptor, layout);
            if (layout < GeometryOutputLayout::Surface)
                descriptor.fragmentShader = m_compactFragments[standard ? 1 : 0][static_cast<unsigned>(layout)];
            else
            {
                if (standard) descriptor.fragmentShader = m_standardFragment;
                if (layout == GeometryOutputLayout::SurfaceIndirect) descriptor.fragmentShader = m_indirectFragments[standard ? 1 : 0];
            }
            descriptor.depthWrite = !prepassed;
        }
        if (terrain && depthResources == DepthResources::Full)
        {
            // Material-free depth (Opaque) keeps the shaders chosen above; every other case shades the layers.
            const auto &shaders = m_terrainShaders;
            const bool colorOnly = depthOnly || layout == GeometryOutputLayout::Color;
            descriptor.vertexShader = (colorOnly ? shaders.colorVertices : shaders.vertices)[instanced ? 1 : 0];
            descriptor.fragmentShader = depthOnly ? shaders.coverageFragment
                : layout < GeometryOutputLayout::Surface ? shaders.compactFragments[static_cast<unsigned>(layout)]
                : layout == GeometryOutputLayout::SurfaceIndirect ? shaders.indirectFragment : shaders.fragment;
            AddTerrainLayerBindings(descriptor);
        }
        if (impostor)
        {
            descriptor.vertexShader = depthOnly || layout == GeometryOutputLayout::Color ? m_impostorShaders.colorVertex
                                                                                         : m_impostorShaders.vertex;
            descriptor.vertexLayout = {};
        }
        if (grass)
        {
            const auto &shaders = m_detailGrassShaders;
            const bool colorOnly = depthOnly || layout == GeometryOutputLayout::Color;
            descriptor.vertexShader = colorOnly ? shaders.colorVertex : shaders.vertex;
            descriptor.fragmentShader = depthOnly ? shaders.coverageFragment
                : layout < GeometryOutputLayout::Surface ? shaders.compactFragments[static_cast<unsigned>(layout)]
                : layout == GeometryOutputLayout::SurfaceIndirect ? shaders.indirectFragment : shaders.fragment;
            descriptor.resourceBindings.push_back({DetailGrassInstanceSlot, 3, 4, rhi::ResourceBindingType::StorageBuffer,
                                                   rhi::ShaderStageMask::Vertex});
        }
        if (graphFragment) descriptor.fragmentShader = {.spirv = *graphFragment};
        ApplySurfaceFeatures(descriptor, features);
        ApplySurfaceShadowMask(descriptor, shadowMask);
        ApplySurfaceDeferredLocalLights(descriptor, deferredLocalLights);
        ApplySurfacePrepassedCoverage(descriptor, prepassedCoverage);
        ApplySurfaceShadowMaskOnly(descriptor, shadowMaskOnly);
        ApplySurfaceDeferredCaptures(descriptor, deferredCaptures);
        if (prepassedCoverage) descriptor.depthCompare = rhi::CompareOperation::Equal;
        descriptor.debugName = grass ? (depthOnly ? "Detail grass coverage" : "Detail grass")
            : impostor ? (depthOnly ? "Impostor coverage" : "Impostor cards")
            : terrain ? (depthOnly ? "Terrain coverage" : "Terrain layers")
            : depthOnly ? "Geometry coverage" : "Geometry required outputs";
        if (prepareStandIn) descriptor.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::Idle;
        auto pipeline = rhi::GraphicsPipeline(*m_device, m_device->CreateGraphicsPipeline(descriptor));
        const auto handle = pipeline.Get();
        m_geometryPipelines.emplace(key, std::move(pipeline));
        m_geometryStandIns.Created(handle);
        if (standard && !terrain && !impostor && !grass)
        {
            // Prepare the matching graph path when the scene first prepares
            // ordinary geometry. Unlit loot and hit effects use this path;
            // compiling it on their first appearance can stall combat for a
            // full second. The representative only selects pipeline state;
            // no geometry is submitted and no material data is changed.
            static const auto graph = std::make_shared<const ShaderGraphProgram>();
            auto graphDraw = draw;
            graphDraw.shaderGraphProgram = graph;
            (void)GeometryPipeline(graphDraw, instanced, layout, depthOnly, prepassed, prepareStandIn);
        }
        // A specialised variant gets its general twin, compiled when the compiler is otherwise idle, so the variants a
        // later change of the frame's features needs have a stand-in while they compile.
        if (standIns && !prepareStandIn && (features != AllSurfaceFeatures || (key.state & GeometryOptimisationBits)))
            (void)GeometryPipeline(draw, instanced, layout, depthOnly, prepassed, true);
        return select(handle);
    }

    rhi::PipelineHandle BasicRenderer::TransparentPipeline(const BasicDraw &draw, bool prepareStandIn)
    {
        const std::uint32_t features = prepareStandIn ? AllSurfaceFeatures : DrawSurfaceFeatures(m_surfaceFeatures, draw,
            SurfaceDrawContext{.lightmapSkyVisibility = m_surfaceLightmapSkyVisibility});
        const std::uint32_t translucency = prepareStandIn ? AllTranslucencyFeatures
            : DrawTranslucencyFeatures(draw, {.globalIllumination = m_ddgiLightsTransparency});
        const auto graphFragment = TransparentGraphFragmentVariant(m_graphVariants.get(), draw);
        if (EvaluatesGraph(draw) && !prepareStandIn)
            ++(graphFragment ? m_frameStats.graphSpecializedDraws : m_frameStats.graphInterpretedDraws);
        // Pipeline state in the low bits, the translucency features above them; the surface features have their own field.
        const GeometryPipelineKey key{unsigned(draw.twoSided) | (unsigned(draw.seeThrough) << 1) | (translucency << 2),
                                      features, graphFragment ? ShaderGraphStructureHash(*draw.shaderGraphProgram) : 0};
        const bool standIns = m_pipelineStandIns;
        const auto select = [&](rhi::PipelineHandle wanted)
        {
            return standIns && !prepareStandIn
                ? m_transparentStandIns.Select(*m_device, m_transparentPipelines, key, wanted, TransparentVariantTraits<GeometryPipelineKey>) : wanted;
        };
        if (const auto found = m_transparentPipelines.find(key); found != m_transparentPipelines.end())
            return select(found->second.Get());
        auto descriptor = m_transparentDescriptor;
        if (draw.twoSided) descriptor.cullMode = rhi::CullMode::None;
        // See-through translucency (MaterialConfig::seeThrough): the same shading, tested against no depth.
        if (draw.seeThrough) descriptor.depthTest = false;
        if (graphFragment) descriptor.fragmentShader = {.spirv = *graphFragment};
        descriptor.debugName = draw.seeThrough
            ? (draw.twoSided ? "RHI see-through translucency (two sided)" : "RHI see-through translucency")
            : (draw.twoSided ? "RHI glass and translucency (two sided)" : "RHI glass and translucency");
        ApplySurfaceFeatures(descriptor, features);
        ApplyTranslucencyFeatures(descriptor, translucency);
        if (prepareStandIn) descriptor.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::Idle;
        auto pipeline = rhi::GraphicsPipeline(*m_device, m_device->CreateGraphicsPipeline(descriptor));
        const auto handle = pipeline.Get();
        m_transparentPipelines.emplace(key, std::move(pipeline));
        m_transparentStandIns.Created(handle);
        if (standIns && !prepareStandIn && (features != AllSurfaceFeatures || translucency != AllTranslucencyFeatures))
            (void)TransparentPipeline(draw, true);
        return select(handle);
    }

    bool BasicRenderer::ShadowMaskOnly(const BasicDraw &draw) const noexcept
    {
        return m_shadowMaskOnlyActive && DirectionalShadowMaskExactFor(draw);
    }

    bool BasicRenderer::DefersCaptures(const BasicDraw &draw, std::uint32_t features, bool shadowMaskOnly,
                                       GeometryOutputLayout layout) const noexcept
    {
        if (!m_deferredCapturesActive || !(features & SurfaceReflectionCaptures) || !DeferredCaptureEligible(draw) ||
            layout < GeometryOutputLayout::Surface || layout == GeometryOutputLayout::SurfaceIndirect ||
            layout == GeometryOutputLayout::Diagnostics)
            return false;
        // Deferring captures alone leaves the shader at the in-shader shadow filter's register peak
        // (DeferredCapturePolicy): with the policy's pairing, only draws that drop the filter too defer.
        const bool shadowFilterCompiled = (features & (SurfaceVirtualShadows | SurfaceCascadedShadows)) != 0;
        return !m_deferredCapturePolicy.requireExactDirectionalShadow || shadowMaskOnly || !shadowFilterCompiled;
    }

    BindlessMaterialFallbacks BasicRenderer::MaterialFallbacks() const
    {
        return {m_fallbackTexture.Get(), m_fallbackNormalTexture.Get(), m_fallbackDataTexture.Get(), m_fallbackSampler.Get()};
    }

    rhi::PipelineHandle BasicRenderer::BindlessGeometryPipeline(const BasicDraw &draw, GeometryOutputLayout layout,
                                                                bool prepassed, bool prepareStandIn)
    {
        const auto cull = GeometryCullMode(draw);
        // A stand-in being prepared is the general variant: every feature and no optimisation constant.
        const std::uint32_t features = prepareStandIn ? AllSurfaceFeatures
            : DrawSurfaceFeatures(m_surfaceFeatures, draw, SurfaceDrawContext{.lightmapSkyVisibility = m_surfaceLightmapSkyVisibility});
        const bool shadowMask = !prepareStandIn && prepassed && m_shadowMaskActive;
        const bool deferredLocalLights = !prepareStandIn && m_deferredLocalLightsActive && DeferredLocalLightEligible(draw) &&
            layout >= GeometryOutputLayout::Surface && layout != GeometryOutputLayout::SurfaceIndirect;
        const bool shadowMaskOnly = shadowMask && ShadowMaskOnly(draw);
        const bool deferredCaptures = !prepareStandIn && DefersCaptures(draw, features, shadowMaskOnly, layout);
        // Pipeline state in the low word, the surface features in the high one.
        const std::uint64_t key = static_cast<unsigned>(layout) | (unsigned(cull) << 3) | (unsigned(prepassed) << 5) |
                                  (unsigned(shadowMask) << 6) | (unsigned(deferredLocalLights) << 7) |
                                  (unsigned(shadowMaskOnly) << 8) | (unsigned(deferredCaptures) << 9) |
                                  (std::uint64_t(features) << 32);
        const bool standIns = m_pipelineStandIns;
        const auto select = [&](rhi::PipelineHandle wanted)
        {
            return standIns && !prepareStandIn
                ? m_bindlessStandIns.Select(*m_device, m_bindlessGeometryPipelines, key, wanted, BindlessVariantTraits) : wanted;
        };
        if (const auto found = m_bindlessGeometryPipelines.find(key); found != m_bindlessGeometryPipelines.end())
            return select(found->second.Get());
        // The standard opaque surface with object and material inputs from GpuDrivenOpaque's tables: no material
        // uniforms, material texture slots or object uniforms, and the bindless texture table.
        auto descriptor = m_geometryDescriptors[0];
        std::erase_if(descriptor.resourceBindings, [](const auto &binding)
        {
            return binding.type == rhi::ResourceBindingType::UniformBuffer ? binding.slot == 8 || binding.slot == 16
                : binding.type == rhi::ResourceBindingType::SampledTexture &&
                    (binding.slot >= 9 && binding.slot <= 12 || binding.slot == 26 ||
                     (binding.slot >= SurfaceTextureSlot && binding.slot < SurfaceTextureSlot + BasicSurfaceTextureCount));
        });
        descriptor.resourceBindings.push_back({GpuDrivenOpaque::InstancesSlot, 2, 1, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Vertex});
        descriptor.resourceBindings.push_back({GpuDrivenOpaque::MaterialsSlot, 2, 2, rhi::ResourceBindingType::StorageBuffer, rhi::ShaderStageMask::Fragment});
        descriptor.bindlessTextures = true;
        descriptor.cullMode = cull;
        descriptor.depthWrite = !prepassed;
        ApplyGeometryOutputs(descriptor, layout);
        const auto &shaders = m_bindlessShaders;
        descriptor.vertexShader = layout == GeometryOutputLayout::Color ? shaders.colorVertex : shaders.vertex;
        descriptor.fragmentShader = layout == GeometryOutputLayout::Color ? shaders.fragments[1]
            : layout == GeometryOutputLayout::ColorMotion ? shaders.fragments[2]
            : layout == GeometryOutputLayout::SurfaceIndirect ? shaders.fragments[3] : shaders.fragments[0];
        ApplySurfaceFeatures(descriptor, features);
        ApplySurfaceShadowMask(descriptor, shadowMask);
        ApplySurfaceDeferredLocalLights(descriptor, deferredLocalLights);
        ApplySurfaceShadowMaskOnly(descriptor, shadowMaskOnly);
        ApplySurfaceDeferredCaptures(descriptor, deferredCaptures);
        descriptor.debugName = "GPU-driven opaque geometry";
        if (prepareStandIn) descriptor.compileTiming = rhi::GraphicsPipelineDescriptor::CompileTiming::Idle;
        auto pipeline = rhi::GraphicsPipeline(*m_device, m_device->CreateGraphicsPipeline(descriptor));
        const auto handle = pipeline.Get();
        m_bindlessGeometryPipelines.emplace(key, std::move(pipeline));
        m_bindlessStandIns.Created(handle);
        if (standIns && !prepareStandIn && (features != AllSurfaceFeatures || (key & 0x3C0u)))
            (void)BindlessGeometryPipeline(draw, layout, prepassed, true);
        return select(handle);
    }

}
