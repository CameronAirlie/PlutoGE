#include "RhiTextureStreaming.h"

#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/Texture.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace PlutoGE::render
{
    namespace
    {
        // Demand is the most any draw wanted over a short window, so one frame's view does not decide a texture's levels.
        constexpr auto kDemandWindow = std::chrono::milliseconds(500);
    }

    RhiTextureStreaming::~RhiTextureStreaming()
    {
        for (auto &load : m_loads)
            if (load.result.valid())
                load.result.wait();
    }

    void RhiTextureStreaming::Register(const Texture &source, TextureCacheKind kind,
                                       const RhiTextureCompression::StoredLocation &location, std::uint32_t levels,
                                       std::uint32_t droppedLevels, std::uint32_t minimumDropped)
    {
        auto &entry = m_entries[{&source, kind}];
        const bool sameContent = entry.identity == source.GetIdentity() && entry.revision == source.GetContentRevision() &&
                                 !entry.lifetime.expired();
        entry.lifetime = source.GetLifetimeToken();
        entry.identity = source.GetIdentity();
        entry.revision = source.GetContentRevision();
        entry.location = location;
        entry.texture = {location.format, location.width, location.height, (std::max)(levels, 1u), droppedLevels,
                         minimumDropped, 0.0f, -1.0f};
        // A re-upload of the same content (a quality change, an exact use ending) keeps what draws wanted.
        if (!sameContent)
        {
            entry.wantedTexels = entry.windowTexels = 0.0f;
            entry.wantedAt.reset();
        }
    }

    void RhiTextureStreaming::NoteDemand(const Texture *source, TextureCacheKind kind, float texels, Clock::time_point now)
    {
        const auto found = m_entries.find({source, kind});
        if (found == m_entries.end())
            return;
        auto &entry = found->second;
        if (!entry.wantedAt || now - entry.windowStart > kDemandWindow)
        {
            // A new window: what the last one saw becomes the demand, unless this frame wants more.
            entry.wantedTexels = entry.wantedAt ? (std::max)(entry.windowTexels, texels) : texels;
            entry.windowTexels = texels;
            entry.windowStart = now;
        }
        else
        {
            entry.windowTexels = (std::max)(entry.windowTexels, texels);
            entry.wantedTexels = (std::max)(entry.wantedTexels, texels);
        }
        entry.wantedAt = now;
    }

    float RhiTextureStreaming::MeshUvRepeat(const Mesh &mesh)
    {
        auto &extent = m_meshExtents[&mesh];
        if (!extent.lifetime.expired() && extent.revision == mesh.GetContentRevision())
            return extent.repeat;
        extent.lifetime = mesh.GetLifetimeToken();
        extent.revision = mesh.GetContentRevision();
        const auto &vertices = mesh.GetMeshData().vertices;
        if (vertices.empty())
        {
            extent.repeat = 1.0f;
            return extent.repeat;
        }
        float minU = std::numeric_limits<float>::max(), minV = minU;
        float maxU = std::numeric_limits<float>::lowest(), maxV = maxU;
        for (const auto &vertex : vertices)
        {
            minU = (std::min)(minU, vertex.uv[0]);
            maxU = (std::max)(maxU, vertex.uv[0]);
            minV = (std::min)(minV, vertex.uv[1]);
            maxV = (std::max)(maxV, vertex.uv[1]);
        }
        const float repeat = (std::max)(maxU - minU, maxV - minV);
        // Below 1 the mesh uses part of the texture (an atlas, a magnified detail) and needs more of its texels.
        // Degenerate UVs (all one point) would want everything; they sample one texel, so treat them as 1.
        extent.repeat = std::isfinite(repeat) && repeat > 0.0f ? std::clamp(repeat, 1.0f / 1024.0f, 1024.0f) : 1.0f;
        return extent.repeat;
    }

    std::vector<RhiTextureStreaming::Change> RhiTextureStreaming::Update(Clock::time_point now,
                                                                         const std::shared_ptr<RhiTextureCompression> &compression,
                                                                         const rhi::IRenderDevice &device,
                                                                         const CurrentLevels &current)
    {
        std::vector<Change> changes;
        // Each applied batch re-prepares the materials sampling it, then their packets and the ray-traced scene built
        // over them. Reloads finish one at a time, so hand them over together: when every pending reload is done, or
        // at most every ApplySeconds while some are still loading.
        const auto ready = [](const Load &load) {
            return load.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        };
        const bool apply = std::ranges::all_of(m_loads, ready) || !m_lastApply ||
                           now - *m_lastApply >= std::chrono::duration<float>(ApplySeconds);
        // Finished reloads, applied when their upload is still the one they were started for. Waiting ones stay in
        // m_loads, so the selection below does not start them again.
        std::erase_if(m_loads, [&](Load &load) {
            if (!apply || !ready(load))
                return false;
            auto texture = load.result.get();
            const auto found = m_entries.find(load.key);
            if (!texture || found == m_entries.end() || found->second.identity != load.identity ||
                found->second.revision != load.revision || found->second.lifetime.expired() ||
                !current(load.key.kind, load.key.source))
                return true;
            found->second.texture.droppedLevels = load.droppedLevels;
            changes.push_back({load.key.source, load.key.kind, load.droppedLevels, std::move(*texture)});
            return true;
        });
        if (!changes.empty())
            m_lastApply = now;

        if (m_lastSelection && now - *m_lastSelection < std::chrono::duration<float>(m_settings.updateSeconds))
            return changes;
        m_lastSelection = now;
        std::erase_if(m_meshExtents, [](const auto &entry) { return entry.second.lifetime.expired(); });

        // Streamed uploads still current, with their demand.
        std::vector<Key> keys;
        std::vector<StreamedTexture> textures;
        std::erase_if(m_entries, [&](auto &item) {
            auto &entry = item.second;
            if (entry.lifetime.expired() || entry.identity != item.first.source->GetIdentity() ||
                entry.revision != item.first.source->GetContentRevision())
                return true;
            const auto dropped = current(item.first.kind, item.first.source);
            if (!dropped)
                return true;
            entry.texture.droppedLevels = *dropped;
            entry.texture.wantedTexels = entry.wantedTexels;
            entry.texture.secondsUnseen = entry.wantedAt ? std::chrono::duration<float>(now - *entry.wantedAt).count() : -1.0f;
            keys.push_back(item.first);
            textures.push_back(entry.texture);
            return false;
        });

        std::uint64_t resident = 0;
        for (const auto &texture : textures)
            resident += StreamedTextureBytes(texture, texture.droppedLevels);
        std::uint64_t budget = m_settings.budgetBytes;
        if (budget == 0)
            if (const auto memory = device.GetMemoryBudget(); memory && memory->budgetBytes > 0)
            {
                // What the device can still allocate, plus what streamed textures hold now.
                const auto others = memory->usageBytes > resident ? memory->usageBytes - resident : 0ull;
                const auto available = memory->budgetBytes > others ? memory->budgetBytes - others : 0ull;
                budget = available > m_settings.headroomBytes ? available - m_settings.headroomBytes : 0ull;
                budget = (std::max)(budget, m_settings.minimumBudgetBytes);
            }
        m_stats = {textures.size(), m_loads.size(), resident, budget};

        const auto targets = SelectStreamingLevels(textures, budget, m_settings);
        // Changes that add detail go first, the most wanted first; then those that free memory, largest first.
        struct Pending
        {
            std::size_t index;
            bool adds;
            float priority;
        };
        std::vector<Pending> pending;
        for (std::size_t index = 0; index < textures.size(); ++index)
        {
            const auto &texture = textures[index];
            if (targets[index] == texture.droppedLevels)
                continue;
            const bool loading = std::ranges::any_of(m_loads, [&](const Load &load) { return load.key == keys[index]; });
            if (loading)
                continue;
            const bool adds = targets[index] < texture.droppedLevels;
            const float priority = adds ? texture.wantedTexels
                                        : static_cast<float>(StreamedTextureBytes(texture, texture.droppedLevels) -
                                                             StreamedTextureBytes(texture, targets[index]));
            pending.push_back({index, adds, priority});
        }
        std::ranges::sort(pending, [](const Pending &a, const Pending &b) {
            return a.adds != b.adds ? a.adds : a.priority > b.priority;
        });
        for (const auto &change : pending)
        {
            if (m_loads.size() >= m_settings.maxChangesPerUpdate)
                break;
            const auto &key = keys[change.index];
            const auto &entry = m_entries.at(key);
            m_loads.push_back({key, entry.identity, entry.revision, targets[change.index],
                               std::async(std::launch::async, [compression, location = entry.location]() {
                                   return compression->LoadStored(location);
                               })});
        }
        m_stats.pending = m_loads.size();
        return changes;
    }
}
