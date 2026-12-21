#include "LightmapBake.h"

#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/SkyIrradiance.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/components/MeshComponent.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <bit>
#include <thread>
#include <cmath>
#include <map>
#include <numeric>
#include <tuple>

namespace PlutoGE::scene::lightmap
{
    namespace
    {
        constexpr float kPi = 3.14159265358979f;
        // Texels a draw gets at least along each side, so a tiny prop still has a gradient.
        constexpr std::uint32_t kMinTargetTexels = 4;

        glm::vec2 TriangleUv(const bake::BakeTriangle &triangle, int corner) { return triangle.lightmapUvs[corner]; }

        double UvArea(const bake::BakeTriangle &triangle)
        {
            const glm::dvec2 a = TriangleUv(triangle, 0), b = TriangleUv(triangle, 1), c = TriangleUv(triangle, 2);
            return 0.5 * std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x));
        }

        // The share of a draw's lightmap UV coverage where two or more of its triangles lie on the same spot: its UVs
        // rasterised at kUvOverlapGrid cells across their bounds, a cell counted where its centre is strictly inside a
        // triangle (so triangles sharing an edge never both count).
        double LightmapUvOverlapShare(const std::vector<bake::BakeTriangle> &triangles, const std::vector<std::uint32_t> &indices,
                                      glm::vec2 uvMin, glm::vec2 uvMax)
        {
            constexpr int kUvOverlapGrid = 128;
            const glm::dvec2 origin(uvMin), extent = glm::max(glm::dvec2(uvMax) - origin, glm::dvec2(1.0e-9));
            std::vector<std::uint8_t> counts(std::size_t(kUvOverlapGrid) * kUvOverlapGrid, 0);
            for (const auto index : indices)
            {
                glm::dvec2 p[3];
                for (int corner = 0; corner < 3; ++corner)
                    p[corner] = (glm::dvec2(TriangleUv(triangles[index], corner)) - origin) / extent * double(kUvOverlapGrid);
                const double area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
                if (std::abs(area) < 1.0e-12)
                    continue;
                const auto lo = glm::max(glm::ivec2(glm::floor(glm::min(p[0], glm::min(p[1], p[2])))), glm::ivec2(0));
                const auto hi = glm::min(glm::ivec2(glm::ceil(glm::max(p[0], glm::max(p[1], p[2])))), glm::ivec2(kUvOverlapGrid));
                for (int y = lo.y; y < hi.y; ++y)
                    for (int x = lo.x; x < hi.x; ++x)
                    {
                        const glm::dvec2 c(x + 0.5, y + 0.5);
                        const double b0 = ((p[1].x - c.x) * (p[2].y - c.y) - (p[1].y - c.y) * (p[2].x - c.x)) / area;
                        const double b1 = ((p[2].x - c.x) * (p[0].y - c.y) - (p[2].y - c.y) * (p[0].x - c.x)) / area;
                        const double b2 = 1.0 - b0 - b1;
                        if (b0 > 1.0e-9 && b1 > 1.0e-9 && b2 > 1.0e-9)
                        {
                            auto &count = counts[std::size_t(y) * kUvOverlapGrid + x];
                            count = std::uint8_t(std::min(count + 1, 255));
                        }
                    }
            }
            std::size_t covered = 0, overlapped = 0;
            for (const auto count : counts)
            {
                covered += count > 0;
                overlapped += count > 1;
            }
            return covered == 0 ? 0.0 : double(overlapped) / double(covered);
        }

        double WorldArea(const bake::BakeTriangle &triangle)
        {
            return 0.5 * glm::length(glm::cross(glm::dvec3(triangle.worldPositions[1] - triangle.worldPositions[0]),
                                                glm::dvec3(triangle.worldPositions[2] - triangle.worldPositions[0])));
        }

        // Deterministic per-texel sequences: a Hammersley set rotated by a hash of the texel (Cranley-Patterson), so
        // neighbouring texels see decorrelated, well-stratified directions and rebakes are identical.
        std::uint32_t Hash(std::uint32_t value)
        {
            value ^= value >> 16; value *= 0x7feb352du;
            value ^= value >> 15; value *= 0x846ca68bu;
            value ^= value >> 16;
            return value;
        }
        float RadicalInverse(std::uint32_t bits)
        {
            bits = (bits << 16u) | (bits >> 16u);
            bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
            bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
            bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
            bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
            return float(bits) * 2.3283064365386963e-10f;
        }
        float Unit(std::uint32_t value) { return float(Hash(value) >> 8) / float(1u << 24); }

        float Luminance(const glm::vec3 &value) { return glm::dot(value, glm::vec3(0.2126f, 0.7152f, 0.0722f)); }

        // The variance of a mean of `count` samples, from their sum and sum of squares.
        float SampleMeanVariance(double sum, double squares, std::size_t count)
        {
            if (count < 2)
                return 0.0f;
            const double n = double(count), mean = sum / n;
            return float(std::max(squares / n - mean * mean, 0.0) / (n - 1.0));
        }

        glm::vec3 CosineDirection(const glm::vec3 &normal, float u, float v)
        {
            glm::vec3 tangent, bitangent;
            bake::BuildTangentBasis(normal, tangent, bitangent);
            const float radius = std::sqrt(u);
            const float angle = 2.0f * kPi * v;
            return glm::normalize(tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle)) +
                                  normal * std::sqrt(std::max(0.0f, 1.0f - u)));
        }

        struct Texel
        {
            glm::vec3 position{0.0f};
            glm::vec3 normal{0.0f};          // shading
            glm::vec3 geometricNormal{0.0f};
            float rayEpsilon = 0.0f;
            float footprint = 0.0f;           // metres a texel spans on its triangle (the side of a square of its area)
            int target = -1;                  // covered texels only
        };

        // Light reaching a texel and where it comes from: radiance, and the luminance-weighted sum of its directions
        // (render::LightmapEncoding::Directionality divides it by the luminance). Denoised as one value, so the
        // direction is filtered with exactly the weights its light is.
        struct DirectionalLight
        {
            glm::vec3 radiance{0.0f};
            glm::vec3 direction{0.0f};

            DirectionalLight() = default;
            explicit DirectionalLight(float value) : radiance(value), direction(value) {}
            DirectionalLight(const glm::vec3 &radiance, const glm::vec3 &direction) : radiance(radiance), direction(direction) {}
            DirectionalLight &operator+=(const DirectionalLight &other)
            {
                radiance += other.radiance;
                direction += other.direction;
                return *this;
            }
            friend DirectionalLight operator*(const DirectionalLight &light, float scale)
            {
                return {light.radiance * scale, light.direction * scale};
            }
            friend DirectionalLight operator/(const DirectionalLight &light, float scale)
            {
                return {light.radiance / scale, light.direction / scale};
            }
        };

        // The Directionality texel (render::LightmapEncoding::Directionality) for `light` baked at `normal`.
        glm::vec4 DirectionalityTexel(const DirectionalLight &light, const glm::vec3 &normal)
        {
            const float luminance = Luminance(light.radiance);
            glm::vec3 direction = luminance > 1.0e-6f ? light.direction / luminance : glm::vec3(0.0f);
            const float length = glm::length(direction);
            if (length > 1.0f)
                direction /= length;
            return {direction, 0.5f + 0.5f * glm::dot(normal, direction)};
        }

        struct Surface
        {
            glm::vec3 albedo{0.0f};
            glm::vec3 emission{0.0f}; // radiance
            bool unlit = false;       // shader graph surfaces that output their colour as radiance
        };

        Surface SampleSurface(const bake::BakeTriangle &triangle, const glm::vec3 &barycentric, const bake::TextureCache &textures)
        {
            Surface surface;
            surface.albedo = bake::SampleTriangleAlbedo(triangle, barycentric, textures);
            // As the probe bake: emission is tinted by the albedo.
            surface.emission = triangle.graphMaterial->emission * surface.albedo;
            if (triangle.graphMaterial->shaderGraphProgram)
            {
                const auto graph = bake::SampleBakeGraph(triangle, barycentric);
                if (triangle.graphMaterial->shaderGraphProgram->data.header.y != 0)
                {
                    surface.unlit = true;
                    surface.emission = glm::vec3(graph.color);
                }
                surface.emission += graph.emission;
            }
            return surface;
        }

        class Integrator
        {
        public:
            explicit Integrator(const LightmapBakeInput &input)
                : m_input(input), m_skyDirections(bake::GenerateSphereDirections(input.settings.skyVisibilitySamples))
            {
            }

            // Mean radiance (irradiance / pi) arriving along one path, after up to `bounces` surface interactions.
            glm::vec3 TracePath(glm::vec3 origin, glm::vec3 direction, std::uint32_t seed) const
            {
                const auto &triangles = *m_input.triangles;
                glm::vec3 radiance(0.0f), throughput(1.0f);
                const int bounces = m_input.settings.bounces;
                const float strength = m_input.settings.bounceStrength;
                for (int depth = 0;; ++depth)
                {
                    const auto hit = bake::TraceScene(origin, direction, std::numeric_limits<float>::max(), triangles,
                                                      *m_input.acceleration, m_input.textures);
                    if (!hit)
                    {
                        radiance += throughput * m_input.environment->Radiance(direction);
                        break;
                    }
                    if (depth >= bounces)
                        break;
                    const auto &triangle = triangles[hit->triangleIndex];
                    const glm::vec3 geometric = bake::ComputeTriangleNormal(triangle);
                    // The far side of a closed surface is inside geometry: no light comes from there.
                    if (glm::dot(geometric, direction) > 0.0f)
                        break;
                    const glm::vec3 position = triangle.worldPositions[0] * hit->barycentric.x +
                                               triangle.worldPositions[1] * hit->barycentric.y +
                                               triangle.worldPositions[2] * hit->barycentric.z;
                    glm::vec3 shading = bake::ResolveInterpolatedNormal(triangle, hit->barycentric);
                    if (glm::dot(shading, geometric) < 0.0f)
                        shading = geometric;
                    const auto surface = SampleSurface(triangle, hit->barycentric, *m_input.textures);
                    const float epsilon = bake::ResolveRayEpsilon(triangle);
                    glm::vec3 outgoing = surface.emission;
                    if (!surface.unlit)
                    {
                        const glm::vec3 irradiance = bake::EvaluateStaticLightIrradiance(
                            position, shading, geometric, epsilon, *m_input.lights, triangles, *m_input.acceleration,
                            *m_input.textures, 1, true);
                        outgoing += surface.albedo * irradiance / kPi;
                    }
                    radiance += throughput * strength * outgoing;
                    if (surface.unlit || depth + 1 >= bounces)
                        break;
                    throughput *= surface.albedo * strength;
                    if (std::max({throughput.r, throughput.g, throughput.b}) < 0.001f)
                        break;
                    origin = position + geometric * epsilon;
                    const std::uint32_t next = seed * 2654435761u + std::uint32_t(depth) * 40503u;
                    direction = CosineDirection(shading, Unit(next), Unit(next ^ 0x9e3779b9u));
                }
                return radiance;
            }

            struct Result
            {
                DirectionalLight direct;
                DirectionalLight indirect;
                float shadowMask = 1.0f;
                glm::vec4 skyVisibility{0.0f, 0.0f, 0.0f, 1.0f}; // LightmapEncoding::SkyVisibility
                // Sampling variance of the estimates (per-sample spread / sample count) of what the denoiser compares:
                // the indirect light's luminance and the sky visibility seen along the texel's normal.
                float indirectVariance = 0.0f;
                float skyVariance = 0.0f;
            };

            [[nodiscard]] bool BakesSkyVisibility() const noexcept { return !m_skyDirections.empty(); }
            [[nodiscard]] bool KeepsDirection() const noexcept
            {
                return m_input.settings.directionality == render::LightmapDirectionality::DominantDirection;
            }

            // The share of the sky a texel sees by direction (SkyVisibilityAccumulator), from rays spread evenly over
            // the sphere as the probes trace them: those below the surface are blocked by it. The direction set turns
            // per texel, so its pattern becomes noise the denoiser removes rather than bands.
            glm::vec4 IntegrateSkyVisibility(const Texel &texel, const glm::vec3 &origin, std::uint32_t texelIndex,
                                             float &variance) const
            {
                const std::uint32_t seed = Hash(texelIndex * 7919u + 17u);
                const glm::vec3 axis = glm::normalize(glm::vec3(Unit(seed), Unit(seed ^ 0x51ed27u), Unit(seed ^ 0x2c1b3cu)) - 0.5f +
                                                      glm::vec3(1.0e-4f));
                const glm::mat3 rotation = glm::mat3(glm::rotate(glm::mat4(1.0f), 6.2831853f * Unit(seed ^ 0x9e37u), axis));
                render::SkyVisibilityAccumulator sky;
                // Each ray's share of the visibility along the normal (SkyVisibilityAccumulator: 1 + 2 cos per visible ray).
                double sum = 0.0, squares = 0.0;
                for (const auto &base : m_skyDirections)
                {
                    const glm::vec3 direction = rotation * base;
                    if (glm::dot(direction, texel.geometricNormal) <= 0.0f)
                    {
                        sky.Add(direction, false);
                        continue;
                    }
                    const bool visible = !bake::TraceOcclusion(origin, direction, std::numeric_limits<float>::max(),
                                                               *m_input.triangles, *m_input.acceleration, m_input.textures);
                    sky.Add(direction, visible);
                    if (visible)
                    {
                        const double share = 1.0 + 2.0 * double(glm::dot(direction, texel.normal));
                        sum += share;
                        squares += share * share;
                    }
                }
                variance = SampleMeanVariance(sum, squares, m_skyDirections.size());
                return sky.Result();
            }

            Result Integrate(const Texel &texel, std::uint32_t texelIndex) const
            {
                Result result;
                const auto &settings = m_input.settings;
                const auto &lights = *m_input.lights;
                const glm::vec3 origin = texel.position + texel.geometricNormal * texel.rayEpsilon;
                if (BakesSkyVisibility())
                    result.skyVisibility = IntegrateSkyVisibility(texel, origin, texelIndex, result.skyVariance);
                for (std::size_t index = 0; index < lights.size(); ++index)
                {
                    const auto &light = lights[index];
                    if (light.mode == render::LightBakeMode::Baked)
                    {
                        // EvaluateBakeLight, with shadow rays over the texel's footprint (anti-aliased edges).
                        const auto path = bake::ResolveBakeLightPath(light, texel.position, texel.rayEpsilon);
                        const float ndotl = glm::max(glm::dot(texel.normal, path.direction), 0.0f);
                        if (ndotl > 0.0f && path.attenuation > 0.0f)
                        {
                            const float visibility = bake::TraceBakeTexelLightVisibility(light, texel.position,
                                texel.geometricNormal, texel.rayEpsilon, texel.footprint, *m_input.triangles,
                                *m_input.acceleration, *m_input.textures, settings.directShadowSamples, false);
                            const glm::vec3 radiance = light.color * (light.intensity * path.attenuation * ndotl) * visibility / kPi;
                            result.direct.radiance += radiance;
                            if (KeepsDirection())
                                result.direct.direction += Luminance(radiance) * path.direction;
                        }
                    }
                    if (static_cast<int>(index) == m_input.shadowMaskLight)
                        // Regardless of N.L: the renderer's own shading handles the side facing away. Over the texel's
                        // footprint, so the mask's edges are anti-aliased.
                        result.shadowMask = bake::TraceBakeTexelLightVisibility(light, texel.position, texel.geometricNormal,
                            texel.rayEpsilon, texel.footprint, *m_input.triangles, *m_input.acceleration, *m_input.textures,
                            settings.directShadowSamples, false);
                }
                const int samples = settings.indirectSamples;
                if (samples > 0)
                {
                    const std::uint32_t seed = Hash(texelIndex * 9781u + 1u);
                    const float rotateU = Unit(seed), rotateV = Unit(seed ^ 0x68bc21ebu);
                    DirectionalLight sum;
                    double luminanceSquares = 0.0;
                    for (int sample = 0; sample < samples; ++sample)
                    {
                        const float u = std::fmod((float(sample) + 0.5f) / float(samples) + rotateU, 1.0f);
                        const float v = std::fmod(RadicalInverse(std::uint32_t(sample)) + rotateV, 1.0f);
                        const glm::vec3 direction = CosineDirection(texel.normal, u, v);
                        // A direction under the triangle's plane would start inside the surface.
                        if (glm::dot(direction, texel.geometricNormal) <= 0.0f)
                            continue;
                        const glm::vec3 radiance = TracePath(origin, direction, seed + std::uint32_t(sample) * 7919u);
                        const float luminance = Luminance(radiance);
                        sum.radiance += radiance;
                        if (KeepsDirection())
                            sum.direction += luminance * direction;
                        luminanceSquares += double(luminance) * luminance;
                    }
                    result.indirect = sum / float(samples);
                    result.indirectVariance = SampleMeanVariance(Luminance(sum.radiance), luminanceSquares, std::size_t(samples));
                }
                return result;
            }

        private:
            const LightmapBakeInput &m_input;
            std::vector<glm::vec3> m_skyDirections;
        };

        // What the integrator writes per texel, filled by the CPU or the GPU.
        struct IntegratedTexels
        {
            std::vector<DirectionalLight> direct, indirect;
            std::vector<float> mask;
            std::vector<glm::vec4> sky;
            std::vector<float> indirectVariance, skyVariance;
        };

        // The covered texels integrated on the GPU. False when the GPU failed (the caller integrates on the CPU, and
        // the progress it counted is taken back); true when integrated or cancelled.
        bool IntegrateOnGpu(render::GpuLightmapBaker::Session &session, const Integrator &integrator,
                            const std::vector<Texel> &texels, const std::vector<std::uint32_t> &covered,
                            const LightmapBakeInput &input, const std::shared_ptr<std::atomic<bool>> &cancel,
                            LightmapProgress *progress, IntegratedTexels &out)
        {
            const auto &settings = input.settings;
            render::GpuBakeIntegration integration;
            integration.directShadowSamples = settings.directShadowSamples;
            integration.indirectSamples = settings.indirectSamples;
            integration.bounces = settings.bounces;
            integration.bounceStrength = settings.bounceStrength;
            integration.keepDirection = integrator.KeepsDirection();
            integration.shadowMaskLight = input.shadowMaskLight;
            for (const auto &direction : bake::GenerateSphereDirections(settings.skyVisibilitySamples))
                integration.skyDirections.emplace_back(direction, 0.0f);
            integration.texels.reserve(covered.size());
            for (const auto index : covered)
            {
                const auto &texel = texels[index];
                // The atlas index seeds the texel's sequences, exactly as on the CPU.
                integration.texels.push_back({glm::vec4(texel.position, texel.rayEpsilon),
                                              glm::vec4(texel.normal, std::bit_cast<float>(index)),
                                              glm::vec4(texel.geometricNormal, texel.footprint)});
            }
            const auto completed = std::make_shared<std::atomic<std::size_t>>(0);
            auto future = session.Integrate(std::move(integration), cancel, completed);
            std::size_t reported = 0;
            const auto report = [&]
            {
                const auto done = completed->load(std::memory_order_relaxed);
                if (progress && done > reported)
                    progress->completedTexels.fetch_add(done - reported, std::memory_order_relaxed);
                reported = std::max(reported, done);
            };
            while (future.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready)
            {
                report();
                // A cancelled bake leaves at once: the host may have stopped pumping, and the work owns its data.
                if (bake::IsBakeCancelled(cancel))
                    return true;
            }
            report();
            std::vector<render::GpuBakeTexelResult> results;
            try
            {
                results = future.get();
            }
            catch (const std::exception &error)
            {
                bake::LogBakeMessage(std::string(error.what()) + "; integrating on the CPU instead.");
                if (progress)
                    progress->completedTexels.fetch_sub(reported, std::memory_order_relaxed);
                return false;
            }
            if (bake::IsBakeCancelled(cancel))
                return true;
            for (std::size_t slot = 0; slot < covered.size() && slot < results.size(); ++slot)
            {
                const auto index = covered[slot];
                const auto &result = results[slot];
                out.direct[index] = {glm::vec3(result.direct), glm::vec3(result.directDirection)};
                out.mask[index] = result.direct.w;
                out.indirectVariance[index] = result.directDirection.w;
                out.indirect[index] = {glm::vec3(result.indirect), glm::vec3(result.indirectDirection)};
                out.skyVariance[index] = result.indirect.w;
                out.sky[index] = result.skyVisibility;
            }
            return true;
        }

        // The value stop admits neighbours within this many standard deviations of a texel's estimate. The variance
        // is the independent-sample one, which overstates the noise of the stratified sequences (several times for
        // the sky directions), so 1 is already permissive; larger values blur contact occlusion again.
        constexpr float kDenoiseValueSigma = 1.0f;
        // Passes of the a-trous filter (steps 1, 2 and 4 texels: a reach of 14 texels).
        constexpr int kDenoisePasses = 3;
        // Despeckle: a texel more than this many times brighter than every neighbour on its surface is a firefly (a few
        // rays that found a small bright emitter) and is scaled down to that bound before filtering. Smooth light never
        // jumps by this much between adjacent texels; contact and occlusion gradients make texels darker, not brighter.
        constexpr float kSpeckleRatio = 3.0f;

        // Edge-stopping a-trous filter (as SVGF) over each target's covered texels. Neighbours average only when they
        // lie on the same surface (normal, plane and world-distance stops: charts side by side in the atlas but apart
        // in the world never mix) and their values differ by no more than the texels' sampling noise explains (the
        // value stop, scaled by the estimate's standard deviation). The filtered variance is carried through the
        // passes, so each pass is stricter than the last: noise smooths away while the occlusion and shadow gradients
        // the samples resolve stay. `scalar(value, texel)` is the quantity `variance` describes and the stop compares.
        // targetTexelWorldSize: metres per texel of each target (targets can have their own Lightmap Scale).
        template<class Value, class Scalar>
        void Denoise(std::vector<Value> &values, std::vector<float> variance, const Scalar &scalar,
                     const std::vector<Texel> &texels, std::uint32_t width, std::uint32_t height,
                     const std::vector<float> &targetTexelWorldSize, bool despeckle)
        {
            constexpr float kernel[3] = {3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
            const std::size_t count = values.size();
            // How much two texels `atlasDistance` texels apart are the same surface (0: not at all).
            const auto geometry = [&](const Texel &center, const Texel &neighbour, float atlasDistance)
            {
                if (neighbour.target != center.target)
                    return 0.0f;
                const float texelSize = std::max(targetTexelWorldSize[center.target], 1.0e-4f);
                const glm::vec3 offset = neighbour.position - center.position;
                const float reach = (2.0f * atlasDistance + 1.0f) * texelSize;
                if (glm::dot(offset, offset) > reach * reach)
                    return 0.0f;
                const float facing = std::max(glm::dot(center.normal, neighbour.normal), 0.0f);
                const float facing2 = facing * facing, facing4 = facing2 * facing2;
                const float plane = std::abs(glm::dot(center.geometricNormal, offset)) / texelSize;
                return facing4 * facing4 * std::exp(-plane * plane);
            };
            const auto rows = [&](auto &&row)
            {
                bake::ParallelFor(height, bake::ResolveBakeWorkerCount(height, 8),
                                  [&](std::size_t y, std::size_t) { row(static_cast<std::uint32_t>(y)); });
            };
            std::vector<float> scalars(count, 0.0f);
            const auto updateScalars = [&]
            {
                rows([&](std::uint32_t y)
                {
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const auto index = std::size_t(y) * width + x;
                        if (texels[index].target >= 0)
                            scalars[index] = scalar(values[index], texels[index]);
                    }
                });
            };
            updateScalars();
            // Fireflies first: the value stop below keeps a lone outlier apart from its neighbours (their estimates
            // disagree with it), and the wider passes then spread it into a blotch the size of their reach.
            if (despeckle)
            {
                std::vector<float> scale(count, 1.0f);
                rows([&](std::uint32_t y)
                {
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const auto index = std::size_t(y) * width + x;
                        if (texels[index].target < 0 || scalars[index] <= 0.0f)
                            continue;
                        float brightest = -1.0f;
                        int neighbours = 0;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                                const int sx = int(x) + dx, sy = int(y) + dy;
                                if ((dx == 0 && dy == 0) || sx < 0 || sy < 0 || sx >= int(width) || sy >= int(height))
                                    continue;
                                const auto neighbourIndex = std::size_t(sy) * width + std::size_t(sx);
                                if (geometry(texels[index], texels[neighbourIndex], std::sqrt(float(dx * dx + dy * dy))) < 0.5f)
                                    continue;
                                brightest = std::max(brightest, scalars[neighbourIndex]);
                                ++neighbours;
                            }
                        // Chart corners and slivers have too few neighbours to call a texel an outlier.
                        if (neighbours < 3)
                            continue;
                        const float bound = kSpeckleRatio * std::max(brightest, 0.0f) + 1.0e-4f;
                        if (scalars[index] > bound)
                            scale[index] = bound / scalars[index];
                    }
                });
                for (std::size_t index = 0; index < count; ++index)
                    if (scale[index] < 1.0f)
                    {
                        values[index] = values[index] * scale[index];
                        variance[index] *= scale[index] * scale[index];
                    }
                updateScalars();
            }
            std::vector<Value> filtered(count);
            std::vector<float> filteredVariance(count, 0.0f), smoothVariance(count, 0.0f);
            for (int pass = 0; pass < kDenoisePasses; ++pass)
            {
                const int step = 1 << pass;
                // The stop reads the variance blurred over 3 x 3 texels: one texel's estimate of it is itself noisy.
                rows([&](std::uint32_t y)
                {
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const auto index = std::size_t(y) * width + x;
                        if (texels[index].target < 0)
                            continue;
                        float sum = 0.0f, weightSum = 0.0f;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                                const int sx = int(x) + dx, sy = int(y) + dy;
                                if (sx < 0 || sy < 0 || sx >= int(width) || sy >= int(height))
                                    continue;
                                const auto neighbourIndex = std::size_t(sy) * width + std::size_t(sx);
                                const float weight = (dx == 0 ? 0.5f : 0.25f) * (dy == 0 ? 0.5f : 0.25f) *
                                                     geometry(texels[index], texels[neighbourIndex], std::sqrt(float(dx * dx + dy * dy)));
                                sum += variance[neighbourIndex] * weight;
                                weightSum += weight;
                            }
                        smoothVariance[index] = weightSum > 0.0f ? sum / weightSum : variance[index];
                    }
                });
                rows([&](std::uint32_t y)
                {
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const auto index = std::size_t(y) * width + x;
                        const auto &center = texels[index];
                        if (center.target < 0)
                        {
                            filtered[index] = values[index];
                            filteredVariance[index] = variance[index];
                            continue;
                        }
                        const float centerScalar = scalars[index];
                        const float valueScale = 1.0f / (kDenoiseValueSigma * std::sqrt(smoothVariance[index]) +
                                                         1.0e-2f * std::abs(centerScalar) + 1.0e-6f);
                        Value sum(0.0f);
                        float weightSum = 0.0f, varianceSum = 0.0f;
                        for (int dy = -2; dy <= 2; ++dy)
                            for (int dx = -2; dx <= 2; ++dx)
                            {
                                const int sx = int(x) + dx * step, sy = int(y) + dy * step;
                                if (sx < 0 || sy < 0 || sx >= int(width) || sy >= int(height))
                                    continue;
                                const auto neighbourIndex = std::size_t(sy) * width + std::size_t(sx);
                                float weight = kernel[std::abs(dx)] * kernel[std::abs(dy)] *
                                               geometry(center, texels[neighbourIndex], float(step) * std::sqrt(float(dx * dx + dy * dy)));
                                if (weight <= 0.0f)
                                    continue;
                                weight *= std::exp(-std::abs(scalars[neighbourIndex] - centerScalar) * valueScale);
                                sum += values[neighbourIndex] * weight;
                                weightSum += weight;
                                varianceSum += weight * weight * variance[neighbourIndex];
                            }
                        filtered[index] = sum / weightSum;
                        filteredVariance[index] = varianceSum / (weightSum * weightSum);
                    }
                });
                values.swap(filtered);
                variance.swap(filteredVariance);
                updateScalars();
            }
        }
    }

    std::vector<LightmapTarget> CollectTargets(const std::vector<bake::BakeTriangle> &triangles, LightmapTargetReport &report)
    {
        using DrawKey = std::tuple<std::uint32_t, EntityID, std::uint32_t>;
        std::map<DrawKey, std::size_t> lookup;
        std::vector<LightmapTarget> targets;
        std::map<DrawKey, bool> rejected;
        for (std::uint32_t index = 0; index < triangles.size(); ++index)
        {
            const auto &triangle = triangles[index];
            const auto *mesh = triangle.meshComponent;
            if (!mesh || !mesh->GetOwner())
                continue; // terrain and foliage
            const DrawKey key{triangle.lightmapGroup, mesh->GetOwner()->GetID(), triangle.submeshIndex};
            if (rejected.contains(key) || mesh->GetLightmapScale() <= 0.0f)
                continue;
            auto found = lookup.find(key);
            if (found == lookup.end())
            {
                if (!mesh->GetMesh() || !mesh->GetMesh()->HasLightmapUvs())
                {
                    rejected[key] = true;
                    report.withoutUvs.push_back(mesh->GetOwner()->GetName());
                    if (triangle.lightmapGroup == 0)
                        report.withoutUvEntities.push_back(mesh->GetOwner()->GetID());
                    continue;
                }
                LightmapTarget target;
                target.key = {std::get<1>(key), std::get<2>(key)};
                target.group = triangle.lightmapGroup;
                target.name = mesh->GetOwner()->GetName();
                target.texelScale = mesh->GetLightmapScale();
                target.uvMin = glm::vec2(std::numeric_limits<float>::max());
                target.uvMax = glm::vec2(std::numeric_limits<float>::lowest());
                found = lookup.emplace(key, targets.size()).first;
                targets.push_back(std::move(target));
            }
            auto &target = targets[found->second];
            target.triangles.push_back(index);
            target.cutout = target.cutout || triangle.alphaMode == render::AlphaMode::Mask;
            target.worldArea += WorldArea(triangle);
            target.uvArea += UvArea(triangle);
            for (int corner = 0; corner < 3; ++corner)
            {
                target.uvMin = glm::min(target.uvMin, TriangleUv(triangle, corner));
                target.uvMax = glm::max(target.uvMax, TriangleUv(triangle, corner));
            }
        }
        // Layouts that leave [0,1] would reach into other draws' texels; layouts without area have none of their own.
        // Layouts whose triangles cover more UV area than their bounds hold overlap: one texel would hold several
        // surfaces' light (foliage cards sharing a leaf's UVs, mirrored halves), which bakes as blotches. Those are lit
        // by probes instead, as engines advise for foliage.
        std::erase_if(targets, [&](const LightmapTarget &target) {
            constexpr float tolerance = 1.0e-3f;
            bool usable = target.uvArea > 1.0e-9 && target.worldArea > 1.0e-9 &&
                          glm::all(glm::greaterThanEqual(target.uvMin, glm::vec2(-tolerance))) &&
                          glm::all(glm::lessThanEqual(target.uvMax, glm::vec2(1.0f + tolerance))) &&
                          glm::all(glm::greaterThan(target.uvMax - target.uvMin, glm::vec2(1.0e-6f)));
            if (usable)
            {
                // Clearly overlapping by area alone (more than their bounds hold), else measured.
                const glm::dvec2 extent = glm::dvec2(target.uvMax) - glm::dvec2(target.uvMin);
                usable = target.uvArea <= extent.x * extent.y * kMaxLightmapUvCoverage &&
                         LightmapUvOverlapShare(triangles, target.triangles, target.uvMin, target.uvMax) <= kMaxLightmapUvOverlap;
            }
            if (!usable)
            {
                report.unusableUvs.push_back(target.name);
                if (target.group == 0)
                    report.unusableUvEntities.push_back(target.key.entity);
            }
            return !usable;
        });
        for (const auto &target : targets)
            if (target.cutout)
            {
                report.cutout.push_back(target.name);
                if (target.group == 0)
                    report.cutoutEntities.push_back(target.key.entity);
            }
        return targets;
    }

    std::optional<LightmapLayout> LayoutTargets(const std::vector<LightmapTarget> &targets, const LightmapBakeSettings &settings)
    {
        if (targets.empty())
            return std::nullopt;
        const auto maxSize = static_cast<std::uint32_t>(settings.maxAtlasSize);
        const auto padding = static_cast<std::uint32_t>(settings.padding);
        const auto maxPages = static_cast<std::uint32_t>(std::max(settings.maxPages, 1));
        // The widest a draw may be, padding excluded: kMaxTargetAtlasFraction of a page, or with more than one page a
        // whole page for a draw that keeps at least kMinPageDrawDensity of its density there (kMaxTargetPageFraction).
        const double targetCap = std::max<double>(kMinTargetTexels,
                                                  std::floor(maxSize * double(kMaxTargetAtlasFraction)) - 2.0 * padding);
        const double pageCap = maxPages > 1
            ? std::max<double>(targetCap, std::floor(maxSize * double(kMaxTargetPageFraction)) - 2.0 * padding)
            : targetCap;
        float density = settings.texelsPerUnit;
        for (int attempt = 0; attempt < 64; ++attempt, density *= 0.9f)
        {
            std::vector<render::PackSize> sizes;
            std::vector<double> capScale(targets.size(), 1.0);
            sizes.reserve(targets.size());
            double area = 0.0;
            for (std::size_t index = 0; index < targets.size(); ++index)
            {
                const auto &target = targets[index];
                // World metres per unit of UV, so the draw's texels are density per metre on average.
                const double metresPerUv = std::sqrt(target.worldArea / target.uvArea);
                glm::dvec2 extent = glm::dvec2(target.uvMax - target.uvMin) * metresPerUv * double(density * target.texelScale);
                // Scaled down uniformly, so the capped draw keeps square texels.
                if (const double widest = std::max(extent.x, extent.y); widest > targetCap)
                {
                    const double pageScale = pageCap / widest;
                    capScale[index] = pageScale >= double(kMinPageDrawDensity) ? std::min(pageScale, 1.0) : targetCap / widest;
                    extent *= capScale[index];
                }
                const render::PackSize inner{std::max(kMinTargetTexels, static_cast<std::uint32_t>(std::ceil(extent.x))),
                                             std::max(kMinTargetTexels, static_cast<std::uint32_t>(std::ceil(extent.y)))};
                const render::PackSize padded{inner.width + 2 * padding, inner.height + 2 * padding};
                sizes.push_back(padded);
                area += double(padded.width) * padded.height;
            }
            const double pageArea = double(maxSize) * maxSize;
            if (area > pageArea * maxPages)
                continue;
            std::vector<render::PackPosition> positions(targets.size());
            std::vector<std::uint32_t> pageOf(targets.size(), 0);
            std::uint32_t width = 0, usedHeight = 0, pages = 0;
            // One page shrunk to what it holds, exactly as before pages existed.
            if (area <= pageArea)
            {
                width = std::clamp(static_cast<std::uint32_t>(std::ceil(std::sqrt(area) * 1.08)), 64u, maxSize);
                if (auto packed = render::SkylinePacker::Pack(sizes, width, maxSize, &usedHeight))
                {
                    positions = std::move(*packed);
                    pages = 1;
                }
            }
            // Otherwise pages of maxSize, each filled with what the previous ones left (largest first).
            if (pages == 0 && maxPages > 1)
            {
                width = maxSize;
                usedHeight = 0;
                std::vector<std::size_t> remaining(targets.size());
                std::iota(remaining.begin(), remaining.end(), std::size_t{0});
                while (!remaining.empty() && pages < maxPages)
                {
                    std::vector<render::PackSize> pageSizes;
                    pageSizes.reserve(remaining.size());
                    for (const auto index : remaining)
                        pageSizes.push_back(sizes[index]);
                    std::uint32_t pageHeight = 0;
                    const auto placed = render::SkylinePacker::PackWhatFits(pageSizes, width, maxSize, &pageHeight);
                    std::vector<std::size_t> left;
                    for (std::size_t slot = 0; slot < remaining.size(); ++slot)
                        if (placed[slot])
                        {
                            positions[remaining[slot]] = *placed[slot];
                            pageOf[remaining[slot]] = pages;
                        }
                        else
                            left.push_back(remaining[slot]);
                    if (left.size() == remaining.size())
                        break;
                    remaining = std::move(left);
                    usedHeight = std::max(usedHeight, pageHeight);
                    ++pages;
                }
                if (!remaining.empty())
                    pages = 0;
            }
            if (pages == 0)
                continue;
            LightmapLayout layout;
            layout.width = width;
            layout.height = std::min(std::max<std::uint32_t>((usedHeight + 3u) & ~3u, 4u), std::max(maxSize, 4u));
            layout.pages = pages;
            layout.texelsPerUnit = density;
            layout.placements.reserve(targets.size());
            for (std::size_t index = 0; index < targets.size(); ++index)
            {
                LightmapPlacement placement;
                placement.origin = {positions[index].x + padding, positions[index].y + padding};
                placement.rect.page = pageOf[index];
                placement.size = {sizes[index].width - 2 * padding, sizes[index].height - 2 * padding};
                placement.texelsPerUnit = static_cast<float>(density * targets[index].texelScale * capScale[index]);
                placement.capped = capScale[index] < 1.0;
                // atlas UV = uv2 * scale + offset maps the draw's UV bounds onto its texels.
                const auto &target = targets[index];
                const glm::dvec2 uvExtent = glm::dvec2(target.uvMax - target.uvMin);
                const glm::dvec2 scale = glm::dvec2(placement.size.width / double(layout.width), placement.size.height / double(layout.height)) / uvExtent;
                const glm::dvec2 offset = glm::dvec2(placement.origin.x / double(layout.width), placement.origin.y / double(layout.height)) -
                                          glm::dvec2(target.uvMin) * scale;
                placement.rect.scale = glm::vec2(scale);
                placement.rect.offset = glm::vec2(offset);
                layout.placements.push_back(placement);
            }
            return layout;
        }
        return std::nullopt;
    }

    namespace
    {
        // Grows each target's texels into the empty texels it owns (padding and chart gutters), `passes` texels deep,
        // so bilinear reads at chart edges never pick up another target or an unbaked texel.
        void Dilate(std::vector<glm::vec4> &values, const std::vector<std::uint32_t> &covered, const std::vector<int> &owner,
                    std::uint32_t width, std::uint32_t height, std::uint32_t passes)
        {
            std::vector<std::uint8_t> filled(values.size(), 0);
            for (const auto index : covered)
                filled[index] = 1;
            // Rows in parallel; each pass reads only what the passes before it filled, so the result does not depend
            // on the order rows finish in.
            std::vector<std::vector<std::pair<std::size_t, glm::vec4>>> grown(height);
            const auto workers = bake::ResolveBakeWorkerCount(height, 16);
            for (std::uint32_t pass = 0; pass < passes; ++pass)
            {
                bake::ParallelFor(height, workers, [&](std::size_t row, std::size_t)
                {
                    auto &rowGrown = grown[row];
                    rowGrown.clear();
                    const auto y = std::uint32_t(row);
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const auto index = std::size_t(y) * width + x;
                        if (filled[index] || owner[index] < 0)
                            continue;
                        glm::vec4 sum(0.0f);
                        int count = 0;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                                const int sx = int(x) + dx, sy = int(y) + dy;
                                if ((dx == 0 && dy == 0) || sx < 0 || sy < 0 || sx >= int(width) || sy >= int(height))
                                    continue;
                                const auto neighbour = std::size_t(sy) * width + std::size_t(sx);
                                if (filled[neighbour] && owner[neighbour] == owner[index])
                                {
                                    sum += values[neighbour];
                                    ++count;
                                }
                            }
                        if (count > 0)
                            rowGrown.emplace_back(index, sum / float(count));
                    }
                });
                bool any = false;
                for (const auto &rowGrown : grown)
                    for (const auto &[index, value] : rowGrown)
                    {
                        values[index] = value;
                        filled[index] = 1;
                        any = true;
                    }
                if (!any)
                    break;
            }
        }
    }

    render::LightmapAtlas BakeAtlas(const std::vector<LightmapTarget> &targets, const LightmapLayout &layout,
                                    const LightmapBakeInput &input, const std::shared_ptr<std::atomic<bool>> &cancel,
                                    LightmapProgress *progress)
    {
        // The pages are baked as one tall atlas, page p in rows [p * pageHeight, (p + 1) * pageHeight): its texels are
        // then each layer's pages in order (render::LightmapLayer), and dilation and denoising, which never mix draws,
        // need no notion of pages.
        const std::uint32_t width = layout.width, pageHeight = layout.height, height = layout.height * layout.pages;
        const std::size_t texelCount = std::size_t(width) * height;
        const auto &triangles = *input.triangles;
        std::vector<Texel> texels(texelCount);
        // The target whose padded rectangle holds each texel, for dilation.
        std::vector<int> owner(texelCount, -1);
        const auto padding = static_cast<std::uint32_t>(input.settings.padding);

        auto stageStart = std::chrono::steady_clock::now();
        // Rasterise: texel centres inside a triangle take its interpolated surface; then texels a triangle only
        // grazes (within one texel of its edge) take its nearest point, so bilinear reads at chart borders stay lit.
        for (std::size_t targetIndex = 0; targetIndex < targets.size(); ++targetIndex)
        {
            const auto &placement = layout.placements[targetIndex];
            const std::uint32_t pageRow = placement.rect.page * pageHeight;
            for (std::uint32_t y = pageRow + placement.origin.y - padding; y < pageRow + placement.origin.y + placement.size.height + padding; ++y)
                for (std::uint32_t x = placement.origin.x - padding; x < placement.origin.x + placement.size.width + padding; ++x)
                    owner[std::size_t(y) * width + x] = static_cast<int>(targetIndex);
            for (int pass = 0; pass < 2; ++pass)
                for (const auto triangleIndex : targets[targetIndex].triangles)
                {
                    const auto &triangle = triangles[triangleIndex];
                    glm::dvec2 p[3];
                    for (int corner = 0; corner < 3; ++corner)
                    {
                        const glm::dvec2 atlasUv = glm::dvec2(TriangleUv(triangle, corner)) * glm::dvec2(placement.rect.scale) +
                                                   glm::dvec2(placement.rect.offset);
                        p[corner] = atlasUv * glm::dvec2(width, pageHeight) + glm::dvec2(0.0, pageRow);
                    }
                    const double area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
                    if (std::abs(area) < 1.0e-12)
                        continue;
                    const double grow = pass == 0 ? 0.0 : 1.0;
                    const auto lo = glm::max(glm::floor(glm::min(p[0], glm::min(p[1], p[2])) - grow), glm::dvec2(0.0));
                    const auto hi = glm::min(glm::ceil(glm::max(p[0], glm::max(p[1], p[2])) + grow), glm::dvec2(width, height));
                    const glm::vec3 geometric = bake::ComputeTriangleNormal(triangle);
                    const float epsilon = bake::ResolveRayEpsilon(triangle);
                    // Each corner's distance from the opposite edge, in world units.
                    double heights[3];
                    // How far a texel spans on this triangle: the side of a square of its world area. Near the draw's
                    // density (1 / texels per metre), held there for triangles whose lightmap UVs are distorted.
                    float footprint = 0.0f;
                    {
                        const glm::dvec3 w0(triangle.worldPositions[0]), w1(triangle.worldPositions[1]), w2(triangle.worldPositions[2]);
                        const double twiceArea = glm::length(glm::cross(w1 - w0, w2 - w0));
                        const double opposite[3] = {glm::length(w2 - w1), glm::length(w0 - w2), glm::length(w1 - w0)};
                        for (int corner = 0; corner < 3; ++corner)
                            heights[corner] = std::max(twiceArea / std::max(opposite[corner], 1.0e-12), 1.0e-12);
                        const double nominal = placement.texelsPerUnit > 0.0f ? 1.0 / placement.texelsPerUnit : 0.0;
                        const double measured = std::sqrt(twiceArea / std::abs(area));
                        footprint = nominal > 0.0 ? float(std::clamp(measured, nominal * 0.25, nominal * 4.0)) : float(measured);
                    }
                    for (auto y = std::uint32_t(lo.y); y < std::uint32_t(hi.y); ++y)
                        for (auto x = std::uint32_t(lo.x); x < std::uint32_t(hi.x); ++x)
                        {
                            const auto index = std::size_t(y) * width + x;
                            if (texels[index].target >= 0 || owner[index] != static_cast<int>(targetIndex))
                                continue;
                            const glm::dvec2 c(x + 0.5, y + 0.5);
                            glm::dvec3 b((p[1].x - c.x) * (p[2].y - c.y) - (p[1].y - c.y) * (p[2].x - c.x),
                                         (p[2].x - c.x) * (p[0].y - c.y) - (p[2].y - c.y) * (p[0].x - c.x),
                                         (p[0].x - c.x) * (p[1].y - c.y) - (p[0].y - c.y) * (p[1].x - c.x));
                            b /= area;
                            if (pass == 0 && (b.x < 0.0 || b.y < 0.0 || b.z < 0.0))
                                continue;
                            if (pass == 1)
                            {
                                // The nearest point of the triangle, approximately: clamp and renormalise.
                                if (b.x < -1.5 || b.y < -1.5 || b.z < -1.5)
                                    continue;
                                b = glm::max(b, glm::dvec3(0.0));
                                const double sum = b.x + b.y + b.z;
                                if (sum <= 0.0)
                                    continue;
                                b /= sum;
                            }
                            // At least a ray epsilon in from every edge: a sample on an edge lies in the plane of the
                            // surface the triangle meets there (a wall's bottom row on the floor), where whether its
                            // rays hit that surface comes down to rounding, and differs between the CPU and the GPU.
                            for (int corner = 0; corner < 3; ++corner)
                            {
                                const double fraction = std::min(double(epsilon) / heights[corner], 1.0 / 3.0);
                                if (b[corner] < fraction)
                                {
                                    const double move = (fraction - b[corner]) / (1.0 - b[corner]);
                                    b = b * (1.0 - move);
                                    b[corner] += move;
                                }
                            }
                            const glm::vec3 barycentric(b);
                            auto &texel = texels[index];
                            texel.position = triangle.worldPositions[0] * barycentric.x + triangle.worldPositions[1] * barycentric.y +
                                             triangle.worldPositions[2] * barycentric.z;
                            texel.normal = bake::ResolveInterpolatedNormal(triangle, barycentric);
                            if (glm::dot(texel.normal, geometric) < 0.0f)
                                texel.normal = geometric;
                            texel.geometricNormal = geometric;
                            texel.rayEpsilon = epsilon;
                            texel.footprint = footprint;
                            texel.target = static_cast<int>(targetIndex);
                        }
                }
        }

        std::vector<std::uint32_t> covered;
        for (std::uint32_t index = 0; index < texelCount; ++index)
            if (texels[index].target >= 0)
                covered.push_back(index);
        if (progress)
            progress->totalTexels.fetch_add(covered.size(), std::memory_order_relaxed); // one atlas after another

        bake::LogBakeTiming("Lightmap rasterise", stageStart);
        stageStart = std::chrono::steady_clock::now();
        IntegratedTexels integrated;
        integrated.direct.resize(texelCount);
        integrated.indirect.resize(texelCount);
        integrated.mask.assign(texelCount, 1.0f);
        integrated.sky.assign(texelCount, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
        integrated.indirectVariance.assign(texelCount, 0.0f);
        integrated.skyVariance.assign(texelCount, 0.0f);
        const Integrator integrator(input);
        if (!input.gpu || !IntegrateOnGpu(*input.gpu, integrator, texels, covered, input, cancel, progress, integrated))
        {
            if (input.awaitAcceleration)
                input.awaitAcceleration();
            const auto workers = bake::ResolveBakeWorkerCount(covered.size(), 64);
            bake::ParallelFor(covered.size(), workers, [&](std::size_t task, std::size_t) {
                if (bake::IsBakeCancelled(cancel))
                    return;
                const auto index = covered[task];
                const auto result = integrator.Integrate(texels[index], index);
                integrated.direct[index] = result.direct;
                integrated.indirect[index] = result.indirect;
                integrated.mask[index] = result.shadowMask;
                integrated.sky[index] = result.skyVisibility;
                integrated.indirectVariance[index] = result.indirectVariance;
                integrated.skyVariance[index] = result.skyVariance;
                if (progress)
                    progress->completedTexels.fetch_add(1, std::memory_order_relaxed);
            });
        }
        auto &direct = integrated.direct, &indirect = integrated.indirect;
        auto &mask = integrated.mask;
        auto &sky = integrated.sky;
        auto &indirectVariance = integrated.indirectVariance, &skyVariance = integrated.skyVariance;

        render::LightmapAtlas atlas;
        if (bake::IsBakeCancelled(cancel))
            return atlas;
        bake::LogBakeTiming(input.gpu ? "Lightmap integrate (GPU)" : "Lightmap integrate (CPU)", stageStart);
        stageStart = std::chrono::steady_clock::now();
        std::vector<float> texelWorldSize(targets.size());
        for (std::size_t targetIndex = 0; targetIndex < targets.size(); ++targetIndex)
            texelWorldSize[targetIndex] = 1.0f / std::max(layout.placements[targetIndex].texelsPerUnit, 1.0e-3f);
        if (input.settings.denoise && input.settings.indirectSamples > 0)
            Denoise(indirect, std::move(indirectVariance),
                    [](const DirectionalLight &value, const Texel &) { return Luminance(value.radiance); },
                    texels, width, height, texelWorldSize, true);
        if (input.settings.denoise && integrator.BakesSkyVisibility())
            Denoise(sky, std::move(skyVariance),
                    [](const glm::vec4 &value, const Texel &texel) { return value.w + glm::dot(glm::vec3(value), texel.normal); },
                    texels, width, height, texelWorldSize, false);

        bake::LogBakeTiming("Lightmap denoise", stageStart);
        stageStart = std::chrono::steady_clock::now();
        // One layer per encoding, each dilated into its targets' padding and chart gutters.
        const auto addLayer = [&](render::LightmapEncoding encoding, const auto &valueAt,
                                  glm::vec4 empty = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f))
        {
            std::vector<glm::vec4> values(texelCount, empty);
            for (const auto index : covered)
                values[index] = valueAt(index);
            Dilate(values, covered, owner, width, height, padding + 2);
            auto &layer = atlas.layers.emplace_back();
            layer.encoding = encoding;
            layer.texels.resize(texelCount * 4);
            bake::ParallelFor(height, bake::ResolveBakeWorkerCount(height, 16), [&](std::size_t row, std::size_t)
            {
                for (std::size_t index = row * width; index < (row + 1) * width; ++index)
                    for (int channel = 0; channel < 4; ++channel)
                        layer.texels[index * 4 + channel] =
                            glm::packHalf1x16(std::clamp(values[index][channel], -65000.0f, 65000.0f));
            });
        };
        addLayer(render::LightmapEncoding::IrradianceShadowMask, [&](std::size_t index)
                 { return glm::max(glm::vec4(direct[index].radiance + indirect[index].radiance, mask[index]), glm::vec4(0.0f)); });
        if (integrator.BakesSkyVisibility())
            addLayer(render::LightmapEncoding::SkyVisibility, [&](std::size_t index) { return sky[index]; });
        // Texels outside every chart keep no direction and a response of 1/2, so they read as non-directional.
        if (integrator.KeepsDirection())
            addLayer(render::LightmapEncoding::Directionality, [&](std::size_t index)
                     {
                         auto light = direct[index];
                         light += indirect[index];
                         return DirectionalityTexel(light, texels[index].normal);
                     },
                     glm::vec4(0.0f, 0.0f, 0.0f, 0.5f));
        bake::LogBakeTiming("Lightmap dilate and pack", stageStart);
        atlas.width = width;
        atlas.height = pageHeight;
        atlas.pages = layout.pages;
        return atlas;
    }
}
