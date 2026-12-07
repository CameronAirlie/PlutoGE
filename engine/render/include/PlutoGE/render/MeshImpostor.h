#pragma once

#include "PlutoGE/render/ImpostorLayout.h"

namespace PlutoGE::render
{
    class Texture;

    // A mesh's octahedral impostor as producers hand it to the renderer: its layout (ImpostorLayout.h) and its atlas
    // textures (albedo in sRGB, normal-depth and surface linear). The surface atlas is null for impostors baked before
    // it existed; their cards shade without the material's maps. Owned by the producer, which keeps it alive with the
    // mesh.
    struct MeshImpostor
    {
        impostor::Parameters parameters;
        const Texture *albedo = nullptr;
        const Texture *normalDepth = nullptr;
        const Texture *surface = nullptr;
    };
}
