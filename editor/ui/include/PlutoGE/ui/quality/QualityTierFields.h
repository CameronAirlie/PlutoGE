#pragma once
// The Quality Settings panel's rows are the engine's graphics quality settings (render/GraphicsQualitySettings.h):
// the editor adds no table of its own, so a setting added there appears here with its label, range and tier defaults.

#include "PlutoGE/render/GraphicsQuality.h"

#include <cstddef>
#include <span>
#include <string_view>

namespace PlutoGE::ui
{
    inline constexpr std::size_t QualityTierCount = render::GraphicsPresetCount;
    [[nodiscard]] std::string_view QualityTierName(std::size_t tier);

    using QualityFieldGroup = render::GraphicsQualityGroup;
    inline constexpr std::size_t QualityFieldGroupCount = render::GraphicsQualityGroupCount;
    [[nodiscard]] inline std::string_view QualityFieldGroupName(QualityFieldGroup group)
    {
        return render::GraphicsQualityGroupName(group);
    }
    using QualityFieldKind = render::GraphicsQualityKind;
    using QualityCost = render::GraphicsQualityCost;
    // One editable ceiling of render::GraphicsQuality (every setting but `enabled`, which is the tier's own switch).
    using QualityTierField = render::GraphicsQualitySetting;

    [[nodiscard]] inline std::span<const QualityTierField> GetQualityTierFields()
    {
        return render::GetGraphicsQualitySettings();
    }
    [[nodiscard]] inline const QualityTierField *FindQualityTierField(std::string_view id)
    {
        return render::FindGraphicsQualitySetting(id);
    }
}
