#pragma once

#include "PlutoGE/render/LightProfileConfig.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

// Photometric light profiles (docs/LIGHT_PROFILES.md): how a point or spot light's intensity varies with direction,
// read from IES LM-63 files. The scene loads a light's profile (LightComponent "IES Profile"); the renderer resamples
// it into a fixed table (LightProfileTable), stacks the frame's tables in one texture (LightProfileAtlas) and scales
// each light's intensity by the table in the direction of the receiver (LightProfiles.slang).
namespace PlutoGE::render
{
    // A type C photometric web (the near-universal kind for architectural luminaires): candela by vertical angle
    // (0 along the luminaire's axis, 180 opposite) and horizontal angle (around the axis), in degrees.
    struct PhotometricProfile
    {
        // Ascending. Vertical angles lie within [0, 180]; horizontal angles start at 0 (or 90) and end at the
        // symmetry the file declares: 0 (the same in every plane), 90 (quadrants), 180 (bilateral) or 360 (none).
        std::vector<float> verticalAngles;
        std::vector<float> horizontalAngles;
        // horizontalAngles.size() rows of verticalAngles.size() values, row-major by horizontal angle, already
        // multiplied by the file's candela multiplier, ballast factor and ballast-lamp factor.
        std::vector<float> candela;

        [[nodiscard]] bool IsValid() const noexcept;
        [[nodiscard]] float PeakCandela() const noexcept;
        // Candela towards (vertical, horizontal) degrees, interpolated, with the file's symmetry applied.
        [[nodiscard]] float Sample(float verticalDegrees, float horizontalDegrees) const noexcept;
    };

    // Reads an IES LM-63 file (1986, 1991, 1995 or 2002 formats; TILT=NONE or INCLUDE). Type A and B photometry
    // (automotive and floodlight conventions) are rejected with a message, as are malformed files.
    [[nodiscard]] std::optional<PhotometricProfile> ParseIesProfile(std::string_view text, std::string *error = nullptr);

    // A profile resampled for the GPU: kVertical samples from 0 to 180 degrees (both ends included) by kHorizontal rows
    // from 0 to 360 degrees (both ends included, so the wrap filters without a seam), scaled so the peak is 1.
    struct LightProfileTable
    {
        static constexpr std::uint32_t kVertical = PLUTO_LIGHT_PROFILE_VERTICAL;
        static constexpr std::uint32_t kHorizontal = PLUTO_LIGHT_PROFILE_HORIZONTAL;
        std::vector<float> values; // kHorizontal rows of kVertical
        float peakCandela = 0.0f;
        // The table's mean over the sphere (solid-angle weighted): the share of an unshaped light's output the profile
        // emits. Passes that light without the table (global illumination) scale the light's intensity by it.
        float meanScale = 1.0f;
        [[nodiscard]] float At(std::uint32_t vertical, std::uint32_t horizontal) const noexcept
        {
            return values[std::size_t(horizontal) * kVertical + vertical];
        }
    };
    [[nodiscard]] LightProfileTable BuildLightProfileTable(const PhotometricProfile &profile);

    // A profile as lights share it: loaded once per file, its table built once.
    struct LightProfileAsset
    {
        std::string reference; // the project:// reference it was loaded from
        LightProfileTable table;
    };
    using LightProfileHandle = std::shared_ptr<const LightProfileAsset>;
    [[nodiscard]] LightProfileHandle MakeLightProfileAsset(std::string reference, const PhotometricProfile &profile);

    // A light's profile and how it is oriented (BasicPointLight::profile). Vertical angle 0 (the luminaire's nadir)
    // points along `axis`; horizontal angle 0 along `right`, 90 degrees along cross(axis, right).
    struct LightProfileBinding
    {
        LightProfileHandle profile;
        glm::vec3 axis{0.0f, -1.0f, 0.0f};
        glm::vec3 right{1.0f, 0.0f, 0.0f};
        // The light's intensity as passes that ignore the profile's directions should see it (meanScale).
        [[nodiscard]] float UnshapedScale() const noexcept { return profile ? profile->table.meanScale : 1.0f; }
    };
}
