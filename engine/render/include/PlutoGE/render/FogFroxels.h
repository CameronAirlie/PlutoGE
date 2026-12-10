#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace PlutoGE::render
{
    // The volumetric fog's froxel lighting volume (FogFroxels.slang, docs/dev/fog-froxels.md): fog lighting and
    // density variation evaluated once per froxel of a grid over the view and reused by every pixel's march, rather
    // than evaluated at every step of every pixel. Pure policy, no device: the grid, the per-frame jitter and when the
    // previous frame's volume may be reused.
    struct FogFroxelSettings
    {
        bool enabled = true;
        // Froxel width and height in pixels of the view the fog is rendered for.
        std::uint32_t tilePixels = 16;
        // Slices over the Shadow Detail Distance, spaced quadratically (finer near the camera).
        std::uint32_t slices = 64;
        // Share of the reprojected previous volume in each froxel, once that volume is valid; 0 disables reuse.
        float historyWeight = 0.9f;
        // The same for the local medium (fog volumes and light glow), whose lights and volumes move: a shorter history
        // so a carried torch's glow does not trail it.
        float mediumHistoryWeight = 0.6f;
        // Integrate the volume into a scattering volume (FogScattering.slang) on frames that draw transparent
        // surfaces, which read their camera-to-surface fog from it with one lookup. Off, they march the fog per pixel.
        bool scatteringVolume = true;
    };

    // `settings` with its grid's resolution scaled by `detail` along each axis: tiles 1 / detail times wider and
    // detail times as many slices, so 0.5 lights an eighth of the froxels. Quality tiers scale the grid this way
    // (GraphicsQuality::fogFroxelDetail); 1 or more, or an invalid detail, leaves it unchanged.
    [[nodiscard]] inline FogFroxelSettings ScaleFogFroxelDetail(FogFroxelSettings settings, float detail) noexcept
    {
        if (!(detail > 0.0f) || detail >= 1.0f) return settings;
        const auto tile = (std::max)(settings.tilePixels, 1u);
        settings.tilePixels = (std::max)(static_cast<std::uint32_t>(std::lround(static_cast<float>(tile) / detail)), tile);
        settings.slices = (std::max)(static_cast<std::uint32_t>(std::lround(static_cast<float>(settings.slices) * detail)), 1u);
        return settings;
    }

    struct FogFroxelGrid
    {
        std::uint32_t width = 0, height = 0, slices = 0;

        // The grid covering a view of the given size: ceil(size / tilePixels) froxels across, at least one.
        [[nodiscard]] static FogFroxelGrid For(std::uint32_t viewWidth, std::uint32_t viewHeight,
                                               const FogFroxelSettings &settings) noexcept
        {
            const auto tile = (std::max)(settings.tilePixels, 1u);
            return {(std::max)((viewWidth + tile - 1u) / tile, 1u), (std::max)((viewHeight + tile - 1u) / tile, 1u),
                    std::clamp(settings.slices, 1u, kMaxSlices)};
        }
        // The 2D atlas holding the grid: slices side by side.
        [[nodiscard]] std::uint32_t AtlasWidth() const noexcept { return width * slices; }
        [[nodiscard]] std::uint32_t AtlasHeight() const noexcept { return height; }
        // The grid at half the resolution on every axis, rounded up, over the same range: the fog's probe light volume
        // (FogFroxels.slang fogProbeLightLayout).
        [[nodiscard]] FogFroxelGrid Coarse() const noexcept
        {
            return {(width + 1u) / 2u, (height + 1u) / 2u, (slices + 1u) / 2u};
        }
        [[nodiscard]] bool operator==(const FogFroxelGrid &) const noexcept = default;

        // Keeps the atlas within common 2D texture limits.
        static constexpr std::uint32_t kMaxSlices = 128;
    };

    // Ray distance at the start of continuous slice coordinate `slice` (slice k spans [k, k + 1)), for slices spread
    // over `range`. Mirrors fogFroxelLayoutDistance in FogFroxelLayout.slang.
    [[nodiscard]] inline float FogFroxelSliceDistance(float slice, std::uint32_t slices, float range) noexcept
    {
        const float t = slice / static_cast<float>((std::max)(slices, 1u));
        return range * t * t;
    }

    // The fog's integrated scattering volume as its readers see it (FogScattering.slang): the froxel grid it is laid
    // out on and the ray distance its slices span. Absent (the default) when the frame has none, and readers march.
    struct FogScatteringLayout
    {
        FogFroxelGrid grid;
        float range = 0.0f;

        [[nodiscard]] bool Present() const noexcept
        {
            return range > 0.0f && grid.width > 0 && grid.height > 0 && grid.slices > 0;
        }
        // The shader's lanes (fogScatteringLanes): grid width, height and slices, and the range; all 0 when absent.
        [[nodiscard]] glm::vec4 Lanes() const noexcept
        {
            if (!Present()) return glm::vec4(0.0f);
            return {static_cast<float>(grid.width), static_cast<float>(grid.height), static_cast<float>(grid.slices),
                    range};
        }
    };

    // The point within each froxel lit in frame `frame`: Halton bases 2, 3 and 5 over a 16-frame cycle, in [0, 1).
    [[nodiscard]] inline glm::vec3 FogFroxelJitter(std::uint64_t frame) noexcept
    {
        const auto halton = [](std::uint32_t index, std::uint32_t base)
        {
            float result = 0.0f, fraction = 1.0f;
            for (; index > 0; index /= base)
            {
                fraction /= static_cast<float>(base);
                result += fraction * static_cast<float>(index % base);
            }
            return result;
        };
        const auto index = static_cast<std::uint32_t>(frame % 16u) + 1u;
        return {halton(index, 2), halton(index, 3), halton(index, 5)};
    }

    // The light reaching the medium, which the volume holds already applied. Gradual changes (a moving sun, drifting
    // clouds) converge through the history like any other; a step larger than kTolerance (a light switched, shadows,
    // cloud or terrain shadows toggled) discards it, so the fog does not fade between the two over several frames.
    struct FogFroxelLighting
    {
        glm::vec3 sunDirection{0.0f};
        glm::vec3 sunRadiance{0.0f};
        float ambient = 0.0f;
        // Mean extinction of each cloud occlusion volume (CloudOcclusionParameters::volumes w).
        glm::vec4 cloudExtinction{0.0f};
        bool shadows = false, cloudShadows = false, physicalSky = false;
        // Terrain sun occlusion on (SunOcclusion.h). Its gradual changes with the sun converge like the rest.
        // Fog volumes and glowing lights are not here: froxels inside those that moved, appeared or went away start
        // over by themselves (FogMediaMotion), so the rest of the volume keeps its history.
        bool terrainShadow = false;
        // The fog's sky light from the DDGI probes (FogProbeLighting.slang): whether a volume lights it this frame, and
        // the fog's Sky Occlusion and Shadow Sky Occlusion. The probes' own light changes gradually and converges.
        bool probeLighting = false;
        float skyOcclusion = 0.0f, shadowSkyOcclusion = 0.0f;

        static constexpr float kTolerance = 0.05f;
        // Two degrees.
        static constexpr float kDirectionCosine = 0.99939f;

        [[nodiscard]] bool Similar(const FogFroxelLighting &other) const noexcept
        {
            const auto close = [](float a, float b)
            { return std::abs(a - b) <= kTolerance * (std::max)(std::abs(a), std::abs(b)) + 1.0e-4f; };
            const auto closeVector = [&](auto a, auto b)
            {
                for (int component = 0; component < a.length(); ++component)
                    if (!close(a[component], b[component])) return false;
                return true;
            };
            const bool sameDirection = glm::dot(sunDirection, sunDirection) == 0.0f
                ? glm::dot(other.sunDirection, other.sunDirection) == 0.0f
                : glm::dot(glm::normalize(sunDirection), glm::normalize(other.sunDirection)) >= kDirectionCosine;
            return shadows == other.shadows && cloudShadows == other.cloudShadows && terrainShadow == other.terrainShadow &&
                   physicalSky == other.physicalSky && probeLighting == other.probeLighting && sameDirection &&
                   closeVector(sunRadiance, other.sunRadiance) && close(ambient, other.ambient) &&
                   closeVector(cloudExtinction, other.cloudExtinction) && close(skyOcclusion, other.skyOcclusion) &&
                   close(shadowSkyOcclusion, other.shadowSkyOcclusion);
        }
    };

    // Whether the previous frame's volume describes this frame's medium: the same grid, a similar fog appearance (the
    // fog packet's parameter lanes, excluding the noise's wind drift, which moves slowly enough to converge through)
    // and similar lighting (FogFroxelLighting).
    class FogFroxelHistory
    {
    public:
        static constexpr std::size_t kAppearanceLanes = 5;
        using Appearance = std::array<glm::vec4, kAppearanceLanes>;

        // Appearances within this relative step of each other converge through the history, so a script easing the
        // fog's density or colour keeps temporal reuse; larger steps (an edited setting, a toggled switch) discard it.
        static constexpr float kAppearanceTolerance = 0.02f;
        [[nodiscard]] static bool SimilarAppearance(const Appearance &a, const Appearance &b) noexcept
        {
            for (std::size_t lane = 0; lane < kAppearanceLanes; ++lane)
                for (int component = 0; component < 4; ++component)
                {
                    const float x = a[lane][component], y = b[lane][component];
                    if (std::abs(x - y) > kAppearanceTolerance * (std::max)(std::abs(x), std::abs(y)) + 1.0e-6f)
                        return false;
                }
            return true;
        }

        // Records this frame's volume; true when the previous one may be reprojected into it.
        bool Observe(const FogFroxelGrid &grid, const Appearance &appearance, const FogFroxelLighting &lighting) noexcept
        {
            const bool valid = m_valid && grid == m_grid && SimilarAppearance(appearance, m_appearance) &&
                               lighting.Similar(m_lighting);
            m_grid = grid;
            m_appearance = appearance;
            m_lighting = lighting;
            m_valid = true;
            return valid;
        }
        void Invalidate() noexcept { m_valid = false; }

    private:
        FogFroxelGrid m_grid;
        Appearance m_appearance{};
        FogFroxelLighting m_lighting;
        bool m_valid = false;
    };
}
