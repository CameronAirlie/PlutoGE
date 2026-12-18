#pragma once
// The ambient probe debug view: a sphere per probe (grid volumes and the adaptive volume) shaded with the probe's own
// stored lighting, and a chrome sphere per reflection capture. The editor viewport draws it (EditorSceneRenderService);
// RenderSceneShot --probe-debug draws the same spheres for offline checks. Spheres are ordinary opaque draws with
// RenderCommand::probeDebug set: BasicLit.slang shades them from the probe data and they stay out of GI and shadows.
//
// probeDebug.x: 1 grid probe (y: its index over the scene's grids, in GetBakedProbeVolumes order), 2 reflection capture
// (y: scene capture index), 3 rejected probe (red), 4 adaptive probe (y: its index in the active adaptive volume; the
// renderer maps it to the probe's data slot and skips probes of streamed sections that are not loaded).
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/RenderCommand.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>

namespace PlutoGE::scene
{
    class Scene;
    struct AdaptiveProbeVolume;
}

namespace PlutoGE::render
{
    struct AmbientProbeDebugOptions
    {
        bool diffuse = false, reflections = false, rejected = false;
        float diffuseRadius = 0.15f, reflectionRadius = 0.5f, reflectionRoughness = 0.02f;
        int maxDiffuseSpheres = 512;
    };

    class AmbientProbeDebug
    {
    public:
        AmbientProbeDebug();
        ~AmbientProbeDebug();

        // Appends the spheres the options ask for: up to maxDiffuseSpheres probes, the nearest in front of the camera. The commands point at this object's mesh
        // and material, so they are valid while it lives.
        void Append(const scene::Scene &scene, const glm::mat4 &view, const AmbientProbeDebugOptions &options,
                    std::vector<RenderCommand> &commands);
        // Releases the mesh, material and cached probes (before the device goes).
        void Reset();

    private:
        struct Probe { glm::vec3 position; int mode; int index; };
        std::unique_ptr<Mesh> m_sphere;
        std::unique_ptr<Material> m_material;
        // The adaptive volume's probe positions, decoded once a bake.
        std::shared_ptr<const scene::AdaptiveProbeVolume> m_adaptiveSource;
        std::vector<Probe> m_adaptiveProbes;
        std::vector<Probe> m_candidates;
    };
}
