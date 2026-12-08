#pragma once

#include <cstdint>

namespace PlutoGE::render
{
    enum class ShadowMethod : std::uint8_t
    {
        Cascaded,
        Virtual
    };

    // The widest directional source angle (BasicLighting::shadowSourceAngle, degrees). Wider lights would need
    // penumbrae beyond what the filters' footprints hold (PLUTO_SHADOW_PENUMBRA_MAX_SUPPORT) almost everywhere.
    inline constexpr float MaxShadowSourceAngle = 10.0f;
}
