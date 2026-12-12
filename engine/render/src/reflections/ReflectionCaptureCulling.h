#pragma once

#include "../DirectionalShadowReach.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RenderCommand.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace PlutoGE::render
{
    // Which of a scene's commands matter to one cube face of a realtime reflection capture: those inside its 90 degree
    // view and far plane, and large enough to cover a texel of its small image. Commands without usable bounds, and
    // ones whose material displaces vertices past them, are always kept.
    class ReflectionCaptureFaceCulling
    {
    public:
        // Texels an object's bounds span before a face draws it, and before its shadow is worth rendering.
        static constexpr float MinDrawnTexels = 1.0f, MinShadowTexels = 3.0f;

        ReflectionCaptureFaceCulling(const glm::vec3 &center, const glm::vec3 &direction, const glm::vec3 &up, float farPlane,
                                     std::uint32_t resolution)
            : m_center(center), m_direction(direction), m_up(up), m_side(glm::cross(direction, up)), m_farPlane(farPlane),
              m_resolution(static_cast<float>(resolution))
        {
        }

        [[nodiscard]] bool Draws(const RenderCommand &command) const
        {
            const auto &bounds = command.worldBounds;
            if (Unbounded(command))
                return true;
            const glm::vec3 offset = bounds.center - m_center;
            const float distance = glm::length(offset), nearest = distance - bounds.radius;
            if (nearest > m_farPlane || (!command.instanceModels && nearest > command.maxDrawDistance))
                return false;
            if (nearest <= 0.0f)
                return true;
            // The four side planes of a 90 degree frustum stand at 45 degrees to its axis.
            const float depth = glm::dot(offset, m_direction);
            const float lateral = std::max(std::abs(glm::dot(offset, m_up)), std::abs(glm::dot(offset, m_side)));
            return (lateral - depth) * 0.70710678f <= bounds.radius && Texels(bounds.radius, distance) >= MinDrawnTexels;
        }

        // `reach` is where casters can shadow what the capture sees; empty when it has no safe bound.
        [[nodiscard]] bool Shadows(const RenderCommand &command, const std::optional<DirectionalShadowReach> &reach) const
        {
            if (!command.castsShadow)
                return false;
            const auto &bounds = command.worldBounds;
            if (Unbounded(command))
                return true;
            const float distance = glm::length(bounds.center - m_center);
            return (!reach || reach->Contains(bounds.center, bounds.radius)) &&
                   distance - bounds.radius <= command.maxShadowDistance &&
                   (distance <= bounds.radius || Texels(bounds.radius, distance) >= MinShadowTexels);
        }

    private:
        static bool Unbounded(const RenderCommand &command)
        {
            const auto &bounds = command.worldBounds;
            if (!(bounds.radius > 0.0f) || !std::isfinite(bounds.radius))
                return true;
            const auto *graph = command.material ? command.material->ReadConfig().shaderGraphProgram.get() : nullptr;
            return graph && graph->data.header.z > 0;
        }
        // The diameter of a sphere at `distance` in a 90 degree face `m_resolution` texels wide.
        [[nodiscard]] float Texels(float radius, float distance) const { return radius / distance * m_resolution; }

        glm::vec3 m_center, m_direction, m_up, m_side;
        float m_farPlane, m_resolution;
    };
}
