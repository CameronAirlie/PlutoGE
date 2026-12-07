#include "CloudNoiseVolume.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <span>
#include <thread>

namespace PlutoGE::render
{
    namespace
    {
        // Mirrors cloudHash in CloudNoise.slang.
        std::uint32_t CloudHash(std::uint32_t value)
        {
            value ^= value >> 16; value *= 0x7feb352du;
            value ^= value >> 15; value *= 0x846ca68bu;
            return value ^ (value >> 16);
        }

        std::uint32_t LatticeHash(std::int32_t x, std::int32_t y, std::int32_t z)
        {
            const std::uint32_t seed = static_cast<std::uint32_t>(x) * 0x8da6b343u ^
                                       static_cast<std::uint32_t>(y) * 0xd8163841u ^
                                       static_cast<std::uint32_t>(z) * 0xcb1ab31fu;
            return CloudHash(seed);
        }

        std::uint32_t SeededHash(std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t seed)
        {
            return CloudHash(LatticeHash(x, y, z) ^ CloudHash(seed * 0x9e3779b9u + 0x632be5abu));
        }

        int Wrap(int value, int period) { return ((value % period) + period) % period; }

        float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

        // Improved gradient noise on a lattice of `period` cells that repeats, in about [-1, 1].
        float Gradient(const glm::vec3 &p, int period, std::uint32_t seed)
        {
            static constexpr std::array<glm::vec3, 12> gradients{
                glm::vec3(1, 1, 0), glm::vec3(-1, 1, 0), glm::vec3(1, -1, 0), glm::vec3(-1, -1, 0),
                glm::vec3(1, 0, 1), glm::vec3(-1, 0, 1), glm::vec3(1, 0, -1), glm::vec3(-1, 0, -1),
                glm::vec3(0, 1, 1), glm::vec3(0, -1, 1), glm::vec3(0, 1, -1), glm::vec3(0, -1, -1)};
            const glm::vec3 cell = glm::floor(p);
            const glm::vec3 f = p - cell;
            const glm::ivec3 base(cell);
            float corners[8];
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::ivec3 offset(corner & 1, (corner >> 1) & 1, corner >> 2);
                const glm::ivec3 c = base + offset;
                const auto hash = SeededHash(Wrap(c.x, period), Wrap(c.y, period), Wrap(c.z, period), seed);
                corners[corner] = glm::dot(gradients[hash % 12u], f - glm::vec3(offset));
            }
            const glm::vec3 w{Fade(f.x), Fade(f.y), Fade(f.z)};
            const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
            return lerp(lerp(lerp(corners[0], corners[1], w.x), lerp(corners[2], corners[3], w.x), w.y),
                        lerp(lerp(corners[4], corners[5], w.x), lerp(corners[6], corners[7], w.x), w.y), w.z);
        }

        // Octaves of gradient noise from `frequency` cells per tile, normalized to about [-1, 1].
        float GradientFbm(const glm::vec3 &unit, int frequency, int octaves, std::uint32_t seed)
        {
            float sum = 0.0f, total = 0.0f, amplitude = 1.0f;
            for (int octave = 0; octave < octaves; ++octave, frequency *= 2, amplitude *= 0.5f)
            {
                sum += amplitude * Gradient(unit * float(frequency), frequency, seed + std::uint32_t(octave));
                total += amplitude;
            }
            return sum / total;
        }

        // Cellular noise of `frequency` jittered feature points per tile, inverted: 1 at a feature point, falling
        // to 0 a cell away, so cells read as rounded billows.
        class Worley
        {
        public:
            Worley(int frequency, std::uint32_t seed) : m_frequency(frequency), m_points(std::size_t(frequency) * frequency * frequency)
            {
                for (int z = 0; z < frequency; ++z)
                    for (int y = 0; y < frequency; ++y)
                        for (int x = 0; x < frequency; ++x)
                        {
                            const auto hash = SeededHash(x, y, z, seed);
                            const auto second = CloudHash(hash), third = CloudHash(second);
                            m_points[Index(x, y, z)] = glm::vec3(float(hash >> 8), float(second >> 8), float(third >> 8)) *
                                                       (1.0f / 16777216.0f);
                        }
            }

            float operator()(const glm::vec3 &unit) const
            {
                const glm::vec3 p = unit * float(m_frequency);
                const glm::ivec3 cell(glm::floor(p));
                float nearest = 1e30f;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const glm::ivec3 c = cell + glm::ivec3(dx, dy, dz);
                            const glm::vec3 feature = glm::vec3(c) +
                                m_points[Index(Wrap(c.x, m_frequency), Wrap(c.y, m_frequency), Wrap(c.z, m_frequency))];
                            const glm::vec3 delta = feature - p;
                            nearest = std::min(nearest, glm::dot(delta, delta));
                        }
                return 1.0f - std::clamp(std::sqrt(nearest), 0.0f, 1.0f);
            }

        private:
            std::size_t Index(int x, int y, int z) const { return (std::size_t(z) * m_frequency + y) * m_frequency + x; }
            int m_frequency;
            std::vector<glm::vec3> m_points;
        };

        // Remaps values to their rank, a uniform distribution over [0, 255].
        void Equalize(std::span<const float> values, std::span<std::uint8_t> texels, std::size_t channel)
        {
            const auto [low, high] = std::minmax_element(values.begin(), values.end());
            const float minimum = *low, range = std::max(*high - *low, 1e-6f);
            constexpr std::size_t bins = 8192;
            std::vector<double> cdf(bins, 0.0);
            const auto bin = [&](float value)
            { return std::min(std::size_t((value - minimum) / range * float(bins)), bins - 1); };
            for (const float value : values)
                cdf[bin(value)] += 1.0;
            double running = 0.0;
            for (auto &count : cdf)
            {
                const double half = count * 0.5;
                running += half;
                const double centre = running; // the bin's mid-rank
                running += half;
                count = centre;
            }
            const double scale = 1.0 / double(values.size());
            for (std::size_t index = 0; index < values.size(); ++index)
                texels[index * 4 + channel] = static_cast<std::uint8_t>(
                    std::clamp(std::lround(cdf[bin(values[index])] * scale * 255.0), 0l, 255l));
        }

        template <class Function>
        void ParallelSlices(std::uint32_t slices, const Function &function)
        {
            const std::uint32_t workers = std::clamp(std::thread::hardware_concurrency(), 1u, slices);
            std::vector<std::thread> threads;
            threads.reserve(workers);
            for (std::uint32_t worker = 0; worker < workers; ++worker)
                threads.emplace_back([&, worker]
                {
                    for (std::uint32_t slice = worker; slice < slices; slice += workers)
                        function(slice);
                });
            for (auto &thread : threads)
                thread.join();
        }
    }

    float CloudNoiseVolume::LatticeValue(std::int32_t x, std::int32_t y, std::int32_t z)
    {
        return static_cast<float>(LatticeHash(x, y, z) >> 8) * (1.0f / 16777216.0f);
    }

    std::vector<std::uint8_t> CloudNoiseVolume::BakeLattice(std::uint32_t size)
    {
        const std::size_t count = std::size_t(size) * size * size;
        std::vector<std::uint8_t> texels(count * 4, 0);
        std::vector<float> shape(count), detail(count), weather(count);
        const Worley shape4(4, 11u), shape8(8, 12u), shape16(16, 13u), shape32(32, 14u);
        const Worley detail8(8, 21u), detail16(16, 22u), detail32(32, 23u);
        ParallelSlices(size, [&](std::uint32_t z)
        {
            for (std::uint32_t y = 0; y < size; ++y)
                for (std::uint32_t x = 0; x < size; ++x)
                {
                    const std::size_t index = (std::size_t(z) * size + y) * size + x;
                    texels[index * 4] = static_cast<std::uint8_t>(LatticeHash(std::int32_t(x), std::int32_t(y), std::int32_t(z)) >> 24);
                    texels[index * 4 + 3] = 255;
                    const glm::vec3 unit = (glm::vec3(float(x), float(y), float(z)) + 0.5f) / float(size);

                    // Perlin-Worley: gradient noise dilated toward 1 inside Worley cells gives connected, rounded
                    // masses; finer Worley octaves then erode their surfaces into billows.
                    const float w4 = shape4(unit), w8 = shape8(unit), w16 = shape16(unit), w32 = shape32(unit);
                    const float cells = w4 * 0.625f + w8 * 0.25f + w16 * 0.125f;
                    const float perlin = std::clamp(0.5f + GradientFbm(unit, 4, 4, 1u), 0.0f, 1.0f);
                    const float perlinWorley = cells + perlin * (1.0f - cells);
                    const float billows = w8 * 0.625f + w16 * 0.25f + w32 * 0.125f;
                    const float erosion = (1.0f - billows) * 0.45f;
                    shape[index] = std::max((perlinWorley - erosion) / (1.0f - erosion), 0.0f);

                    detail[index] = detail8(unit) * 0.625f + detail16(unit) * 0.25f + detail32(unit) * 0.125f;
                    weather[index] = GradientFbm(unit, 4, 4, 2u);
                }
        });
        Equalize(shape, texels, 1);
        Equalize(detail, texels, 2);
        Equalize(weather, texels, 3);
        return texels;
    }

    const std::vector<std::uint8_t> &CloudNoiseVolume::Baked()
    {
        static std::once_flag once;
        static std::vector<std::uint8_t> texels;
        std::call_once(once, [] { texels = BakeLattice(Size); });
        return texels;
    }

    glm::vec3 CloudNoiseVolume::SampleShape(const glm::vec3 &uvw)
    {
        const auto &texels = Baked();
        const glm::vec3 p = uvw * float(Size) - 0.5f;
        const glm::vec3 cell = glm::floor(p);
        const glm::vec3 f = p - cell;
        const glm::ivec3 base(cell);
        glm::vec3 result{0.0f};
        for (int corner = 0; corner < 8; ++corner)
        {
            const glm::ivec3 offset(corner & 1, (corner >> 1) & 1, corner >> 2);
            const glm::ivec3 c = base + offset;
            const std::size_t index =
                (std::size_t(Wrap(c.z, Size)) * Size + Wrap(c.y, Size)) * Size + Wrap(c.x, Size);
            const float weight = (offset.x ? f.x : 1.0f - f.x) * (offset.y ? f.y : 1.0f - f.y) *
                                 (offset.z ? f.z : 1.0f - f.z);
            result += weight * glm::vec3(texels[index * 4 + 1], texels[index * 4 + 2], texels[index * 4 + 3]);
        }
        return result * (1.0f / 255.0f);
    }

    bool CloudNoiseVolume::Initialize(rhi::IRenderDevice &device)
    {
        const auto &texels = Baked();
        m_texture = rhi::Texture(device, device.CreateTexture(
            {.width = Size, .height = Size, .format = rhi::Format::R8G8B8A8Unorm, .usage = rhi::TextureUsage::Sampled,
             .debugName = "Cloud noise", .sampled = true, .depth = Size, .mipLevels = 1},
            std::as_bytes(std::span(texels))));
        m_sampler = rhi::Sampler(device, device.CreateSampler({.linearFiltering = true, .repeat = true,
                                                               .debugName = "Cloud noise"}));
        return m_texture && m_sampler;
    }
}
