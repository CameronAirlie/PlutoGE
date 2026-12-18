#include "PlutoGE/render/AmbientProbeDebug.h"

#include "PlutoGE/render/AmbientProbeConfig.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/BakedProbeVolume.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"

#include <algorithm>
#include <glm/gtc/matrix_transform.hpp>

namespace PlutoGE::render
{
    AmbientProbeDebug::AmbientProbeDebug() = default;
    AmbientProbeDebug::~AmbientProbeDebug() = default;

    void AmbientProbeDebug::Reset()
    {
        m_sphere.reset();
        m_material.reset();
        m_adaptiveSource.reset();
        m_adaptiveProbes = {};
        m_candidates = {};
    }

    void AmbientProbeDebug::Append(const scene::Scene &scene, const glm::mat4 &view, const AmbientProbeDebugOptions &options,
                                   std::vector<RenderCommand> &commands)
    {
        if (!options.diffuse && !options.reflections && !options.rejected) return;
        if (!m_sphere) m_sphere.reset(Mesh::Sphere(12, 20));
        if (!m_material)
        {
            MaterialConfig config;
            config.castsShadow = false;
            m_material = std::make_unique<Material>(config);
        }
        m_material->SetRoughness(options.reflectionRoughness);
        const auto append = [&](glm::vec3 position, float radius, int mode, int index) {
            RenderCommand command;
            command.mesh = m_sphere.get();
            command.material = m_material.get();
            // The mesh is a sphere of diameter 1.
            command.model = command.previousModel = glm::translate(glm::mat4(1), position) * glm::scale(glm::mat4(1), glm::vec3(radius * 2));
            command.worldBounds = command.previousWorldBounds = MeshBounds{position, radius};
            command.castsShadow = false;
            command.probeDebug = glm::vec2(mode, index);
            commands.push_back(command);
        };
        const glm::mat4 cameraTransform = glm::inverse(view);
        const glm::vec3 camera(cameraTransform[3]);
        const glm::vec3 forward = -glm::normalize(glm::vec3(cameraTransform[2]));
        const float diffuseRadius = std::clamp(options.diffuseRadius, .03f, 1.0f);
        if (options.diffuse || options.rejected)
        {
            m_candidates.clear();
            // Only probes in front of the camera: the nearest ones behind it would spend the display limit unseen.
            const auto consider = [&](glm::vec3 position, bool valid, int validMode, int index) {
                if ((valid ? !options.diffuse : !options.rejected) || glm::dot(position - camera, forward) < -diffuseRadius) return;
                m_candidates.push_back({position, valid ? validMode : 3, index});
            };
            auto volumes = scene.GetBakedProbeVolumes();
            // The renderer uploads the first PLUTO_AMBIENT_PROBE_VOLUMES grids, in this order.
            if (volumes.size() > PLUTO_AMBIENT_PROBE_VOLUMES) volumes.resize(PLUTO_AMBIENT_PROBE_VOLUMES);
            int base = 0;
            for (const auto *grid : volumes)
            {
                const auto &volume = *grid;
                const bool directional = volume.HasDirectionalData();
                const auto r = volume.resolution;
                for (std::size_t i = 0; i < volume.irradiance.size(); ++i)
                {
                    const bool valid = !directional || volume.positions[i].w > .5f;
                    const glm::ivec3 cell(static_cast<int>(i % r.x), static_cast<int>(i / r.x % r.y), static_cast<int>(i / (r.x * r.y)));
                    consider(directional ? glm::vec3(volume.positions[i]) : volume.GridToWorld((glm::vec3(cell) + .5f) / glm::vec3(r)),
                             valid, 1, base + static_cast<int>(i));
                }
                base += static_cast<int>(volume.irradiance.size());
            }
            // The adaptive volume the renderer draws (RhiSceneRenderer::UploadAdaptiveProbeVolume).
            const auto *component = scene.GetActiveAdaptiveProbeVolume();
            const auto adaptive = component ? component->GetBakedVolume() : nullptr;
            if (adaptive != m_adaptiveSource)
            {
                m_adaptiveSource = adaptive;
                m_adaptiveProbes.clear();
                if (adaptive)
                {
                    m_adaptiveProbes.reserve(adaptive->ProbeCount());
                    for (std::size_t i = 0; i < adaptive->ProbeCount(); ++i)
                    {
                        const bool valid = adaptive->probeTexels[(i * scene::kAdaptiveProbeTexels + 8) * 4 + 3] != 0;
                        m_adaptiveProbes.push_back({adaptive->ProbePosition(i), valid ? 4 : 3, static_cast<int>(i)});
                    }
                }
            }
            for (const auto &probe : m_adaptiveProbes) consider(probe.position, probe.mode == 4, 4, probe.index);
            const auto limit = std::min(m_candidates.size(), static_cast<std::size_t>(std::clamp(options.maxDiffuseSpheres, 16, 2048)));
            const auto nearer = [&](const Probe &a, const Probe &b) {
                return glm::dot(a.position - camera, a.position - camera) < glm::dot(b.position - camera, b.position - camera);
            };
            std::nth_element(m_candidates.begin(), m_candidates.begin() + static_cast<std::ptrdiff_t>(limit), m_candidates.end(), nearer);
            for (std::size_t i = 0; i < limit; ++i)
                append(m_candidates[i].position, diffuseRadius, m_candidates[i].mode, m_candidates[i].index);
        }
        if (options.reflections)
        {
            // Spheres name captures by scene index; the renderer maps it to the captures resident this frame and
            // shows a capture that is not resident (beyond the nearest PLUTO_MAX_IBL_CAPTURES) as rejected.
            const auto &captures = scene.GetIblCaptureVolumes();
            for (std::size_t index = 0; index < captures.size(); ++index)
            {
                const auto &capture = captures[index];
                // Realtime captures have no baked map: the renderer captures them itself.
                if (!capture.IsValid() || (capture.environmentMapTexture && capture.environmentMapTexture->GetCubemapPixels().empty())) continue;
                append(capture.origin + capture.size * 0.5f, std::clamp(options.reflectionRadius, 0.1f, 3.0f), 2, static_cast<int>(index));
            }
        }
    }
}
