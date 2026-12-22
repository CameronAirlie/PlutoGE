#pragma once
#include "PlutoGE/assets/LoadingScreenAsset.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace PlutoGE::core
{
    // Which loading screen one scene transition shows, and how it behaves.
    // Plain data so hosts, scripts and future native callers (save games,
    // network travel) can all describe a transition the same way.
    struct LoadingScreenRequest
    {
        enum class Source : std::uint8_t
        {
            Inherit,    // Use the next level of the selection chain.
            None,       // No screen: the host presents cleared (black) frames.
            Asset,      // A .plutoloading asset reference.
            Definition, // A document/controller pair supplied directly by code.
        };
        using Parameter = std::pair<std::string, std::string>;

        Source source = Source::Inherit;
        std::string asset;
        assets::LoadingScreenAsset definition;
        // Read by the screen's controller. Keys are unique; later values win.
        std::vector<Parameter> parameters;
        // The screen stays up at least this long, measured from its first frame.
        float minimumDisplaySeconds = 0;

        static constexpr std::size_t kMaxParameters = 64;
        static constexpr std::size_t kMaxParameterKey = 128;
        static constexpr std::size_t kMaxParameterValue = 4096;
        static constexpr float kMaxMinimumDisplaySeconds = 30;

        [[nodiscard]] static LoadingScreenRequest None() { return {.source = Source::None}; }
        [[nodiscard]] static LoadingScreenRequest FromAsset(std::string reference)
        { return {.source = Source::Asset, .asset = std::move(reference)}; }
        [[nodiscard]] static LoadingScreenRequest FromDefinition(assets::LoadingScreenAsset definition)
        { return {.source = Source::Definition, .definition = std::move(definition)}; }

        // Validates and canonicalizes in place (asset references gain the
        // project:// scheme, duplicate parameter keys collapse to the last value).
        bool Normalize(std::string *error = nullptr);
        [[nodiscard]] const std::string *FindParameter(std::string_view key) const;
    };

    // Resolves the screen for a transition. Highest priority first:
    //   1. the request passed with the transition,
    //   2. the runtime default a script set for this play session,
    //   3. the project's selected screen,
    //   4. none.
    // A level whose source is Inherit defers the screen choice to the next
    // level, while its parameters and minimum display time still apply.
    class LoadingScreenSelector
    {
    public:
        // An Inherit request clears the runtime default.
        bool SetRuntimeDefault(LoadingScreenRequest request, std::string *error = nullptr);
        void ClearRuntimeDefault() noexcept { m_runtimeDefault.reset(); }
        [[nodiscard]] const std::optional<LoadingScreenRequest> &GetRuntimeDefault() const noexcept { return m_runtimeDefault; }
        // The result's source is never Inherit.
        [[nodiscard]] LoadingScreenRequest Resolve(const LoadingScreenRequest &request,
                                                   std::string_view projectDefault) const;
    private:
        std::optional<LoadingScreenRequest> m_runtimeDefault;
    };
}
