#pragma once

#include "BasicDrawBatching.h"
#include "ImpostorDraws.h"
#include "RetainedOpaqueBatches.h"
#include "PlutoGE/render/RenderCommandView.h"

#include <memory>

namespace PlutoGE::render
{
    class Texture;

    // Skinned poses are never cached. Instance arrays are cached only when the
    // producer stamps the command with an identity and a revision that changes
    // whenever it rebuilds the array (FoliageComponent).
    inline bool Cacheable(const RenderCommand &command)
    {
        if (command.jointMatrices) return false;
        if (!command.instanceModels && !command.previousInstanceModels) return true;
        return command.sourceObject && command.sourceRevision;
    }

    // Lists belong to one RhiSceneRenderer/viewport. Authoritative producer
    // revisions share immutable rigid packets across passes; procedural callers
    // retain value validation. Neither path treats addresses or Static as proof
    // of immutability, and material configs still support direct editing.
    class RhiDrawPreparationCache
    {
      public:
        std::vector<const RenderCommand *> giSource;
        // The visible draws expanded with their impostor card draws, as the renderer receives them.
        ImpostorDraws impostors;
        struct MaterialEntry
        {
            BasicDraw draw;
            std::uint64_t revision = 0;
            std::uint64_t frame = 0;
            std::uint64_t sourceIdentity = 0, sourceRevision = 0, textureResidencyRevision = 0;
            // The material's streamed textures (texture streaming demand): each texture and its TextureCacheKind.
            std::vector<std::pair<const Texture *, std::uint8_t>> streamedTextures;
        };
        struct Entry
        {
            RenderCommand input;
            std::uint64_t materialRevision = 0;
            // The LOD the list draws the command at (its LOD policy), not the camera's: lists whose LOD does not
            // follow the camera (shadow casters, GI's scene) keep their packets as camera LODs change.
            std::uint32_t lod = 0;
            // The packet, shared and immutable: lists move entries whenever a command enters or leaves (GI's whole-scene
            // list holds tens of thousands), and copies share the packet with the retained store and other lists.
            std::shared_ptr<const BasicDraw> draw;
            bool valid = false;
            bool emitted = false;

            bool Matches(const RenderCommand &command, std::uint64_t revision, std::uint32_t listLod) const
            {
                // Array contents can mutate behind const shared_ptrs. Do not
                // infer pose/instance revisions from pointer equality; only a
                // producer revision vouches for an instance array (foliage).
                const bool common = valid && Cacheable(command) &&
                       materialRevision == revision && input.mesh == command.mesh &&
                       input.material == command.material && input.submeshIndex == command.submeshIndex &&
                       lod == listLod && input.minShadowLodIndex == command.minShadowLodIndex &&
                       input.castsShadow == command.castsShadow && input.isStatic == command.isStatic &&
                       input.hasMoved == command.hasMoved &&
                       input.probeDebug == command.probeDebug &&
                       input.foliageWind == command.foliageWind && input.lodDistanceScale == command.lodDistanceScale &&
                       input.foliageCrownNormals == command.foliageCrownNormals;
                if (!common) return false;
                // A producer revision vouches for array contents, not for which array is attached.
                if (command.sourceObject && command.sourceRevision)
                    return input.sourceObject == command.sourceObject && input.sourceRevision == command.sourceRevision &&
                           input.instanceModels == command.instanceModels &&
                           input.previousInstanceModels == command.previousInstanceModels;
                return input.sourceObject == command.sourceObject &&
                       input.worldBounds.center == command.worldBounds.center &&
                       input.worldBounds.radius == command.worldBounds.radius &&
                       std::memcmp(&input.model[0][0], &command.model[0][0], sizeof(float) * 16) == 0 &&
                       std::memcmp(&input.previousModel[0][0], &command.previousModel[0][0], sizeof(float) * 16) == 0;
            }
            void Store(const RenderCommand &command, std::uint64_t revision, std::uint32_t listLod, const BasicDraw *packet)
            {
                input = command;
                materialRevision = revision;
                lod = listLod;
                emitted = packet != nullptr;
                if (packet)
                    draw = std::make_shared<const BasicDraw>(*packet);
                else
                    draw.reset();
                valid = Cacheable(command);
            }
        };
        struct RetainedKey
        {
            std::uint64_t object;
            const Material *material;
            std::uint32_t submesh, lod;
            bool emissiveGi;
            // A shadow-only packet of an instanced command carries no instance LOD chain (so no per-instance LODs,
            // impostors or GPU culling): a camera list given one drew every instance of a cluster at full detail. Other
            // packets are the same in every pass and are shared (see Key).
            bool shadowOnly;
            bool operator==(const RetainedKey &) const = default;
        };
        struct RetainedHash
        {
            std::size_t operator()(const RetainedKey &key) const
            {
                std::size_t hash = 0;
                HashBatchValue(hash, key.object); HashBatchValue(hash, key.material);
                HashBatchValue(hash, key.submesh); HashBatchValue(hash, key.lod); HashBatchValue(hash, key.emissiveGi);
                HashBatchValue(hash, key.shadowOnly);
                return hash;
            }
        };
        struct RetainedEntry { Entry packet; std::uint64_t lastUse = 0; };
        static bool CanRetain(const RenderCommand &command)
        {
            return command.sourceObject && command.sourceRevision && Cacheable(command);
        }
        // drawLod is the LOD the packet actually draws; shadow lists may select
        // a coarser caster than the visible list for the same command.
        static RetainedKey Key(const RenderCommand &command, std::uint32_t drawLod, bool emissiveGi, bool shadowOnly)
        {
            const bool instanced = command.instanceModels && command.instanceModels->size() > 1;
            return {command.sourceObject, command.material, command.submeshIndex, drawLod, emissiveGi, shadowOnly && instanced};
        }
        // The key's drawLod already pins the geometry; the packet may come from a list with another LOD policy, so the
        // caller sets its own Entry::lod on the copy.
        const Entry *FindRetained(const RenderCommand &command, std::uint64_t revision, std::uint32_t drawLod, bool emissiveGi,
                                  bool shadowOnly, std::uint64_t frame)
        {
            if (!CanRetain(command)) return nullptr;
            const auto found = retained.find(Key(command, drawLod, emissiveGi, shadowOnly));
            if (found == retained.end() || !found->second.packet.Matches(command, revision, found->second.packet.lod))
                return nullptr;
            found->second.lastUse = frame;
            return &found->second.packet;
        }
        void Retain(const Entry &entry, std::uint32_t drawLod, bool emissiveGi, bool shadowOnly, std::uint64_t frame)
        {
            if (entry.valid && entry.emitted && CanRetain(entry.input))
            {
                const auto key = Key(entry.input, drawLod, emissiveGi, shadowOnly);
                if (retained.size() < MaxRetainedPackets || retained.contains(key))
                    retained.insert_or_assign(key, RetainedEntry{entry, frame});
            }
        }
        void BeginFrame(std::uint64_t frame)
        {
            // Lists retain their own active packets. The shared store keeps
            // recently invisible variants without accumulating dead producers.
            if (frame % RetentionFrames == 0)
                std::erase_if(retained, [&](const auto &item) { return item.second.lastUse + RetentionFrames < frame; });
        }
        static constexpr std::size_t MaxRetainedPackets = 16384;
        static constexpr std::uint64_t RetentionFrames = 120;
        struct List
        {
            std::vector<Entry> entries;
            std::vector<BasicDraw> draws;

            // Keep only the preceding list, with a reusable second buffer. Full
            // value validation remains authoritative; hashes only find candidates.
            std::vector<Entry> previous;
            std::vector<std::size_t> candidateHeads, candidateNext;

            static std::size_t Identity(const RenderCommand &command)
            {
                std::size_t hash = 0;
                HashBatchValue(hash, command.mesh);
                HashBatchValue(hash, command.material);
                HashBatchValue(hash, command.submeshIndex);
                // Translation separates repeated mesh instances cheaply. Full
                // transform/history/LOD validation handles hash collisions.
                HashBatchValue(hash, command.model[3]);
                return hash;
            }

            template<class Revision, class ListLod>
            void Reconcile(RenderCommandView commands, Revision revision, ListLod listLod)
            {
                // Animation invalidates individual packets every frame, but
                // usually leaves list slots in the same order. Retain storage
                // and cached packets in that case instead of rehashing and
                // moving the entire scene because one actor changed pose.
                // Producer identity preserves placement while a tracked object
                // moves. Legacy callers without IDs need model equality here:
                // repeated mesh/material pairs do not establish object identity.
                // Matches still validates revisions and all mutable payloads.
                bool sameSlots = entries.size() == commands.size();
                for (size_t i = 0; sameSlots && i < commands.size(); ++i)
                    sameSlots = entries[i].input.mesh == commands[i].mesh &&
                                entries[i].input.material == commands[i].material &&
                                entries[i].input.submeshIndex == commands[i].submeshIndex &&
                                entries[i].input.sourceObject == commands[i].sourceObject &&
                                (commands[i].sourceObject || entries[i].input.model == commands[i].model);
                if (sameSlots)
                    return;
                previous.swap(entries);
                entries.clear();
                entries.resize(commands.size());
                constexpr auto end = std::numeric_limits<std::size_t>::max();
                // Flat chained buckets avoid one allocation per packet on
                // every moving-camera frame. Storage is reused on the next miss.
                candidateHeads.assign(std::bit_ceil(std::max(std::size_t{1}, previous.size() * 2)), end);
                candidateNext.resize(previous.size());
                const auto mask = candidateHeads.size() - 1;
                for (std::size_t i = 0; i < previous.size(); ++i)
                    if (previous[i].valid)
                    {
                        auto &head = candidateHeads[Identity(previous[i].input) & mask];
                        candidateNext[i] = head;
                        head = i;
                    }
                for (std::size_t i = 0; i < commands.size(); ++i)
                {
                    const auto materialRevision = revision(commands[i]);
                    auto *link = &candidateHeads[Identity(commands[i]) & mask];
                    while (*link != end)
                    {
                        const auto candidate = *link;
                        if (previous[candidate].Matches(commands[i], materialRevision, listLod(commands[i])))
                        {
                            entries[i] = std::move(previous[candidate]);
                            *link = candidateNext[candidate];
                            break;
                        }
                        link = &candidateNext[candidate];
                    }
                }
                previous.clear();
            }
        };

        std::uint64_t NextRevision()
        {
            return ++m_revision;
        }
        void InvalidateMesh(const Mesh *mesh)
        {
            const auto invalidate = [&](List &list)
            {
                for (auto &entry : list.entries)
                    if (entry.input.mesh == mesh) entry.valid = false;
            };
            for (auto *list : {&visible, &shadows, &gi})
                invalidate(*list);
            for (auto &list : outlines)
                invalidate(list);
            std::erase_if(retained, [&](const auto &item) { return item.second.packet.input.mesh == mesh; });
        }
        void Reset()
        {
            materials.clear();
            retained.clear();
            visible = {};
            shadows = {};
            gi = {};
            outlines = {};
            batched.clear();
            opaqueBatches = {};
            // Never recycle tokens while the downstream renderer is alive.
        }

        std::unordered_map<const Material *, MaterialEntry> materials;
        std::unordered_map<RetainedKey, RetainedEntry, RetainedHash> retained;
        List visible, shadows, gi;
        // Each outline layer's subset of the visible commands (RhiSceneRenderer::SetOutlines), drawn into its mask.
        std::array<List, MaxOutlineLayers> outlines;
        std::vector<BasicDraw> batched;
        RetainedOpaqueBatches opaqueBatches;

      private:
        std::uint64_t m_revision = 0;
    };
} // namespace PlutoGE::render
