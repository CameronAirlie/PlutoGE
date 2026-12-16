#pragma once

#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/render/BakedLighting.h"
#include "PlutoGE/render/LightProfile.h"
#include "PlutoGE/render/LocalLight.h"
#include "PlutoGE/render/ShadowMethod.h"
#include "PlutoGE/render/SunOcclusion.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <glm/glm.hpp>

namespace PlutoGE::render { class Texture; }

namespace PlutoGE::scene
{

    // Serialized by value: append new types only.
    enum class LightType
    {
        Point,
        Directional,
        Spot,
        // A one-sided rectangle (sourceWidth x sourceHeight) facing `direction`, shaded with linearly transformed
        // cosines; it casts no shadow maps, only contact shadows.
        Rect
    };

    inline constexpr int kMaxDirectionalShadowCascades = 4;
    inline constexpr int kDefaultDirectionalShadowCascades = 4;

    struct DirectionalShadowSettings
    {
        render::ShadowMethod method = render::ShadowMethod::Virtual;
        int virtualPoolPages = 256;
        int virtualSpotResolution = 2048;
        int virtualMaxPageAge = 8;
        bool virtualAllowOversizedPages = true;
        float virtualCoarseMinCasterTexels = 0.5f;
        bool virtualClusterCulling = true;
        int virtualPageBudget = 64;
        int virtualTriangleBudget = 1000000;
        bool virtualAdaptiveBudget = false;
        int cascadeCount = kDefaultDirectionalShadowCascades;
        int resolution = 2048;
        // 0.5 reduces a 2048 base map to 256 pixels by cascade four.
        float cascadeResolutionFalloff = 0.75f;
        float maxDistance = 150.0f;
        // Maximum distance searched toward the light for occluders. Zero keeps
        // legacy behavior by matching the receiver shadow distance.
        float casterDistance = 0.0f;
        float nearCascadeDistance = 8.0f;
        float splitLambda = 0.9f;
        float cascadeBlendDistance = 4.0f;
        float softness = 1.5f;
        // The light's angular diameter in degrees (render::BasicLighting::shadowSourceAngle): shadows harden at contacts
        // and soften with distance. New lights take the sun's; files without it load 0, the fixed softness they had.
        float sourceAngle = 0.53f;
        float minCasterTexelRadius = 0.0f;
        bool screenSpaceFilterEnabled = true;
        float screenSpaceFilterRenderScale = 0.5f;
        int screenSpaceFilterRadius = 2;
        float screenSpaceFilterDepthScale = 0.015f;
        float screenSpaceFilterMinDepthScale = 0.05f;
        float screenSpaceFilterNormalThreshold = 0.72f;
        float screenSpaceFilterNormalSoftness = 0.26f;
        // World length of screen-space contact shadows, which catch occluders too close for the shadow map to
        // resolve (feet, props, creases); 0 disables them.
        float contactShadowLength = 0.25f;
        // Past the shadow distance: terrain and forest canopies shadow distant surfaces (docs/DISTANT_SHADOWS.md).
        render::DistantShadowSettings distant;
    };

    struct Light
    {
        LightType type = LightType::Point; // Type of the light (point, directional, spot)
        glm::vec3 position{0.0f, 0.0f, 0.0f};
        glm::vec3 color{1.0f, 1.0f, 1.0f};          // Color of the light (default to white)
        render::SpotCone spotCone;
        float intensity = 1.0f; // Candela for point/spot, illuminance for directional.
        // Point, spot and rect lights: the most distance the light reaches, in metres; 0 leaves it automatic. A light
        // reaches where it falls to 0.01 lux (LocalLightRange), and a bright one reaches far: a 450 cd street lamp
        // lights 200 m of space it cannot visibly brighten. A shorter range cuts the light off there (fading over its
        // last 10%), so fewer surfaces shade it and the light selector sees it out of view sooner. It never extends
        // the automatic range, so intensity 0 still turns the light off.
        float rangeLimit = 0.0f;
        [[nodiscard]] float AutomaticRange() const { return render::LocalLightRange(EffectiveIntensity(), color); }
        [[nodiscard]] float GetRange() const
        {
            const float automatic = AutomaticRange();
            return rangeLimit > 0.0f ? std::min(rangeLimit, automatic) : automatic;
        }
        glm::vec3 direction{0.0f, -1.0f, 0.0f};     // Direction of the light (for directional and spot lights)
        // Emitter shape for point and spot lights, in metres: a sphere of this radius, which softens and widens
        // highlights; for point lights optionally stretched into a tube of `sourceLength` along `direction`.
        // Zero is an ideal point. Shapes change specular only; falloff and shadows stay those of the centre.
        float sourceRadius = 0.0f;
        float sourceLength = 0.0f;
        // Rect lights: the emitter's size in metres along `right` (the transform's x axis) and up (its y axis).
        float sourceWidth = 1.0f;
        float sourceHeight = 1.0f;
        glm::vec3 right{1.0f, 0.0f, 0.0f};
        // Point, spot and rect lights: world length of screen-space contact shadows towards the light; 0 disables
        // them. Directional lights use directionalShadowSettings.contactShadowLength.
        float contactShadowLength = 0.0f;
        // Point, spot and rect lights without a shadow map: whether the renderer may test them against the world
        // (traced shadows), so their light stops at walls, floors and terrain. Off lets the light pass through them.
        bool tracedShadows = true;
        // Point, spot and rect lights: how much the light glows in volumetric fog, times the Height Fog's Local Light
        // Contribution (docs/FOG.md). 0 keeps the light out of the fog.
        float volumetricScattering = 1.0f;
        // Point and spot lights: a photometric profile (docs/LIGHT_PROFILES.md) shaping the light by direction, the
        // asset it was loaded from (an .ies file), and whether the light's peak intensity is the file's candela rather
        // than `intensity`. Set through LightComponent::SetProfile, which loads it.
        std::string profileReference;
        render::LightProfileHandle profile;
        bool useProfileIntensity = false;
        // The light's peak intensity (candela for point and spot lights): the profile's peak under useProfileIntensity,
        // else `intensity`. A profile only ever dims other directions, so this also sets the light's range.
        [[nodiscard]] float EffectiveIntensity() const noexcept
        {
            return useProfileIntensity && profile ? profile->table.peakCandela : intensity;
        }
        // Its output spread evenly, for passes that ignore the profile's directions (baking): the profile's mean.
        [[nodiscard]] float UnshapedIntensity() const noexcept
        {
            return EffectiveIntensity() * (profile ? profile->table.meanScale : 1.0f);
        }
        // Spot lights: a cookie (docs/LIGHT_COOKIES.md), an image projected over the cone that tints and masks the
        // light (window frames, foliage, gobos), its asset reference, and the loaded texture. Image +x follows the
        // light's transform x axis (`right`). Set through LightComponent::SetCookie, which loads it.
        std::string cookieReference;
        const render::Texture *cookie = nullptr;
        // Point, spot and rect lights: the light channels the light reaches (docs/LIGHT_CHANNELS.md); bit i is channel
        // i + 1. A mesh is lit when its Light Channels share a bit. Directional lights light every channel.
        std::uint8_t lightChannels = 1;
        DirectionalShadowSettings directionalShadowSettings{};
        bool castsShadows = false;   // Whether the light casts shadows
        // How the light takes part in baked lighting (render/BakedLighting.h). Saved as "Mode"; older scenes' "Static"
        // flag loads as Mixed (true) or Realtime (false).
        render::LightBakeMode bakeMode = render::LightBakeMode::Realtime;
        bool isDirty = true;         // Dirty lights need their shadow data refreshed
    };

    class LightComponent : public TypedComponent<LightComponent>
    {
    public:
        LightComponent() = default;
        ~LightComponent() override;

        void SetLightType(LightType type);
        void SetColor(const glm::vec3 &color);
        void SetIntensity(float intensity);
        // Light::rangeLimit: metres, 0 (or anything not positive and finite) for automatic.
        void SetRangeLimit(float range);
        void SetSpotCone(float innerAngle, float outerAngle);
        void SetDirection(const glm::vec3 &direction);
        void SetBakeMode(render::LightBakeMode mode);
        [[nodiscard]] render::LightBakeMode GetBakeMode() const { return m_config.bakeMode; }
        void SetCastsShadows(bool castsShadows);
        void SetSourceShape(float radius, float length);
        void SetRectSize(float width, float height);
        void SetContactShadowLength(float length);
        void SetTracedShadows(bool tracedShadows);
        void SetVolumetricScattering(float scattering);
        // Loads the profile `reference` names (LoadLightProfile); empty clears it. A reference that fails to load is
        // kept, so the scene saves it, and the light shades without a profile.
        void SetProfile(const std::string &reference);
        // Sets a loaded profile directly (tools and tests).
        void SetProfile(std::string reference, render::LightProfileHandle profile);
        void SetUseProfileIntensity(bool useProfileIntensity);
        // Loads the cookie texture `reference` names through the engine's asset manager; empty clears it. A reference
        // that fails to load is kept, so the scene saves it, and the spot shines uncookied.
        void SetCookie(const std::string &reference);
        // Sets a loaded cookie directly (tools and tests).
        void SetCookie(std::string reference, const render::Texture *cookie);
        // Bit i lights channel i + 1; zero is kept as channel 1 so a light never silently lights nothing.
        void SetLightChannels(std::uint8_t channels);
        void SetDirectionalShadowSettings(const DirectionalShadowSettings &settings);
        void MarkDirty();
        void ClearDirty();
        bool IsDirty() const;

        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        void Update(float deltaTime) override;
        Light &GetLight() { return m_config; }
        const Light &GetLight() const { return m_config; }

    private:
        Light m_config;
    };
}
