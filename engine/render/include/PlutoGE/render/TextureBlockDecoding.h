#pragma once

#include "PlutoGE/render/TextureCompression.h"

#include <cstddef>
#include <optional>
#include <vector>

// CPU decoding of block-compressed textures, the inverse of the encoders in TextureCompression.h.
//
// An exported game may ship a texture only in its cooked, compressed form (docs/dev/CONTENT_PACKAGING_PLAN.md, phase 2).
// The GPU samples that form directly; CPU code that reads the texture's pixels (exact uploads, terrain layer arrays,
// script pixel reads) gets them decoded from it, as close to the source as the encoding kept.
namespace PlutoGE::render
{
    // Whether DecodeBlockCompressedTopLevel reads `format`. Add a format's decoder here when a new encoder ships.
    [[nodiscard]] bool CanDecodeBlockCompressed(rhi::Format format) noexcept;

    // The first mip level of `texture` as RGBA8 (width x height x 4 bytes), or nothing when its format has no decoder
    // or its data is too short. Channel layout matches the sources the encoders take:
    //  - BC1 and BC3: RGBA as encoded (BC1's punch-through alpha decodes to 0 or 255).
    //  - BC4: the one channel in R, G and B (grey), alpha 255.
    //  - BC5 (tangent-space normals): X and Y in R and G, Z rebuilt into B as a unit normal, alpha 255, so the result
    //    reads like the RGB normal map it was encoded from (NormalTextureEncoding::Rgb).
    [[nodiscard]] std::optional<std::vector<std::byte>> DecodeBlockCompressedTopLevel(const EncodedTexture &texture);
}
