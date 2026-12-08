// Photometric light profiles (render/LightProfile.h): IES LM-63 parsing, symmetry folding, resampling into the GPU
// table, and the profile atlas' slot management (LightProfileAtlas). Rendering with profiles is checked by
// PlutoGEVulkanRhiTests --light-profiles.
#include "PlutoGE/render/LightProfile.h"
#include "lighting/LightProfileAtlas.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 1.0e-3f) { return std::abs(a - b) <= tolerance; }

    // A downlight: 1000 cd straight down falling to nothing at 90 degrees, the same in every plane.
    constexpr const char *Downlight = R"(IESNA:LM-63-2002
[TEST] downlight
[MANUFAC] PlutoGE
TILT=NONE
1 -1 1 3 1 1 2 0 0 0
1 1 50
0 45 90
0
1000 500 0
)";

    void CheckParsing()
    {
        std::string error;
        const auto profile = ParseIesProfile(Downlight, &error);
        Require(profile.has_value(), "downlight parses: " + error);
        Require(profile->verticalAngles.size() == 3 && profile->horizontalAngles.size() == 1, "angle counts");
        Require(Near(profile->PeakCandela(), 1000.0f), "peak candela");
        Require(Near(profile->Sample(0.0f, 0.0f), 1000.0f) && Near(profile->Sample(22.5f, 123.0f), 750.0f),
                "axially symmetric interpolation");
        Require(profile->Sample(120.0f, 0.0f) == 0.0f, "no light beyond the measured vertical range");

        // Commas, a '+' sign, a candela multiplier and a ballast factor; TILT=INCLUDE with a two-angle table.
        const auto tilted = ParseIesProfile(R"(IESNA91
TILT=INCLUDE
1
2
0, 90
1, 1
1 1000 2 2 1 1 2 0 0 0
0.5 0 10
0 +180
0
100 40
)", &error);
        Require(tilted.has_value(), "tilted file parses: " + error);
        Require(Near(tilted->PeakCandela(), 100.0f), "multiplier and ballast factor scale candela (100 x 2 x 0.5)");

        Require(!ParseIesProfile("no tilt line here", &error) && !error.empty(), "files without TILT are rejected");
        Require(!ParseIesProfile("TILT=NONE\n1 -1 1 3 1 2 2 0 0 0\n1 1 50\n0 45 90\n0\n1 1 1\n", &error) &&
                    error.find("type C") != std::string::npos,
                "type B photometry is rejected");
        Require(!ParseIesProfile("TILT=NONE\n1 -1 1 3 1 1 2 0 0 0\n1 1 50\n0 45 90\n0\n1000\n", &error),
                "truncated candela tables are rejected");
        Require(!ParseIesProfile("TILT=NONE\n1 -1 1 2 1 1 2 0 0 0\n1 1 50\n90 0\n0\n10 10\n", &error),
                "descending angles are rejected");
        std::cout << "PASS IES parsing\n";
    }

    void CheckSymmetry()
    {
        // Quadrant symmetry (0-90 horizontal): brighter towards 90 degrees, mirrored into every quadrant.
        PhotometricProfile quadrant;
        quadrant.verticalAngles = {0.0f, 90.0f};
        quadrant.horizontalAngles = {0.0f, 90.0f};
        quadrant.candela = {10.0f, 10.0f, 30.0f, 30.0f};
        Require(quadrant.IsValid(), "quadrant profile valid");
        for (const float mirrored : {90.0f, 270.0f})
            Require(Near(quadrant.Sample(45.0f, mirrored), 30.0f), "quadrant mirrors to " + std::to_string(mirrored));
        for (const float mirrored : {0.0f, 180.0f, 360.0f})
            Require(Near(quadrant.Sample(45.0f, mirrored), 10.0f), "quadrant mirrors to " + std::to_string(mirrored));
        Require(Near(quadrant.Sample(45.0f, 135.0f), 20.0f), "quadrant folds 135 to 45");

        // Bilateral about the 0-180 plane.
        PhotometricProfile bilateral = quadrant;
        bilateral.horizontalAngles = {0.0f, 180.0f};
        Require(Near(bilateral.Sample(45.0f, 270.0f), 20.0f) && Near(bilateral.Sample(45.0f, 180.0f), 30.0f),
                "bilateral folds 270 to 90");

        // Bilateral about the 90-270 plane.
        PhotometricProfile side = quadrant;
        side.horizontalAngles = {90.0f, 270.0f};
        // Mirrored across the 90-270 plane: 0 folds to 180 (halfway from 90 to 270), 300 to 240 (150 of the 180 degrees).
        Require(Near(side.Sample(45.0f, 0.0f), 20.0f) && Near(side.Sample(45.0f, 300.0f), 10.0f + 20.0f * 150.0f / 180.0f),
                "90-270 bilateral folds into its range");
        std::cout << "PASS IES symmetry\n";
    }

    void CheckTable()
    {
        const auto profile = ParseIesProfile(Downlight);
        Require(profile.has_value(), "downlight parses");
        const auto table = BuildLightProfileTable(*profile);
        Require(table.values.size() == std::size_t(LightProfileTable::kVertical) * LightProfileTable::kHorizontal,
                "table size");
        Require(Near(table.At(0, 0), 1.0f) && Near(table.peakCandela, 1000.0f), "table peak is 1, peak candela kept");
        const std::uint32_t horizon = (LightProfileTable::kVertical - 1) / 2; // about 90 degrees
        Require(table.At(horizon + 2, 0) == 0.0f && table.At(LightProfileTable::kVertical - 1, 5) == 0.0f,
                "nothing above the horizon");
        for (std::uint32_t column = 0; column < LightProfileTable::kVertical; ++column)
            Require(Near(table.At(column, 0), table.At(column, LightProfileTable::kHorizontal - 1)),
                    "the last row repeats the first, so the wrap filters without a seam");
        // Mean over the sphere of 1 - angle / 90 degrees on the lower hemisphere: (1 - 2 / pi) / 2.
        Require(Near(table.meanScale, (1.0f - 2.0f / 3.14159265f) * 0.5f, 0.01f),
                "a downlight's mean is its solid-angle average: " + std::to_string(table.meanScale));
        PhotometricProfile uniform;
        uniform.verticalAngles = {0.0f, 180.0f};
        uniform.horizontalAngles = {0.0f};
        uniform.candela = {50.0f, 50.0f};
        Require(Near(BuildLightProfileTable(uniform).meanScale, 1.0f), "a uniform profile keeps the whole output");
        std::cout << "PASS light profile table\n";
    }

    void CheckAtlasSlots()
    {
        const auto profile = ParseIesProfile(Downlight);
        const auto a = MakeLightProfileAsset("project://A.ies", *profile);
        const auto b = MakeLightProfileAsset("project://B.ies", *profile);
        LightProfileSlots slots;
        const int first = slots.Acquire(a), second = slots.Acquire(b);
        Require(first >= 0 && second >= 0 && first != second, "two profiles take two layers");
        Require(slots.Acquire(a) == first, "a profile keeps its layer");
        Require(slots.Acquire(nullptr) < 0, "no profile, no layer");
        Require(slots.Dirty(), "new profiles need an upload");
        slots.ClearDirty();
        slots.BeginFrame();
        Require(slots.Acquire(b) == second, "layers survive frames while used");
        slots.EndFrame();
        slots.BeginFrame();
        slots.EndFrame(); // a frame using neither: both layers free (a's already did at the end of the last)
        int filled = 0;
        for (int index = 0; index < int(LightProfileSlots::kCapacity) + 4; ++index)
        {
            const auto extra = MakeLightProfileAsset("project://" + std::to_string(index) + ".ies", *profile);
            filled += slots.Acquire(extra) >= 0 ? 1 : 0;
        }
        Require(filled == int(LightProfileSlots::kCapacity), "the atlas holds kCapacity profiles; others go without");
        std::cout << "PASS light profile atlas slots\n";
    }
}

int main()
{
    try
    {
        CheckParsing();
        CheckSymmetry();
        CheckTable();
        CheckAtlasSlots();
        std::cout << "PASS light profiles\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
