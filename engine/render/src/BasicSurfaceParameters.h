#pragma once

#include "PlutoGE/render/BasicRenderer.h"

#include <algorithm>
#include <cmath>

namespace PlutoGE::render
{
    // The material parameter lanes for a draw's optional surface textures and layers, shared by the bound
    // (BasicMaterialParameters) and bindless (BindlessMaterialRecord) paths so both shade a material alike.
    // BasicLit.slang's surfaceTexturePresent / surfaceTextureChannel decode them.
    struct BasicSurfaceParameters
    {
        // x: bit i set when BasicSurfaceTexture i is bound; y: its channel in bits 2i..2i+1; z: the draw's light
        // channels (BasicDraw::lightChannels); w: bit 0 set when the draw ignores decals (BasicDraw::receivesDecals).
        glm::uvec4 textures{0u};
        glm::vec4 occlusion{0.0f}; // x strength, y diffuse transmission's albedo tint
        glm::vec4 clearCoat{0.0f}; // x factor, y roughness
        glm::vec4 sheen{0.0f};     // rgb colour, a roughness
        glm::vec4 diffuseTransmission{0.0f}; // rgb colour, a factor
        // Crown normals (BasicDraw::foliageCrown): xyz the crown's centre in the mesh's space, w the strength. Impostor
        // cards negate the strength: they rebuild the crown from their atlas rather than the vertex position.
        glm::vec4 foliageCrown{0.0f};
        // x: the crown's vertical scale (BasicDraw::foliageCrownVerticalScale); yzw unused.
        glm::vec4 foliageCrownShape{1.0f, 0.0f, 0.0f, 0.0f};
    };

    inline BasicSurfaceParameters MakeBasicSurfaceParameters(const BasicDraw &draw)
    {
        static_assert(BasicSurfaceTextureCount <= 16, "Channels pack two bits per surface texture");
        BasicSurfaceParameters parameters;
        for (std::size_t index = 0; index < BasicSurfaceTextureCount; ++index)
        {
            if (!draw.surfaceTextures[index]) continue;
            parameters.textures.x |= 1u << index;
            parameters.textures.y |= (draw.surfaceTextureChannels[index] & 3u) << (2 * index);
        }
        parameters.textures.z = draw.lightChannels;
        parameters.textures.w = draw.receivesDecals ? 0u : 1u;
        parameters.occlusion.x = std::clamp(draw.occlusionStrength, 0.0f, 1.0f);
        parameters.occlusion.y = std::clamp(draw.diffuseTransmissionAlbedoTint, 0.0f, 1.0f);
        parameters.diffuseTransmission = {glm::clamp(draw.diffuseTransmissionColor, glm::vec3(0.0f), glm::vec3(1.0f)),
                                          std::clamp(draw.diffuseTransmission, 0.0f, 1.0f)};
        // zw: anisotropy strength and rotation (BasicLit.slang layerAnisotropy).
        parameters.clearCoat = {std::clamp(draw.clearCoat, 0.0f, 1.0f), std::clamp(draw.clearCoatRoughness, 0.0f, 1.0f),
                                std::clamp(draw.anisotropy, 0.0f, 1.0f),
                                std::isfinite(draw.anisotropyRotation) ? draw.anisotropyRotation : 0.0f};
        parameters.sheen = {glm::clamp(draw.sheenColor, glm::vec3(0.0f), glm::vec3(1.0f)),
                            std::clamp(draw.sheenRoughness, 0.0f, 1.0f)};
        const float crown = std::clamp(draw.foliageCrown.w, 0.0f, 1.0f);
        if (crown > 0.0f)
        {
            parameters.foliageCrown = {glm::vec3(draw.foliageCrown), draw.impostor ? -crown : crown};
            const float vertical = draw.foliageCrownVerticalScale;
            parameters.foliageCrownShape.x = std::isfinite(vertical) ? std::clamp(vertical, 1.0f / 64.0f, 64.0f) : 1.0f;
        }
        return parameters;
    }
}
