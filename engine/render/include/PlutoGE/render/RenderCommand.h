#pragma once
#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/render/FoliageWind.h"
#include "PlutoGE/render/LodDistanceScale.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/MeshImpostor.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <limits>
#include <memory>
#include <vector>

namespace PlutoGE::render
{
    class Material;
    struct RenderCommand
    {
        Material *material = nullptr; // Material to use for rendering
        Mesh *mesh = nullptr;         // Mesh to render
        glm::mat4 model = glm::mat4(1.0f); // Model matrix for the object (position, rotation, scale)
        glm::mat4 previousModel = glm::mat4(1.0f);
        MeshBounds worldBounds{};
        MeshBounds previousWorldBounds{};
        const std::vector<glm::mat4> *jointMatrices = nullptr;
        bool skinningPoseChanged = false;
        std::shared_ptr<const std::vector<glm::mat4>> instanceModels;
        std::shared_ptr<const std::vector<glm::mat4>> previousInstanceModels;
        uint32_t submeshIndex = 0;
        uint32_t lodIndex = 0;
        uint32_t minLodIndex = 0;
        uint32_t minShadowLodIndex = 0;
        float maxDrawDistance = std::numeric_limits<float>::max();
        float maxShadowDistance = std::numeric_limits<float>::max();
        // Moves this command's LOD switches nearer or farther (LodDistanceScale.h): its cluster LOD and, when
        // instanced, its per-instance LODs.
        float lodDistanceScale = DefaultLodDistanceScale;
        // Instanced commands of a mesh with an impostor: the camera passes draw instances smaller than the impostor's
        // screen radius as impostor cards instead of this submesh. Exactly one command per cluster, the owner, also
        // draws those cards (one card per instance represents every submesh); the others only hand them over.
        const MeshImpostor *impostor = nullptr;
        bool impostorOwner = false;
        bool isStatic = false;
        // The object has moved since it was first drawn (a vehicle, a door). Sticky, so an object that stops and starts
        // does not change class: virtual shadow maps keep such casters apart from the ones that stand still.
        bool hasMoved = false;
        // Where the draw's secondary UVs land in the scene's lightmap atlas; invalid when it is not lightmapped.
        LightmapRect lightmap;
        bool castsShadow = true;
        // The light channels the draw receives local lights on (BasicDraw::lightChannels).
        std::uint8_t lightChannels = 1;
        // Whether decals paint the draw (BasicDraw::receivesDecals).
        bool receivesDecals = true;
        // Drawn only into shadow maps (and GI's scene list), never by a camera: RhiSceneRenderer drops it from the camera
        // list (CameraCommandSelection). A mesh hiding joints from cameras casts its full shadow this way.
        bool shadowOnly = false;
        bool terrainGeomorph = false;
        // How the geometry bends in the scene's wind (foliage types); disabled for everything else.
        FoliageWindResponse foliageWind{};
        // Crown normals (docs/FOLIAGE.md), 0 to 1: how far a tree's two-sided leaves shade with the normal of its crown
        // (the mesh's bounding sphere) rather than their own. 0 for everything but foliage types that set it.
        float foliageCrownNormals = 0.0f;
        // Editor lighting preview: mode (0 off, 1 SH, 2 reflection, 3 rejected), source index.
        glm::vec2 probeDebug{0};
        // Optional producer-owned identity/revision for immutable rigid object
        // state (including motion history and bounds). Zero retains value-based
        // validation for procedural callers and mutable pose/instance arrays.
        std::uint64_t sourceObject = 0, sourceRevision = 0;
        // Opaque ID of the scene entity that produced this command, or zero for
        // procedural geometry. Camera filters use it to select commands by tag.
        std::uint32_t ownerEntity = 0;

        // LOD transition state is transient and packed into the otherwise
        // unused high bits of minLodIndex.
        uint32_t GetMinLodIndex() const { return minLodIndex & 0xffu; }
        uint32_t GetLodTransitionIndex() const { return (minLodIndex >> 8u) & 0xffu; }
        float GetLodTransitionFade() const
        {
            return static_cast<float>((minLodIndex >> 16u) & 0xffffu) / 65535.0f;
        }
        void SetLodTransition(uint32_t transitionIndex, float fade)
        {
            const uint32_t encodedFade = static_cast<uint32_t>(glm::clamp(fade, 0.0f, 1.0f) * 65535.0f + 0.5f);
            minLodIndex = GetMinLodIndex() |
                          ((transitionIndex & 0xffu) << 8u) |
                          ((encodedFade & 0xffffu) << 16u);
        }
    };

    // Shadow caster LOD shared by every shadow backend. A caster is never more
    // detailed than its visible geometry, honours the producer's shadow floor
    // and any backend floor, and is clamped to the submesh's coarsest LOD.
    inline uint32_t SelectShadowCasterLod(const RenderCommand &command, uint32_t backendLodFloor = 0)
    {
        const uint32_t requested = std::max({command.lodIndex, command.minShadowLodIndex, backendLodFloor});
        if (!command.mesh)
            return requested;
        const auto lodCount = static_cast<uint32_t>(command.mesh->GetSubmeshLodCount(command.submeshIndex));
        return std::min(requested, lodCount > 0 ? lodCount - 1 : 0u);
    }

    // The LOD global illumination's scene (voxel and ray-traced) uses: independent of the camera, so GI's scene does
    // not change, and its caches stay valid, as LODs change with view distance. Occluders need no more detail than
    // shadow casters, so it is the producer's caster floor, never finer than its render floor.
    inline uint32_t SelectGiSceneLod(const RenderCommand &command)
    {
        const uint32_t requested = std::max(command.GetMinLodIndex(), command.minShadowLodIndex);
        if (!command.mesh)
            return requested;
        const auto lodCount = static_cast<uint32_t>(command.mesh->GetSubmeshLodCount(command.submeshIndex));
        return std::min(requested, lodCount > 0 ? lodCount - 1 : 0u);
    }
}
