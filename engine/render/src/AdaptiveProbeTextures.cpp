#include "PlutoGE/render/AdaptiveProbeTextures.h"

#include <algorithm>
#include <iostream>
#include <span>

namespace PlutoGE::render
{
    namespace
    {
        // Index words and probes go in rows of at most 4096 (AdaptiveProbeSampling.slang), within the 16384 rows every
        // Vulkan device samples. A page is one band of kAdaptiveProbeTexels rows: `dataWidth` probes.
        constexpr std::uint32_t RowWidth = 4096, MaxRows = 16384;
        constexpr std::uint32_t Texels = scene::kAdaptiveProbeTexels;
        constexpr std::uint32_t MaxPages = MaxRows / Texels;

        std::uint32_t PagesFor(std::size_t probes, std::uint32_t width)
        {
            return static_cast<std::uint32_t>((probes + width - 1) / width);
        }
    }

    void AdaptiveProbeTextures::Reset()
    {
        m_volume.reset();
        m_paging = {};
        m_groups.clear();
        m_loaded.clear();
        m_slots.clear();
        m_words.clear();
        m_pageUsed.clear();
        m_index = {};
        m_data = {};
        m_indexWidth = m_dataWidth = m_bricksBase = m_residentPages = m_capacityPages = 0;
        m_maxPages = m_slackPages = 0;
    }

    std::uint32_t AdaptiveProbeTextures::UsedPages() const noexcept
    {
        return static_cast<std::uint32_t>(std::ranges::count(m_pageUsed, true));
    }

    bool AdaptiveProbeTextures::Upload(rhi::IRenderDevice &device, std::shared_ptr<const scene::AdaptiveProbeVolume> volume,
                                       const std::vector<bool> &loaded)
    {
        Reset();
        if (!volume)
            return false;
        const auto index = scene::BuildAdaptiveProbeIndex(*volume);
        const std::size_t probes = volume->ProbeCount();
        const std::size_t indexRows = (index.words.size() + RowWidth - 1) / RowWidth;
        if (index.words.empty() || probes == 0 || indexRows > MaxRows)
        {
            std::cerr << "Adaptive probe volume of " << probes << " probes does not fit the renderer's textures; it is not drawn.\n";
            return false;
        }
        m_volume = std::move(volume);
        m_paging = scene::BuildAdaptiveProbePaging(*m_volume);
        const auto &resident = m_paging.residentProbes;
        // The narrowest pages that hold every probe at once, so a small group wastes little of its last page. Without
        // groups, one page row of up to RowWidth probes as before.
        if (m_paging.groups.empty())
            m_dataWidth = static_cast<std::uint32_t>(std::min<std::size_t>(probes, RowWidth));
        else
            for (m_dataWidth = 256; m_dataWidth < RowWidth; m_dataWidth *= 2)
            {
                std::uint32_t pages = PagesFor(resident.size(), m_dataWidth);
                for (const auto &group : m_paging.groups)
                    pages += PagesFor(group.probes.size(), m_dataWidth);
                if (pages <= MaxPages)
                    break;
            }
        m_residentPages = std::max(PagesFor(resident.size(), m_dataWidth), 1u);
        std::uint32_t groupPages = 0, largest = 0;
        m_groups.resize(m_paging.groups.size());
        for (std::size_t g = 0; g < m_groups.size(); ++g)
        {
            auto &group = m_groups[g];
            group.pages = PagesFor(m_paging.groups[g].probes.size(), m_dataWidth);
            groupPages += group.pages;
            largest = std::max(largest, group.pages);
            // The fallback bricks' entries are exactly those the group's bricks refine.
            for (const auto fallback : m_paging.groups[g].fallbacks)
            {
                const std::uint32_t word = scene::AdaptiveProbeEntryWord(*m_volume, fallback);
                for (const auto entry : scene::AdaptiveProbeBrickEntries(*m_volume, index, fallback))
                {
                    group.entries.push_back(entry);
                    group.loadedWords.push_back(index.words[entry]);
                    group.fallbackWords.push_back(word);
                }
            }
        }
        if (m_residentPages + largest > MaxPages)
        {
            std::cerr << "Adaptive probe volume of " << probes << " probes does not fit the renderer's textures; it is not drawn.\n";
            Reset();
            return false;
        }
        m_maxPages = MaxPages;
        // Room beyond the loaded groups for the largest group, or a quarter of them all: a section streaming in then
        // takes free pages rather than re-creating the textures.
        m_slackPages = groupPages ? std::max(largest, (groupPages + 3) / 4) : 0;
        m_indexWidth = static_cast<std::uint32_t>(std::min<std::size_t>(index.words.size(), RowWidth));
        m_words = index.words;
        m_words.resize(indexRows * m_indexWidth, scene::kAdaptiveProbeNoBrick);
        m_bricksBase = index.bricksBase;
        // The always-resident probes keep the first slots; the records of the bricks that use only them never change.
        m_slots.assign(probes, NoSlot);
        for (std::size_t slot = 0; slot < resident.size(); ++slot)
            m_slots[resident[slot]] = static_cast<std::uint32_t>(slot);
        for (std::size_t brick = 0; brick < m_volume->bricks.size(); ++brick)
        {
            const auto &record = m_volume->bricks[brick];
            if (record.group >= 0 && !record.fallback)
                continue;
            for (std::size_t probe = 0; probe < 64; ++probe)
                m_words[m_bricksBase + brick * scene::kAdaptiveProbeBrickRecord + 4 + probe] =
                    m_slots[m_volume->brickProbes[brick * 64 + probe]];
        }
        m_loaded = loaded;
        m_loaded.resize(m_groups.size(), false);
        std::uint32_t needed = m_residentPages;
        for (std::size_t g = 0; g < m_groups.size(); ++g)
            needed += m_loaded[g] ? m_groups[g].pages : 0;
        return Create(device, std::min(needed + m_slackPages, m_maxPages));
    }

    bool AdaptiveProbeTextures::Create(rhi::IRenderDevice &device, std::uint32_t capacityPages)
    {
        m_index = {};
        m_data = {};
        m_capacityPages = capacityPages;
        m_pageUsed.assign(capacityPages, false);
        std::fill_n(m_pageUsed.begin(), std::min(m_residentPages, capacityPages), true);
        // Loaded groups packed after the resident pages; one that no longer fits keeps its fallback bricks.
        std::vector<bool> ignored;
        for (std::size_t g = 0; g < m_groups.size(); ++g)
        {
            auto &group = m_groups[g];
            group.resident = false;
            for (const auto probe : m_paging.groups[g].probes)
                m_slots[probe] = NoSlot;
            if (m_loaded[g] && !Allocate(group))
                std::cerr << "Adaptive probe volume: no room for a streamed section's probes; it keeps its coarser ones.\n";
            if (group.resident)
            {
                PlaceGroup(g);
                WriteRecords(g, ignored);
            }
            WriteEntries(g, group.resident, ignored);
        }
        std::vector<std::uint16_t> texels(static_cast<std::size_t>(m_dataWidth) * capacityPages * Texels * 4, 0);
        // The resident probes are slots 0.. in order: a "group" of the whole resident list.
        const auto &volume = *m_volume;
        const auto copy = [&](std::uint32_t probe, std::uint32_t slot, std::vector<std::uint16_t> &rows, std::uint32_t firstRow) {
            for (std::uint32_t texel = 0; texel < Texels; ++texel)
            {
                const std::size_t row = slot / m_dataWidth * Texels + texel - firstRow;
                std::uint16_t *target = rows.data() + (row * m_dataWidth + slot % m_dataWidth) * 4;
                std::copy_n(volume.probeTexels.data() + (static_cast<std::size_t>(probe) * Texels + texel) * 4, 4, target);
                // Without baked sky visibility the probes read as open sky (share 1, no gradient), so fog keeps the
                // frame's sky light (FogAmbientVolumes.slang). Surfaces ignore it: their live sky lanes are 0 then.
                if (!volume.hasSkyVisibility && texel < 4)
                    target[3] = texel == 0 ? 0x3C00 : 0; // half 1, 0
            }
        };
        for (std::size_t slot = 0; slot < m_paging.residentProbes.size(); ++slot)
            copy(m_paging.residentProbes[slot], static_cast<std::uint32_t>(slot), texels, 0);
        for (std::size_t g = 0; g < m_groups.size(); ++g)
            if (m_groups[g].resident)
                FillPages(g, texels, 0);
        rhi::TextureDescriptor indexDescriptor{m_indexWidth, static_cast<std::uint32_t>(m_words.size() / m_indexWidth),
                                               rhi::Format::R32Uint, rhi::TextureUsage::Sampled, "Adaptive probe volume index"};
        rhi::TextureDescriptor dataDescriptor{m_dataWidth, capacityPages * Texels, rhi::Format::R16G16B16A16Float,
                                              rhi::TextureUsage::Sampled, "Adaptive probe volume data"};
        // Read texel by texel: no mips (which would also keep their rows from being rewritten in place).
        indexDescriptor.mipLevels = dataDescriptor.mipLevels = 1;
        m_index = rhi::Texture(device, device.CreateTexture(indexDescriptor, std::as_bytes(std::span(m_words))));
        m_data = rhi::Texture(device, device.CreateTexture(dataDescriptor, std::as_bytes(std::span(texels))));
        ++m_creations;
        return Ready();
    }

    bool AdaptiveProbeTextures::Allocate(Group &group)
    {
        if (group.pages == 0)
        {
            // Every probe of its bricks is resident already.
            group.firstPage = m_residentPages;
            return group.resident = true;
        }
        std::uint32_t run = 0;
        for (std::uint32_t page = m_residentPages; page < m_capacityPages; ++page)
        {
            run = m_pageUsed[page] ? 0 : run + 1;
            if (run < group.pages)
                continue;
            group.firstPage = page + 1 - group.pages;
            std::fill_n(m_pageUsed.begin() + group.firstPage, group.pages, true);
            group.resident = true;
            return true;
        }
        return false;
    }

    void AdaptiveProbeTextures::PlaceGroup(std::size_t g)
    {
        const auto &probes = m_paging.groups[g].probes;
        for (std::size_t i = 0; i < probes.size(); ++i)
            m_slots[probes[i]] = m_groups[g].firstPage * m_dataWidth + static_cast<std::uint32_t>(i);
    }

    void AdaptiveProbeTextures::FillPages(std::size_t g, std::vector<std::uint16_t> &texels, std::uint32_t firstRow) const
    {
        const auto &volume = *m_volume;
        for (const auto probe : m_paging.groups[g].probes)
        {
            const std::uint32_t slot = m_slots[probe];
            for (std::uint32_t texel = 0; texel < Texels; ++texel)
            {
                const std::size_t row = slot / m_dataWidth * Texels + texel - firstRow;
                std::uint16_t *target = texels.data() + (row * m_dataWidth + slot % m_dataWidth) * 4;
                std::copy_n(volume.probeTexels.data() + (static_cast<std::size_t>(probe) * Texels + texel) * 4, 4, target);
                if (!volume.hasSkyVisibility && texel < 4)
                    target[3] = texel == 0 ? 0x3C00 : 0;
            }
        }
    }

    void AdaptiveProbeTextures::WriteRecords(std::size_t g, std::vector<bool> &dirtyRows)
    {
        for (const auto brick : m_paging.groups[g].bricks)
            for (std::size_t probe = 0; probe < 64; ++probe)
            {
                const std::size_t word = m_bricksBase + static_cast<std::size_t>(brick) * scene::kAdaptiveProbeBrickRecord + 4 + probe;
                m_words[word] = m_slots[m_volume->brickProbes[static_cast<std::size_t>(brick) * 64 + probe]];
                if (!dirtyRows.empty())
                    dirtyRows[word / m_indexWidth] = true;
            }
    }

    void AdaptiveProbeTextures::WriteEntries(std::size_t g, bool loaded, std::vector<bool> &dirtyRows)
    {
        const auto &group = m_groups[g];
        for (std::size_t i = 0; i < group.entries.size(); ++i)
        {
            m_words[group.entries[i]] = loaded ? group.loadedWords[i] : group.fallbackWords[i];
            if (!dirtyRows.empty())
                dirtyRows[group.entries[i] / m_indexWidth] = true;
        }
    }

    bool AdaptiveProbeTextures::FlushIndexRows(rhi::IRenderDevice &device, const std::vector<bool> &dirtyRows)
    {
        for (std::size_t row = 0; row < dirtyRows.size();)
        {
            if (!dirtyRows[row])
            {
                ++row;
                continue;
            }
            std::size_t end = row;
            while (end < dirtyRows.size() && dirtyRows[end])
                ++end;
            const auto words = std::span(m_words).subspan(row * m_indexWidth, (end - row) * m_indexWidth);
            if (!device.WriteTextureRows(m_index.Get(), static_cast<std::uint32_t>(row), static_cast<std::uint32_t>(end - row),
                                         std::as_bytes(words)))
                return false;
            row = end;
        }
        return true;
    }

    bool AdaptiveProbeTextures::Update(rhi::IRenderDevice &device, const std::vector<bool> &loaded)
    {
        if (!m_volume || !Ready())
            return false;
        std::vector<bool> wanted = loaded;
        wanted.resize(m_groups.size(), false);
        if (wanted == m_loaded)
            return true;
        // Written whole when the rows cannot be written in place or the free pages run out: the loaded groups are
        // packed again into textures with room for them and some to spare.
        const auto recreate = [&] {
            m_loaded = wanted;
            std::uint32_t needed = m_residentPages;
            for (std::size_t g = 0; g < m_groups.size(); ++g)
                needed += m_loaded[g] ? m_groups[g].pages : 0;
            return Create(device, std::min(std::max(needed + m_slackPages, m_capacityPages), m_maxPages));
        };
        std::vector<bool> dirtyRows(m_words.size() / m_indexWidth, false);
        // Unloads first, so their pages serve the loads.
        for (std::size_t g = 0; g < m_groups.size(); ++g)
        {
            if (wanted[g] || !m_loaded[g])
                continue;
            m_loaded[g] = false;
            auto &group = m_groups[g];
            if (!group.resident)
                continue; // it never fitted: its fallback bricks are drawn already
            group.resident = false;
            std::fill_n(m_pageUsed.begin() + group.firstPage, group.pages, false);
            for (const auto probe : m_paging.groups[g].probes)
                m_slots[probe] = NoSlot;
            WriteEntries(g, false, dirtyRows);
        }
        for (std::size_t g = 0; g < m_groups.size(); ++g)
        {
            if (!wanted[g] || m_loaded[g])
                continue;
            auto &group = m_groups[g];
            if (!Allocate(group))
                return recreate();
            m_loaded[g] = true;
            PlaceGroup(g);
            if (group.pages)
            {
                const std::uint32_t firstRow = group.firstPage * Texels;
                std::vector<std::uint16_t> texels(static_cast<std::size_t>(m_dataWidth) * group.pages * Texels * 4, 0);
                FillPages(g, texels, firstRow);
                if (!device.WriteTextureRows(m_data.Get(), firstRow, group.pages * Texels, std::as_bytes(std::span(texels))))
                    return recreate();
            }
            WriteRecords(g, dirtyRows);
            WriteEntries(g, true, dirtyRows);
        }
        return FlushIndexRows(device, dirtyRows) || recreate();
    }
}
