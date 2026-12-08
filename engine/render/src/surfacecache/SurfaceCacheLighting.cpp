#include "SurfaceCacheLighting.h"

#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/SurfaceCacheConfig.h"

#include <algorithm>
#include <array>

namespace PlutoGE::render
{
    namespace
    {
        // SurfaceCacheLighting.slang bindings (set 0; command slots equal the bindings).
        constexpr std::uint32_t ParametersSlot = 0, CardsSlot = 1, TilesSlot = 2, AlbedoSlot = 3, NormalSlot = 4,
                                EmissionSlot = 5, DepthSlot = 6, RadianceSlot = 7, ShadowSlot = 8;
        constexpr std::uint32_t TileSize = 8;
        // A dispatch's groups along x are limited (Vulkan guarantees 65535).
        constexpr std::size_t MaxTiles = 65535;

        // Mirrors SurfaceCacheLightingParameters in SurfaceCacheLighting.slang.
        struct alignas(16) SurfaceCacheLightingParameters
        {
            glm::vec4 sunDirection{0.0f};
            glm::vec4 sunRadiance{0.0f};
            glm::mat4 shadowMatrix{1.0f};
            glm::vec4 shadowParameters{1.0f, 0.0f, 0.0f, 0.0f};
            glm::vec4 shadowTexel{0.0f};
            glm::uvec4 counts{0u};
            std::array<SurfaceCacheLocalLight, SurfaceCacheLighting::MaxLocalLights> localLights{};
        };
        static_assert(sizeof(SurfaceCacheLightingParameters) == 16 * (9 + 4 * SurfaceCacheLighting::MaxLocalLights));

        // Mirrors SurfaceCacheLitCard.
        struct alignas(16) LitCard
        {
            glm::mat4 cardToWorld{1.0f};
            glm::uvec4 rect{0u};
        };
        static_assert(sizeof(LitCard) == 80);

        SurfaceCacheLightingParameters MakeParameters(const SurfaceCacheLightingInputs &inputs, std::uint32_t tiles,
                                                      std::uint32_t atlasSize)
        {
            SurfaceCacheLightingParameters parameters;
            const float sunLength = glm::length(inputs.sunDirection);
            if (inputs.sun && sunLength > 1.0e-6f)
            {
                parameters.sunDirection = glm::vec4(-inputs.sunDirection / sunLength, 1.0f);
                const auto &shadow = inputs.sunShadow;
                parameters.sunRadiance = glm::vec4(inputs.sunRadiance, shadow.Valid() ? 1.0f : 0.0f);
                parameters.shadowMatrix = shadow.matrix;
                parameters.shadowParameters = {shadow.depthScale, shadow.depthBias, shadow.flipY ? 1.0f : 0.0f, shadow.receiverBias};
                parameters.shadowTexel = glm::vec4(glm::vec2(1.0f / float(std::max(shadow.resolution, 1u))), 0.0f, 0.0f);
            }
            const auto lights = std::min<std::size_t>(inputs.localLights.size(), SurfaceCacheLighting::MaxLocalLights);
            std::copy_n(inputs.localLights.begin(), lights, parameters.localLights.begin());
            parameters.counts = {static_cast<std::uint32_t>(lights), tiles, atlasSize, 0u};
            return parameters;
        }
    }

    bool SurfaceCacheLighting::Initialize(rhi::IRenderDevice &device, const Shaders &shaders, const Settings &settings)
    {
        Shutdown();
        if (shaders.lighting.spirv.empty())
            return false;
        rhi::ComputePipelineDescriptor descriptor;
        descriptor.computeShader = shaders.lighting;
        const auto bind = [&](std::uint32_t slot, std::uint32_t binding, rhi::ResourceBindingType type)
        { descriptor.resourceBindings.push_back({slot, 0, binding, type, rhi::ShaderStageMask::Compute}); };
        bind(ParametersSlot, ParametersSlot, rhi::ResourceBindingType::UniformBuffer);
        bind(CardsSlot, CardsSlot, rhi::ResourceBindingType::StorageBuffer);
        bind(TilesSlot, TilesSlot, rhi::ResourceBindingType::StorageBuffer);
        for (const auto slot : {AlbedoSlot, NormalSlot, EmissionSlot, DepthSlot, ShadowSlot})
            bind(slot, slot, rhi::ResourceBindingType::SampledTexture);
        bind(RadianceSlot, RadianceSlot, rhi::ResourceBindingType::StorageImage);
        // DDGI's forward lookup (DDGIForward.slang), with the slots the transparent pipelines use.
        bind(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, PLUTO_DDGI_FORWARD_PARAMETERS_BINDING, rhi::ResourceBindingType::UniformBuffer);
        bind(PLUTO_DDGI_FORWARD_STATE_BINDING, PLUTO_DDGI_FORWARD_STATE_BINDING, rhi::ResourceBindingType::SampledTexture);
        bind(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, rhi::ResourceBindingType::SampledTexture);
        bind(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, PLUTO_DDGI_FORWARD_DISTANCE_BINDING, rhi::ResourceBindingType::SampledTexture);
        descriptor.debugName = "Surface cache lighting";
        m_pipeline = rhi::GraphicsPipeline(device, device.CreateComputePipeline(descriptor));
        if (!m_pipeline)
            return false;

        rhi::SamplerDescriptor point;
        point.linearFiltering = false;
        point.repeat = false;
        point.debugName = "Surface cache lighting";
        m_pointSampler = rhi::Sampler(device, device.CreateSampler(point));
        rhi::TextureDescriptor placeholder{1, 1, rhi::Format::R8G8B8A8Unorm, rhi::TextureUsage::Sampled, "Surface cache lighting placeholder"};
        placeholder.mipLevels = 1;
        const std::array<std::uint8_t, 4> black{0, 0, 0, 0};
        m_placeholder = rhi::Texture(device, device.CreateTexture(placeholder, std::as_bytes(std::span(black))));
        // A shadow map that never shadows (depth 1 everywhere); bound when the frame has none.
        rhi::TextureDescriptor shadow{1, 1, rhi::Format::R32Float, rhi::TextureUsage::Sampled, "Surface cache lighting shadow placeholder"};
        shadow.mipLevels = 1;
        const float far = 1.0f;
        m_shadowPlaceholder = rhi::Texture(device, device.CreateTexture(shadow, std::as_bytes(std::span(&far, 1))));
        // An all-zero DDGI parameter block: no cascades, so lookups report no coverage.
        const DdgiForwardGpuParameters none{};
        m_ddgiPlaceholder = rhi::Buffer(device, device.CreateBuffer({sizeof(none), rhi::BufferUsage::Uniform,
                                                                     "Surface cache lighting DDGI placeholder", true},
                                                                    std::as_bytes(std::span(&none, 1))));
        m_uniforms.Initialize(device, "Surface cache lighting");
        m_device = &device;
        SetSettings(settings);
        if (!m_pointSampler || !m_placeholder || !m_shadowPlaceholder || !m_ddgiPlaceholder)
        {
            Shutdown();
            return false;
        }
        return true;
    }

    void SurfaceCacheLighting::Shutdown()
    {
        m_pipeline.Reset();
        m_radiance.Reset();
        m_cards.Reset();
        m_tiles.Reset();
        m_pointSampler.Reset();
        m_placeholder.Reset();
        m_shadowPlaceholder.Reset();
        m_ddgiPlaceholder.Reset();
        m_uniforms.Reset();
        m_schedule.Reset();
        m_radianceSize = 0;
        m_cardCapacity = m_tileCapacity = 0;
        m_lightingKnown = false;
        m_stats = {};
        m_device = nullptr;
    }

    void SurfaceCacheLighting::SetSettings(const Settings &settings)
    {
        m_settings = settings;
        m_schedule.SetSettings(settings.schedule);
    }

    bool SurfaceCacheLighting::EnsureRadiance(std::uint32_t size)
    {
        if (m_radiance && m_radianceSize == size)
            return false;
        rhi::TextureDescriptor descriptor{size, size, rhi::Format::R16G16B16A16Float, rhi::TextureUsage::Sampled,
                                          "Surface cache radiance", true};
        descriptor.storage = true;
        descriptor.mipLevels = 1;
        m_radiance = rhi::Texture(*m_device, m_device->CreateTexture(descriptor));
        m_radianceSize = m_radiance ? size : 0;
        return true;
    }

    void SurfaceCacheLighting::Upload(rhi::Buffer &buffer, std::size_t &capacity, std::span<const std::byte> bytes,
                                      const char *name)
    {
        if (!buffer || capacity < bytes.size())
        {
            capacity = std::max<std::size_t>(bytes.size() * 3 / 2, 256);
            buffer = rhi::Buffer(*m_device, m_device->CreateBuffer({capacity, rhi::BufferUsage::Storage, name}));
        }
        m_device->UpdateBuffer(buffer.Get(), 0, bytes);
    }

    void SurfaceCacheLighting::Update(rhi::ICommandContext &commands, const SurfaceCacheScene &scene,
                                      const SurfaceCacheLightingInputs &inputs)
    {
        m_stats = {};
        if (!Available() || !scene.Available())
            return;
        // A new radiance layer, or a new atlas, has no lit card: relight everything.
        bool restart = EnsureRadiance(scene.GetSettings().residency.atlasSize);
        if (!m_radiance)
            return;
        restart |= scene.AtlasGeneration() != m_atlasGeneration;
        m_atlasGeneration = scene.AtlasGeneration();
        if (restart)
            m_schedule.Reset();
        const bool changed = restart || !m_lightingKnown || inputs.signature != m_signature;
        m_signature = inputs.signature;
        m_lightingKnown = true;

        // Every card holding captured contents, in the scene's (nearest first) order.
        m_resident.clear();
        m_residentPlaces.clear();
        const auto objects = scene.Objects();
        for (std::uint32_t objectIndex = 0; objectIndex < objects.size(); ++objectIndex)
        {
            const auto *resident = scene.Residency().Find(objects[objectIndex].key);
            if (!resident)
                continue;
            for (int face = 0; face < PLUTO_SURFACE_CACHE_FACES; ++face)
            {
                const auto &card = resident->cards[face];
                if (!card.Valid() || (resident->captureDirty & (1u << face)) != 0)
                    continue;
                m_resident.push_back({{objects[objectIndex].key, static_cast<std::uint8_t>(face)},
                                      static_cast<std::uint32_t>(card.width) * card.height});
                m_residentPlaces.push_back({objectIndex, static_cast<std::uint32_t>(face)});
            }
        }
        m_schedule.Plan(m_resident, scene.Captured(), changed, m_litCards);
        m_stats.schedule = m_schedule.FrameStats();
        if (m_litCards.empty())
            return;

        std::vector<LitCard> cards;
        std::vector<glm::uvec4> tiles;
        cards.reserve(m_litCards.size());
        for (const auto index : m_litCards)
        {
            const auto objectIndex = m_residentPlaces[index].x, face = m_residentPlaces[index].y;
            const auto &object = objects[objectIndex];
            const auto &rect = scene.Residency().Find(object.key)->cards[face];
            const std::size_t tilesNeeded = std::size_t((rect.width + TileSize - 1) / TileSize) * ((rect.height + TileSize - 1) / TileSize);
            if (tiles.size() + tilesNeeded > MaxTiles)
                break;
            const auto cardIndex = static_cast<std::uint32_t>(cards.size());
            cards.push_back({SurfaceCacheCardToWorld(object, static_cast<int>(face)), {rect.x, rect.y, rect.width, rect.height}});
            for (std::uint32_t y = 0; y < rect.height; y += TileSize)
                for (std::uint32_t x = 0; x < rect.width; x += TileSize)
                    tiles.push_back({rect.x + x, rect.y + y, cardIndex, 0u});
            m_stats.litTexels += std::size_t(rect.width) * rect.height;
        }
        m_stats.litCards = cards.size();
        m_stats.tiles = tiles.size();

        // Buffer and uniform updates are recorded before the dispatch.
        Upload(m_cards, m_cardCapacity, std::as_bytes(std::span(cards)), "Surface cache lit cards");
        Upload(m_tiles, m_tileCapacity, std::as_bytes(std::span(tiles)), "Surface cache lit tiles");
        m_uniforms.BeginFrame();
        const auto parameters = m_uniforms.Push(MakeParameters(inputs, static_cast<std::uint32_t>(tiles.size()), m_radianceSize));

        commands.BeginGpuScope("RHI Surface Cache / Lighting");
        commands.BindPipeline(m_pipeline.Get());
        commands.BindUniformBuffer(ParametersSlot, parameters);
        commands.BindStorageBuffer(CardsSlot, m_cards.Get());
        commands.BindStorageBuffer(TilesSlot, m_tiles.Get());
        commands.BindTexture(AlbedoSlot, scene.Albedo(), m_pointSampler.Get());
        commands.BindTexture(NormalSlot, scene.Normal(), m_pointSampler.Get());
        commands.BindTexture(EmissionSlot, scene.Emission(), m_pointSampler.Get());
        commands.BindTexture(DepthSlot, scene.Depth(), m_pointSampler.Get());
        commands.BindTexture(ShadowSlot, inputs.sun && inputs.sunShadow.Valid() ? inputs.sunShadow.depth : m_shadowPlaceholder.Get(),
                             m_pointSampler.Get());
        commands.BindStorageImage(RadianceSlot, m_radiance.Get());
        if (inputs.ddgi.Valid())
        {
            commands.BindUniformBuffer(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, inputs.ddgi.parameters);
            commands.BindTexture(PLUTO_DDGI_FORWARD_STATE_BINDING, inputs.ddgi.states, inputs.ddgi.pointSampler);
            commands.BindTexture(PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, inputs.ddgi.irradiance, inputs.ddgi.linearSampler);
            commands.BindTexture(PLUTO_DDGI_FORWARD_DISTANCE_SLOT, inputs.ddgi.distance, inputs.ddgi.linearSampler);
        }
        else
        {
            commands.BindUniformBuffer(PLUTO_DDGI_FORWARD_PARAMETERS_SLOT, m_ddgiPlaceholder.Get());
            for (const auto slot : {PLUTO_DDGI_FORWARD_STATE_BINDING, PLUTO_DDGI_FORWARD_IRRADIANCE_BINDING, PLUTO_DDGI_FORWARD_DISTANCE_SLOT})
                commands.BindTexture(slot, m_placeholder.Get(), m_pointSampler.Get());
        }
        commands.Dispatch(static_cast<std::uint32_t>(tiles.size()), 1, 1);
        const std::array radiance{m_radiance.Get()};
        commands.ComputeImageBarrier(radiance);
        commands.EndGpuScope();
    }
}
