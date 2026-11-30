#include "PlutoGE/core/LoadingScreenRequest.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace PlutoGE::core
{
    namespace
    {
        bool Fail(std::string *error, std::string message)
        {
            if (error) *error = std::move(message);
            return false;
        }

        bool HasControlCharacters(std::string_view text)
        {
            return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
        }

        // "UI/Loading/Forest.rml" and "/UI/..." become "project://UI/...".
        void AddProjectScheme(std::string &reference)
        {
            if (reference.find("://") != std::string::npos) return;
            reference.erase(0, reference.find_first_not_of("/\\"));
            reference.insert(0, "project://");
        }

        void Overlay(std::vector<LoadingScreenRequest::Parameter> &target,
                     const std::vector<LoadingScreenRequest::Parameter> &source)
        {
            for (const auto &[key, value] : source)
            {
                const auto existing = std::find_if(target.begin(), target.end(),
                    [&](const auto &parameter) { return parameter.first == key; });
                if (existing != target.end()) existing->second = value;
                else target.emplace_back(key, value);
            }
        }
    }

    bool LoadingScreenRequest::Normalize(std::string *error)
    {
        switch (source)
        {
        case Source::Inherit:
        case Source::None:
            asset.clear();
            definition = {};
            break;
        case Source::Asset:
            definition = {};
            if (asset.empty()) return Fail(error, "Loading screen asset reference is empty");
            if (asset.size() > 4096 || HasControlCharacters(asset))
                return Fail(error, "Loading screen asset reference is invalid");
            AddProjectScheme(asset);
            if (!asset.ends_with(".plutoloading"))
                return Fail(error, "Loading screen asset must be a .plutoloading file: " + asset);
            break;
        case Source::Definition:
            asset.clear();
            AddProjectScheme(definition.document);
            if (!assets::IsValidLoadingScreenAsset(definition))
                return Fail(error, "Loading screen needs a project .rml document and a valid controller class name: " +
                                   definition.document);
            break;
        default:
            return Fail(error, "Unknown loading screen source");
        }

        if (!std::isfinite(minimumDisplaySeconds) || minimumDisplaySeconds < 0)
            return Fail(error, "Minimum loading screen display time must be zero or more seconds");
        minimumDisplaySeconds = std::min(minimumDisplaySeconds, kMaxMinimumDisplaySeconds);

        if (parameters.size() > kMaxParameters)
            return Fail(error, "Loading screens accept at most " + std::to_string(kMaxParameters) + " parameters");
        for (const auto &[key, value] : parameters)
        {
            if (key.empty() || key.size() > kMaxParameterKey || HasControlCharacters(key))
                return Fail(error, "Loading screen parameter names must be 1-128 printable characters");
            if (value.size() > kMaxParameterValue || value.find('\0') != std::string::npos)
                return Fail(error, "Loading screen parameter '" + key + "' is too long or contains a null character");
        }
        std::vector<Parameter> unique;
        Overlay(unique, parameters);
        parameters = std::move(unique);
        return true;
    }

    const std::string *LoadingScreenRequest::FindParameter(std::string_view key) const
    {
        const auto found = std::find_if(parameters.begin(), parameters.end(),
            [&](const auto &parameter) { return parameter.first == key; });
        return found == parameters.end() ? nullptr : &found->second;
    }

    bool LoadingScreenSelector::SetRuntimeDefault(LoadingScreenRequest request, std::string *error)
    {
        if (!request.Normalize(error)) return false;
        if (request.source == LoadingScreenRequest::Source::Inherit && request.parameters.empty() &&
            request.minimumDisplaySeconds == 0)
            m_runtimeDefault.reset();
        else
            m_runtimeDefault = std::move(request);
        return true;
    }

    LoadingScreenRequest LoadingScreenSelector::Resolve(const LoadingScreenRequest &request,
                                                        std::string_view projectDefault) const
    {
        const auto project = projectDefault.empty()
            ? LoadingScreenRequest::None() : LoadingScreenRequest::FromAsset(std::string(projectDefault));
        std::vector<const LoadingScreenRequest *> chain{&request};
        if (m_runtimeDefault) chain.push_back(&*m_runtimeDefault);
        chain.push_back(&project);

        // The first level that names a screen owns the choice. Levels below it
        // were overridden; levels above it refine it with parameters/timing.
        const auto owner = std::find_if(chain.begin(), chain.end(),
            [](const auto *level) { return level->source != LoadingScreenRequest::Source::Inherit; });
        LoadingScreenRequest result = LoadingScreenRequest::None();
        if (owner == chain.end()) return result;
        result.source = (*owner)->source;
        result.asset = (*owner)->asset;
        result.definition = (*owner)->definition;
        for (auto level = std::make_reverse_iterator(std::next(owner)); level != chain.rend(); ++level)
        {
            Overlay(result.parameters, (*level)->parameters);
            if ((*level)->minimumDisplaySeconds > 0) result.minimumDisplaySeconds = (*level)->minimumDisplaySeconds;
        }
        return result;
    }
}
