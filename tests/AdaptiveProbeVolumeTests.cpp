// Adaptive probe volumes (scene/AdaptiveProbeVolume.h): layout planning, the shaders' lookup stream, shared probes,
// the probe budget, packing, stitching and the .plutoprobes file.
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
#include <algorithm>
#include <vector>

namespace
{
    using namespace PlutoGE::scene;

    void Require(bool condition, const std::string &message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    int Pow3(int exponent)
    {
        int value = 1;
        for (int i = 0; i < exponent; ++i)
            value *= 3;
        return value;
    }

    // A floor of two triangles across the box at height y.
    std::vector<glm::vec3> Floor(glm::vec3 low, glm::vec3 high, float y)
    {
        return {{low.x, y, low.z}, {high.x, y, low.z}, {high.x, y, high.z},
                {low.x, y, low.z}, {high.x, y, high.z}, {low.x, y, high.z}};
    }

    AdaptiveProbeVolume PlanFloor(std::string *message = nullptr, std::size_t budget = 1u << 20)
    {
        AdaptiveProbeLayoutSettings settings;
        settings.origin = {0, 0, 0};
        settings.size = {54, 27, 54};
        settings.spacing = 1;
        settings.levels = 3;
        settings.probeBudget = budget;
        auto volume = PlanAdaptiveProbeVolume(settings, Floor({0, 0, 0}, {54, 0, 54}, 2.5f), message);
        Require(volume.has_value(), "The floor volume was not planned");
        return std::move(*volume);
    }

    bool BrickContains(const AdaptiveProbeBrick &brick, glm::vec3 lattice)
    {
        const float extent = static_cast<float>(Pow3(brick.level + 1));
        return glm::all(glm::greaterThanEqual(lattice, glm::vec3(brick.lattice))) &&
               glm::all(glm::lessThan(lattice, glm::vec3(brick.lattice) + extent));
    }

    void CheckLayout()
    {
        const auto volume = PlanFloor();
        Require(volume.levels == 3 && volume.spacing == 1.0f && volume.topResolution == glm::ivec3(2, 1, 2),
                "The plan does not keep the requested spacing and levels");
        // Level-0 bricks fill the level-1 nodes the floor passes through (a refined node has all 27 children); the
        // bricks far above it are coarse.
        int fine = 0, coarse = 0;
        for (const auto &brick : volume.bricks)
        {
            if (brick.level == 0)
            {
                ++fine;
                Require(brick.lattice.y < 9, "A finest brick lies outside the nodes holding geometry");
            }
            if (brick.level == 2)
                ++coarse;
        }
        Require(fine > 0 && coarse == 0, "Bricks at the floor are not the finest, or a top cell over it stayed whole");
        Require(std::ranges::any_of(volume.bricks, [](const auto &brick) { return brick.level == 1 && brick.lattice.y >= 9; }),
                "Open air above the floor is not coarser");
        // Bricks tile the grid: their volumes add up to it.
        long long covered = 0;
        for (const auto &brick : volume.bricks)
            covered += static_cast<long long>(Pow3(brick.level + 1)) * Pow3(brick.level + 1) * Pow3(brick.level + 1);
        const glm::ivec3 units = volume.topResolution * volume.TopLattice();
        Require(covered == static_cast<long long>(units.x) * units.y * units.z, "Bricks overlap or leave gaps");
        // Neighbouring bricks share border probes, each lattice point is one probe.
        Require(volume.ProbeCount() < volume.bricks.size() * 64, "Border probes are not shared");
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            for (int probe = 0; probe < 64; ++probe)
            {
                const auto &record = volume.bricks[brick];
                const glm::ivec3 expected = record.lattice + glm::ivec3(probe % 4, probe / 4 % 4, probe / 16) * Pow3(record.level);
                Require(volume.probeLattice[volume.brickProbes[brick * 64 + probe]] == expected,
                        "A brick names a probe at another lattice point");
            }
        std::cout << "PASS layout: " << volume.bricks.size() << " bricks, " << volume.ProbeCount() << " probes\n";
    }

    void CheckLookup()
    {
        const auto volume = PlanFloor();
        const auto index = BuildAdaptiveProbeIndex(volume);
        Require(!index.words.empty() && index.bricksBase > 0, "No lookup stream");
        std::mt19937 random(7);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        const glm::vec3 size = volume.GridSize();
        for (int sample = 0; sample < 20000; ++sample)
        {
            const glm::vec3 position = glm::vec3(unit(random), unit(random), unit(random)) * size * 0.9999f;
            const auto cell = FindAdaptiveProbeCell(volume, index, position);
            Require(cell.brick >= 0, "A point inside the volume finds no brick");
            const auto &brick = volume.bricks[static_cast<std::size_t>(cell.brick)];
            const glm::vec3 lattice = (position - volume.origin) / volume.spacing;
            Require(BrickContains(brick, lattice), "The lookup finds a brick that does not contain the point");
            // The cell and fraction reconstruct the point.
            const glm::vec3 rebuilt = glm::vec3(brick.lattice) + (glm::vec3(cell.cell) + cell.fraction) * static_cast<float>(Pow3(brick.level));
            Require(glm::length(rebuilt - lattice) < 0.001f, "The cell and fraction do not locate the point");
        }
        Require(FindAdaptiveProbeCell(volume, index, {-1, 1, 1}).brick < 0 &&
                FindAdaptiveProbeCell(volume, index, {1, 1, size.z + 1}).brick < 0, "A point outside the volume finds a brick");
        std::cout << "PASS lookup: 20000 points against brick bounds\n";
    }

    void CheckBudget()
    {
        std::string message;
        const auto full = PlanFloor();
        const auto volume = PlanFloor(&message, full.ProbeCount() / 4);
        Require(volume.levels == full.levels && volume.spacing > full.spacing && volume.ProbeCount() <= full.ProbeCount() / 4,
                "Over the budget the spacing does not widen");
        // Widened just enough: a quarter of the probes takes about twice the spacing near a floor, not three times.
        // Widened just enough: a tenth finer no longer fits.
        AdaptiveProbeLayoutSettings finer;
        finer.origin = {0, 0, 0};
        finer.size = {54, 27, 54};
        finer.spacing = volume.spacing * 0.9f;
        finer.levels = volume.levels;
        finer.probeBudget = 1u << 20;
        const auto finerPlan = PlanAdaptiveProbeVolume(finer, Floor({0, 0, 0}, {54, 0, 54}, 2.5f));
        Require(finerPlan && finerPlan->ProbeCount() > full.ProbeCount() / 4,
                "Over the budget the spacing widens further than the budget needs");
        Require(!message.empty(), "Coarsening is not reported");
        std::cout << "PASS budget: " << message << "\n";
    }

    // A box fitted to a 14 km floor (Bistro's ground plane) at 0.5 m spacing once marked tens of millions of bricks and
    // ran out of memory. As one triangle and as 80,000 (each too small to prove anything alone), it must widen to fit.
    void CheckHugeBox()
    {
        AdaptiveProbeLayoutSettings settings;
        settings.origin = {0, 0, 0};
        settings.size = {14000, 40, 14000};
        settings.spacing = 0.5f;
        settings.levels = 3;
        settings.probeBudget = 262144;
        const auto start = std::chrono::steady_clock::now();
        std::string message;
        const auto single = PlanAdaptiveProbeVolume(settings, Floor({0, 0, 0}, {14000, 0, 14000}, 2.5f), &message);
        Require(single && single->ProbeCount() <= settings.probeBudget && single->spacing > 10.0f && !message.empty(),
                "A 14 km floor does not widen to fit the budget");
        std::vector<glm::vec3> tiles;
        constexpr int kTiles = 200;
        const float tile = 14000.0f / kTiles;
        for (int z = 0; z < kTiles; ++z)
            for (int x = 0; x < kTiles; ++x)
            {
                const auto quad = Floor({x * tile, 0, z * tile}, {(x + 1) * tile, 0, (z + 1) * tile}, 2.5f);
                tiles.insert(tiles.end(), quad.begin(), quad.end());
            }
        const auto tiled = PlanAdaptiveProbeVolume(settings, tiles, &message);
        Require(tiled && tiled->ProbeCount() <= settings.probeBudget && tiled->spacing > 10.0f,
                "A 14 km floor of small tiles does not widen to fit the budget");
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "PASS huge box: " << single->ProbeCount() << " and " << tiled->ProbeCount() << " probes at "
                  << single->spacing << " / " << tiled->spacing << " m spacing in " << seconds << " s\n";
    }

    // Automatic probes' box: a level of small triangles (a 60 x 12 x 40 m town of 20 x 20 small blocks) is covered
    // with a margin, while a 10 km ground plane through it and a stray prop 3 km away are left out. A plain 200 m floor
    // of two triangles is still covered whole, and a handful of triangles needs no trimming.
    void CheckAutomaticBounds()
    {
        std::vector<glm::vec3> corners;
        for (int x = 0; x < 20; ++x)
            for (int z = 0; z < 20; ++z)
                for (int level = 0; level < 4; ++level)
                {
                    const glm::vec3 base(float(x) * 3.0f, float(level) * 4.0f, float(z) * 2.0f);
                    for (const auto &corner : Floor(base, base + glm::vec3(2.0f, 0.0f, 1.5f), base.y))
                        corners.push_back(corner);
                }
        const auto ground = Floor({-5000, 0, -5000}, {5000, 0, 5000}, -0.1f);
        corners.insert(corners.end(), ground.begin(), ground.end());
        const auto stray = Floor({3000, 0, 3000}, {3001, 0, 3001}, 5.0f);
        corners.insert(corners.end(), stray.begin(), stray.end());
        const auto bounds = FitAutomaticProbeBounds(corners);
        Require(bounds.has_value(), "No automatic bounds for a town");
        const glm::vec3 high = bounds->origin + bounds->size;
        Require(bounds->origin.x <= 0.0f && bounds->origin.z <= 0.0f && high.x >= 59.0f && high.z >= 39.5f && high.y >= 12.0f,
                "The automatic box does not cover the town");
        Require(bounds->origin.x >= -10.0f && high.x <= 70.0f && high.z <= 50.0f && bounds->origin.y >= -10.0f,
                "The automatic box takes in the ground plane or the stray prop");
        Require(bounds->origin.x <= -2.0f && high.y >= 14.0f, "The automatic box has no margin for moving objects");

        const auto floor = Floor({0, 0, 0}, {200, 0, 200}, 0.0f);
        const auto plain = FitAutomaticProbeBounds(floor);
        Require(plain && plain->origin.x <= 0.0f && plain->origin.x + plain->size.x >= 200.0f &&
                    plain->origin.z + plain->size.z >= 200.0f,
                "A 200 m floor of two triangles is not covered whole");
        Require(!FitAutomaticProbeBounds(std::vector<glm::vec3>{}), "Bounds without triangles");
        std::cout << "PASS automatic probe bounds\n";
    }

    void CheckPacking()
    {
        auto volume = PlanFloor();
        AdaptiveProbe probe;
        probe.valid = true;
        probe.offset = {0.01f, -0.02f, 0.0f};
        for (int c = 0; c < 9; ++c)
            probe.sh[c] = glm::vec3(0.5f * c, 1.0f + c, -0.25f * c);
        probe.skyVisibility = {0.1f, -0.2f, 0.3f, 0.75f};
        probe.sunVisibility = 0.5f;
        for (int d = 0; d < 64; ++d)
            probe.distances[d] = 0.5f + d * 0.25f;
        volume.SetProbe(3, probe);
        const auto read = volume.GetProbe(3);
        Require(read.valid && glm::length(read.offset - probe.offset) < 1e-3f && read.sunVisibility == 0.5f &&
                glm::length(read.skyVisibility - probe.skyVisibility) < 1e-3f, "Probe validity, offset or visibility do not round-trip");
        for (int c = 0; c < 9; ++c)
            Require(glm::length(read.sh[c] - probe.sh[c]) < 1e-2f, "SH do not round-trip");
        for (int d = 0; d < 64; ++d)
            Require(std::abs(read.distances[d] - probe.distances[d]) < 0.01f, "Distances do not round-trip");
        Require(glm::length(volume.ProbePosition(3) - (volume.LatticePosition(volume.probeLattice[3]) + probe.offset)) < 1e-3f,
                "The probe position is not its lattice point plus its offset");
        std::cout << "PASS packing: " << volume.MemoryBytes() / volume.ProbeCount() << " bytes a probe\n";
    }

    void CheckStitching()
    {
        auto volume = PlanFloor();
        // Probes of coarser bricks (including those a finest brick shares with them) carry a linear function of position;
        // probes only finest bricks use, a constant that differs from it.
        const auto linear = [](glm::vec3 lattice) { return 1.0f + 0.1f * lattice.x + 0.05f * lattice.y; };
        std::vector<int> coarsestLevel(volume.ProbeCount(), -1);
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            for (int probe = 0; probe < 64; ++probe)
            {
                auto &level = coarsestLevel[volume.brickProbes[brick * 64 + probe]];
                level = std::max(level, volume.bricks[brick].level);
            }
        for (std::size_t probe = 0; probe < volume.ProbeCount(); ++probe)
        {
            AdaptiveProbe value;
            value.valid = true;
            value.sh[0] = glm::vec3(coarsestLevel[probe] == 0 ? 100.0f : linear(glm::vec3(volume.probeLattice[probe])));
            volume.SetProbe(probe, value);
        }
        StitchAdaptiveProbeVolume(volume);
        // A level-0 brick's probes on a face against a coarser brick now continue the coarse function; its interior
        // probes keep their own value.
        const auto index = BuildAdaptiveProbeIndex(volume);
        int stitched = 0, kept = 0;
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
        {
            const auto &record = volume.bricks[brick];
            if (record.level != 0)
                continue;
            for (int axis = 0; axis < 3; ++axis)
                for (int side = 0; side < 2; ++side)
                {
                    glm::vec3 across = glm::vec3(record.lattice) + 1.5f;
                    across[axis] = static_cast<float>(record.lattice[axis]) + (side ? 3.5f : -0.5f);
                    const auto neighbour = FindAdaptiveProbeCell(volume, index, volume.origin + across * volume.spacing);
                    if (neighbour.brick < 0 || volume.bricks[static_cast<std::size_t>(neighbour.brick)].level == 0)
                        continue;
                    for (int b = 0; b < 4; ++b)
                        for (int a = 0; a < 4; ++a)
                        {
                            glm::ivec3 ijk(0);
                            ijk[axis] = side ? 3 : 0;
                            ijk[(axis + 1) % 3] = a;
                            ijk[(axis + 2) % 3] = b;
                            const auto id = volume.brickProbes[brick * 64 + ijk.x + 4 * (ijk.y + 4 * ijk.z)];
                            const float value = volume.GetProbe(id).sh[0].x;
                            const float expected = linear(glm::vec3(volume.probeLattice[id]));
                            if (std::abs(value - expected) > 0.02f * expected)
                                throw std::runtime_error("A border probe against a coarser brick is not stitched: " +
                                                         std::to_string(value) + " vs " + std::to_string(expected));
                            ++stitched;
                        }
                }
            const auto interior = volume.brickProbes[brick * 64 + 1 + 4 * (1 + 4 * 1)];
            if (volume.GetProbe(interior).sh[0].x == 100.0f)
                ++kept;
        }
        Require(stitched > 0, "No face against a coarser brick was found");
        Require(kept > 0, "Stitching changed interior probes");
        std::cout << "PASS stitching: " << stitched << " border probes\n";
    }

    void CheckFile()
    {
        auto volume = PlanFloor();
        volume.skyIrradianceScale = 3.0f;
        volume.hasSkyVisibility = true;
        volume.hasSunVisibility = true;
        volume.sunVisibilityDirection = {0, -1, 0};
        AdaptiveProbe probe;
        probe.valid = true;
        probe.sh[4] = {1, 2, 3};
        volume.SetProbe(volume.ProbeCount() - 1, probe);
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEAdaptiveProbeTest.plutoprobes";
        std::string error;
        Require(WriteAdaptiveProbeFile(path, volume, &error), "Write failed: " + error);
        const auto read = ReadAdaptiveProbeFile(path, &error);
        std::filesystem::remove(path);
        Require(read.has_value(), "Read failed: " + error);
        Require(read->origin == volume.origin && read->size == volume.size && read->spacing == volume.spacing &&
                read->levels == volume.levels && read->topResolution == volume.topResolution &&
                read->skyIrradianceScale == 3.0f && read->hasSkyVisibility && read->hasSunVisibility &&
                read->sunVisibilityDirection == volume.sunVisibilityDirection, "The header does not round-trip");
        Require(read->brickProbes == volume.brickProbes && read->probeTexels == volume.probeTexels &&
                read->probeLattice == volume.probeLattice && read->bricks.size() == volume.bricks.size(),
                "Bricks, probes or lattice points do not round-trip");
        std::cout << "PASS file round trip\n";
    }

    // Streamed sections: bricks refined for one section's geometry alone belong to its group, under a fallback brick of
    // the node they refine; bricks refined for the scene's own geometry stay resident even beside a section's.
    void CheckSections()
    {
        AdaptiveProbeLayoutSettings settings;
        settings.origin = {0, 0, 0};
        settings.size = {54, 27, 54};
        settings.spacing = 1;
        settings.levels = 3;
        // The scene's floor under the x < 24 part; section 0 a ledge high in that half (its own level-1 node), section
        // 1 a floor in the empty half (a whole top cell), section 2 the same top cell's far corner, so that top cell is
        // shared: one group of sections 1 and 2.
        auto corners = Floor({0, 0, 0}, {24, 0, 54}, 2.5f); // its one-unit margin stays out of the x >= 27 top cells
        std::vector<std::int32_t> owners(2, -1);
        for (const auto &[low, high, y, owner] : {std::tuple{glm::vec3(3, 0, 30), glm::vec3(6, 0, 33), 22.5f, 0},
                                                  std::tuple{glm::vec3(30, 0, 30), glm::vec3(40, 0, 40), 5.5f, 1},
                                                  std::tuple{glm::vec3(50, 0, 50), glm::vec3(53, 0, 53), 20.5f, 2}})
        {
            const auto floor = Floor(low, high, y);
            corners.insert(corners.end(), floor.begin(), floor.end());
            owners.insert(owners.end(), 2, owner);
        }
        std::string message;
        auto planned = PlanAdaptiveProbeVolume(settings, corners, &message, owners);
        Require(planned.has_value(), "The sectioned volume was not planned: " + message);
        auto &volume = *planned;
        Require(volume.IsValid(), "The sectioned volume is not valid");
        Require(volume.groups.size() == 2, "Expected two groups, got " + std::to_string(volume.groups.size()));
        const auto groupOf = [&](std::vector<std::uint32_t> sections) {
            for (std::size_t g = 0; g < volume.groups.size(); ++g)
                if (volume.groups[g].sections == sections)
                    return static_cast<std::int32_t>(g);
            throw std::runtime_error("No group of the expected sections");
        };
        const std::int32_t ledge = groupOf({0}), shared = groupOf({1, 2});
        int ledgeFallbacks = 0, sharedFallbacks = 0;
        for (const auto &brick : volume.bricks)
            if (brick.fallback)
            {
                (brick.group == ledge ? ledgeFallbacks : sharedFallbacks) += 1;
                Require(brick.group == ledge ? brick.level == 1 : brick.level == 2,
                        "A fallback brick is not the node its section refined");
            }
        Require(ledgeFallbacks == 1 && sharedFallbacks == 1, "Expected one fallback brick a group");
        // Each group brick lies in its group's fallback brick; the floor's bricks are resident.
        for (const auto &brick : volume.bricks)
        {
            if (brick.group < 0 || brick.fallback)
                continue;
            const bool inside = std::ranges::any_of(volume.bricks, [&](const AdaptiveProbeBrick &fallback) {
                return fallback.fallback && fallback.group == brick.group && BrickContains(fallback, glm::vec3(brick.lattice));
            });
            Require(inside && brick.level < (brick.group == ledge ? 1 : 2), "A group brick lies outside its fallback brick");
        }
        const auto index = BuildAdaptiveProbeIndex(volume);
        Require(volume.bricks[static_cast<std::size_t>(FindAdaptiveProbeCell(volume, index, {10, 2.5f, 10}).brick)].group == -1,
                "The scene's floor is not in resident bricks");
        const auto ledgeCell = FindAdaptiveProbeCell(volume, index, {4.5f, 22.5f, 31.5f});
        Require(ledgeCell.brick >= 0 && volume.bricks[static_cast<std::size_t>(ledgeCell.brick)].group == ledge &&
                    !volume.bricks[static_cast<std::size_t>(ledgeCell.brick)].fallback,
                "The index does not hold the loaded state at the ledge");
        // The fallback brick's entries are those its group's bricks take.
        for (std::int32_t g = 0; g < static_cast<std::int32_t>(volume.groups.size()); ++g)
        {
            std::vector<std::uint32_t> fine, coarse;
            for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
                if (volume.bricks[brick].group == g)
                {
                    const auto entries = AdaptiveProbeBrickEntries(volume, index, brick);
                    (volume.bricks[brick].fallback ? coarse : fine).insert(
                        (volume.bricks[brick].fallback ? coarse : fine).end(), entries.begin(), entries.end());
                }
            std::ranges::sort(fine);
            std::ranges::sort(coarse);
            Require(!fine.empty() && fine == coarse, "A fallback brick's entries differ from its group's bricks'");
            for (const auto entry : fine)
                Require(volume.bricks[index.words[entry] & kAdaptiveProbeBrickMask].group == g &&
                            !volume.bricks[index.words[entry] & kAdaptiveProbeBrickMask].fallback,
                        "An entry of a group does not name the group's brick");
        }
        // Paging: a group's probes are used only by its bricks; fallback probes stay resident.
        const auto paging = BuildAdaptiveProbePaging(volume);
        std::vector<std::int32_t> probeGroup(volume.ProbeCount(), -2);
        for (const auto probe : paging.residentProbes)
            probeGroup[probe] = -1;
        std::size_t paged = 0;
        for (std::size_t g = 0; g < paging.groups.size(); ++g)
            for (const auto probe : paging.groups[g].probes)
            {
                Require(probeGroup[probe] == -2, "A probe is paged twice or also resident");
                probeGroup[probe] = static_cast<std::int32_t>(g);
                ++paged;
            }
        Require(std::ranges::none_of(probeGroup, [](std::int32_t g) { return g == -2; }), "A probe is in no page");
        Require(paged > 0, "No probe is paged with a section");
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
        {
            const auto &record = volume.bricks[brick];
            for (std::size_t probe = 0; probe < 64; ++probe)
            {
                const auto owner = probeGroup[volume.brickProbes[brick * 64 + probe]];
                Require(owner == -1 || (owner == record.group && !record.fallback),
                        "A brick uses a probe paged with another group, or a fallback brick a paged probe");
            }
        }
        // Without section owners the plan has no groups and the same bricks as one made without owners.
        const auto plain = PlanAdaptiveProbeVolume(settings, corners);
        const auto allScene = PlanAdaptiveProbeVolume(settings, corners, nullptr, std::vector<std::int32_t>(owners.size(), -1));
        Require(plain && allScene && plain->groups.empty() && allScene->groups.empty() &&
                    plain->brickProbes == allScene->brickProbes &&
                    std::ranges::none_of(plain->bricks, [](const AdaptiveProbeBrick &brick) { return brick.group >= 0; }),
                "A plan without sections differs from one with every triangle the scene's");
        // The file keeps the sections, groups and brick groups.
        volume.sections = {"Sections/Ledge.plutoscene", "Sections/East.plutoscene", "Sections/Corner.plutoscene"};
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEAdaptiveProbeSections.plutoprobes";
        std::string error;
        Require(WriteAdaptiveProbeFile(path, volume, &error), "Write failed: " + error);
        const auto read = ReadAdaptiveProbeFile(path, &error);
        std::filesystem::remove(path);
        Require(read.has_value(), "Read failed: " + error);
        Require(read->sections == volume.sections && read->groups.size() == volume.groups.size() &&
                    std::ranges::equal(read->groups, volume.groups, [](const auto &a, const auto &b) { return a.sections == b.sections; }) &&
                    std::ranges::equal(read->bricks, volume.bricks, [](const auto &a, const auto &b) {
                        return a.lattice == b.lattice && a.level == b.level && a.group == b.group && a.fallback == b.fallback;
                    }),
                "Sections, groups or brick groups do not round-trip");
        volume.sections.resize(1);
        Require(!WriteAdaptiveProbeFile(path, volume, &error), "A group naming a missing section was written");
        std::cout << "PASS sections: " << volume.bricks.size() << " bricks, " << paged << " of " << volume.ProbeCount()
                  << " probes paged in " << volume.groups.size() << " groups\n";
    }

    // A scene that names its .plutoprobes file loads the probes back; re-deserializing with the same file (the inspector
    // does on every edit) keeps the probes in memory rather than reading the file again.
    void CheckComponentReload()
    {
        auto volume = PlanFloor();
        const auto path = std::filesystem::temp_directory_path() / "PlutoGEAdaptiveProbeComponent.plutoprobes";
        std::string error;
        Require(WriteAdaptiveProbeFile(path, volume, &error), "Write failed: " + error);
        AdaptiveProbeVolumeComponent saved;
        saved.SetBakedVolume(volume);
        Require(saved.GetDataReference().empty(), "A new bake keeps the old file's reference");
        saved.SetDataReference(path.generic_string());
        const auto properties = saved.Serialize();
        AdaptiveProbeVolumeComponent loaded;
        loaded.Deserialize(properties);
        Require(loaded.GetBakedVolume() && loaded.GetBakedVolume()->ProbeCount() == volume.ProbeCount() &&
                    loaded.GetBakedVolume()->probeTexels == volume.probeTexels,
                "The component does not load its baked data file");
        const auto *resident = loaded.GetBakedVolume().get();
        const auto revision = loaded.GetRevision();
        loaded.Deserialize(loaded.Serialize());
        Require(loaded.GetBakedVolume().get() == resident && loaded.GetRevision() == revision,
                "Re-deserializing with the same file reloads the probes");
        std::filesystem::remove(path);
        AdaptiveProbeVolumeComponent missing;
        missing.Deserialize(properties);
        Require(!missing.GetBakedVolume() && missing.GetDataReference() == path.generic_string(),
                "A missing data file is not reported as unbaked with its reference kept");
        std::cout << "PASS component reload\n";
    }
}

int main()
{
    try
    {
        CheckLayout();
        CheckLookup();
        CheckBudget();
        CheckHugeBox();
        CheckAutomaticBounds();
        CheckPacking();
        CheckStitching();
        CheckFile();
        CheckSections();
        CheckComponentReload();
        std::cout << "All adaptive probe volume checks passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
