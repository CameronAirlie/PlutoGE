#pragma once

#include "PlutoGE/render/HeightFog.h"
#include "PlutoGE/render/postprocess/IPostProcessEffect.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace PlutoGE::assets
{
    struct PostProcessEffectAsset
    {
        std::string typeName;
        bool enabled = true;
        std::vector<render::PostProcessParameter> parameters;

        bool operator==(const PostProcessEffectAsset &) const = default;
    };

    struct PostProcessPresetAsset
    {
        std::vector<PostProcessEffectAsset> effects;

        bool operator==(const PostProcessPresetAsset &) const = default;
    };

    PostProcessPresetAsset CreateDefaultPostProcessPresetAsset();
    // A registered effect type with its default settings; empty parameters for an unknown type.
    PostProcessEffectAsset CreateDefaultPostProcessEffectAsset(const std::string &typeName, bool enabled = true);
    PostProcessPresetAsset CapturePostProcessPreset(const std::vector<std::unique_ptr<render::IPostProcessEffect>> &effects);
    std::vector<std::unique_ptr<render::IPostProcessEffect>> InstantiatePostProcessPreset(const PostProcessPresetAsset &asset);

    // The settings an effect of `typeName` actually ends up with when `edited` is applied after `previous`. Effects
    // derive some settings from others (choosing a colour grading or quality preset fills in the rest, and changing
    // those switches the preset to Custom), clamp out-of-range values and report settings older files lack, so a
    // parameter list as typed is not necessarily what renders. Null `previous` starts from the defaults. Unknown
    // types return `edited` unchanged.
    std::vector<render::PostProcessParameter> ResolvePostProcessParameters(const std::string &typeName,
                                                                           const std::vector<render::PostProcessParameter> *previous,
                                                                           const std::vector<render::PostProcessParameter> &edited);
    // Resolves every effect in `after` whose settings differ from its counterpart (the same occurrence of the same
    // type) in `before`, or that is new. Editors call this after each change so they show what will render.
    void ResolvePostProcessPresetEdit(const PostProcessPresetAsset &before, PostProcessPresetAsset &after);
    // Resolves every effect against its defaults, e.g. a preset loaded from a file.
    void ResolvePostProcessPreset(PostProcessPresetAsset &preset);

    // Makes `effects` match `asset`. Existing effects are reused for entries of the same type, so their GPU
    // resources and temporal history survive an edit, and only settings that differ are applied. Effects of
    // unregistered types are skipped. Returns true when anything changed.
    bool SyncPostProcessEffects(const PostProcessPresetAsset &asset, std::vector<std::unique_ptr<render::IPostProcessEffect>> &effects);

    // The height fog an effect list saved before fog became a scene component carries: its first enabled legacy
    // "VolumetricFog" entry (render::LegacyHeightFogEffectType), read as that effect did. None without one.
    std::optional<render::HeightFogSettings> LegacyHeightFog(const std::vector<PostProcessEffectAsset> &effects);

    // The retired Voxel Cone Traced GI effect's type name (renderer parity step 17).
    inline constexpr std::string_view RetiredVctGiEffectType = "VCTGI";
    // Rewrites effects the engine retired as their replacements: a "VCTGI" entry becomes DDGI with its voxel scene
    // settings (resolution, cascades, volume size, update speed, local lights, bounces, voxelization budget,
    // intensity and enabled state), or is dropped when the list already has DDGI. Logs one line naming `owner` when
    // anything changed. Returns true when it did.
    bool MigrateRetiredPostProcessEffects(std::vector<PostProcessEffectAsset> &effects, std::string_view owner);
}
