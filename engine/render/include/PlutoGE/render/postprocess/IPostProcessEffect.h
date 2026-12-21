#pragma once

#include <string>
#include <vector>
#include <cstdint>

namespace PlutoGE::render
{
    enum class PostProcessParameterType
    {
        Float,
        Int,
        String,
        Bool,
        Enum,
        Color,
    };

    struct PostProcessParameter
    {
        std::string name;
        PostProcessParameterType type = PostProcessParameterType::String;
        std::string value;
        std::vector<std::string> enumOptions;

        bool operator==(const PostProcessParameter &) const = default;
    };

    // How editors present one parameter. Kept apart from PostProcessParameter so it is never serialized or compared.
    struct PostProcessParameterInfo
    {
        std::string name;
        // Parameters sharing a group sit under one heading; consecutive parameters should share it.
        std::string group;
        std::string tooltip;
        // A String parameter holding a texture asset reference: editors offer a texture picker, whose empty choice
        // is the effect's built-in default.
        bool textureAsset = false;
    };

    class IPostProcessEffect
    {
    public:
        virtual ~IPostProcessEffect() = default;

        virtual std::string GetTypeName() const = 0;
        virtual std::string GetDisplayName() const { return GetTypeName(); }
        virtual std::vector<PostProcessParameter> GetParameters() const { return {}; }
        virtual void SetParameters(const std::vector<PostProcessParameter> &parameters) {}
        // Read-only facts editors show beneath the parameters, such as the cost and memory the current settings
        // imply, or caveats. Not serialized.
        virtual std::vector<std::string> GetSummary() const { return {}; }
        // Headings and tooltips for editors, by parameter name. Parameters without an entry show ungrouped.
        virtual std::vector<PostProcessParameterInfo> GetParameterInfo() const { return {}; }

        // Route external configuration changes through this wrapper so render
        // passes can detect them without rebuilding and serializing every
        // effect's parameter list on every frame.
        void ApplyParameters(const std::vector<PostProcessParameter> &parameters)
        {
            SetParameters(parameters);
            ++m_configurationRevision;
        }

        std::uint64_t GetConfigurationRevision() const { return m_configurationRevision; }

        bool IsEnabled() const { return m_isEnabled; }
        void SetEnabled(bool enabled)
        {
            if (m_isEnabled == enabled)
                return;
            m_isEnabled = enabled;
            ++m_configurationRevision;
        }

    private:
        bool m_isEnabled = true;
        std::uint64_t m_configurationRevision = 0;
    };
}
