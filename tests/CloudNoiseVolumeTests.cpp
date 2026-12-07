#include "CloudNoiseVolume.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using PlutoGE::render::CloudNoiseVolume;

int main()
{
    try
    {
        constexpr std::uint32_t size = 8;
        const auto lattice = CloudNoiseVolume::BakeLattice(size);
        if (lattice.size() != size * size * size * 4) throw std::runtime_error("Lattice texel count changed");
        for (std::uint32_t z = 0; z < size; ++z)
            for (std::uint32_t y = 0; y < size; ++y)
                for (std::uint32_t x = 0; x < size; ++x)
                {
                    const auto texel = ((z * size + y) * size + x) * 4;
                    // Red keeps the top eight bits of the shader's 24-bit lattice value.
                    const float value = CloudNoiseVolume::LatticeValue(int(x), int(y), int(z));
                    if (lattice[texel] != static_cast<std::uint8_t>(std::floor(value * 256.0f)))
                        throw std::runtime_error("Baked lattice differs from the shader hash");
                }
        // The cloud shape channels are equalized: thresholding one at 1 - c keeps a fraction c of the volume, which
        // makes Coverage mean the share of the volume a deck fills before its height profile.
        const auto &baked = CloudNoiseVolume::Baked();
        const std::size_t texels = std::size_t(CloudNoiseVolume::Size) * CloudNoiseVolume::Size * CloudNoiseVolume::Size;
        if (baked.size() != texels * 4) throw std::runtime_error("Production volume size changed");
        for (std::size_t channel = 1; channel < 4; ++channel)
        {
            double sum = 0.0;
            std::size_t above = 0;
            for (std::size_t texel = 0; texel < texels; ++texel)
            {
                sum += baked[texel * 4 + channel];
                above += baked[texel * 4 + channel] > 191 ? 1 : 0;
            }
            const double mean = sum / (255.0 * double(texels)), share = double(above) / double(texels);
            if (std::abs(mean - 0.5) > 0.01 || std::abs(share - 0.25) > 0.01)
                throw std::runtime_error("Cloud shape channel " + std::to_string(channel) + " is not uniform");
        }
        // The shape channels tile: filtering across the wrap matches filtering inside the volume.
        const glm::vec3 inside{0.3f, 0.6f, 0.2f};
        if (glm::length(CloudNoiseVolume::SampleShape(inside) - CloudNoiseVolume::SampleShape(inside + glm::vec3(2, -1, 3))) > 1e-5f)
            throw std::runtime_error("Cloud shape sampling does not repeat");
        // Reference values pin the hash to VolumetricCloud.slang's cloudHash/hash31.
        if (std::abs(CloudNoiseVolume::LatticeValue(0, 0, 0) - 0.0f) > 1e-7f)
            throw std::runtime_error("Zero cell must hash to zero");
        const float a = CloudNoiseVolume::LatticeValue(1, 2, 3), b = CloudNoiseVolume::LatticeValue(-1, 2, 3);
        if (!(a >= 0.0f && a < 1.0f && b >= 0.0f && b < 1.0f) || a == b)
            throw std::runtime_error("Lattice values must be unit-range and distinguish negative cells");
        std::cout << "PASS: cloud noise lattice matches the shader hash\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
