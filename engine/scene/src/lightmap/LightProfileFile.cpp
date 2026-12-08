#include "PlutoGE/scene/LightProfileFile.h"

#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/platform/ContentPack.h"

#include <iterator>
#include <mutex>
#include <unordered_map>

namespace PlutoGE::scene
{
    render::LightProfileHandle ReadLightProfileFile(const std::filesystem::path &path, std::string reference,
                                                    std::string *error)
    {
        content::InputFile file(path, std::ios::binary);
        if (!file.is_open())
        {
            if (error) *error = "Could not open " + path.string();
            return nullptr;
        }
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        std::string parseError;
        const auto profile = render::ParseIesProfile(text, &parseError);
        if (!profile)
        {
            if (error) *error = path.string() + ": " + parseError;
            return nullptr;
        }
        return render::MakeLightProfileAsset(std::move(reference), *profile);
    }

    render::LightProfileHandle LoadLightProfile(const std::string &reference, std::string *error)
    {
        if (reference.empty())
            return nullptr;
        // Lights share a file's profile, and its atlas layer with it, for as long as any of them holds it.
        static std::mutex mutex;
        static std::unordered_map<std::string, std::weak_ptr<const render::LightProfileAsset>> loaded;
        {
            std::lock_guard lock(mutex);
            if (auto held = loaded[reference].lock())
                return held;
        }
        // Asset references resolve through the project; anything else is a file path (tools and tests).
        const bool asset = reference.starts_with("project://") || reference.starts_with("asset://");
        const std::string path = asset ? core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(reference) : reference;
        if (path.empty())
        {
            if (error) *error = "Cannot resolve " + reference;
            return nullptr;
        }
        auto profile = ReadLightProfileFile(path, reference, error);
        if (profile)
        {
            std::lock_guard lock(mutex);
            loaded[reference] = profile;
        }
        return profile;
    }
}
