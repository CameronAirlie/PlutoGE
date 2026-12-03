#include "PlutoGE/ui/quality/QualityTierFields.h"

#include <array>

namespace PlutoGE::ui
{
    std::string_view QualityTierName(std::size_t tier)
    {
        constexpr std::array<std::string_view, QualityTierCount> names{"Low", "Medium", "High", "Ultra"};
        return tier < names.size() ? names[tier] : "Unknown";
    }
}
