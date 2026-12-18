#include "PlutoGE/assets/SceneFormat.h"
#include "PlutoGE/scene/SceneStreaming.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/LightmapFile.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"
#include <iostream>
#include "PlutoGE/platform/ContentPack.h"
#include <atomic>
#include <fstream>
#include <map>
#include <thread>
#include <limits>
#include <stdexcept>

namespace PlutoGE::scene
{
    struct SceneStreaming::Impl
    {
        struct Request
        {
            SceneSectionState state = SceneSectionState::Reading;
            bool activate = true;
            bool forget = false;
            std::atomic<bool> done{false};
            std::atomic<std::uint64_t> bytes{0}, size{0};
            std::string data, error;
            // The section's lightmaps, when the scene's bake covers it (BakedLightingComponent's Streamed Sections):
            // read by the worker with the scene unless already in memory.
            std::filesystem::path path;
            std::string lightmapReference;
            std::filesystem::path lightmapPath;
            std::shared_ptr<const render::LightmapAtlas> lightmap;
            std::string lightmapError;
            bool lightmapReserved = false; // its pages hold slots (BakedLightingComponent::ReserveSection)
            std::uint32_t lightmapWaitPumps = 0;
            std::jthread worker; // Destroy/join before the data it references.
        };
        Scene &scene;
        inline static std::atomic<std::uint64_t> nextGeneration{1};
        std::uint64_t generation = nextGeneration.fetch_add(1);
        SceneSectionID next = 1;
        std::map<SceneSectionID, std::unique_ptr<Request>> requests;
        explicit Impl(Scene &value) : scene(value) {}
    };
    SceneStreaming::SceneStreaming(Scene &scene) : m_impl(std::make_unique<Impl>(scene)) {}
    SceneStreaming::~SceneStreaming() = default;
    std::uint64_t SceneStreaming::Generation() const { return m_impl->generation; }
    SceneSectionID SceneStreaming::Load(const std::filesystem::path &path, bool activateWhenReady)
    {
        if (m_impl->requests.size() >= 64 || m_impl->next == std::numeric_limits<SceneSectionID>::max()) return 0;
        std::size_t pending = 0;
        for (const auto &[id, request] : m_impl->requests)
            if (request->state == SceneSectionState::Reading || request->state == SceneSectionState::Ready || !request->done.load(std::memory_order_acquire)) ++pending;
        if (pending >= 4) return 0;
        auto request = std::make_unique<Impl::Request>();
        request->activate = activateWhenReady;
        auto *raw = request.get();
        raw->path = path;
        if (const auto *baked = m_impl->scene.GetBakedLighting())
            if (const int index = baked->FindSectionBake(path); index >= 0)
            {
                const auto &section = baked->GetBake().sections[std::size_t(index)];
                raw->lightmapReference = section.atlasReference;
                raw->lightmap = section.rects.empty() ? nullptr : section.atlas;
                if (!raw->lightmap && !section.rects.empty() && !section.atlasReference.empty())
                    raw->lightmapPath = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(section.atlasReference);
            }
        raw->worker = std::jthread([raw, path](std::stop_token stop)
        {
            try
            {
                std::error_code fileError;
                if (!content::IsRegularFile(path, fileError) || fileError) throw std::runtime_error("Scene section is not a regular file");
                const auto size = content::FileSize(path, fileError);
                if (fileError || size == 0 || size > 64 * 1024 * 1024) throw std::runtime_error("Scene section size must be between 1 byte and 64 MiB");
                if (stop.stop_requested()) { raw->done.store(true, std::memory_order_release); return; }
                content::InputFile input(path, std::ios::binary);
                if (!input.is_open()) throw std::runtime_error("Cannot open scene section");
                raw->size = static_cast<std::uint64_t>(size);
                raw->data.resize(static_cast<std::size_t>(size));
                input.seekg(0);
                std::size_t offset = 0;
                while (offset < raw->data.size() && !stop.stop_requested())
                {
                    const auto count = std::min<std::size_t>(65536, raw->data.size() - offset);
                    if (!input.read(raw->data.data() + offset, count)) throw std::runtime_error("Scene section read was interrupted or truncated");
                    offset += count;
                    raw->bytes = offset;
                }
                if (stop.stop_requested()) std::string{}.swap(raw->data);
                if (!stop.stop_requested() && !raw->lightmapPath.empty())
                {
                    if (auto atlas = ReadLightmapFile(raw->lightmapPath, &raw->lightmapError))
                        raw->lightmap = std::make_shared<const render::LightmapAtlas>(std::move(*atlas));
                }
            }
            catch (const std::exception &error) { raw->error = error.what(); std::string{}.swap(raw->data); }
            raw->done.store(true, std::memory_order_release);
        });
        const auto id = m_impl->next++;
        m_impl->requests.emplace(id, std::move(request));
        return id;
    }
    SceneSectionStatus SceneStreaming::Status(SceneSectionID id) const
    {
        const auto it = m_impl->requests.find(id);
        if (it == m_impl->requests.end() || it->second->forget) return {SceneSectionState::Failed, 0, "Unknown scene section"};
        const auto &r = *it->second;
        const auto size = r.size.load();
        const float progress = r.state == SceneSectionState::Active ? 1.0f : size ? 0.9f * float(r.bytes.load()) / float(size) : 0;
        // Worker error/data may only be read after its release publication.
        return {r.state, progress, r.done.load(std::memory_order_acquire) ? r.error : std::string{}};
    }
    bool SceneStreaming::Activate(SceneSectionID id)
    {
        auto it = m_impl->requests.find(id);
        if (it == m_impl->requests.end()) return false;
        auto &r = *it->second;
        if (r.state != SceneSectionState::Reading && r.state != SceneSectionState::Ready) return false;
        r.activate = true;
        return true;
    }
    bool SceneStreaming::Cancel(SceneSectionID id)
    {
        auto it = m_impl->requests.find(id);
        if (it == m_impl->requests.end()) return false;
        auto &r = *it->second;
        if (r.state != SceneSectionState::Reading && r.state != SceneSectionState::Ready) return false;
        r.worker.request_stop();
        r.state = SceneSectionState::Cancelled;
        return true;
    }
    bool SceneStreaming::Unload(SceneSectionID id)
    {
        auto it = m_impl->requests.find(id);
        if (it == m_impl->requests.end() || it->second->state != SceneSectionState::Active) return false;
        if (auto *baked = m_impl->scene.GetBakedLighting())
            baked->DetachSection(id);
        m_impl->scene.UnloadSectionEntities(id);
        it->second->state = SceneSectionState::Unloaded;
        return true;
    }
    bool SceneStreaming::Forget(SceneSectionID id)
    {
        auto it = m_impl->requests.find(id);
        if (it == m_impl->requests.end()) return false;
        const auto state = it->second->state;
        if (state == SceneSectionState::Reading || state == SceneSectionState::Ready || state == SceneSectionState::Active) return false;
        if (!it->second->done.load(std::memory_order_acquire))
        {
            it->second->forget = true; // Reclaim on Pump after the worker releases its storage.
            return true;
        }
        m_impl->requests.erase(it);
        return true;
    }
    namespace
    {
        // How long a ready section waits for its lightmap pages to reach the GPU before it loads anyway (its static
        // meshes then draw without lightmaps until they do): a renderer that stopped drawing the scene must not hold
        // streaming up. The renderer writes about 16 MB of pages a frame, so a 2048 page of three layers takes 6.
        constexpr std::uint32_t kLightmapWaitPumps = 120;

        bool HasLightmappedMeshes(const Scene &section)
        {
            bool found = false;
            const auto visit = [&](auto &&self, const Entity *entity) -> void {
                if (!entity || found) return;
                for (const auto *mesh : entity->GetComponents<MeshComponent>())
                    found |= mesh->IsStatic() && mesh->GetLightmapScale() > 0.0f && mesh->GetMesh() != nullptr;
                for (const auto *child : entity->GetChildren())
                    self(self, child);
            };
            for (const auto *root : section.GetRootEntities())
                visit(visit, root);
            return found;
        }
    }

    void SceneStreaming::Pump()
    {
        auto *baked = m_impl->scene.GetBakedLighting();
        bool activated = false;
        for (auto &[id, ptr] : m_impl->requests)
        {
            auto &r = *ptr;
            if (!r.done.load(std::memory_order_acquire)) continue;
            if (r.state == SceneSectionState::Cancelled)
            {
                std::string{}.swap(r.data);
                if (std::exchange(r.lightmapReserved, false) && baked)
                    baked->DetachSection(id);
                continue;
            }
            if (r.state == SceneSectionState::Reading) r.state = r.error.empty() ? SceneSectionState::Ready : SceneSectionState::Failed;
            if (r.state != SceneSectionState::Ready || !r.activate) continue;
            // The section's lightmap pages go to the GPU before its entities load, so its static meshes never draw
            // a frame without them (or with half-written pages). Reserving takes no activation turn.
            if (!r.lightmapReserved && r.lightmap && baked && baked->IsActive())
                if (const int index = baked->FindSectionBake(r.path);
                    index >= 0 && baked->GetBake().sections[std::size_t(index)].atlasReference == r.lightmapReference)
                    r.lightmapReserved = baked->ReserveSection(id, std::size_t(index), r.lightmap);
            if (r.lightmapReserved && baked && !baked->IsSectionUploaded(id) && ++r.lightmapWaitPumps < kLightmapWaitPumps)
                continue;
            if (activated) continue;
            activated = true;
            try
            {
                if (!assets::SceneFormatVersion(r.data))
                    throw std::runtime_error("Unsupported or missing scene section header");
                bool unsupported = false;
                auto section = SceneSerializer::LoadFromString(r.data, &r.error, [&](std::string_view message)
                {
                    unsupported |= message.find("skipped unknown") != std::string_view::npos;
                });
                if (unsupported) throw std::runtime_error("Scene section contains an unsupported component");
                if (!section || !r.error.empty()) throw std::runtime_error(r.error.empty() ? "Invalid scene section" : r.error);
                const bool lightmapped = baked && baked->IsActive() && HasLightmappedMeshes(*section);
                const auto remap = m_impl->scene.AdoptSectionEntities(*section, id);
                r.state = SceneSectionState::Active;
                // The section's lightmaps; a section without them is lit by the ambient volumes like moving objects.
                const int sectionBake = baked ? baked->FindSectionBake(r.path) : -1;
                if (lightmapped && (sectionBake < 0 || baked->GetBake().sections[std::size_t(sectionBake)].rects.empty()))
                    std::cerr << "Section lightmaps not loaded for " << r.path.generic_string()
                              << ": the scene's bake does not cover it (add it to Baked Lighting's Streamed Sections and"
                                 " bake lighting again); its static meshes are lit like moving objects"
                              << std::endl;
                if (baked)
                    baked->NoteSectionLoaded(id, r.path);
                if (baked)
                    if (const int index = baked->FindSectionBake(r.path); index >= 0)
                    {
                        // Its Ambient Light Volumes take the probes baked with the scene around them.
                        baked->ApplySectionVolumes(std::size_t(index), remap);
                    }
                if (baked)
                    if (const int index = baked->FindSectionBake(r.path);
                        index >= 0 && !baked->GetBake().sections[std::size_t(index)].rects.empty())
                    {
                        std::string lightmapError = r.lightmapError;
                        if (baked->GetBake().sections[std::size_t(index)].atlasReference != r.lightmapReference)
                            lightmapError = "the bake changed while the section streamed in";
                        else if (!r.lightmap && lightmapError.empty())
                            lightmapError = "its lightmap atlas was never saved";
                        if (!lightmapError.empty() || !r.lightmap ||
                            !baked->AttachSection(id, std::size_t(index), r.lightmap, remap, &lightmapError))
                        {
                            baked->DetachSection(id);
                            std::cerr << "Section lightmaps not loaded for " << r.path.generic_string() << ": " << lightmapError
                                      << std::endl;
                        }
                    }
                r.lightmapReserved = false;
                r.lightmap.reset();
            }
            catch (const std::exception &error)
            {
                r.error = error.what();
                r.state = SceneSectionState::Failed;
                if (std::exchange(r.lightmapReserved, false) && baked)
                    baked->DetachSection(id);
            }
            std::string{}.swap(r.data);
        }
        if (baked)
            baked->PublishUploadedSections();
        std::erase_if(m_impl->requests, [](const auto &entry)
        {
            return entry.second->forget && entry.second->done.load(std::memory_order_acquire);
        });
    }
    void SceneStreaming::Reset()
    {
        for (auto &[id, request] : m_impl->requests)
        {
            request->worker.request_stop();
            if (auto *baked = m_impl->scene.GetBakedLighting())
                baked->DetachSection(id); // an active section's pages, or a waiting one's reserved slots
            if (request->state == SceneSectionState::Active)
                m_impl->scene.UnloadSectionEntities(id);
        }
        m_impl->requests.clear();
        m_impl->generation = Impl::nextGeneration.fetch_add(1);
    }
}
