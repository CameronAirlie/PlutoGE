#pragma once
// The GPU textures of the scene's adaptive probe volume (docs/ADAPTIVE_PROBE_VOLUMES.md): the lookup index (R32Uint)
// and the probe data (RGBA16F), as AdaptiveProbeSampling.slang reads them.
//
// A volume without streamed-section groups uploads whole. With groups, the probes always resident come first and each
// loaded group's probes take a run of pages (`dataWidth` probes, kAdaptiveProbeTexels rows each) after them; a group
// that unloads gives its pages back and its fallback bricks take its index entries again. Pages and entries are
// rewritten in place (IRenderDevice::WriteTextureRows); the textures are re-created only when the pages run out (they
// then grow) or the device cannot write rows. The CPU volume stays whole.
#include "PlutoGE/render/rhi/Resource.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace PlutoGE::render
{
    class AdaptiveProbeTextures
    {
    public:
        static constexpr std::uint32_t NoSlot = 0xFFFFFFFFu;

        // Uploads `volume` with the groups `loaded` marks (one flag per volume group). False, with nothing to draw,
        // when it does not fit the textures.
        bool Upload(rhi::IRenderDevice &device, std::shared_ptr<const scene::AdaptiveProbeVolume> volume,
                    const std::vector<bool> &loaded);
        // Pages groups in and out to match `loaded`. False when the volume no longer fits (nothing to draw).
        bool Update(rhi::IRenderDevice &device, const std::vector<bool> &loaded);
        void Reset();

        [[nodiscard]] const std::shared_ptr<const scene::AdaptiveProbeVolume> &Source() const noexcept { return m_volume; }
        [[nodiscard]] bool Ready() const noexcept { return m_index && m_data; }
        [[nodiscard]] rhi::TextureHandle Index() const noexcept { return m_index.Get(); }
        [[nodiscard]] rhi::TextureHandle Data() const noexcept { return m_data.Get(); }
        [[nodiscard]] std::uint32_t DataWidth() const noexcept { return m_dataWidth; }
        [[nodiscard]] std::uint32_t BricksBase() const noexcept { return m_bricksBase; }
        // Data pages the texture holds and those in use (diagnostics, tests).
        [[nodiscard]] std::uint32_t CapacityPages() const noexcept { return m_capacityPages; }
        [[nodiscard]] std::uint32_t UsedPages() const noexcept;
        // Where a probe's data is now, or NoSlot while its group is not loaded.
        [[nodiscard]] std::uint32_t Slot(std::uint32_t probe) const noexcept
        {
            return probe < m_slots.size() ? m_slots[probe] : NoSlot;
        }
        [[nodiscard]] const std::vector<bool> &Loaded() const noexcept { return m_loaded; }
        // How many times the textures were (re-)created, for tests: paging alone does not.
        [[nodiscard]] std::uint32_t CreationCount() const noexcept { return m_creations; }

    private:
        struct Group
        {
            std::uint32_t pages = 0;     // its probes' page count
            std::uint32_t firstPage = 0; // while loaded
            bool resident = false;
            std::vector<std::uint32_t> entries, loadedWords, fallbackWords;
        };

        bool Create(rhi::IRenderDevice &device, std::uint32_t capacityPages);
        bool Allocate(Group &group);
        void PlaceGroup(std::size_t group);
        void WriteRecords(std::size_t group, std::vector<bool> &dirtyRows);
        void WriteEntries(std::size_t group, bool loaded, std::vector<bool> &dirtyRows);
        void FillPages(std::size_t group, std::vector<std::uint16_t> &texels, std::uint32_t firstRow) const;
        bool FlushIndexRows(rhi::IRenderDevice &device, const std::vector<bool> &dirtyRows);

        std::shared_ptr<const scene::AdaptiveProbeVolume> m_volume;
        scene::AdaptiveProbePaging m_paging;
        std::vector<Group> m_groups;
        std::vector<bool> m_loaded;
        std::vector<std::uint32_t> m_slots;
        std::vector<std::uint32_t> m_words; // the index texture's contents, padded to whole rows
        std::vector<bool> m_pageUsed;
        rhi::Texture m_index, m_data;
        std::uint32_t m_indexWidth = 0, m_dataWidth = 0, m_bricksBase = 0, m_residentPages = 0, m_capacityPages = 0;
        std::uint32_t m_maxPages = 0, m_slackPages = 0, m_creations = 0;
    };
}
