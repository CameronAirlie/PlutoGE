#include "PlutoGE/scene/components/IblCaptureComponent.h"

#include "PlutoGE/render/Texture.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <limits>

#include <glm/gtc/matrix_transform.hpp>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr int kMinCaptureResolution = 32;
        constexpr int kMaxCaptureResolution = 2048;

        glm::vec3 ParseVec3(const std::string &value, const glm::vec3 &fallback)
        {
            glm::vec3 parsed = fallback;
            std::sscanf(value.c_str(), "%f,%f,%f", &parsed.x, &parsed.y, &parsed.z);
            return parsed;
        }

        std::string SerializeVec3(const glm::vec3 &value)
        {
            return std::to_string(value.x) + "," + std::to_string(value.y) + "," + std::to_string(value.z);
        }

        std::string Base64Encode(const unsigned char *data, std::size_t size)
        {
            static constexpr char kAlphabet[] =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

            std::string encoded;
            encoded.reserve(((size + 2) / 3) * 4);
            for (std::size_t index = 0; index < size; index += 3)
            {
                const unsigned int octetA = data[index];
                const unsigned int octetB = index + 1 < size ? data[index + 1] : 0;
                const unsigned int octetC = index + 2 < size ? data[index + 2] : 0;
                const unsigned int triple = (octetA << 16) | (octetB << 8) | octetC;

                encoded.push_back(kAlphabet[(triple >> 18) & 0x3F]);
                encoded.push_back(kAlphabet[(triple >> 12) & 0x3F]);
                encoded.push_back(index + 1 < size ? kAlphabet[(triple >> 6) & 0x3F] : '=');
                encoded.push_back(index + 2 < size ? kAlphabet[triple & 0x3F] : '=');
            }

            return encoded;
        }

        int Base64DecodeValue(char character)
        {
            if (character >= 'A' && character <= 'Z')
                return character - 'A';
            if (character >= 'a' && character <= 'z')
                return character - 'a' + 26;
            if (character >= '0' && character <= '9')
                return character - '0' + 52;
            if (character == '+')
                return 62;
            if (character == '/')
                return 63;
            return -1;
        }

        std::vector<unsigned char> Base64Decode(const std::string &encoded)
        {
            std::vector<unsigned char> decoded;
            decoded.reserve((encoded.size() / 4) * 3);

            int values[4] = {};
            int valueCount = 0;
            for (const char character : encoded)
            {
                if (character == '=')
                {
                    values[valueCount++] = -2;
                }
                else
                {
                    const int value = Base64DecodeValue(character);
                    if (value < 0)
                    {
                        continue;
                    }
                    values[valueCount++] = value;
                }

                if (valueCount != 4)
                {
                    continue;
                }

                const int a = values[0] >= 0 ? values[0] : 0;
                const int b = values[1] >= 0 ? values[1] : 0;
                const int c = values[2] >= 0 ? values[2] : 0;
                const int d = values[3] >= 0 ? values[3] : 0;
                const unsigned int triple = (static_cast<unsigned int>(a) << 18) |
                                            (static_cast<unsigned int>(b) << 12) |
                                            (static_cast<unsigned int>(c) << 6) |
                                            static_cast<unsigned int>(d);

                decoded.push_back(static_cast<unsigned char>((triple >> 16) & 0xFF));
                if (values[2] != -2)
                {
                    decoded.push_back(static_cast<unsigned char>((triple >> 8) & 0xFF));
                }
                if (values[3] != -2)
                {
                    decoded.push_back(static_cast<unsigned char>(triple & 0xFF));
                }

                valueCount = 0;
            }

            return decoded;
        }

        void ExpandBounds(glm::vec3 &minBounds, glm::vec3 &maxBounds, const glm::vec3 &point)
        {
            minBounds = glm::min(minBounds, point);
            maxBounds = glm::max(maxBounds, point);
        }
    }

    void IblCaptureComponent::SetSize(const glm::vec3 &size)
    {
        m_size = glm::max(size, glm::vec3(0.0001f));
    }

    void IblCaptureComponent::SetIntensity(float intensity)
    {
        m_intensity = std::max(intensity, 0.0f);
    }

    void IblCaptureComponent::SetBlendDistance(float blendDistance)
    {
        m_blendDistance = std::max(blendDistance, 0.0f);
    }

    void IblCaptureComponent::SetResolution(int resolution)
    {
        const int clampedResolution = std::clamp(resolution, kMinCaptureResolution, kMaxCaptureResolution);
        if (m_resolution != clampedResolution)
        {
            m_resolution = clampedResolution;
            m_captureTexture.reset();
            m_capturePixels.clear();
            ++m_captureRevision;
            MarkDirty();
        }
    }

    void IblCaptureComponent::SetFacesPerFrame(int faces)
    {
        m_facesPerFrame = std::clamp(faces, 1, 6);
    }

    void IblCaptureComponent::SetFaceInterval(float seconds)
    {
        m_faceInterval = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 10.0f) : 0.0f;
    }

    void IblCaptureComponent::SetFarPlane(float farPlane)
    {
        const float clampedFarPlane = std::max(farPlane, 1.0f);
        if (m_farPlane != clampedFarPlane)
        {
            m_farPlane = clampedFarPlane;
            MarkDirty();
        }
    }

    void IblCaptureComponent::DiscardCaptureResult()
    {
        m_captureTexture.reset();
        m_capturePixels.clear();
        ++m_captureRevision;
        MarkDirty();
    }

    bool IblCaptureComponent::SetCapturePixels(std::span<const float> pixels)
    {
        std::unique_ptr<render::Texture> texture(render::Texture::CpuColorCubemap(m_resolution, pixels));
        if (!texture) return false;
        std::vector<float> retained(pixels.begin(), pixels.end());
        m_capturePixels = std::move(retained);
        m_captureTexture = std::move(texture);
        ++m_captureRevision;
        m_dirty = false;
        return true;
    }

    glm::mat4 IblCaptureComponent::GetVolumeTransform() const
    {
        const auto *owner = GetOwner();
        const glm::mat4 ownerTransform = owner ? owner->GetWorldTransform() : glm::mat4(1.0f);
        return ownerTransform * glm::scale(glm::mat4(1.0f), m_size);
    }

    IblCaptureVolume IblCaptureComponent::BuildCaptureVolume() const
    {
        const glm::mat4 volumeTransform = GetVolumeTransform();
        glm::vec3 minBounds(std::numeric_limits<float>::max());
        glm::vec3 maxBounds(-std::numeric_limits<float>::max());

        for (int cornerIndex = 0; cornerIndex < 8; ++cornerIndex)
        {
            const glm::vec3 localCorner(
                (cornerIndex & 1) ? 0.5f : -0.5f,
                (cornerIndex & 2) ? 0.5f : -0.5f,
                (cornerIndex & 4) ? 0.5f : -0.5f);
            ExpandBounds(minBounds, maxBounds, glm::vec3(volumeTransform * glm::vec4(localCorner, 1.0f)));
        }

        IblCaptureVolume volume{
            .origin = minBounds,
            .size = glm::max(maxBounds - minBounds, glm::vec3(0.0001f)),
            .environmentMapTexture = IsRealtime() ? nullptr : m_captureTexture.get(),
            .intensity = m_intensity,
            .blendDistance = m_blendDistance,
            .priority = m_priority,
            // A realtime capture is the live scene already: there is nothing to relight.
            .relightFromAmbient = m_relightFromAmbient && !IsRealtime(),
            .infiniteProjection = m_projection == Projection::Infinite,
        };
        if (IsRealtime())
        {
            IblCaptureVolume::Realtime realtime{.source = this,
                                                .center = glm::vec3(volumeTransform * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)),
                                                .resolution = m_resolution,
                                                .farPlane = m_farPlane,
                                                .facesPerFrame = m_facesPerFrame,
                                                .faceInterval = m_faceInterval};
            if (const auto *owner = GetOwner(); owner && m_excludeOwnHierarchy)
            {
                std::vector<const Entity *> pending{owner};
                while (!pending.empty())
                {
                    const auto *entity = pending.back();
                    pending.pop_back();
                    realtime.excludedEntities.push_back(entity->GetID());
                    for (const auto *child : entity->GetChildren())
                        pending.push_back(child);
                }
            }
            volume.realtime = std::move(realtime);
        }
        return volume;
    }

    void IblCaptureComponent::RecordAutomaticPlacement(const glm::vec3 &worldPosition, const glm::vec3 &size)
    {
        m_hasAutomaticPlacement = true;
        m_automaticPosition = worldPosition;
        m_automaticSize = glm::max(size, glm::vec3(0.0001f));
    }

    bool IblCaptureComponent::HasMovedFromAutomaticPlacement() const
    {
        if (!m_automaticallyPlaced || !m_hasAutomaticPlacement) return false;
        // Compare the full volume so moves, rotations, scaling and Size edits all count.
        const glm::mat4 placed = glm::translate(glm::mat4(1.0f), m_automaticPosition) * glm::scale(glm::mat4(1.0f), m_automaticSize);
        const glm::mat4 current = GetVolumeTransform();
        const float tolerance = 0.001f * std::max(1.0f, glm::length(m_automaticSize));
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 3; ++row)
                if (std::abs(current[column][row] - placed[column][row]) > tolerance) return true;
        return false;
    }

    bool IblCaptureComponent::RestoreAutomaticPlacement()
    {
        m_keepPlacement = false;
        auto *owner = GetOwner();
        if (!owner || !m_hasAutomaticPlacement) return false;
        const glm::mat4 world = glm::translate(glm::mat4(1.0f), m_automaticPosition);
        owner->SetLocalTransformMatrix(owner->GetParent() ? glm::inverse(owner->GetParent()->GetWorldTransform()) * world : world);
        SetSize(m_automaticSize);
        MarkDirty();
        return true;
    }

    std::vector<Property> IblCaptureComponent::Serialize() const
    {
        return MaterializeSharedProperties(SerializeShared());
    }

    std::vector<Property> IblCaptureComponent::SerializeForInspector() const
    {
        auto properties = SerializeEditableProperties();
        properties.push_back({"Automatically Placed", PropertyType::Bool, m_automaticallyPlaced ? "true" : "false"});
        properties.push_back({"Keep Placement", PropertyType::Bool, m_keepPlacement ? "true" : "false"});
        if (m_hasAutomaticPlacement)
        {
            properties.push_back({"Automatic Position", PropertyType::Vec3, SerializeVec3(m_automaticPosition)});
            properties.push_back({"Automatic Size", PropertyType::Vec3, SerializeVec3(m_automaticSize)});
        }
        return properties;
    }

    std::vector<Property> IblCaptureComponent::SerializeShared() const
    {
        auto properties = SerializeForInspector();
        Property capture{"Capture Pixels", PropertyType::String};
        capture.sharedValue = m_captureText.Get(m_captureRevision, [this]
        {
            return m_capturePixels.empty() ? std::string{}
                                           : Base64Encode(reinterpret_cast<const unsigned char *>(m_capturePixels.data()),
                                                          m_capturePixels.size() * sizeof(float));
        });
        properties.push_back(std::move(capture));
        return properties;
    }

    std::vector<Property> IblCaptureComponent::SerializeEditableProperties() const
    {
        return {
            {"Size", PropertyType::Vec3, SerializeVec3(m_size)},
            {"Intensity", PropertyType::Float, std::to_string(m_intensity)},
            {"Blend Distance", PropertyType::Float, std::to_string(m_blendDistance)},
            {"Priority", PropertyType::Int, std::to_string(m_priority)},
            {"Resolution", PropertyType::Int, std::to_string(m_resolution)},
            {"Far Plane", PropertyType::Float, std::to_string(m_farPlane)},
            {"Relight From Ambient Volume", PropertyType::Bool, m_relightFromAmbient ? "true" : "false"},
            {"Update Mode", PropertyType::Enum, std::to_string(static_cast<int>(m_updateMode)), {"Baked", "Realtime"}},
            {"Projection", PropertyType::Enum, std::to_string(static_cast<int>(m_projection)), {"Box", "Infinite"}},
            {"Faces Per Frame", PropertyType::Int, std::to_string(m_facesPerFrame)},
            {"Face Interval", PropertyType::Float, std::to_string(m_faceInterval)},
            {"Exclude Own Hierarchy", PropertyType::Bool, m_excludeOwnHierarchy ? "true" : "false"},
            {"Dirty", PropertyType::Bool, m_dirty ? "true" : "false"},
        };
    }

    void IblCaptureComponent::Deserialize(const std::vector<Property> &properties)
    {
        for (const auto &property : properties)
        {
            if (property.name == "Automatically Placed") m_automaticallyPlaced = property.value == "true";
            else if (property.name == "Keep Placement") m_keepPlacement = property.value == "true";
            else if (property.name == "Automatic Position")
            {
                m_automaticPosition = ParseVec3(property.value, m_automaticPosition);
                m_hasAutomaticPlacement = true;
            }
            else if (property.name == "Automatic Size")
            {
                m_automaticSize = glm::max(ParseVec3(property.value, m_automaticSize), glm::vec3(0.0001f));
                m_hasAutomaticPlacement = true;
            }
            else if (property.name == "Size")
            {
                SetSize(ParseVec3(property.value, m_size));
            }
            else if (property.name == "Intensity")
            {
                SetIntensity(std::stof(property.value));
            }
            else if (property.name == "Blend Distance")
            {
                SetBlendDistance(std::stof(property.value));
            }
            else if (property.name == "Priority")
            {
                SetPriority(std::stoi(property.value));
            }
            else if (property.name == "Resolution")
            {
                SetResolution(std::stoi(property.value));
            }
            else if (property.name == "Far Plane")
            {
                SetFarPlane(std::stof(property.value));
            }
            else if (property.name == "Relight From Ambient Volume")
            {
                m_relightFromAmbient = property.value == "true";
            }
            else if (property.name == "Update Mode")
            {
                m_updateMode = std::stoi(property.value) == 1 ? UpdateMode::Realtime : UpdateMode::Baked;
            }
            else if (property.name == "Projection")
            {
                m_projection = std::stoi(property.value) == 1 ? Projection::Infinite : Projection::Box;
            }
            else if (property.name == "Faces Per Frame")
            {
                SetFacesPerFrame(std::stoi(property.value));
            }
            else if (property.name == "Face Interval")
            {
                SetFaceInterval(std::stof(property.value));
            }
            else if (property.name == "Exclude Own Hierarchy")
            {
                m_excludeOwnHierarchy = property.value == "true";
            }
            else if (property.name == "Dirty")
            {
                m_dirty = property.value == "true";
            }
            else if (property.name == "Capture Pixels")
            {
                const auto decoded = Base64Decode(property.Text());
                const std::size_t facePixelCount = static_cast<std::size_t>(m_resolution) *
                                                   static_cast<std::size_t>(m_resolution) * 4;
                const std::size_t expectedByteCount = facePixelCount * 6 * sizeof(float);
                if (decoded.size() == expectedByteCount)
                {
                    m_capturePixels.resize(facePixelCount * 6);
                    std::memcpy(m_capturePixels.data(), decoded.data(), decoded.size());
                    SetCapturePixels(m_capturePixels);
                    m_dirty = false;
                }
            }
        }
    }

    void IblCaptureComponent::Update(float deltaTime)
    {
        (void)deltaTime;

        if (!IsEnabled() || (!m_captureTexture && !IsRealtime()))
        {
            return;
        }

        auto *owner = GetOwner();
        auto *scene = owner ? owner->GetScene() : nullptr;
        if (!scene)
        {
            return;
        }

        scene->AddIblCaptureVolume(BuildCaptureVolume());
    }
}
