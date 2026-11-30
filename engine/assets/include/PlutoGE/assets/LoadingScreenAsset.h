#pragma once
#include <iosfwd>
#include <string>

namespace PlutoGE::assets
{
    // What a loading screen shows: an RML document plus an optional managed
    // LoadingScreenController class. A .plutoloading file is the serialized
    // form; scripts can also supply one directly. Independent of the scene
    // being replaced and of its host.
    struct LoadingScreenAsset
    {
        std::string document;   // project://....rml
        std::string controller; // Full managed class name; empty for none.
    };
    // Same rules the reader and writer enforce.
    [[nodiscard]] bool IsValidLoadingScreenAsset(const LoadingScreenAsset &asset);
    bool ReadLoadingScreenAsset(std::istream &input, LoadingScreenAsset &asset);
    bool WriteLoadingScreenAsset(std::ostream &output, const LoadingScreenAsset &asset);
}
