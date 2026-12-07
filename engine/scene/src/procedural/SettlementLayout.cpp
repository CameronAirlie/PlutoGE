#include "PlutoGE/scene/procedural/SettlementLayout.h"

#include "PlutoGE/scene/procedural/ProceduralNoise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <sstream>

namespace PlutoGE::scene::procedural
{
    namespace
    {
        using Polygon = std::vector<glm::vec2>;

        constexpr std::array<std::string_view, SettlementPartCount> PartNames{"Urban", "Streets", "Blocks", "Plazas", "Parks", "Roofs", "Density"};
        constexpr std::array<std::string_view, SettlementBuildingRoleCount> RoleNames{"Terrace", "House", "Tower", "Industrial", "Landmark"};
        constexpr std::uint64_t GeneratedIdBit = 1ull << 63; // FoliageComponent's ProceduralFoliageInstanceIdBit
        constexpr float EdgeSoftness = 1.0f;                // metres over which a part's coverage eases out

        float SmoothStep(float edge0, float edge1, float x)
        {
            if (edge1 <= edge0)
                return x >= edge1 ? 1.0f : 0.0f;
            const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        float Soft(float signedDistance) { return std::clamp(0.5f - signedDistance / EdgeSoftness, 0.0f, 1.0f); }

        float Cross(glm::vec2 a, glm::vec2 b) { return a.x * b.y - a.y * b.x; }

        float Area(const Polygon &polygon)
        {
            float area = 0.0f;
            for (std::size_t i = 0, count = polygon.size(); i < count; ++i)
                area += Cross(polygon[i], polygon[(i + 1) % count]);
            return 0.5f * area;
        }

        glm::vec2 Centroid(const Polygon &polygon)
        {
            const float area = Area(polygon);
            if (std::abs(area) < 1e-4f)
            {
                glm::vec2 sum(0.0f);
                for (const auto &point : polygon)
                    sum += point;
                return polygon.empty() ? sum : sum / static_cast<float>(polygon.size());
            }
            glm::vec2 centre(0.0f);
            for (std::size_t i = 0, count = polygon.size(); i < count; ++i)
            {
                const auto &a = polygon[i], &b = polygon[(i + 1) % count];
                centre += (a + b) * Cross(a, b);
            }
            return centre / (6.0f * area);
        }

        float Radius(const Polygon &polygon, glm::vec2 centre)
        {
            float radius = 0.0f;
            for (const auto &point : polygon)
                radius = std::max(radius, glm::distance(point, centre));
            return radius;
        }

        // Keeps the part of a convex polygon where dot(normal, p) <= offset (Sutherland-Hodgman against one plane).
        Polygon Clip(const Polygon &polygon, glm::vec2 normal, float offset)
        {
            Polygon out;
            const std::size_t count = polygon.size();
            out.reserve(count + 1);
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto &a = polygon[i], &b = polygon[(i + 1) % count];
                const float da = glm::dot(normal, a) - offset, db = glm::dot(normal, b) - offset;
                if (da <= 0.0f)
                    out.push_back(a);
                if ((da <= 0.0f) != (db <= 0.0f))
                    out.push_back(a + (b - a) * (da / (da - db)));
            }
            return out.size() >= 3 ? out : Polygon{};
        }

        // Signed distance to a convex counter-clockwise polygon: negative inside (exact), positive outside (exact
        // along the edges, a little short near corners, which only softens corners).
        float SignedDistance(const Polygon &polygon, glm::vec2 point)
        {
            float distance = -1.0e9f;
            for (std::size_t i = 0, count = polygon.size(); i < count; ++i)
            {
                const auto &a = polygon[i], &b = polygon[(i + 1) % count];
                const glm::vec2 edge = b - a;
                const float length = glm::length(edge);
                if (length < 1e-5f)
                    continue;
                const glm::vec2 outward(edge.y / length, -edge.x / length);
                distance = std::max(distance, glm::dot(point - a, outward));
            }
            return distance;
        }

        float Random(std::uint32_t seed, std::uint32_t a, std::uint32_t b = 0, std::uint32_t c = 0)
        {
            return UnitFloat(Hash(seed, a, b, c));
        }

        std::uint32_t GridCoordinate(float value, float size) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(value / size))); }

        std::string Escape(std::string_view text)
        {
            static constexpr char Hex[] = "0123456789ABCDEF";
            std::string out;
            for (const char c : text)
            {
                const auto byte = static_cast<unsigned char>(c);
                if (byte <= ' ' || c == '%' || c == '=' || byte >= 0x7f)
                    out += '%', out += Hex[byte >> 4], out += Hex[byte & 15];
                else
                    out += c;
            }
            return out;
        }

        std::string Unescape(std::string_view text)
        {
            std::string out;
            for (std::size_t i = 0; i < text.size(); ++i)
            {
                if (text[i] == '%' && i + 2 < text.size())
                {
                    const auto digit = [](char c) { return c >= 'A' ? (c & ~32) - 'A' + 10 : c - '0'; };
                    out += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
                    i += 2;
                }
                else
                    out += text[i];
            }
            return out;
        }

        float ParseFloat(std::string_view text, float fallback)
        {
            try
            {
                return std::stof(std::string(text));
            }
            catch (...)
            {
                return fallback;
            }
        }

        SettlementSettings Sanitized(SettlementSettings settings)
        {
            const auto finite = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
            settings.radius = std::clamp(finite(settings.radius, 1200.0f), 50.0f, 20000.0f);
            settings.core = std::clamp(finite(settings.core, 0.35f), 0.0f, 1.0f);
            settings.blockSize = std::clamp(finite(settings.blockSize, 70.0f), 20.0f, 1000.0f);
            settings.outerBlockSize = std::clamp(finite(settings.outerBlockSize, 130.0f), settings.blockSize, 2000.0f);
            settings.streetWidth = std::clamp(finite(settings.streetWidth, 8.0f), 2.0f, settings.blockSize * 0.5f);
            settings.outerStreetWidth = std::clamp(finite(settings.outerStreetWidth, 12.0f), 2.0f, settings.outerBlockSize * 0.5f);
            settings.avenueWidth = std::clamp(finite(settings.avenueWidth, 24.0f), 2.0f, 200.0f);
            settings.avenues = std::clamp(settings.avenues, 0, 16);
            settings.ringRadius = std::clamp(finite(settings.ringRadius, 0.5f), 0.0f, 1.0f);
            settings.irregularity = std::clamp(finite(settings.irregularity, 0.85f), 0.0f, 1.0f);
            settings.edgeBreakup = std::clamp(finite(settings.edgeBreakup, 0.3f), 0.0f, 0.9f);
            for (float *chance : {&settings.plazaChance, &settings.parkChance, &settings.industryChance, &settings.towerChance})
                *chance = std::clamp(finite(*chance, 0.0f), 0.0f, 1.0f);
            settings.maxSlope = std::clamp(finite(settings.maxSlope, 16.0f), 0.0f, 89.0f);
            settings.waterLevel = finite(settings.waterLevel, 0.0f);
            for (auto &building : settings.buildings)
            {
                building.footprint = glm::max(building.footprint, glm::vec2(1.0f));
                building.density = glm::clamp(building.density, glm::vec2(0.0f), glm::vec2(1.0f));
                building.weight = std::max(finite(building.weight, 1.0f), 0.0f);
            }
            return settings;
        }
    }

    std::string_view ToString(SettlementPart part) { return PartNames[static_cast<std::size_t>(part)]; }
    std::string_view ToString(SettlementBuildingRole role) { return RoleNames[static_cast<std::size_t>(role)]; }

    std::optional<SettlementPart> ParseSettlementPart(std::string_view text)
    {
        for (std::size_t index = 0; index < PartNames.size(); ++index)
            if (PartNames[index] == text)
                return static_cast<SettlementPart>(index);
        return std::nullopt;
    }

    std::optional<SettlementBuildingRole> ParseSettlementBuildingRole(std::string_view text)
    {
        for (std::size_t index = 0; index < RoleNames.size(); ++index)
            if (RoleNames[index] == text)
                return static_cast<SettlementBuildingRole>(index);
        return std::nullopt;
    }

    std::string EncodeSettlementBuildings(const std::vector<SettlementBuildingType> &buildings)
    {
        std::ostringstream out;
        for (const auto &building : buildings)
            out << "building type=" << Escape(building.foliageType) << " role=" << ToString(building.role)
                << " width=" << building.footprint.x << " depth=" << building.footprint.y << " min=" << building.density.x
                << " max=" << building.density.y << " weight=" << building.weight << "\n";
        return out.str();
    }

    std::vector<SettlementBuildingType> DecodeSettlementBuildings(std::string_view text)
    {
        std::vector<SettlementBuildingType> buildings;
        std::size_t begin = 0;
        while (begin < text.size())
        {
            const auto end = std::min(text.find('\n', begin), text.size());
            const std::string_view line = text.substr(begin, end - begin);
            begin = end + 1;
            if (line.rfind("building", 0) != 0)
                continue;
            SettlementBuildingType building;
            std::size_t position = 0;
            while (position < line.size())
            {
                const auto next = std::min(line.find(' ', position), line.size());
                const auto field = line.substr(position, next - position);
                position = next + 1;
                const auto equals = field.find('=');
                if (equals == std::string_view::npos)
                    continue;
                const auto key = field.substr(0, equals), value = field.substr(equals + 1);
                if (key == "type")
                    building.foliageType = Unescape(value);
                else if (key == "role")
                    building.role = ParseSettlementBuildingRole(value).value_or(building.role);
                else if (key == "width")
                    building.footprint.x = ParseFloat(value, building.footprint.x);
                else if (key == "depth")
                    building.footprint.y = ParseFloat(value, building.footprint.y);
                else if (key == "min")
                    building.density.x = ParseFloat(value, building.density.x);
                else if (key == "max")
                    building.density.y = ParseFloat(value, building.density.y);
                else if (key == "weight")
                    building.weight = ParseFloat(value, building.weight);
            }
            if (!building.foliageType.empty())
                buildings.push_back(std::move(building));
        }
        return buildings;
    }

    std::uint64_t SettlementLayout::GridKey(int x, int z) const
    {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(z);
    }

    void SettlementLayout::NearestCells(glm::vec2 world, int &nearest, int &second) const
    {
        nearest = second = -1;
        float best = 1.0e30f, next = 1.0e30f;
        const int cx = static_cast<int>(std::floor(world.x / m_gridSize)), cz = static_cast<int>(std::floor(world.y / m_gridSize));
        // Rings outward until the second nearest seed found is nearer than anything a further ring could hold.
        for (int ring = 0; ring <= 8; ++ring)
        {
            for (int z = cz - ring; z <= cz + ring; ++z)
                for (int x = cx - ring; x <= cx + ring; ++x)
                {
                    if (std::max(std::abs(x - cx), std::abs(z - cz)) != ring)
                        continue;
                    const auto found = m_cellGrid.find(GridKey(x, z));
                    if (found == m_cellGrid.end())
                        continue;
                    for (const auto index : found->second)
                    {
                        const glm::vec2 offset = m_cells[index].seed - world;
                        const float distance = glm::dot(offset, offset);
                        if (distance < best)
                        {
                            next = best, second = nearest;
                            best = distance, nearest = static_cast<int>(index);
                        }
                        else if (distance < next)
                            next = distance, second = static_cast<int>(index);
                    }
                }
            const float reach = static_cast<float>(ring) * m_gridSize;
            if (second >= 0 && next <= reach * reach)
                return;
        }
    }

    std::shared_ptr<const SettlementLayout> SettlementLayout::Generate(const SettlementSettings &input, glm::vec2 centre,
                                                                       const SettlementGround &ground)
    {
        auto layout = std::make_shared<SettlementLayout>();
        auto &self = *layout;
        self.m_settings = Sanitized(input);
        self.m_centre = centre;
        const auto &s = self.m_settings;
        const std::uint32_t seed = Hash(s.seed, 0x5e771eu);
        const float radius = s.radius, coreRadius = s.core * radius;
        const auto outer = [&](float r) { return SmoothStep(coreRadius, radius, r); };
        const auto spacing = [&](float r) { return s.blockSize + (s.outerBlockSize - s.blockSize) * outer(r); };
        const auto streetAt = [&](float r) { return s.streetWidth + (s.outerStreetWidth - s.streetWidth) * outer(r); };
        NoiseSettings edgeNoise;
        edgeNoise.type = NoiseType::Fbm;
        edgeNoise.scale = std::max(radius * 0.5f, 50.0f);
        edgeNoise.octaves = 3;
        edgeNoise.seed = seed;
        const auto edgeRadius = [&](glm::vec2 point) {
            const glm::vec2 offset = point - centre;
            const float length = glm::length(offset);
            const glm::vec2 direction = length > 1e-3f ? offset / length : glm::vec2(1.0f, 0.0f);
            const float noise = EvaluateNoise(edgeNoise, centre + direction * radius, seed);
            return radius * (1.0f + s.edgeBreakup * (noise - 0.5f) * 2.0f);
        };
        const float reach = radius * (1.0f + s.edgeBreakup) + s.outerBlockSize;
        const auto heightAt = [&](glm::vec2 point) -> std::optional<float> { return ground ? ground(point) : std::optional<float>(0.0f); };
        const float maxSlope = std::tan(glm::radians(s.maxSlope));

        // ---- block middles: a lattice per quarter -----------------------------------------------------------------
        // A lattice's Voronoi cells are rectangles, so each quarter of town gets its own: turned its own way and
        // stretched along it (perimeter blocks are longer than they are deep), jittered by the irregularity. Quarters
        // are the sectors between the boulevards, cut into the old town, inside the ring and outside it; where they
        // meet, blocks of different grain abut, as in a town that grew piece by piece.
        const float step = s.blockSize * 0.5f;
        self.m_gridSize = std::max(s.outerBlockSize * 0.6f, step);
        struct Candidate
        {
            glm::vec2 point;
            std::uint32_t order;
        };
        std::vector<Candidate> candidates;
        constexpr float Tau = 2.0f * std::numbers::pi_v<float>;
        const float quarterAngle = Random(seed, 101) * Tau; // the first boulevard's, so quarters end at boulevards
        const int sectors = s.avenues >= 3 ? s.avenues : 5;
        const float ringBand = s.ringRadius > 0.0f ? s.ringRadius * radius : 0.55f * radius;
        const float bands[] = {coreRadius, std::max(ringBand, coreRadius * 1.2f), 1.0e30f};
        const auto quarterOf = [&](glm::vec2 point) {
            const glm::vec2 offset = point - centre;
            const float angle = std::fmod(std::atan2(offset.y, offset.x) - quarterAngle + 2.0f * Tau, Tau);
            const int sector = std::min(static_cast<int>(angle / Tau * static_cast<float>(sectors)), sectors - 1);
            const float r = glm::length(offset);
            const int band = r < bands[0] ? 0 : r < bands[1] ? 1 : 2;
            return band == 0 ? 0 : 1 + (band - 1) * sectors + sector; // the old town is one quarter
        };
        const int quarters = 1 + 2 * sectors;
        for (int quarter = 0; quarter < quarters; ++quarter)
        {
            const auto q = static_cast<std::uint32_t>(quarter);
            const int band = quarter == 0 ? 0 : 1 + (quarter - 1) / sectors;
            const int sector = quarter == 0 ? 0 : (quarter - 1) % sectors;
            // Outside the old town the grain runs out from the centre (along the sector's middle), give or take.
            const float bisector = quarterAngle + (static_cast<float>(sector) + 0.5f) / static_cast<float>(sectors) * Tau;
            const float turn = band == 0 ? Random(seed, 110, q) * Tau : bisector + (Random(seed, 110, q) - 0.5f) * 0.9f;
            const glm::vec2 along(std::cos(turn), std::sin(turn)), across(-along.y, along.x);
            const float middleRadius = band == 0 ? 0.0f : band == 1 ? 0.5f * (bands[0] + bands[1]) : 0.5f * (bands[1] + radius);
            const float depth = spacing(middleRadius) * 0.8f;
            const float length = depth * (band == 0 ? 1.35f : 1.5f + 0.7f * Random(seed, 111, q));
            const float jitter = s.irregularity * (band == 0 ? 0.32f : 0.16f);
            const glm::vec2 origin = centre + glm::vec2(Random(seed, 112, q), Random(seed, 113, q)) * glm::vec2(length, depth);
            const int spanAlong = static_cast<int>(std::ceil(reach / length)) + 1, spanAcross = static_cast<int>(std::ceil(reach / depth)) + 1;
            for (int j = -spanAcross; j <= spanAcross; ++j)
            {
                // Each row of blocks slides along a little: streets meet in T-junctions, not one even grid.
                const float slide = (Random(seed, 114, q, static_cast<std::uint32_t>(j)) - 0.5f) * length * 0.6f * s.irregularity;
                for (int i = -spanAlong; i <= spanAlong; ++i)
                {
                    const auto key = Hash(q, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
                    const glm::vec2 wobble(Random(seed, 115, key) - 0.5f, Random(seed, 116, key) - 0.5f);
                    const glm::vec2 point = origin + along * ((static_cast<float>(i) + wobble.x * 2.0f * jitter) * length + slide) +
                                            across * ((static_cast<float>(j) + wobble.y * 2.0f * jitter) * depth);
                    if (glm::distance(point, centre) > reach || quarterOf(point) != quarter)
                        continue;
                    candidates.push_back({point, Hash(seed, key, 3)});
                }
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.order < b.order; });
        std::vector<glm::vec2> seeds;
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
        const auto cellOf = [&](glm::vec2 point) {
            return std::pair<int, int>(static_cast<int>(std::floor(point.x / self.m_gridSize)), static_cast<int>(std::floor(point.y / self.m_gridSize)));
        };
        const auto near = [&](glm::vec2 point, float distance, auto &&visit) {
            const auto [cx, cz] = cellOf(point);
            const int cells = static_cast<int>(std::ceil(distance / self.m_gridSize));
            for (int z = cz - cells; z <= cz + cells; ++z)
                for (int x = cx - cells; x <= cx + cells; ++x)
                    if (const auto found = grid.find(self.GridKey(x, z)); found != grid.end())
                        for (const auto index : found->second)
                            visit(index);
        };
        for (const auto &candidate : candidates)
        {
            // Only drops near-duplicates where quarters meet: within a quarter the lattice already spaces blocks.
            const float minimum = 0.45f * spacing(glm::distance(candidate.point, centre));
            bool clear = true;
            near(candidate.point, minimum, [&](std::uint32_t index) {
                if (glm::distance(seeds[index], candidate.point) < minimum)
                    clear = false;
            });
            if (!clear)
                continue;
            const auto [cx, cz] = cellOf(candidate.point);
            grid[self.GridKey(cx, cz)].push_back(static_cast<std::uint32_t>(seeds.size()));
            seeds.push_back(candidate.point);
        }

        // A seed's cell: its Voronoi cell, each side moved in by half the street there.
        const auto cellPolygon = [&](std::size_t index, bool streets) {
            const glm::vec2 own = seeds[index];
            const float size = spacing(glm::distance(own, centre)) * 2.0f;
            Polygon polygon{own + glm::vec2(-size, -size), own + glm::vec2(size, -size), own + glm::vec2(size, size), own + glm::vec2(-size, size)};
            near(own, size * 2.0f, [&](std::uint32_t other) {
                if (other == index || polygon.empty())
                    return;
                const glm::vec2 offset = seeds[other] - own;
                const float length = glm::length(offset);
                if (length < 1e-3f)
                    return;
                const glm::vec2 normal = offset / length;
                const glm::vec2 middle = (own + seeds[other]) * 0.5f;
                const float inset = streets ? 0.5f * streetAt(glm::distance(middle, centre)) : 0.0f;
                polygon = Clip(polygon, normal, glm::dot(normal, middle) - inset);
            });
            return polygon;
        };

        // Lloyd relaxation evens the blocks out the less irregular the settlement is.
        const int relaxations = static_cast<int>(std::lround((1.0f - s.irregularity) * 2.0f));
        for (int pass = 0; pass < relaxations; ++pass)
        {
            std::vector<glm::vec2> moved(seeds.size());
            for (std::size_t index = 0; index < seeds.size(); ++index)
            {
                const auto polygon = cellPolygon(index, false);
                moved[index] = polygon.empty() ? seeds[index] : Centroid(polygon);
            }
            seeds = std::move(moved);
            grid.clear();
            for (std::size_t index = 0; index < seeds.size(); ++index)
            {
                const auto [cx, cz] = cellOf(seeds[index]);
                grid[self.GridKey(cx, cz)].push_back(static_cast<std::uint32_t>(index));
            }
        }

        // ---- cells: used where the ground allows, then cut by the boulevards -------------------------------------
        self.m_cells.resize(seeds.size());
        const float ringRadius = s.ringRadius * radius;
        struct Avenue
        {
            glm::vec2 direction;
            glm::vec2 normal;
        };
        std::vector<Avenue> avenues;
        const float avenueStart = coreRadius * 0.25f;
        const float baseAngle = Random(seed, 101) * 2.0f * std::numbers::pi_v<float>;
        for (int k = 0; k < s.avenues; ++k)
        {
            const float slice = 2.0f * std::numbers::pi_v<float> / static_cast<float>(s.avenues);
            const float angle = baseAngle + slice * static_cast<float>(k) + (Random(seed, 102, static_cast<std::uint32_t>(k)) - 0.5f) * 0.35f * slice;
            const glm::vec2 direction(std::cos(angle), std::sin(angle));
            avenues.push_back({direction, glm::vec2(-direction.y, direction.x)});
        }
        const float halfAvenue = 0.5f * s.avenueWidth;
        int centreCell = -1;
        float centreDistance = 1.0e30f;
        for (std::size_t index = 0; index < seeds.size(); ++index)
        {
            auto &cell = self.m_cells[index];
            cell.seed = seeds[index];
            const float r = glm::distance(cell.seed, centre);
            const float edge = edgeRadius(cell.seed);
            cell.density = std::clamp(1.0f - SmoothStep(coreRadius * 0.5f, edge, r) + (Random(seed, 7, static_cast<std::uint32_t>(index)) - 0.5f) * 0.15f,
                                      0.0f, 1.0f);
            if (r > edge)
            {
                ++self.m_stats.openCells;
                continue;
            }
            // Ground: present, above the water and not too steep across the block.
            const float probe = spacing(r) * 0.3f;
            float low = 1.0e9f, high = -1.0e9f;
            bool ok = true;
            for (const glm::vec2 offset : {glm::vec2(0.0f), glm::vec2(probe, 0.0f), glm::vec2(-probe, 0.0f), glm::vec2(0.0f, probe), glm::vec2(0.0f, -probe)})
            {
                const auto height = heightAt(cell.seed + offset);
                if (!height || *height < s.waterLevel + 1.0f)
                {
                    ok = false;
                    break;
                }
                low = std::min(low, *height), high = std::max(high, *height);
            }
            if (!ok || (high - low) > maxSlope * 2.0f * probe * 1.5f)
            {
                ++self.m_stats.openCells;
                continue;
            }
            auto polygon = cellPolygon(index, true);
            if (polygon.empty() || Area(polygon) < 150.0f)
            {
                ++self.m_stats.openCells;
                continue;
            }
            cell.used = true;
            if (r < centreDistance)
                centreDistance = r, centreCell = static_cast<int>(index);

            std::vector<Polygon> pieces{std::move(polygon)};
            const auto cut = [&](glm::vec2 normal, float offset, float halfWidth, auto &&applies) {
                std::vector<Polygon> result;
                for (auto &piece : pieces)
                {
                    const glm::vec2 middle = Centroid(piece);
                    if (!applies(middle, Radius(piece, middle)))
                    {
                        result.push_back(std::move(piece));
                        continue;
                    }
                    for (auto part : {Clip(piece, normal, offset - halfWidth), Clip(piece, -normal, -offset - halfWidth)})
                        if (!part.empty())
                            result.push_back(std::move(part));
                }
                pieces = std::move(result);
            };
            for (const auto &avenue : avenues)
                cut(avenue.normal, glm::dot(avenue.normal, centre), halfAvenue, [&](glm::vec2 middle, float pieceRadius) {
                    const glm::vec2 offset = middle - centre;
                    return glm::dot(offset, avenue.direction) > avenueStart - pieceRadius &&
                           std::abs(glm::dot(offset, avenue.normal)) < halfAvenue + pieceRadius;
                });
            if (ringRadius > 0.0f && !pieces.empty())
            {
                // The ring, straight across each block: its tangent at the block's middle.
                const glm::vec2 offset = Centroid(pieces.front()) - centre;
                const float length = glm::length(offset);
                if (length > 1e-3f)
                {
                    const glm::vec2 outward = offset / length;
                    cut(outward, glm::dot(outward, centre) + ringRadius, halfAvenue, [&](glm::vec2 middle, float pieceRadius) {
                        return std::abs(glm::distance(middle, centre) - ringRadius) < halfAvenue + pieceRadius;
                    });
                }
            }
            for (auto &piece : pieces)
                if (Area(piece) >= 120.0f)
                    cell.pieces.push_back({std::move(piece), PieceKind::Built});
        }

        // ---- squares and parks ------------------------------------------------------------------------------------
        std::vector<bool> landmark(self.m_cells.size(), false);
        for (std::size_t index = 0; index < self.m_cells.size(); ++index)
        {
            auto &cell = self.m_cells[index];
            if (!cell.used)
                continue;
            const float r = glm::distance(cell.seed, centre);
            PieceKind kind = PieceKind::Built;
            if (static_cast<int>(index) == centreCell)
                kind = PieceKind::Plaza, landmark[index] = true;
            else if (r < coreRadius && Random(seed, 8, static_cast<std::uint32_t>(index)) < s.plazaChance)
                kind = PieceKind::Plaza, landmark[index] = Random(seed, 9, static_cast<std::uint32_t>(index)) < 0.5f;
            else if (r > std::max(ringRadius, coreRadius) && Random(seed, 10, static_cast<std::uint32_t>(index)) < s.parkChance)
                kind = PieceKind::Park;
            for (auto &piece : cell.pieces)
                piece.kind = kind;
        }

        // ---- buildings ---------------------------------------------------------------------------------------------
        const auto &types = s.buildings;
        const auto hasRole = [&](SettlementBuildingRole role) {
            return std::any_of(types.begin(), types.end(), [role](const SettlementBuildingType &type) { return type.role == role && type.weight > 0.0f; });
        };
        // A type of this role for this density (types whose range holds it first), by a 0..1 roll.
        const auto pick = [&](SettlementBuildingRole role, float density, float roll) -> int {
            for (const bool strict : {true, false})
            {
                float total = 0.0f;
                for (const auto &type : types)
                    if (type.role == role && (!strict || (density >= type.density.x - 1e-4f && density <= type.density.y + 1e-4f)))
                        total += type.weight;
                if (total <= 0.0f)
                    continue;
                float target = roll * total;
                int last = -1;
                for (std::size_t index = 0; index < types.size(); ++index)
                {
                    const auto &type = types[index];
                    if (type.role != role || (strict && (density < type.density.x - 1e-4f || density > type.density.y + 1e-4f)) || type.weight <= 0.0f)
                        continue;
                    last = static_cast<int>(index);
                    target -= type.weight;
                    if (target <= 0.0f)
                        return last;
                }
                return last;
            }
            return -1;
        };
        const auto fallback = [&](SettlementBuildingRole role) { return hasRole(role) ? role : SettlementBuildingRole::Terrace; };

        // Places a building if the ground and the block allow: corners on dry, gentle ground, inside the block.
        const auto place = [&](std::uint32_t typeIndex, glm::vec2 middle, glm::vec2 front, glm::vec2 scale, const Polygon &block, float margin,
                               std::uint64_t key) {
            const auto &type = types[typeIndex];
            const glm::vec2 half = type.footprint * scale * 0.5f;
            const glm::vec2 across(-front.y, front.x); // the building's +X, along the street
            float low = 1.0e9f, high = -1.0e9f, sum = 0.0f;
            for (const glm::vec2 corner : {glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f)})
            {
                const glm::vec2 point = middle + across * (corner.x * half.x) + front * (corner.y * half.y);
                if (!block.empty() && SignedDistance(block, point) > margin)
                {
                    ++self.m_stats.rejected;
                    return false;
                }
                const auto height = heightAt(point);
                if (!height || *height < s.waterLevel + 0.5f)
                {
                    ++self.m_stats.rejected;
                    return false;
                }
                low = std::min(low, *height), high = std::max(high, *height), sum += *height;
            }
            if (high - low > maxSlope * 2.0f * glm::length(half) + 0.5f)
            {
                ++self.m_stats.rejected;
                return false;
            }
            SettlementBuilding building;
            building.id = (Hash64(seed, key) & ~GeneratedIdBit) | GeneratedIdBit;
            building.type = typeIndex;
            // Between the mean and the lowest corner: the plinth hides the downhill side.
            building.position = glm::vec3(middle.x, 0.5f * (sum * 0.25f + low) - 0.15f, middle.y);
            building.yaw = std::atan2(front.x, front.y);
            building.scale = glm::vec3(scale.x, 1.0f, scale.y);
            self.m_buildings.push_back(building);
            return true;
        };

        for (const auto &cell : self.m_cells)
            if (cell.used)
                for (const auto &piece : cell.pieces)
                    ++(piece.kind == PieceKind::Plaza ? self.m_stats.plazas : piece.kind == PieceKind::Park ? self.m_stats.parks : self.m_stats.blocks);

        for (std::size_t index = 0; index < self.m_cells.size(); ++index)
        {
            const auto &cell = self.m_cells[index];
            if (!cell.used || types.empty())
                continue;
            for (std::size_t pieceIndex = 0; pieceIndex < cell.pieces.size(); ++pieceIndex)
            {
                const auto &piece = cell.pieces[pieceIndex];
                const auto &polygon = piece.polygon;
                const glm::vec2 middle = Centroid(polygon);
                const auto key = [&](std::uint32_t lot) {
                    return (static_cast<std::uint64_t>(index) << 24) ^ (static_cast<std::uint64_t>(pieceIndex) << 16) ^ lot;
                };
                // The longest edge: halls, slabs and churches line up with it.
                std::size_t longest = 0;
                float longestLength = 0.0f;
                for (std::size_t edge = 0; edge < polygon.size(); ++edge)
                    if (const float length = glm::distance(polygon[edge], polygon[(edge + 1) % polygon.size()]); length > longestLength)
                        longest = edge, longestLength = length;
                const glm::vec2 along = (polygon[(longest + 1) % polygon.size()] - polygon[longest]) / std::max(longestLength, 1e-3f);
                const glm::vec2 inward(-along.y, along.x);
                const float roll = Random(seed, 20, static_cast<std::uint32_t>(index), static_cast<std::uint32_t>(pieceIndex));

                if (piece.kind == PieceKind::Plaza)
                {
                    if (!landmark[index] || pieceIndex != 0 || !hasRole(SettlementBuildingRole::Landmark))
                        continue;
                    const int type = pick(SettlementBuildingRole::Landmark, cell.density, roll);
                    for (const float scale : {1.0f, 0.85f, 0.7f})
                        if (place(static_cast<std::uint32_t>(type), middle, -inward, glm::vec2(scale), polygon, -2.0f, key(1)))
                            break;
                    continue;
                }
                if (piece.kind == PieceKind::Park)
                    continue;

                const float density = cell.density;
                SettlementBuildingRole role = SettlementBuildingRole::Terrace;
                if (density < 0.35f && roll < s.industryChance && hasRole(SettlementBuildingRole::Industrial))
                    role = SettlementBuildingRole::Industrial;
                else if (density > 0.2f && density < 0.65f && Random(seed, 21, static_cast<std::uint32_t>(index)) < s.towerChance &&
                         hasRole(SettlementBuildingRole::Tower))
                    role = SettlementBuildingRole::Tower;
                else if (density < 0.28f)
                    role = fallback(SettlementBuildingRole::House);
                if (!hasRole(role))
                    continue;

                if (role == SettlementBuildingRole::Industrial || role == SettlementBuildingRole::Tower)
                {
                    // Rows parallel to the longest edge, as many as fit.
                    const int type = pick(role, density, Random(seed, 22, static_cast<std::uint32_t>(index)));
                    const glm::vec2 footprint = types[static_cast<std::size_t>(type)].footprint;
                    float minAlong = 1.0e9f, maxAlong = -1.0e9f, minIn = 1.0e9f, maxIn = -1.0e9f;
                    for (const auto &point : polygon)
                    {
                        minAlong = std::min(minAlong, glm::dot(point - middle, along)), maxAlong = std::max(maxAlong, glm::dot(point - middle, along));
                        minIn = std::min(minIn, glm::dot(point - middle, inward)), maxIn = std::max(maxIn, glm::dot(point - middle, inward));
                    }
                    const float gapAlong = role == SettlementBuildingRole::Tower ? footprint.x * 0.3f : 6.0f;
                    const float gapIn = role == SettlementBuildingRole::Tower ? footprint.y * 2.0f : 8.0f;
                    const int columns = std::clamp(static_cast<int>((maxAlong - minAlong) / (footprint.x + gapAlong)), 1, 4);
                    const int rows = std::clamp(static_cast<int>((maxIn - minIn) / (footprint.y + gapIn)), 1, 3);
                    std::uint32_t lot = 0;
                    for (int row = 0; row < rows; ++row)
                        for (int column = 0; column < columns; ++column)
                        {
                            const float u = (static_cast<float>(column) + 0.5f) / static_cast<float>(columns) - 0.5f;
                            const float v = (static_cast<float>(row) + 0.5f) / static_cast<float>(rows) - 0.5f;
                            const glm::vec2 at = middle + along * (u * (maxAlong - minAlong) + (minAlong + maxAlong) * 0.5f) +
                                                 inward * (v * (maxIn - minIn) + (minIn + maxIn) * 0.5f);
                            place(static_cast<std::uint32_t>(type), at, -inward, glm::vec2(1.0f), polygon, -1.5f, key(++lot));
                        }
                    continue;
                }

                // Terraces and houses along every street side of the block.
                const bool houses = role == SettlementBuildingRole::House;
                std::uint32_t lot = 0;
                for (std::size_t edge = 0; edge < polygon.size(); ++edge)
                {
                    const glm::vec2 a = polygon[edge], b = polygon[(edge + 1) % polygon.size()];
                    const float length = glm::distance(a, b);
                    if (length < 6.0f)
                        continue;
                    const glm::vec2 direction = (b - a) / length;
                    const glm::vec2 in(-direction.y, direction.x);
                    // The next side's first building takes the corner.
                    const int typical = pick(role, density, 0.5f);
                    const float depth = types[static_cast<std::size_t>(typical)].footprint.y;
                    const float end = length - depth * 0.9f;
                    const float setback = houses ? 3.0f : 0.0f;
                    float t = houses ? 2.0f : 0.0f;
                    while (t < end)
                    {
                        const std::uint32_t lotIndex = ++lot;
                        const int type = pick(role, density, Random(seed, 23, static_cast<std::uint32_t>(key(lotIndex)), static_cast<std::uint32_t>(key(lotIndex) >> 32)));
                        const glm::vec2 footprint = types[static_cast<std::size_t>(type)].footprint;
                        float width = footprint.x * (0.88f + 0.24f * Random(seed, 24, static_cast<std::uint32_t>(key(lotIndex))));
                        const float remaining = end - t;
                        if (remaining < width * 1.35f)
                            width = remaining; // the last lot stretches or squeezes to the corner
                        const float scaleX = width / footprint.x;
                        if (scaleX < 0.6f)
                            break;
                        if (scaleX <= 1.45f)
                        {
                            const glm::vec2 at = a + direction * (t + width * 0.5f) + in * (setback + footprint.y * 0.5f);
                            place(static_cast<std::uint32_t>(type), at, -in, glm::vec2(scaleX, 1.0f), polygon, houses ? -0.5f : 1.0f, key(lotIndex));
                        }
                        t += width + (houses ? footprint.x * (0.3f + 0.4f * Random(seed, 25, static_cast<std::uint32_t>(key(lotIndex)))) : 0.0f);
                    }
                }
            }
        }
        self.m_stats.buildings = self.m_buildings.size();

        // ---- lookups -----------------------------------------------------------------------------------------------
        self.m_cellGrid.clear();
        glm::vec2 low(1.0e30f), high(-1.0e30f);
        for (std::size_t index = 0; index < self.m_cells.size(); ++index)
        {
            const auto &cell = self.m_cells[index];
            const auto [cx, cz] = cellOf(cell.seed);
            self.m_cellGrid[self.GridKey(cx, cz)].push_back(static_cast<std::uint32_t>(index));
            if (!cell.used)
                continue;
            // A used cell's streets reach to its Voronoi edges: half a block past its seed is a safe bound.
            const float extent = spacing(glm::distance(cell.seed, centre)) * 1.6f;
            low = glm::min(low, cell.seed - extent), high = glm::max(high, cell.seed + extent);
        }
        for (std::uint32_t index = 0; index < self.m_buildings.size(); ++index)
        {
            const auto &building = self.m_buildings[index];
            const glm::vec2 middle(building.position.x, building.position.z);
            const float extent = 0.5f * glm::length(types[building.type].footprint * glm::vec2(building.scale.x, building.scale.z)) + 1.0f;
            low = glm::min(low, middle - extent), high = glm::max(high, middle + extent);
            for (auto z = static_cast<int>(std::floor((middle.y - extent) / self.m_buildingGridSize));
                 z <= static_cast<int>(std::floor((middle.y + extent) / self.m_buildingGridSize)); ++z)
                for (auto x = static_cast<int>(std::floor((middle.x - extent) / self.m_buildingGridSize));
                     x <= static_cast<int>(std::floor((middle.x + extent) / self.m_buildingGridSize)); ++x)
                    self.m_buildingGrid[self.GridKey(x, z)].push_back(index);
        }
        if (low.x > high.x)
            low = high = centre;
        self.m_boundsMin = low;
        self.m_boundsMax = high;
        return layout;
    }

    float SettlementLayout::Coverage(SettlementPart part, glm::vec2 world) const
    {
        if (world.x < m_boundsMin.x || world.y < m_boundsMin.y || world.x > m_boundsMax.x || world.y > m_boundsMax.y)
            return 0.0f;
        if (part == SettlementPart::Roofs)
        {
            const auto found = m_buildingGrid.find(GridKey(static_cast<int>(std::floor(world.x / m_buildingGridSize)),
                                                           static_cast<int>(std::floor(world.y / m_buildingGridSize))));
            if (found == m_buildingGrid.end())
                return 0.0f;
            float best = 0.0f;
            for (const auto index : found->second)
            {
                const auto &building = m_buildings[index];
                const glm::vec2 offset(world.x - building.position.x, world.y - building.position.z);
                const float c = std::cos(building.yaw), s = std::sin(building.yaw);
                // Into the building's frame: +Z is (sin yaw, cos yaw), +X is (cos yaw, -sin yaw).
                const glm::vec2 local(offset.x * c - offset.y * s, offset.x * s + offset.y * c);
                const glm::vec2 half = m_settings.buildings[building.type].footprint * glm::vec2(building.scale.x, building.scale.z) * 0.5f;
                best = std::max(best, Soft(std::max(std::abs(local.x) - half.x, std::abs(local.y) - half.y)));
            }
            return best;
        }

        int nearest = -1, second = -1;
        NearestCells(world, nearest, second);
        if (nearest < 0)
            return 0.0f;
        const auto &cell = m_cells[static_cast<std::size_t>(nearest)];
        float urban = 0.0f;
        if (cell.used)
            urban = 1.0f;
        else if (second >= 0 && m_cells[static_cast<std::size_t>(second)].used)
        {
            // The street around the edge of town: half of it lies in the open cell, along the cells' shared edge.
            const glm::vec2 other = m_cells[static_cast<std::size_t>(second)].seed;
            const glm::vec2 normal = glm::normalize(other - cell.seed);
            const glm::vec2 middle = (other + cell.seed) * 0.5f;
            const float r = glm::distance(middle, m_centre);
            const float t = SmoothStep(m_settings.core * m_settings.radius, m_settings.radius, r);
            const float street = m_settings.streetWidth + (m_settings.outerStreetWidth - m_settings.streetWidth) * t;
            urban = Soft(-glm::dot(world - middle, normal) - 0.5f * street);
        }
        if (urban <= 0.0f)
            return 0.0f;
        if (part == SettlementPart::Urban)
            return urban;
        if (part == SettlementPart::Density)
            return urban * cell.density;

        float built = 0.0f, plaza = 0.0f, park = 0.0f;
        for (const auto &piece : cell.pieces)
        {
            const float inside = Soft(SignedDistance(piece.polygon, world));
            switch (piece.kind)
            {
            case PieceKind::Built: built = std::max(built, inside); break;
            case PieceKind::Plaza: plaza = std::max(plaza, inside); break;
            case PieceKind::Park: park = std::max(park, inside); break;
            }
        }
        switch (part)
        {
        case SettlementPart::Streets: return urban * (1.0f - std::max({built, plaza, park}));
        case SettlementPart::Blocks: return built;
        case SettlementPart::Plazas: return plaza;
        case SettlementPart::Parks: return park;
        default: return 0.0f;
        }
    }

    glm::vec3 SettlementLayout::LinearRoofColour() const
    {
        const auto linear = [](float value) { return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f); };
        return glm::vec3(linear(m_settings.roofColour.r), linear(m_settings.roofColour.g), linear(m_settings.roofColour.b));
    }

    void SettlementSet::Add(std::string name, std::shared_ptr<const SettlementLayout> layout)
    {
        if (layout)
            m_settlements.push_back({std::move(name), std::move(layout)});
    }

    float SettlementSet::Coverage(std::string_view query, glm::vec2 world) const
    {
        std::string_view name, partName = query;
        if (const auto colon = query.rfind(':'); colon != std::string_view::npos)
            name = query.substr(0, colon), partName = query.substr(colon + 1);
        const auto part = ParseSettlementPart(partName);
        if (!part)
            return 0.0f;
        float best = 0.0f;
        for (const auto &entry : m_settlements)
            if (name.empty() || entry.name == name)
                best = std::max(best, entry.layout->Coverage(*part, world));
        return best;
    }

    float SettlementSet::Roofs(glm::vec2 world, glm::vec3 &linearColour) const
    {
        float best = 0.0f;
        for (const auto &entry : m_settlements)
            if (const float cover = entry.layout->Coverage(SettlementPart::Roofs, world); cover > best)
                best = cover, linearColour = entry.layout->LinearRoofColour();
        return best;
    }
}
