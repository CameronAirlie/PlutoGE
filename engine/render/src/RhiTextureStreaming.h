#pragma once
// The renderer's side of texture mip streaming (TextureStreaming.h, docs/TEXTURE_STREAMING.md): which material uploads
// stream, what draws want of them, and the chains being reloaded at new level counts. It never touches the renderer's
// caches; RhiSceneRenderer swaps the uploads it returns, through its retire and residency path.

#include "PlutoGE/render/TextureStreaming.h"
#include "RhiTextureCompression.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace PlutoGE::render
{
    class Mesh;
    class Texture;

    class RhiTextureStreaming
    {
    public:
        using Clock = std::chrono::steady_clock;

        explicit RhiTextureStreaming(TextureStreamingSettings settings) : m_settings(settings) {}
        ~RhiTextureStreaming();
        RhiTextureStreaming(const RhiTextureStreaming &) = delete;
        RhiTextureStreaming &operator=(const RhiTextureStreaming &) = delete;

        [[nodiscard]] const TextureStreamingSettings &Settings() const noexcept { return m_settings; }
        [[nodiscard]] bool Enabled() const noexcept { return m_settings.enabled; }
        // Settings are read at each selection, so changes other than enabling keep the registered textures.
        void SetSettings(const TextureStreamingSettings &settings) noexcept { m_settings = settings; }

        // An upload of `source` made from its stored chain (`location`, `levels` levels) without its largest
        // `droppedLevels`. `minimumDropped` is the quality setting's cap (TextureResolutionPolicy).
        void Register(const Texture &source, TextureCacheKind kind, const RhiTextureCompression::StoredLocation &location,
                      std::uint32_t levels, std::uint32_t droppedLevels, std::uint32_t minimumDropped);
        // A draw this frame wants `texels` of `source` on the longer side.
        void NoteDemand(const Texture *source, TextureCacheKind kind, float texels, Clock::time_point now);
        // How often a texture repeats across `mesh`: its UV extent (1 for 0..1 UVs), cached per mesh revision.
        [[nodiscard]] float MeshUvRepeat(const Mesh &mesh);

        struct Change
        {
            const Texture *source = nullptr;
            TextureCacheKind kind = TextureCacheKind::Linear;
            std::uint32_t droppedLevels = 0;
            EncodedTexture texture; // The full stored chain; the renderer uploads it without droppedLevels levels.
        };
        // The cached upload's dropped levels, or nullopt when it is no longer a streamed (stored, compressed) upload.
        using CurrentLevels = std::function<std::optional<std::uint32_t>(TextureCacheKind, const Texture *)>;
        // Every updateSeconds, selects levels within the budget and starts reloading the textures that change. Returns
        // the reloads that finished, still current for their upload.
        [[nodiscard]] std::vector<Change> Update(Clock::time_point now, const std::shared_ptr<RhiTextureCompression> &compression,
                                                 const rhi::IRenderDevice &device, const CurrentLevels &current);

        struct Stats
        {
            std::size_t textures = 0, pending = 0;
            std::uint64_t residentBytes = 0, budgetBytes = 0;
        };
        [[nodiscard]] Stats GetStats() const noexcept { return m_stats; }

    private:
        struct Key
        {
            const Texture *source;
            TextureCacheKind kind;
            bool operator==(const Key &) const = default;
        };
        struct KeyHash
        {
            std::size_t operator()(const Key &key) const noexcept
            {
                return std::hash<const void *>()(key.source) ^ (static_cast<std::size_t>(key.kind) << 1);
            }
        };
        struct Entry
        {
            std::weak_ptr<const void> lifetime;
            std::uint64_t identity = 0, revision = 0;
            RhiTextureCompression::StoredLocation location;
            StreamedTexture texture;
            float wantedTexels = 0.0f;
            std::optional<Clock::time_point> wantedAt;
            // Demand collected since wantedAt's window began; replaces wantedTexels when the window closes.
            float windowTexels = 0.0f;
            Clock::time_point windowStart{};
        };
        struct Load
        {
            Key key;
            std::uint64_t identity = 0, revision = 0;
            std::uint32_t droppedLevels = 0;
            std::future<std::optional<EncodedTexture>> result;
        };
        struct MeshExtent
        {
            std::weak_ptr<const void> lifetime;
            std::uint64_t revision = 0;
            float repeat = 1.0f;
        };

        TextureStreamingSettings m_settings;
        std::unordered_map<Key, Entry, KeyHash> m_entries;
        std::vector<Load> m_loads;
        std::unordered_map<const Mesh *, MeshExtent> m_meshExtents;
        std::optional<Clock::time_point> m_lastSelection;
        std::optional<Clock::time_point> m_lastApply;
        static constexpr float ApplySeconds = 0.25f;
        Stats m_stats;
    };
}
