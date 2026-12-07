#pragma once

#include "PlutoGE/render/rhi/Resource.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace PlutoGE::render
{
    // Baked noise for volumetric clouds and fog, one tiling RGBA8 volume.
    //
    // Red: the lattice of CloudNoise.slang's value noise. Its interpolation
    // hashes lattice corners with smoothstep weights; storing the hashes lets
    // one trilinear fetch at floor(p) + smoothstep(frac(p)) replace eight
    // integer hashes and seven interpolations per octave. Height fog's density
    // noise samples it this way. The lattice repeats every Size cells.
    //
    // Green, blue and alpha are smooth tiling noises for the cloud shape
    // (VolumetricCloudDensity.slang), sampled with ordinary trilinear
    // filtering in tile units, each remapped to a uniform distribution so
    // thresholding a channel at 1 - c keeps a fraction c of the volume:
    //  - green: Perlin-Worley, the billowy base shape. Four octaves of
    //    gradient noise from 4 cells per tile, dilated by Worley cells from 4
    //    to 32 per tile.
    //  - blue: Worley fBm, 8 to 32 cells per tile, the erosion detail.
    //  - alpha: gradient-noise fBm, 4 to 32 cells per tile, the weather map
    //    (coverage and cloud type) and the distortion of the detail.
    // Keep Size in sync with PLUTO_CLOUD_NOISE_VOLUME_SIZE in CloudNoise.slang.
    class CloudNoiseVolume
    {
    public:
        static constexpr std::uint32_t Size = 128;
        // Features per tile of the cloud channels' lowest octave: green and
        // alpha 4, blue 8 (CloudNoise.slang cloudShapeNoise callers).
        static constexpr float ShapeFrequency = 4.0f;
        static constexpr float DetailFrequency = 8.0f;

        // RGBA8 texels, x fastest. Red holds the top eight bits of the shader's hash31.
        [[nodiscard]] static std::vector<std::uint8_t> BakeLattice(std::uint32_t size = Size);
        // The production volume, baked once per process and shared by the GPU texture and CPU estimates.
        [[nodiscard]] static const std::vector<std::uint8_t> &Baked();
        // The shader's cloudHash/hash31 lattice value for an integer cell.
        [[nodiscard]] static float LatticeValue(std::int32_t x, std::int32_t y, std::int32_t z);
        // Green, blue and alpha of the production volume at uvw (tile units,
        // repeating), filtered as the GPU's linear sampler filters them.
        [[nodiscard]] static glm::vec3 SampleShape(const glm::vec3 &uvw);

        bool Initialize(rhi::IRenderDevice &device);
        [[nodiscard]] rhi::TextureHandle Texture() const noexcept { return m_texture.Get(); }
        [[nodiscard]] rhi::SamplerHandle Sampler() const noexcept { return m_sampler.Get(); }

    private:
        rhi::Texture m_texture;
        rhi::Sampler m_sampler;
    };
}
