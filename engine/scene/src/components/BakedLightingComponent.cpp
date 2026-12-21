#include "PlutoGE/scene/components/BakedLightingComponent.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/FastTextNumbers.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"

#include <iostream>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>

namespace PlutoGE::scene
{
    namespace
    {
        // Revisions are global so a component replaced by another never repeats the previous one's revision.
        std::atomic<std::uint64_t> nextRevision{1};

        // "Lightmap Rects": "<version> <hasMask> <maskDir xyz> <count> {entity submesh scale.xy offset.xy}..."
        // The version also names the lightmap UV layouts the rects were baked against: bakes from another version
        // load as no bake (realtime lighting until rebaked) rather than sampling the wrong texels.
        // 2: stretched built-in shapes use layouts fitted to their scale (MeshComponent::GetLightmapMesh).
        // Version 3 adds each rect's atlas page; bakes on one page still write version 2, as before pages existed.
        constexpr int kRectTextVersion = 2;
        constexpr int kPagedRectTextVersion = 3;
        constexpr std::size_t kMaxRects = 1u << 20;

        // Without `includeRects` only the header (the shadow mask) is written: a bake whose own atlas is not saved.
        std::string EncodeRects(const LightmapBakeOutput &bake, bool includeRects = true)
        {
            // Sorted, so saves are stable across runs (unordered_map order is not).
            std::vector<std::pair<LightmapKey, render::LightmapRect>> rects;
            if (includeRects)
                rects.assign(bake.rects.begin(), bake.rects.end());
            std::sort(rects.begin(), rects.end(), [](const auto &a, const auto &b) {
                return a.first.entity != b.first.entity ? a.first.entity < b.first.entity : a.first.submesh < b.first.submesh;
            });
            std::string text;
            text.reserve(64 + rects.size() * 48);
            const auto number = [&text](auto value) {
                if (!text.empty()) text.push_back(' ');
                if constexpr (std::is_floating_point_v<decltype(value)>) AppendNumber(text, static_cast<float>(value));
                else AppendNumber(text, static_cast<std::uint64_t>(value));
            };
            const bool paged = std::any_of(rects.begin(), rects.end(), [](const auto &entry) { return entry.second.page > 0; });
            number(paged ? kPagedRectTextVersion : kRectTextVersion);
            number(bake.hasShadowMask ? 1u : 0u);
            number(bake.shadowMaskDirection.x); number(bake.shadowMaskDirection.y); number(bake.shadowMaskDirection.z);
            number(rects.size());
            for (const auto &[key, rect] : rects)
            {
                number(key.entity); number(key.submesh);
                number(rect.scale.x); number(rect.scale.y); number(rect.offset.x); number(rect.offset.y);
                if (paged)
                    number(rect.page);
            }
            return text;
        }

        class RectReader
        {
        public:
            explicit RectReader(std::string_view text) : m_text(text) {}
            explicit operator bool() const { return m_good; }
            // A string written by AppendString: its byte length, a space, then the bytes.
            RectReader &String(std::string &value)
            {
                std::size_t length = 0;
                *this >> length;
                if (!m_good || m_text.data() == nullptr || length > m_text.size())
                {
                    m_good = false;
                    return *this;
                }
                value.assign(m_text.substr(0, length));
                m_text.remove_prefix(length);
                return *this;
            }
            template <typename T>
            RectReader &operator>>(T &value)
            {
                std::string_view token;
                while (m_good)
                {
                    if (!NextToken(m_text, ' ', token)) { m_good = false; break; }
                    if (token.empty()) continue;
                    if (const auto parsed = ParseNumberToken<T>(token)) value = *parsed;
                    else m_good = false;
                    break;
                }
                return *this;
            }
        private:
            std::string_view m_text;
            bool m_good = true;
        };

        bool DecodeRects(std::string_view text, LightmapBakeOutput &bake)
        {
            RectReader in(text);
            int version = 0;
            int hasMask = 0;
            std::size_t count = 0;
            in >> version >> hasMask >> bake.shadowMaskDirection.x >> bake.shadowMaskDirection.y >> bake.shadowMaskDirection.z >> count;
            if (!in || (version != kRectTextVersion && version != kPagedRectTextVersion) || count > kMaxRects)
                return false;
            bake.hasShadowMask = hasMask == 1;
            bake.rects.clear();
            bake.rects.reserve(count);
            for (std::size_t index = 0; index < count; ++index)
            {
                LightmapKey key;
                render::LightmapRect rect;
                in >> key.entity >> key.submesh >> rect.scale.x >> rect.scale.y >> rect.offset.x >> rect.offset.y;
                if (version == kPagedRectTextVersion)
                    in >> rect.page;
                if (!in || rect.page >= render::kMaxLightmapPages)
                    return false;
                if (rect.IsValid())
                    bake.rects[key] = rect;
            }
            return true;
        }

        // "Lightmap Sections": "<version> <pageWidth> <pageHeight> <count>", then per section "<scene> <atlas>
        // <rectCount> {entity submesh scale.xy offset.xy page}...", strings as "<byte length> <bytes>"; version 2 then
        // "<volumeCount> {entity <probe volume text>}..." (EncodeProbeVolume). Rects address the UV layouts of rect text
        // version 2. A section is written when its atlas is saved (an unsaved atlas would not load: its rects are left
        // out without one) or it has volumes. Version 1 remains readable.
        constexpr int kSectionTextVersion = 2;
        constexpr std::size_t kMaxSectionVolumes = 64;

        bool PersistsSection(const LightmapSectionBake &section)
        {
            return !section.atlasReference.empty() || !section.volumes.empty();
        }
        constexpr std::size_t kMaxSections = 4096;

        void AppendString(std::string &text, const std::string &value)
        {
            if (!text.empty()) text.push_back(' ');
            AppendNumber(text, static_cast<std::uint64_t>(value.size()));
            text.push_back(' ');
            text += value;
        }

        std::string EncodeSections(const LightmapBakeOutput &bake)
        {
            std::string text;
            const auto number = [&text](auto value) {
                if (!text.empty()) text.push_back(' ');
                if constexpr (std::is_floating_point_v<decltype(value)>) AppendNumber(text, static_cast<float>(value));
                else AppendNumber(text, static_cast<std::uint64_t>(value));
            };
            const auto saved = std::count_if(bake.sections.begin(), bake.sections.end(), PersistsSection);
            number(kSectionTextVersion);
            number(bake.pageSize.x); number(bake.pageSize.y);
            number(static_cast<std::size_t>(saved));
            for (const auto &section : bake.sections)
            {
                if (!PersistsSection(section))
                    continue;
                AppendString(text, section.scene);
                AppendString(text, section.atlasReference);
                std::vector<std::pair<LightmapKey, render::LightmapRect>> rects;
                if (!section.atlasReference.empty())
                    rects.assign(section.rects.begin(), section.rects.end());
                std::sort(rects.begin(), rects.end(), [](const auto &a, const auto &b) {
                    return a.first.entity != b.first.entity ? a.first.entity < b.first.entity : a.first.submesh < b.first.submesh;
                });
                number(rects.size());
                for (const auto &[key, rect] : rects)
                {
                    number(key.entity); number(key.submesh);
                    number(rect.scale.x); number(rect.scale.y); number(rect.offset.x); number(rect.offset.y);
                    number(rect.page);
                }
                number(section.volumes.size());
                for (const auto &[entity, volume] : section.volumes)
                {
                    number(entity);
                    AppendString(text, volume ? EncodeProbeVolume(*volume) : std::string());
                }
            }
            return text;
        }

        bool DecodeSections(std::string_view text, LightmapBakeOutput &bake)
        {
            RectReader in(text);
            int version = 0;
            std::size_t count = 0;
            in >> version >> bake.pageSize.x >> bake.pageSize.y >> count;
            if (!in || (version != 1 && version != kSectionTextVersion) || count > kMaxSections || bake.pageSize.x > kMaxLightmapAtlasSize ||
                bake.pageSize.y > kMaxLightmapAtlasSize)
                return false;
            bake.sections.clear();
            bake.sections.reserve(count);
            for (std::size_t index = 0; index < count; ++index)
            {
                LightmapSectionBake section;
                std::size_t rectCount = 0;
                in.String(section.scene).String(section.atlasReference) >> rectCount;
                if (!in || rectCount > kMaxRects)
                    return false;
                section.rects.reserve(rectCount);
                for (std::size_t rectIndex = 0; rectIndex < rectCount; ++rectIndex)
                {
                    LightmapKey key;
                    render::LightmapRect rect;
                    in >> key.entity >> key.submesh >> rect.scale.x >> rect.scale.y >> rect.offset.x >> rect.offset.y >> rect.page;
                    if (!in || rect.page >= render::kMaxLightmapPages)
                        return false;
                    if (rect.IsValid())
                        section.rects[key] = rect;
                }
                std::size_t volumeCount = 0;
                if (version >= 2)
                    in >> volumeCount;
                if (!in || volumeCount > kMaxSectionVolumes)
                    return false;
                for (std::size_t volumeIndex = 0; volumeIndex < volumeCount; ++volumeIndex)
                {
                    EntityID entity = 0;
                    std::string volumeText;
                    in >> entity;
                    in.String(volumeText);
                    if (!in)
                        return false;
                    if (auto volume = DecodeProbeVolume(volumeText))
                        section.volumes[entity] = std::make_shared<const BakedProbeVolume>(std::move(*volume));
                }
                bake.sections.push_back(std::move(section));
            }
            return true;
        }

        // Whether two resolved scene paths name the same file: equal once normalised (case-blind on Windows, where
        // the file system is), or the same file on disk.
        bool SameScenePath(const std::filesystem::path &a, const std::filesystem::path &b)
        {
            if (a.empty() || b.empty())
                return false;
            auto normal = [](const std::filesystem::path &path) {
                auto text = path.lexically_normal().generic_string();
#ifdef _WIN32
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
                return text;
            };
            if (normal(a) == normal(b))
                return true;
            std::error_code error;
            return std::filesystem::equivalent(a, b, error) && !error;
        }

        std::atomic<std::uint64_t> nextSlotSerial{1};

        // "Streamed Sections": scene references separated by '|', which no file name holds.
        std::string JoinSections(const std::vector<std::string> &sections)
        {
            std::string text;
            for (const auto &section : sections)
            {
                if (!text.empty()) text.push_back('|');
                text += section;
            }
            return text;
        }
        std::vector<std::string> SplitSections(std::string_view text)
        {
            std::vector<std::string> sections;
            std::string_view token;
            while (NextToken(text, '|', token))
                if (!token.empty())
                    sections.emplace_back(token);
            return sections;
        }
    }

    int LightmapPageMegabytes(const LightmapBakeSettings &settings)
    {
        const int layers = 1 + (settings.skyVisibilitySamples > 0 ? 1 : 0) +
                           (settings.directionality != render::LightmapDirectionality::None ? 1 : 0);
        const double bytes = double(settings.maxAtlasSize) * settings.maxAtlasSize * 8.0 * layers;
        return static_cast<int>(std::ceil(bytes / (1024.0 * 1024.0))); // never "about 0 MB"
    }

    namespace
    {
        struct QualityPreset
        {
            LightmapQuality quality;
            int directShadowSamples, indirectSamples, skyVisibilitySamples, bounces;
        };
        constexpr QualityPreset kQualityPresets[] = {
            {LightmapQuality::Draft, 4, 32, 16, 1},
            {LightmapQuality::Standard, 16, 128, 64, 2},
            {LightmapQuality::High, 32, 512, 128, 3},
        };
    }

    LightmapQuality GetLightmapQuality(const LightmapBakeSettings &settings)
    {
        for (const auto &preset : kQualityPresets)
            if (settings.directShadowSamples == preset.directShadowSamples && settings.indirectSamples == preset.indirectSamples &&
                settings.skyVisibilitySamples == preset.skyVisibilitySamples && settings.bounces == preset.bounces)
                return preset.quality;
        return LightmapQuality::Custom;
    }

    void ApplyLightmapQuality(LightmapBakeSettings &settings, LightmapQuality quality)
    {
        for (const auto &preset : kQualityPresets)
            if (preset.quality == quality)
            {
                settings.directShadowSamples = preset.directShadowSamples;
                settings.indirectSamples = preset.indirectSamples;
                settings.skyVisibilitySamples = preset.skyVisibilitySamples;
                settings.bounces = preset.bounces;
            }
    }

    void SanitizeLightmapBakeSettings(LightmapBakeSettings &settings)
    {
        const auto finite = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
        settings.texelsPerUnit = std::clamp(finite(settings.texelsPerUnit, 4.0f), 0.05f, 256.0f);
        settings.maxAtlasSize = std::clamp(settings.maxAtlasSize, 64, 8192);
        // As many pages as the file holds (kMaxLightmapTexels): 16 of 2048, 64 of 1024 and smaller.
        const auto pageTexels = std::size_t(settings.maxAtlasSize) * std::size_t(settings.maxAtlasSize);
        settings.maxPages = std::clamp(settings.maxPages, 1,
                                       int(std::min<std::size_t>(render::kMaxLightmapPages, kMaxLightmapTexels / pageTexels)));
        settings.padding = std::clamp(settings.padding, 1, 16);
        settings.directShadowSamples = std::clamp(settings.directShadowSamples, 1, 256);
        settings.indirectSamples = std::clamp(settings.indirectSamples, 0, 4096);
        settings.skyVisibilitySamples = std::clamp(settings.skyVisibilitySamples, 0, 1024);
        settings.bounces = std::clamp(settings.bounces, 0, 8);
        settings.bounceStrength = std::clamp(finite(settings.bounceStrength, 1.0f), 0.0f, 4.0f);
        if (settings.directionality != render::LightmapDirectionality::DominantDirection)
            settings.directionality = render::LightmapDirectionality::None;
    }

    void BakedLightingComponent::SetLightingMode(SceneLightingMode mode)
    {
        if (mode == m_mode)
            return;
        m_mode = mode;
        Touch(false);
    }

    void BakedLightingComponent::SetMixedShadows(MixedShadowMode mode)
    {
        if (mode == m_mixedShadows)
            return;
        m_mixedShadows = mode;
        Touch(false);
    }

    void BakedLightingComponent::SetReflectionOcclusion(float strength)
    {
        strength = std::isfinite(strength) ? std::clamp(strength, 0.0f, 1.0f) : 1.0f;
        if (strength == m_reflectionOcclusion)
            return;
        m_reflectionOcclusion = strength;
        Touch(false);
    }

    void BakedLightingComponent::SetRealtimeGi(RealtimeGiMode mode)
    {
        if (mode == m_realtimeGi)
            return;
        m_realtimeGi = mode;
        Touch(false);
    }

    void BakedLightingComponent::SetLightmapFilter(LightmapFilter filter)
    {
        if (filter == m_filter)
            return;
        m_filter = filter;
        Touch(false);
    }

    void BakedLightingComponent::SetAutomaticProbes(bool automatic)
    {
        if (automatic == m_automaticProbes)
            return;
        m_automaticProbes = automatic;
        m_automaticRevision = nextRevision.fetch_add(1);
        Touch(false);
    }

    void BakedLightingComponent::SetAutomaticProbeSpacing(float spacing)
    {
        spacing = std::isfinite(spacing) ? std::clamp(spacing, kMinAutomaticProbeSpacing, kMaxAutomaticProbeSpacing) : 1.0f;
        if (spacing == m_automaticProbeSpacing)
            return;
        m_automaticProbeSpacing = spacing;
        Touch(false);
    }

    void BakedLightingComponent::SetAutomaticProbeVolume(AdaptiveProbeVolume volume)
    {
        m_automaticVolume = volume.IsValid() ? std::make_shared<const AdaptiveProbeVolume>(std::move(volume)) : nullptr;
        m_automaticReference.clear();
        m_automaticRevision = nextRevision.fetch_add(1);
        Touch(false);
    }

    void BakedLightingComponent::ClearAutomaticProbeVolume()
    {
        if (!m_automaticVolume && m_automaticReference.empty())
            return;
        m_automaticVolume.reset();
        m_automaticReference.clear();
        m_automaticRevision = nextRevision.fetch_add(1);
        Touch(false);
    }

    bool BakedLightingComponent::HasUsableAutomaticProbes() const
    {
        return m_automaticProbes && m_mode == SceneLightingMode::Baked && m_automaticVolume && m_automaticVolume->IsValid() &&
               IsEnabled() && (!GetOwner() || GetOwner()->IsActive());
    }

    void BakedLightingComponent::SetBakeSettings(LightmapBakeSettings settings)
    {
        SanitizeLightmapBakeSettings(settings);
        m_settings = settings;
    }

    void BakedLightingComponent::SetStreamedSections(std::vector<std::string> sections)
    {
        std::erase_if(sections, [](const std::string &section) { return section.empty(); });
        m_streamedSections = std::move(sections);
    }

    bool BakedLightingComponent::HasBake() const
    {
        // A section with volumes alone does not make the scene's lighting baked.
        return (m_bake.atlas && m_bake.atlas->IsValid() && !m_bake.rects.empty()) ||
               std::any_of(m_bake.sections.begin(), m_bake.sections.end(), [](const auto &section) { return !section.rects.empty(); });
    }

    bool BakedLightingComponent::IsActive() const
    {
        return m_mode == SceneLightingMode::Baked && HasBake() && IsEnabled() && (!GetOwner() || GetOwner()->IsActive());
    }

    render::LightmapRect BakedLightingComponent::FindRect(EntityID entity, std::uint32_t submesh) const
    {
        if (const auto found = m_bake.rects.find({entity, submesh}); found != m_bake.rects.end())
        {
            if (!m_bake.atlas)
                return {};
            return render::LightmapRectInSlot(found->second, m_bake.atlas->width, m_bake.atlas->height, m_residency.width,
                                              m_residency.height, 0);
        }
        const auto section = m_sectionRects.find({entity, submesh});
        return section != m_sectionRects.end() ? section->second : render::LightmapRect{};
    }

    void BakedLightingComponent::SetBake(LightmapBakeOutput bake)
    {
        m_bake = std::move(bake);
        m_bakeFingerprint = 0;
        // Loaded sections' rects and pages belong to the previous bake; their meshes rebuild with the rest (Touch).
        m_attached.clear();
        m_sectionRects.clear();
        RebuildResidency();
        Touch(true);
    }

    void BakedLightingComponent::SetSectionAtlasReference(std::size_t section, std::string reference)
    {
        if (section >= m_bake.sections.size() || reference == m_bake.sections[section].atlasReference)
            return;
        m_bake.sections[section].atlasReference = std::move(reference);
        m_bakeRevision = nextRevision.fetch_add(1);
    }

    glm::uvec2 BakedLightingComponent::PageSize() const
    {
        if (m_bake.pageSize.x > 0 && m_bake.pageSize.y > 0)
            return m_bake.pageSize;
        return m_bake.atlas ? glm::uvec2(m_bake.atlas->width, m_bake.atlas->height) : glm::uvec2(0);
    }

    void BakedLightingComponent::TouchResidency()
    {
        m_residencyRevision = nextRevision.fetch_add(1);
    }

    // The scene's own pages take the first slots; attached sections keep the slots they were given.
    void BakedLightingComponent::RebuildResidency()
    {
        const auto size = PageSize();
        render::LightmapResidency residency;
        residency.width = size.x;
        residency.height = size.y;
        residency.uploads = m_uploads;
        const auto addLayers = [&](const render::LightmapAtlas &atlas) {
            for (const auto &layer : atlas.layers)
                if (residency.LayerIndex(layer.encoding) < 0)
                    residency.layers.push_back(layer.encoding);
        };
        std::uint32_t ownPages = 0;
        if (m_bake.atlas && m_bake.atlas->IsValid())
        {
            ownPages = m_bake.atlas->pages;
            addLayers(*m_bake.atlas);
        }
        std::uint32_t slotCount = ownPages;
        for (const auto &[id, attached] : m_attached)
        {
            slotCount = std::max(slotCount, attached.firstSlot + attached.pages);
            if (const auto &atlas = attached.atlas)
                addLayers(*atlas);
        }
        std::ranges::sort(residency.layers, [](render::LightmapEncoding a, render::LightmapEncoding b) {
            const auto order = [](render::LightmapEncoding encoding) {
                return std::ranges::find(render::LightmapLayerOrder, encoding) - std::begin(render::LightmapLayerOrder);
            };
            return order(a) < order(b);
        });
        residency.slots.resize(slotCount);
        // Slots that keep what they held keep their serial, so the renderer re-uploads only what changed.
        const auto place = [&](std::uint32_t slot, const std::shared_ptr<const render::LightmapAtlas> &atlas, std::uint32_t page) {
            auto &resident = residency.slots[slot];
            resident.atlas = atlas;
            resident.page = page;
            const bool same = slot < m_residency.slots.size() && m_residency.slots[slot].atlas == atlas &&
                              m_residency.slots[slot].page == page;
            resident.serial = same ? m_residency.slots[slot].serial : nextSlotSerial.fetch_add(1);
        };
        residency.ownSlots = ownPages;
        for (std::uint32_t page = 0; page < ownPages; ++page)
            place(page, m_bake.atlas, page);
        for (const auto &[id, attached] : m_attached)
            if (const auto &atlas = attached.atlas)
                for (std::uint32_t page = 0; page < attached.pages; ++page)
                    place(attached.firstSlot + page, atlas, page);
        m_residency = std::move(residency);
        TouchResidency();
    }

    void BakedLightingComponent::ClearBake()
    {
        SetBake({});
    }

    void BakedLightingComponent::SetAtlasReference(std::string reference)
    {
        if (reference == m_bake.atlasReference)
            return;
        m_bake.atlasReference = std::move(reference);
        // Saved data changes; the render state does not.
        m_bakeRevision = nextRevision.fetch_add(1);
    }

    bool BakedLightingComponent::LoadAtlas(std::string *error)
    {
        if (m_bake.atlas || m_bake.atlasReference.empty())
            return m_bake.atlas != nullptr;
        const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(m_bake.atlasReference);
        if (path.empty())
        {
            if (error) *error = "Cannot resolve " + m_bake.atlasReference;
            return false;
        }
        auto atlas = ReadLightmapFile(path, error);
        if (!atlas)
            return false;
        m_bake.atlas = std::make_shared<const render::LightmapAtlas>(std::move(*atlas));
        RebuildResidency();
        Touch(false);
        return true;
    }

    int BakedLightingComponent::FindSectionBake(const std::filesystem::path &path) const
    {
        if (m_bake.sections.empty() || path.empty())
            return -1;
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        for (std::size_t index = 0; index < m_bake.sections.size(); ++index)
            if (SameScenePath(assets.ResolveAssetPath(m_bake.sections[index].scene), path))
                return static_cast<int>(index);
        return -1;
    }

    bool BakedLightingComponent::ReserveSection(SceneSectionID id, std::size_t sectionBake,
                                                std::shared_ptr<const render::LightmapAtlas> atlas, std::string *error)
    {
        const auto fail = [error](std::string message) {
            if (error) *error = std::move(message);
            return false;
        };
        if (sectionBake >= m_bake.sections.size() || !atlas || !atlas->IsValid())
            return fail("No lightmap atlas for the section");
        if (const auto found = m_attached.find(id);
            found != m_attached.end() && found->second.bake == sectionBake && found->second.atlas == atlas)
            return true;
        const auto size = PageSize();
        if (atlas->width > size.x || atlas->height > size.y)
            return fail("The section's lightmap pages (" + std::to_string(atlas->width) + "x" + std::to_string(atlas->height) +
                        ") are larger than the bake's (" + std::to_string(size.x) + "x" + std::to_string(size.y) +
                        "): bake lighting again");
        DetachSection(id);

        // The first run of free slots long enough, after the scene's own pages; otherwise past the last slot in use.
        const std::uint32_t ownPages = m_bake.atlas ? m_bake.atlas->pages : 0u;
        std::vector<bool> used(m_residency.slots.size(), false);
        for (std::uint32_t slot = 0; slot < std::min<std::size_t>(ownPages, used.size()); ++slot)
            used[slot] = true;
        for (const auto &[other, attached] : m_attached)
            for (std::uint32_t page = 0; page < attached.pages; ++page)
                if (attached.firstSlot + page < used.size())
                    used[attached.firstSlot + page] = true;
        std::uint32_t first = ownPages;
        for (std::uint32_t run = 0; first + run < used.size() && run < atlas->pages;)
        {
            if (used[first + run]) { first += run + 1; run = 0; }
            else ++run;
        }
        if (first + atlas->pages > render::LightmapUploadLedger::kSlots)
            return fail("Too many lightmap pages are loaded");

        AttachedSection attached;
        attached.bake = sectionBake;
        attached.atlas = std::move(atlas);
        attached.firstSlot = first;
        attached.pages = attached.atlas->pages;
        m_attached.emplace(id, std::move(attached));
        RebuildResidency();
        return true;
    }

    bool BakedLightingComponent::IsSectionUploaded(SceneSectionID id) const
    {
        const auto found = m_attached.find(id);
        if (found == m_attached.end() || !IsActive() || !m_uploads->hasRenderer.load(std::memory_order_acquire))
            return true;
        const auto &section = found->second;
        for (std::uint32_t page = 0; page < section.pages; ++page)
        {
            const std::uint32_t slot = section.firstSlot + page;
            if (slot >= m_residency.slots.size() || !m_uploads->IsUploaded(slot, m_residency.slots[slot].serial))
                return false;
        }
        return true;
    }

    bool BakedLightingComponent::AttachSection(SceneSectionID id, std::size_t sectionBake,
                                               std::shared_ptr<const render::LightmapAtlas> atlas,
                                               const std::unordered_map<EntityID, EntityID> &remap, std::string *error)
    {
        if (!ReserveSection(id, sectionBake, std::move(atlas), error))
            return false;
        auto &attached = m_attached.at(id);
        for (const auto &[key, rect] : attached.rects)
            m_sectionRects.erase(key);
        attached.rects.clear();
        attached.published = false;
        const auto size = PageSize();
        for (const auto &[key, rect] : m_bake.sections[sectionBake].rects)
        {
            const auto loaded = remap.find(key.entity);
            if (loaded == remap.end() || rect.page >= attached.pages)
                continue;
            attached.rects.emplace_back(LightmapKey{loaded->second, key.submesh},
                                        render::LightmapRectInSlot(rect, attached.atlas->width, attached.atlas->height, size.x,
                                                                   size.y, attached.firstSlot));
        }
        // Until its slots are uploaded the section's static meshes draw without lightmaps, as moving objects do;
        // SceneStreaming waits for the upload before loading the entities, so that is rare.
        if (IsSectionUploaded(id))
            PublishSection(attached);
        return true;
    }

    void BakedLightingComponent::PublishSection(AttachedSection &section)
    {
        section.published = true;
        for (const auto &[key, rect] : section.rects)
            m_sectionRects[key] = rect;
        // The section's meshes may have built their render commands before their rects existed.
        auto *scene = GetOwner() ? GetOwner()->GetScene() : nullptr;
        if (!scene)
            return;
        EntityID last = 0;
        for (const auto &[key, rect] : section.rects)
        {
            if (key.entity == last)
                continue;
            last = key.entity;
            if (auto *entity = scene->FindEntityByID(key.entity))
                for (auto *mesh : entity->GetComponents<MeshComponent>())
                    if (mesh->IsStatic())
                        mesh->NotifyBakedLightingChanged();
        }
    }

    void BakedLightingComponent::PublishUploadedSections()
    {
        for (auto &[id, section] : m_attached)
            if (!section.published && !section.rects.empty() && IsSectionUploaded(id))
                PublishSection(section);
    }

    std::size_t BakedLightingComponent::ApplySectionVolumes(std::size_t sectionBake,
                                                            const std::unordered_map<EntityID, EntityID> &remap) const
    {
        auto *scene = GetOwner() ? GetOwner()->GetScene() : nullptr;
        if (!scene || sectionBake >= m_bake.sections.size())
            return 0;
        std::size_t applied = 0;
        for (const auto &[file, volume] : m_bake.sections[sectionBake].volumes)
        {
            const auto loaded = remap.find(file);
            auto *entity = loaded != remap.end() ? scene->FindEntityByID(loaded->second) : nullptr;
            auto *component = entity ? entity->GetComponent<AmbientLightVolumeComponent>() : nullptr;
            if (!component || !volume)
                continue;
            component->SetBakedVolume(*volume);
            ++applied;
        }
        return applied;
    }

    void BakedLightingComponent::SetSectionVolumes(const std::string &sceneReference,
                                                   std::map<EntityID, std::shared_ptr<const BakedProbeVolume>> volumes)
    {
        auto found = std::find_if(m_bake.sections.begin(), m_bake.sections.end(),
                                  [&](const auto &section) { return section.scene == sceneReference; });
        if (found == m_bake.sections.end())
        {
            if (volumes.empty())
                return;
            LightmapSectionBake section;
            section.scene = sceneReference;
            found = m_bake.sections.insert(m_bake.sections.end(), std::move(section));
        }
        found->volumes = std::move(volumes);
        // Saved data changes; loaded volumes keep what they were given until their section streams in again.
        m_bakeRevision = nextRevision.fetch_add(1);
    }

    void BakedLightingComponent::NoteSectionLoaded(SceneSectionID id, std::filesystem::path path)
    {
        m_loadedSections[id] = std::move(path);
        ++m_loadedSectionsRevision;
    }

    bool BakedLightingComponent::IsStreamedSectionLoaded(const std::string &reference) const
    {
        if (m_loadedSections.empty() || reference.empty())
            return false;
        const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(reference);
        return std::ranges::any_of(m_loadedSections, [&](const auto &entry) { return SameScenePath(entry.second, path); });
    }

    void BakedLightingComponent::DetachSection(SceneSectionID id)
    {
        if (m_loadedSections.erase(id))
            ++m_loadedSectionsRevision;
        const auto found = m_attached.find(id);
        if (found == m_attached.end())
            return;
        for (const auto &[key, rect] : found->second.rects)
            m_sectionRects.erase(key);
        m_attached.erase(found);
        RebuildResidency();
    }

    void BakedLightingComponent::Touch(bool bakeChanged)
    {
        m_revision = nextRevision.fetch_add(1);
        if (bakeChanged)
        {
            m_bakeRevision = m_revision;
            MarkMeshesDirty();
        }
    }

    void BakedLightingComponent::MarkMeshesDirty() const
    {
        const auto *owner = GetOwner();
        auto *scene = owner ? owner->GetScene() : nullptr;
        if (!scene)
            return; // Nothing has built render commands yet.
        const auto visit = [](auto &&self, Entity *entity) -> void {
            if (!entity) return;
            for (auto *mesh : entity->GetComponents<MeshComponent>())
                if (mesh->IsStatic())
                    mesh->NotifyBakedLightingChanged();
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : scene->GetRootEntities())
            visit(visit, root);
    }

    std::vector<Property> BakedLightingComponent::SerializeEditableProperties() const
    {
        return {
            {"Lighting Mode", PropertyType::Enum, std::to_string(static_cast<int>(m_mode)), {"Realtime", "Baked"}},
            {"Mixed Shadows", PropertyType::Enum, std::to_string(static_cast<int>(m_mixedShadows)),
             {"All Realtime", "Moving Objects Only (Shadowmask)"}},
            {"Reflection Occlusion", PropertyType::Float, std::to_string(m_reflectionOcclusion)},
            {"Realtime GI", PropertyType::Enum, std::to_string(static_cast<int>(m_realtimeGi)),
             {"Alongside Bake", "Off While Baked"}},
            {"Lightmap Filter", PropertyType::Enum, std::to_string(static_cast<int>(m_filter)), {"Bilinear", "Bicubic"}},
            {"Texels Per Unit", PropertyType::Float, std::to_string(m_settings.texelsPerUnit)},
            {"Max Atlas Size", PropertyType::Int, std::to_string(m_settings.maxAtlasSize)},
            {"Max Atlas Pages", PropertyType::Int, std::to_string(m_settings.maxPages)},
            {"Chart Padding", PropertyType::Int, std::to_string(m_settings.padding)},
            {"Direct Shadow Samples", PropertyType::Int, std::to_string(m_settings.directShadowSamples)},
            {"Indirect Samples", PropertyType::Int, std::to_string(m_settings.indirectSamples)},
            {"Sky Visibility Samples", PropertyType::Int, std::to_string(m_settings.skyVisibilitySamples)},
            {"Bounces", PropertyType::Int, std::to_string(m_settings.bounces)},
            {"Bounce Strength", PropertyType::Float, std::to_string(m_settings.bounceStrength)},
            {"Denoise", PropertyType::Bool, m_settings.denoise ? "true" : "false"},
            {"Directional Lightmaps", PropertyType::Enum, std::to_string(static_cast<int>(m_settings.directionality)),
             {"None", "Dominant Direction"}},
            {"Streamed Sections", PropertyType::String, JoinSections(m_streamedSections)},
            {"Auto Bake", PropertyType::Bool, m_autoBake ? "true" : "false"},
            {"Automatic Probes", PropertyType::Bool, m_automaticProbes ? "true" : "false"},
            {"Automatic Probe Spacing", PropertyType::Float, std::to_string(m_automaticProbeSpacing)},
        };
    }

    std::vector<Property> BakedLightingComponent::Serialize() const
    {
        return MaterializeSharedProperties(SerializeShared());
    }

    std::vector<Property> BakedLightingComponent::SerializeShared() const
    {
        auto properties = SerializeEditableProperties();
        if (!m_automaticReference.empty())
            properties.push_back({"Automatic Probes Data", PropertyType::String, m_automaticReference});
        // Only saved atlases are written: a bake whose files were never written would load without its texels.
        const bool ownSaved = !m_bake.atlasReference.empty() && !m_bake.rects.empty();
        const bool sectionsSaved = std::any_of(m_bake.sections.begin(), m_bake.sections.end(), PersistsSection);
        if (!ownSaved && !sectionsSaved)
            return properties;
        if (ownSaved)
            properties.push_back({"Lightmap Atlas", PropertyType::String, m_bake.atlasReference});
        if (m_bakeFingerprint != 0)
            properties.push_back({"Bake Fingerprint", PropertyType::String, std::to_string(m_bakeFingerprint)});
        Property rects{"Lightmap Rects", PropertyType::String};
        rects.sharedValue = m_rectText.Get(m_bakeRevision, [this, ownSaved] { return EncodeRects(m_bake, ownSaved); });
        properties.push_back(std::move(rects));
        if (sectionsSaved)
        {
            Property sections{"Lightmap Sections", PropertyType::String};
            sections.sharedValue = m_sectionText.Get(m_bakeRevision, [this] { return EncodeSections(m_bake); });
            properties.push_back(std::move(sections));
        }
        return properties;
    }

    void BakedLightingComponent::Deserialize(const std::vector<Property> &properties)
    {
        auto settings = m_settings;
        std::string atlasReference;
        std::optional<LightmapBakeOutput> bake;
        std::optional<LightmapBakeOutput> sections;
        bool sawLightingMode = false, sawMixedShadows = false, sawDirectionality = false, sawRealtimeGi = false,
             sawMaxPages = false;
        std::uint64_t fingerprint = 0;
        std::optional<std::string> automaticReference;
        for (const auto &property : properties)
        {
            try
            {
                if (property.name == "Lighting Mode")
                {
                    sawLightingMode = true;
                    SetLightingMode(std::stoi(property.value) == 0 ? SceneLightingMode::Realtime : SceneLightingMode::Baked);
                }
                else if (property.name == "Mixed Shadows")
                {
                    sawMixedShadows = true;
                    SetMixedShadows(std::stoi(property.value) == 0 ? MixedShadowMode::Realtime : MixedShadowMode::Shadowmask);
                }
                else if (property.name == "Realtime GI")
                {
                    sawRealtimeGi = true;
                    SetRealtimeGi(std::stoi(property.value) == 0 ? RealtimeGiMode::AlongsideBake : RealtimeGiMode::OffWhileBaked);
                }
                else if (property.name == "Automatic Probes")
                    SetAutomaticProbes(property.value == "true" || property.value == "1");
                else if (property.name == "Automatic Probe Spacing") SetAutomaticProbeSpacing(std::stof(property.value));
                else if (property.name == "Automatic Probes Data") automaticReference = property.Text();
                else if (property.name == "Lightmap Filter")
                    SetLightmapFilter(std::stoi(property.value) == 0 ? LightmapFilter::Bilinear : LightmapFilter::Bicubic);
                else if (property.name == "Texels Per Unit") settings.texelsPerUnit = std::stof(property.value);
                else if (property.name == "Bake Fingerprint") fingerprint = std::stoull(property.value);
                else if (property.name == "Max Atlas Size") settings.maxAtlasSize = std::stoi(property.value);
                else if (property.name == "Max Atlas Pages")
                {
                    sawMaxPages = true;
                    settings.maxPages = std::stoi(property.value);
                }
                else if (property.name == "Chart Padding") settings.padding = std::stoi(property.value);
                else if (property.name == "Direct Shadow Samples") settings.directShadowSamples = std::stoi(property.value);
                else if (property.name == "Indirect Samples") settings.indirectSamples = std::stoi(property.value);
                else if (property.name == "Sky Visibility Samples") settings.skyVisibilitySamples = std::stoi(property.value);
                else if (property.name == "Reflection Occlusion") SetReflectionOcclusion(std::stof(property.value));
                else if (property.name == "Bounces") settings.bounces = std::stoi(property.value);
                else if (property.name == "Bounce Strength") settings.bounceStrength = std::stof(property.value);
                else if (property.name == "Denoise") settings.denoise = property.value == "true" || property.value == "1";
                else if (property.name == "Directional Lightmaps")
                {
                    sawDirectionality = true;
                    settings.directionality = static_cast<render::LightmapDirectionality>(std::clamp(std::stoi(property.value), 0, 1));
                }
                else if (property.name == "Lightmap Atlas") atlasReference = property.value;
                else if (property.name == "Lightmap Rects")
                {
                    LightmapBakeOutput decoded;
                    if (DecodeRects(property.Text(), decoded))
                        bake = std::move(decoded);
                }
                else if (property.name == "Lightmap Sections")
                {
                    LightmapBakeOutput decoded;
                    if (DecodeSections(property.Text(), decoded))
                        sections = std::move(decoded);
                }
                else if (property.name == "Streamed Sections")
                    SetStreamedSections(SplitSections(property.value));
                else if (property.name == "Auto Bake")
                    m_autoBake = property.value == "true" || property.value == "1";
            }
            catch (const std::exception &)
            {
                // Keep the previous value on malformed text.
            }
        }
        // A complete property set without the setting was saved before it existed, when every caster was realtime.
        if (sawLightingMode && !sawMixedShadows)
            SetMixedShadows(MixedShadowMode::Realtime);
        // And for realtime GI, which ran alongside every bake before the setting existed.
        if (sawLightingMode && !sawRealtimeGi)
            SetRealtimeGi(RealtimeGiMode::AlongsideBake);
        // Likewise for directional lightmaps: a rebake keeps the lighting the scene was saved with.
        if (sawLightingMode && !sawDirectionality)
            settings.directionality = render::LightmapDirectionality::None;
        // And for pages: a rebake keeps the single page the scene was baked into, until Max Atlas Pages is raised.
        if (sawLightingMode && !sawMaxPages)
            settings.maxPages = 1;
        SetBakeSettings(settings);
        // The same file keeps the probes in memory (inspector edits and undo re-deserialize); text without the
        // property (a snapshot of an unsaved bake) keeps them too.
        if (automaticReference && *automaticReference != m_automaticReference)
        {
            m_automaticReference = *automaticReference;
            m_automaticVolume.reset();
            m_automaticRevision = nextRevision.fetch_add(1);
            if (!m_automaticReference.empty())
            {
                std::string error;
                const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(m_automaticReference);
                auto volume = path.empty() ? std::nullopt : ReadAdaptiveProbeFile(path, &error);
                if (volume)
                    m_automaticVolume = std::make_shared<const AdaptiveProbeVolume>(std::move(*volume));
                else
                    std::cerr << "Automatic probes not loaded: " << (path.empty() ? "cannot resolve " + m_automaticReference : error)
                              << std::endl;
            }
        }
        if (bake && sections)
        {
            bake->sections = std::move(sections->sections);
            bake->pageSize = sections->pageSize;
        }
        if (bake && (!atlasReference.empty() || !bake->sections.empty()))
        {
            bake->atlasReference = atlasReference;
            if (atlasReference.empty())
                bake->rects.clear();
            // The same atlas file keeps the pixels already in memory (inspector edits re-deserialize).
            if (!atlasReference.empty() && atlasReference == m_bake.atlasReference)
                bake->atlas = m_bake.atlas;
            for (auto &section : bake->sections)
                for (const auto &previous : m_bake.sections)
                    if (previous.atlasReference == section.atlasReference && previous.scene == section.scene)
                        section.atlas = previous.atlas;
            SetBake(std::move(*bake));
            SetBakeFingerprint(fingerprint);
            // Lighting without its atlas renders unlit by bakes: say so rather than fail the scene.
            std::string atlasError;
            if (!atlasReference.empty() && !LoadAtlas(&atlasError))
                std::cerr << "Baked lighting atlas not loaded: " << atlasError << std::endl;
        }
    }

    MixedShadowsStatus DescribeMixedShadows(const Scene &scene)
    {
        const auto *baked = scene.GetBakedLighting();
        if (!baked)
            return {false, false, "Mixed lights' static shadows are realtime until lighting is baked."};
        if (baked->GetMixedShadows() == MixedShadowMode::Realtime)
            return {false, false, "Every object casts realtime shadows from Mixed lights. Moving Objects Only is faster: "
                                  "static shadows come from the bake."};
        if (baked->GetLightingMode() != SceneLightingMode::Baked)
            return {false, false, "No effect while Lighting Mode is Realtime."};
        if (!baked->HasBake())
            return {false, true, "Bake lighting to bake static shadows."};

        // The renderer's sun: the first directional light.
        const Light *sun = nullptr;
        for (const auto *light : scene.GetLights())
            if (light && light->type == LightType::Directional)
            {
                sun = light;
                break;
            }
        if (!sun)
            return {false, false, "No directional light: only a Mixed sun's static shadows are baked."};
        if (sun->bakeMode == render::LightBakeMode::Baked)
            return {false, false, "The sun is Baked: all of its light and shadows come from the bake already."};
        if (sun->bakeMode != render::LightBakeMode::Mixed || !sun->castsShadows)
            return {false, true, "Set the sun's Mode to Mixed, with Casts Shadows on, and bake lighting to bake its "
                                 "static shadows."};
        const auto &bake = baked->GetBake();
        if (!bake.hasShadowMask)
            return {false, true, "The bake has no sun shadows (the sun was not Mixed when baked): bake lighting again."};
        if (!render::SameBakedSunDirection(sun->direction, bake.shadowMaskDirection))
            return {false, true, "The sun has turned since the bake, so every object casts realtime shadows until you "
                                 "bake lighting again."};

        bool probesHaveSun = false;
        for (const auto *volume : scene.GetBakedProbeVolumes())
            probesHaveSun |= volume && volume->HasSunVisibility() &&
                             render::SameBakedSunDirection(sun->direction, volume->sunVisibilityDirection);
        // The adaptive probes drawn, placed or automatic, record it too (AdaptiveProbeSampling.slang).
        if (const auto adaptive = scene.GetActiveAdaptiveProbes().volume)
            probesHaveSun |= adaptive->hasSunVisibility &&
                             render::SameBakedSunDirection(sun->direction, adaptive->sunVisibilityDirection);
        if (!probesHaveSun)
            return {true, true, "Static shadows are baked; only moving objects cast realtime shadows. Moving objects and "
                                "surfaces without lightmaps are not shadowed by static geometry yet: bake lighting again "
                                "so the probes record the sun."};
        return {true, false, "Static shadows are baked; only moving objects cast realtime shadows. Moving objects take "
                             "static shadows from the probes."};
    }
}
