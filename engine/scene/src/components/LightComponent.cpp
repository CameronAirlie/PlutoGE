#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/LightProfileFile.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/core/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace PlutoGE::scene
{
    namespace
    {
        int ClampCascadeCount(int cascadeCount)
        {
            return std::clamp(cascadeCount, 1, kMaxDirectionalShadowCascades);
        }

        bool ParseBool(const std::string &value)
        {
            return value == "true" || value == "1";
        }

        bool ApproximatelyEqual(const glm::vec3 &a, const glm::vec3 &b, float epsilon = 0.0001f)
        {
            return glm::dot(a - b, a - b) <= epsilon * epsilon;
        }

        glm::vec3 EulerDegreesFromDirection(const glm::vec3 &direction)
        {
            const glm::vec3 normalizedDirection = glm::normalize(direction);
            const float pitchRadians = std::asin(glm::clamp(normalizedDirection.y, -1.0f, 1.0f));
            const float yawRadians = std::atan2(-normalizedDirection.x, -normalizedDirection.z);
            constexpr float kRadiansToDegrees = 57.29577951308232f;
            return glm::vec3(pitchRadians * kRadiansToDegrees, yawRadians * kRadiansToDegrees, 0.0f);
        }
    }

    LightComponent::~LightComponent() = default;

    void LightComponent::SetLightType(LightType type)
    {
        if (m_config.type == type)
        {
            return;
        }

        m_config.type = type;
        MarkDirty();
    }

    void LightComponent::SetIntensity(float intensity)
    {
        if (m_config.intensity == intensity)
        {
            return;
        }

        m_config.intensity = std::isfinite(intensity) ? std::max(intensity, 0.0f) : 0.0f;
        if (m_config.type != LightType::Directional)
            MarkDirty(); // Local intensity changes the derived shadow/culling radius.
    }

    void LightComponent::SetRangeLimit(float range)
    {
        const float limit = std::isfinite(range) && range > 0.0f ? range : 0.0f;
        if (m_config.rangeLimit == limit)
            return;
        m_config.rangeLimit = limit;
        MarkDirty(); // The range is the light's culling and shadow radius.
    }

    void LightComponent::SetColor(const glm::vec3 &color)
    {
        if (m_config.color == color)
        {
            return;
        }

        m_config.color = glm::max(color, glm::vec3(0.0f));
        if (m_config.type != LightType::Directional) MarkDirty();
    }

    void LightComponent::SetSpotCone(float innerAngle, float outerAngle)
    {
        m_config.spotCone = {innerAngle, outerAngle};
        m_config.spotCone.Sanitize();
        MarkDirty();
    }

    void LightComponent::SetDirection(const glm::vec3 &direction)
    {
        if (glm::dot(direction, direction) <= 0.000001f)
        {
            return;
        }

        const glm::vec3 normalizedDirection = glm::normalize(direction);
        if (m_config.direction == normalizedDirection)
        {
            return;
        }

        m_config.direction = normalizedDirection;
        if (auto *owner = GetOwner())
        {
            owner->SetRotation(EulerDegreesFromDirection(normalizedDirection));
        }
        MarkDirty();
    }

    void LightComponent::SetBakeMode(render::LightBakeMode mode)
    {
        if (m_config.bakeMode == mode)
            return;
        m_config.bakeMode = mode;
        MarkDirty();
    }

    void LightComponent::SetCastsShadows(bool castsShadows)
    {
        if (m_config.castsShadows == castsShadows)
        {
            return;
        }

        m_config.castsShadows = castsShadows;
        MarkDirty();
    }

    void LightComponent::SetSourceShape(float radius, float length)
    {
        const auto sanitize = [](float value) { return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f; };
        m_config.sourceRadius = sanitize(radius);
        m_config.sourceLength = sanitize(length);
    }

    void LightComponent::SetRectSize(float width, float height)
    {
        // A rectangle needs some extent; a millimetre is effectively a point.
        const auto sanitize = [](float value) { return std::isfinite(value) ? std::max(value, 0.001f) : 1.0f; };
        m_config.sourceWidth = sanitize(width);
        m_config.sourceHeight = sanitize(height);
    }

    void LightComponent::SetContactShadowLength(float length)
    {
        m_config.contactShadowLength = std::isfinite(length) ? std::clamp(length, 0.0f, 2.0f) : 0.0f;
    }

    void LightComponent::SetTracedShadows(bool tracedShadows)
    {
        m_config.tracedShadows = tracedShadows;
    }

    void LightComponent::SetVolumetricScattering(float scattering)
    {
        m_config.volumetricScattering = std::isfinite(scattering) ? std::clamp(scattering, 0.0f, 16.0f) : 1.0f;
    }

    void LightComponent::SetProfile(const std::string &reference)
    {
        if (reference == m_config.profileReference && (m_config.profile || reference.empty()))
            return;
        std::string error;
        auto profile = LoadLightProfile(reference, &error);
        if (!reference.empty() && !profile)
            std::fprintf(stderr, "Light profile: %s\n", error.c_str());
        SetProfile(reference, std::move(profile));
    }

    void LightComponent::SetProfile(std::string reference, render::LightProfileHandle profile)
    {
        m_config.profileReference = std::move(reference);
        m_config.profile = std::move(profile);
        MarkDirty();
    }

    void LightComponent::SetCookie(const std::string &reference)
    {
        if (reference == m_config.cookieReference && (m_config.cookie || reference.empty()))
            return;
        const render::Texture *cookie = nullptr;
        if (!reference.empty())
        {
            auto &assets = core::Engine::GetInstance().GetAssetManager();
            const auto path = assets.ResolveAssetPath(reference);
            cookie = assets.LoadTexture(path.c_str(), render::TextureColorSpace::SRGB);
            if (!cookie)
                std::fprintf(stderr, "Light cookie: could not load '%s'\n", reference.c_str());
        }
        SetCookie(reference, cookie);
    }

    void LightComponent::SetCookie(std::string reference, const render::Texture *cookie)
    {
        m_config.cookieReference = std::move(reference);
        m_config.cookie = cookie;
        MarkDirty();
    }

    void LightComponent::SetLightChannels(std::uint8_t channels)
    {
        m_config.lightChannels = channels == 0 ? std::uint8_t(1) : channels;
        MarkDirty();
    }

    void LightComponent::SetUseProfileIntensity(bool useProfileIntensity)
    {
        m_config.useProfileIntensity = useProfileIntensity;
        MarkDirty();
    }

    void LightComponent::SetDirectionalShadowSettings(const DirectionalShadowSettings &settings)
    {
        m_config.directionalShadowSettings = settings;
        m_config.directionalShadowSettings.cascadeCount = ClampCascadeCount(m_config.directionalShadowSettings.cascadeCount);
        MarkDirty();
    }

    void LightComponent::MarkDirty()
    {
        m_config.isDirty = true;
    }

    void LightComponent::ClearDirty()
    {
        m_config.isDirty = false;
    }

    bool LightComponent::IsDirty() const
    {
        return m_config.isDirty;
    }

    std::vector<Property> LightComponent::Serialize() const
    {
        std::vector<Property> properties{
            {"Color", PropertyType::Vec3, std::to_string(m_config.color.x) + "," + std::to_string(m_config.color.y) + "," + std::to_string(m_config.color.z)},
            {"Intensity", PropertyType::Float, std::to_string(m_config.intensity)},
            {"CastsShadows", PropertyType::Bool, m_config.castsShadows ? "true" : "false"},
            {"Direction", PropertyType::Vec3, std::to_string(m_config.direction.x) + "," + std::to_string(m_config.direction.y) + "," + std::to_string(m_config.direction.z)},
            {"LightType", PropertyType::Enum, std::to_string(static_cast<int>(m_config.type)), {"Point", "Directional", "Spot", "Rect"}},
            {"Mode", PropertyType::Enum, std::to_string(static_cast<int>(m_config.bakeMode)), {"Realtime", "Mixed", "Baked"}},
        };

        if (m_config.type == LightType::Spot)
        {
            properties.push_back({"Inner Cone Angle (degrees)", PropertyType::Float, std::to_string(m_config.spotCone.innerAngle)});
            properties.push_back({"Outer Cone Angle (degrees)", PropertyType::Float, std::to_string(m_config.spotCone.outerAngle)});
        }
        if (m_config.type == LightType::Point || m_config.type == LightType::Spot)
        {
            properties.push_back({"Source Radius", PropertyType::Float, std::to_string(m_config.sourceRadius)});
            properties.push_back({"IES Profile", PropertyType::String, m_config.profileReference});
            properties.push_back({"Use Profile Intensity", PropertyType::Bool, m_config.useProfileIntensity ? "true" : "false"});
        }
        if (m_config.type == LightType::Spot)
            properties.push_back({"Cookie", PropertyType::String, m_config.cookieReference});
        if (m_config.type == LightType::Rect)
        {
            properties.push_back({"Source Width", PropertyType::Float, std::to_string(m_config.sourceWidth)});
            properties.push_back({"Source Height", PropertyType::Float, std::to_string(m_config.sourceHeight)});
        }
        if (m_config.type != LightType::Directional)
        {
            properties.push_back({"Range (0 = Auto)", PropertyType::Float, std::to_string(m_config.rangeLimit)});
            properties.push_back({"Contact Shadow Length (0 = Off)", PropertyType::Float, std::to_string(m_config.contactShadowLength)});
            properties.push_back({"Traced Shadows", PropertyType::Bool, m_config.tracedShadows ? "true" : "false"});
            properties.push_back({"Volumetric Scattering", PropertyType::Float, std::to_string(m_config.volumetricScattering)});
            properties.push_back({"Light Channels", PropertyType::Int, std::to_string(m_config.lightChannels)});
        }
        if (m_config.type == LightType::Point)
            properties.push_back({"Source Length", PropertyType::Float, std::to_string(m_config.sourceLength)});
        if (m_config.type == LightType::Directional)
        {
            properties.push_back({"Shadow Method", PropertyType::Enum,
                std::to_string(static_cast<int>(m_config.directionalShadowSettings.method)),
                {"Cascaded Shadow Maps (Legacy)", "Virtual Shadow Maps (Default)"}});
            properties.push_back({"VSM Cluster Culling", PropertyType::Bool, m_config.directionalShadowSettings.virtualClusterCulling ? "true" : "false"});
            properties.push_back({"VSM Pool Pages", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.virtualPoolPages)});
            properties.push_back({"VSM Spotlight Resolution", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.virtualSpotResolution)});
            properties.push_back({"VSM Maximum Page Age", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.virtualMaxPageAge)});
            properties.push_back({"VSM Allow Oversized Pages", PropertyType::Bool, m_config.directionalShadowSettings.virtualAllowOversizedPages ? "true" : "false"});
            properties.push_back({"VSM Coarse Minimum Caster Texels", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.virtualCoarseMinCasterTexels)});
            properties.push_back({"VSM Page Updates per Frame", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.virtualPageBudget)});
            properties.push_back({"VSM Triangle Budget per Frame", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.virtualTriangleBudget)});
            properties.push_back({"VSM Adaptive Triangle Budget", PropertyType::Bool, m_config.directionalShadowSettings.virtualAdaptiveBudget ? "true" : "false"});
            properties.push_back({"Shadow Cascade Count", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.cascadeCount)});
            properties.push_back({"Shadow Resolution", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.resolution)});
            properties.push_back({"Shadow Cascade Resolution Falloff", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.cascadeResolutionFalloff)});
            properties.push_back({"Shadow Distance (0 = Camera Far)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.maxDistance)});
            properties.push_back({"Shadow Caster Distance (0 = Shadow Distance)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.casterDistance)});
            properties.push_back({"Near Shadow Distance (0 = Auto)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.nearCascadeDistance)});
            properties.push_back({"Shadow Split Lambda", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.splitLambda)});
            properties.push_back({"Shadow Cascade Blend Distance", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.cascadeBlendDistance)});
            properties.push_back({"Shadow Softness (0 = Hard Shadows)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.softness)});
            properties.push_back({"Source Angle (degrees, 0 = Fixed Softness)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.sourceAngle)});
            properties.push_back({"Shadow Min Caster Texel Radius", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.minCasterTexelRadius)});
            properties.push_back({"Shadow Filter Enabled", PropertyType::Bool, m_config.directionalShadowSettings.screenSpaceFilterEnabled ? "true" : "false"});
            properties.push_back({"Shadow Filter Render Scale", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterRenderScale)});
            properties.push_back({"Shadow Filter Radius", PropertyType::Int, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterRadius)});
            properties.push_back({"Shadow Filter Depth Scale", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterDepthScale)});
            properties.push_back({"Shadow Filter Min Depth Scale", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterMinDepthScale)});
            properties.push_back({"Shadow Filter Normal Threshold", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterNormalThreshold)});
            properties.push_back({"Shadow Filter Normal Softness", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.screenSpaceFilterNormalSoftness)});
            properties.push_back({"Contact Shadow Length (0 = Off)", PropertyType::Float, std::to_string(m_config.directionalShadowSettings.contactShadowLength)});
            const auto &distant = m_config.directionalShadowSettings.distant;
            properties.push_back({"Distant Terrain Shadows", PropertyType::Bool, distant.terrain ? "true" : "false"});
            properties.push_back({"Distant Canopy Shadows", PropertyType::Bool, distant.canopy ? "true" : "false"});
            properties.push_back({"Canopy Density", PropertyType::Float, std::to_string(distant.canopyDensity)});
            properties.push_back({"Canopy Minimum Height", PropertyType::Float, std::to_string(distant.canopyMinHeight)});
            properties.push_back({"Canopy Sky Occlusion", PropertyType::Float, std::to_string(distant.canopySkyOcclusion)});
            properties.push_back({"Terrain Sky Occlusion", PropertyType::Float, std::to_string(distant.terrainSkyOcclusion)});
            properties.push_back({"Impostor Ground Shading", PropertyType::Float, std::to_string(distant.impostorGroundShading)});
            properties.push_back({"Distant Shadow Resolution", PropertyType::Int, std::to_string(distant.resolution)});
        }

        return properties;
    }

    void LightComponent::Deserialize(const std::vector<Property> &properties)
    {
        bool sawShadowMethod = false, sawSoftness = false, sawSourceAngle = false;
        for (const auto &property : properties)
        {
            if (property.name == "Color")
            {
                std::sscanf(property.value.c_str(), "%f,%f,%f", &m_config.color.x, &m_config.color.y, &m_config.color.z);
            }
            else if (property.name == "Intensity")
            {
                const float intensity = std::stof(property.value);
                m_config.intensity = std::isfinite(intensity) ? std::max(intensity, 0.0f) : 0.0f;
            }
            else if (property.name == "Inner Cone Angle (degrees)")
                m_config.spotCone.innerAngle = std::stof(property.value);
            else if (property.name == "Outer Cone Angle (degrees)")
                m_config.spotCone.outerAngle = std::stof(property.value);
            else if (property.name == "Source Radius")
                SetSourceShape(std::stof(property.value), m_config.sourceLength);
            else if (property.name == "Source Length")
                SetSourceShape(m_config.sourceRadius, std::stof(property.value));
            else if (property.name == "Source Width")
                SetRectSize(std::stof(property.value), m_config.sourceHeight);
            else if (property.name == "Source Height")
                SetRectSize(m_config.sourceWidth, std::stof(property.value));
            else if (property.name == "Range")
            {
                // Legacy scenes may contain Range, authored for the old falloff law: intensity determines the cutoff
                // unless "Range (0 = Auto)" limits it.
            }
            else if (property.name == "Range (0 = Auto)")
            {
                try { SetRangeLimit(std::stof(property.value)); }
                catch (const std::exception &) {}
            }
            else if (property.name == "CastsShadows")
            {
                m_config.castsShadows = (property.value == "true");
            }
            else if (property.name == "Traced Shadows")
            {
                m_config.tracedShadows = (property.value == "true");
            }
            else if (property.name == "IES Profile")
                SetProfile(property.value);
            else if (property.name == "Cookie")
                SetCookie(property.value);
            else if (property.name == "Light Channels")
            {
                try { SetLightChannels(std::uint8_t(std::clamp(std::stoi(property.value), 0, 255))); }
                catch (const std::exception &) {}
            }
            else if (property.name == "Use Profile Intensity")
                m_config.useProfileIntensity = ParseBool(property.value);
            else if (property.name == "Volumetric Scattering")
            {
                try { SetVolumetricScattering(std::stof(property.value)); }
                catch (const std::exception &) {}
            }
            else if (property.name == "Direction")
            {
                std::sscanf(property.value.c_str(), "%f,%f,%f", &m_config.direction.x, &m_config.direction.y, &m_config.direction.z);
            }
            else if (property.name == "LightType")
            {
                int type;
                std::sscanf(property.value.c_str(), "%d", &type);
                m_config.type = static_cast<LightType>(type);
            }
            else if (property.name == "Mode")
            {
                const int mode = std::atoi(property.value.c_str());
                m_config.bakeMode = mode >= 0 && mode <= static_cast<int>(render::LightBakeMode::Baked)
                    ? static_cast<render::LightBakeMode>(mode) : render::LightBakeMode::Realtime;
            }
            else if (property.name == "Static")
            {
                // Before light modes: a static light baked its bounce and stayed realtime, which is Mixed.
                m_config.bakeMode = property.value == "true" ? render::LightBakeMode::Mixed : render::LightBakeMode::Realtime;
            }
            else if (property.name == "Shadow Distance (0 = Camera Far)")
            {
                m_config.directionalShadowSettings.maxDistance = std::stof(property.value);
            }
            else if (property.name == "Shadow Caster Distance (0 = Shadow Distance)")
            {
                m_config.directionalShadowSettings.casterDistance = std::max(std::stof(property.value), 0.0f);
            }
            else if (property.name == "Near Shadow Distance (0 = Auto)")
            {
                m_config.directionalShadowSettings.nearCascadeDistance = std::max(std::stof(property.value), 0.0f);
            }
            else if (property.name == "Shadow Method")
            {
                sawShadowMethod = true;
                m_config.directionalShadowSettings.method = property.value == "1"
                    ? render::ShadowMethod::Virtual : render::ShadowMethod::Cascaded;
            }
            else if (property.name == "VSM Cluster Culling")
                m_config.directionalShadowSettings.virtualClusterCulling = property.value == "true";
            else if (property.name == "VSM Pool Pages")
                m_config.directionalShadowSettings.virtualPoolPages = std::clamp(std::stoi(property.value), 256, 1024);
            else if (property.name == "VSM Spotlight Resolution")
                m_config.directionalShadowSettings.virtualSpotResolution = std::clamp(std::stoi(property.value), 512, 2048);
            else if (property.name == "VSM Maximum Page Age")
                m_config.directionalShadowSettings.virtualMaxPageAge = std::clamp(std::stoi(property.value), 1, 120);
            else if (property.name == "VSM Allow Oversized Pages")
                m_config.directionalShadowSettings.virtualAllowOversizedPages = property.value == "true";
            else if (property.name == "VSM Coarse Minimum Caster Texels")
                m_config.directionalShadowSettings.virtualCoarseMinCasterTexels = std::clamp(std::stof(property.value), 0.0f, 4.0f);
            else if (property.name == "VSM Page Updates per Frame")
            {
                m_config.directionalShadowSettings.virtualPageBudget = std::clamp(std::stoi(property.value), 1, 1024);
            }
            else if (property.name == "VSM Triangle Budget per Frame")
            {
                m_config.directionalShadowSettings.virtualTriangleBudget = std::clamp(std::stoi(property.value), 1, 16000000);
            }
            else if (property.name == "VSM Adaptive Triangle Budget")
                m_config.directionalShadowSettings.virtualAdaptiveBudget = property.value == "true";
            else if (property.name == "Shadow Cascade Count")
            {
                m_config.directionalShadowSettings.cascadeCount = ClampCascadeCount(std::stoi(property.value));
            }
            else if (property.name == "Shadow Resolution")
            {
                m_config.directionalShadowSettings.resolution = std::max(std::stoi(property.value), 256);
            }
            else if (property.name == "Shadow Cascade Resolution Falloff")
            {
                m_config.directionalShadowSettings.cascadeResolutionFalloff = std::clamp(std::stof(property.value), 0.25f, 1.0f);
            }
            else if (property.name == "Shadow Split Lambda")
            {
                m_config.directionalShadowSettings.splitLambda = std::clamp(std::stof(property.value), 0.0f, 1.0f);
            }
            else if (property.name == "Shadow Cascade Blend Distance")
            {
                m_config.directionalShadowSettings.cascadeBlendDistance = std::max(std::stof(property.value), 0.0f);
            }
            else if (property.name == "Shadow Softness (0 = Hard Shadows)")
            {
                sawSoftness = true;
                m_config.directionalShadowSettings.softness = std::max(std::stof(property.value), 0.0f);
            }
            else if (property.name == "Source Angle (degrees, 0 = Fixed Softness)")
            {
                sawSourceAngle = true;
                const float angle = std::stof(property.value);
                m_config.directionalShadowSettings.sourceAngle =
                    std::isfinite(angle) ? std::clamp(angle, 0.0f, render::MaxShadowSourceAngle) : 0.0f;
            }
            else if (property.name == "Shadow Min Caster Texel Radius")
            {
                m_config.directionalShadowSettings.minCasterTexelRadius = std::max(std::stof(property.value), 0.0f);
            }
            else if (property.name == "Shadow Filter Enabled")
            {
                m_config.directionalShadowSettings.screenSpaceFilterEnabled = ParseBool(property.value);
            }
            else if (property.name == "Shadow Filter Render Scale")
            {
                m_config.directionalShadowSettings.screenSpaceFilterRenderScale = std::clamp(std::stof(property.value), 0.25f, 1.0f);
            }
            else if (property.name == "Shadow Filter Radius")
            {
                m_config.directionalShadowSettings.screenSpaceFilterRadius = std::clamp(std::stoi(property.value), 0, 4);
            }
            else if (property.name == "Shadow Filter Depth Scale")
            {
                m_config.directionalShadowSettings.screenSpaceFilterDepthScale = std::clamp(std::stof(property.value), 0.0f, 0.25f);
            }
            else if (property.name == "Shadow Filter Min Depth Scale")
            {
                m_config.directionalShadowSettings.screenSpaceFilterMinDepthScale = std::clamp(std::stof(property.value), 0.001f, 2.0f);
            }
            else if (property.name == "Shadow Filter Normal Threshold")
            {
                m_config.directionalShadowSettings.screenSpaceFilterNormalThreshold = std::clamp(std::stof(property.value), -1.0f, 1.0f);
            }
            else if (property.name == "Shadow Filter Normal Softness")
            {
                m_config.directionalShadowSettings.screenSpaceFilterNormalSoftness = std::clamp(std::stof(property.value), 0.001f, 1.0f);
            }
            else if (property.name == "Distant Terrain Shadows")
                m_config.directionalShadowSettings.distant.terrain = ParseBool(property.value);
            else if (property.name == "Distant Canopy Shadows")
                m_config.directionalShadowSettings.distant.canopy = ParseBool(property.value);
            else if (property.name == "Canopy Density")
                m_config.directionalShadowSettings.distant.canopyDensity = std::stof(property.value);
            else if (property.name == "Canopy Minimum Height")
                m_config.directionalShadowSettings.distant.canopyMinHeight = std::stof(property.value);
            else if (property.name == "Canopy Sky Occlusion")
                m_config.directionalShadowSettings.distant.canopySkyOcclusion = std::stof(property.value);
            else if (property.name == "Terrain Sky Occlusion")
                m_config.directionalShadowSettings.distant.terrainSkyOcclusion = std::stof(property.value);
            else if (property.name == "Impostor Ground Shading")
                m_config.directionalShadowSettings.distant.impostorGroundShading = std::stof(property.value);
            else if (property.name == "Distant Shadow Resolution")
                m_config.directionalShadowSettings.distant.resolution = std::stoi(property.value);
            else if (property.name == "Contact Shadow Length (0 = Off)")
            {
                // One property for every type; the light type may be read after it.
                const float length = std::stof(property.value);
                m_config.directionalShadowSettings.contactShadowLength = std::isfinite(length) ? std::clamp(length, 0.0f, 2.0f) : 0.0f;
                SetContactShadowLength(length);
            }
        }
        // A whole light saved before source angles (its shadow method and softness, but no angle) keeps the fixed
        // softness it was authored with. Single-property updates (scripts, timelines) never carry both.
        if (sawShadowMethod && sawSoftness && !sawSourceAngle)
            m_config.directionalShadowSettings.sourceAngle = 0.0f;
        m_config.spotCone.Sanitize();
        m_config.directionalShadowSettings.distant = m_config.directionalShadowSettings.distant.Sanitized();
        // Every deserialized setting can change the light's shadows.
        MarkDirty();
    }

    void LightComponent::Update(float deltaTime)
    {
        (void)deltaTime;

        if (auto *owner = GetOwner())
        {
            const glm::vec3 previousPosition = m_config.position;
            const glm::vec3 previousDirection = m_config.direction;
            const glm::vec3 previousRight = m_config.right;

            m_config.position = owner->GetWorldPosition();

            // Derive forward from the composed transform instead of converting
            // its decomposed Euler angles back into a direction. Besides losing
            // roll, that round trip is ambiguous for hierarchical rotations and
            // can make a child light turn unexpectedly as its parent rotates.
            const glm::vec3 worldForward = -glm::vec3(owner->GetWorldTransform()[2]);
            if (glm::dot(worldForward, worldForward) > 0.000001f)
            {
                m_config.direction = glm::normalize(worldForward);
            }
            // Rect lights also need roll: their width runs along the transform's x axis.
            const glm::vec3 worldRight = glm::vec3(owner->GetWorldTransform()[0]);
            if (glm::dot(worldRight, worldRight) > 0.000001f)
            {
                m_config.right = glm::normalize(worldRight);
            }

            if (!ApproximatelyEqual(m_config.position, previousPosition) ||
                !ApproximatelyEqual(m_config.direction, previousDirection) ||
                !ApproximatelyEqual(m_config.right, previousRight))
            {
                MarkDirty();
            }
        }
    }
}
