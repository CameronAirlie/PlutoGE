#pragma once
#include "PlutoGE/render/RenderCommandView.h"
#include <algorithm>
#include <span>
#include <vector>

namespace PlutoGE::render
{
    // Rigid meshes the GI scene left out because they are not Static (SelectVctScene), and how many of them are as
    // large as level geometry: walls, floors and roofs that were never marked Static let the sky into the rooms they
    // enclose, while props and vehicles left out are the policy working as meant.
    struct VctSceneExclusions
    {
        std::size_t meshes = 0;
        std::size_t large = 0;
    };

    // A mesh at least this wide (bounding radius, metres) left out of the GI scene is reported as large.
    inline constexpr float VctLargeExcludedMeshRadius = 4.0f;

    namespace detail
    {
        inline bool IsVctRigid(const RenderCommand &command)
        {
            return command.mesh && command.material && (!command.jointMatrices || command.jointMatrices->empty());
        }

        template <typename Commands, typename Append>
        VctSceneExclusions SelectVctScene(const Commands &source, Append &&append)
        {
            const bool hasStatic = std::ranges::any_of(source, [](const RenderCommand &command) {
                return command.isStatic && IsVctRigid(command);
            });
            VctSceneExclusions excluded;
            for (const RenderCommand &command : source)
            {
                if (!IsVctRigid(command))
                    continue;
                if (!hasStatic || command.isStatic)
                {
                    append(command);
                    continue;
                }
                ++excluded.meshes;
                if (command.worldBounds.radius >= VctLargeExcludedMeshRadius)
                    ++excluded.large;
            }
            return excluded;
        }
    }

    // The GI scene (the voxel scene and the ray-traced scene DDGI traces): authored Static geometry. Moving meshes
    // would rebuild it whenever they move, so once a scene marks any rigid mesh Static, meshes that are not Static are
    // left out and the returned exclusions count them. Entirely unclassified scenes (imports, labs) keep every rigid
    // mesh. Skinned meshes are never part of it.
    inline VctSceneExclusions SelectVctScene(std::span<const RenderCommand> source, std::vector<RenderCommand> &destination)
    {
        destination.clear();
        destination.reserve(source.size());
        return detail::SelectVctScene(source, [&](const RenderCommand &command) { destination.push_back(command); });
    }
    inline VctSceneExclusions SelectVctScene(RenderCommandView source, std::vector<const RenderCommand *> &destination)
    {
        destination.clear();
        destination.reserve(source.size());
        return detail::SelectVctScene(source, [&](const RenderCommand &command) { destination.push_back(&command); });
    }

}
