#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace PlutoGE::scene::procedural
{
    // Settlements (docs/SETTLEMENTS.md): towns and cities laid out from a few settings, deterministically. The layout
    // is plain data: streets and blocks for terrain rules to paint (the Settlement rule input), and building placements
    // for a Foliage component to draw. Nothing here knows about entities or rendering.

    // What a building model is for, which decides where the layout puts it.
    enum class SettlementBuildingRole : std::uint8_t
    {
        Terrace,    // joined houses or apartment rows lining a block's streets: the dense fabric
        House,      // detached houses with gaps between, set back from the street: the outskirts
        Tower,      // free-standing slabs inside a block: post-war estates
        Industrial, // halls filling a block at the edge of town
        Landmark,   // churches and halls standing on squares
    };
    inline constexpr std::size_t SettlementBuildingRoleCount = 5;

    // One building model the layout may place: a foliage type (by name) of the settlement's Foliage component. Its
    // mesh's pivot is at ground level in the middle of its footprint, its street front faces +Z, and its walls reach
    // below ground (a plinth), so it stands on gently sloping ground without floating.
    struct SettlementBuildingType
    {
        std::string foliageType;
        SettlementBuildingRole role = SettlementBuildingRole::Terrace;
        glm::vec2 footprint{30.0f, 12.0f}; // width along the street (x) and depth (z), metres at scale 1
        glm::vec2 density{0.0f, 1.0f};     // the urban density it is used at: 0 the edge of town, 1 the old core
        float weight = 1.0f;               // its chance among the types that fit
        bool operator==(const SettlementBuildingType &) const = default;
    };

    struct SettlementSettings
    {
        std::uint32_t seed = 1;
        float radius = 1200.0f;        // metres from the centre to the edge of the built-up area
        float core = 0.35f;            // share of the radius that is the dense old town
        float blockSize = 70.0f;       // metres between neighbouring blocks' middles in the core
        float outerBlockSize = 130.0f; // ... at the edge
        float streetWidth = 8.0f;      // between blocks in the core
        float outerStreetWidth = 12.0f;
        float avenueWidth = 24.0f;     // the radial boulevards and the ring
        int avenues = 6;               // radial boulevards from the old town outward
        float ringRadius = 0.5f;       // share of the radius where a ring boulevard runs (the old walls); 0 for none
        float irregularity = 0.85f;    // 0 even blocks .. 1 an organic tangle (the core is always the most irregular)
        float edgeBreakup = 0.3f;      // how ragged the edge of town is, as a share of the radius
        float plazaChance = 0.05f;     // core blocks left open as squares (a church on half of them)
        float parkChance = 0.06f;      // blocks beyond the ring left as parks
        float industryChance = 0.12f;  // outskirt blocks given to industry
        float towerChance = 0.15f;     // blocks in the middle band rebuilt as slabs
        float maxSlope = 16.0f;        // degrees: buildings need ground flatter than this under them
        float waterLevel = 0.0f;       // ground less than a metre above this stays open (the sea, a lake)
        glm::vec3 roofColour{0.46f, 0.31f, 0.26f}; // sRGB: roofs as the overview bake shows them from far away
        std::vector<SettlementBuildingType> buildings;
        bool operator==(const SettlementSettings &) const = default;
    };

    // The parts of a settlement terrain rules can read (IRuleInputs::Settlement), each 0..1 with soft edges.
    enum class SettlementPart : std::uint8_t
    {
        Urban,   // the built-up area: blocks, squares, parks and the streets between them
        Streets, // streets, boulevards and the ring
        Blocks,  // the ground of built blocks: courtyards, yards, pavements in front of houses
        Plazas,  // open squares
        Parks,   // parks
        Roofs,   // under a building's footprint (the overview bake paints roofs here)
        Density, // how urban the built-up area is: 1 in the old core, falling to 0 at the edge of town
    };
    inline constexpr std::size_t SettlementPartCount = 7;
    [[nodiscard]] std::string_view ToString(SettlementPart part);
    [[nodiscard]] std::optional<SettlementPart> ParseSettlementPart(std::string_view text);
    [[nodiscard]] std::string_view ToString(SettlementBuildingRole role);
    [[nodiscard]] std::optional<SettlementBuildingRole> ParseSettlementBuildingRole(std::string_view text);

    // The building list as text (one line per type, key=value fields, values percent-escaped), so a component can keep
    // it in one property. Unknown keys are ignored.
    [[nodiscard]] std::string EncodeSettlementBuildings(const std::vector<SettlementBuildingType> &buildings);
    [[nodiscard]] std::vector<SettlementBuildingType> DecodeSettlementBuildings(std::string_view text);

    // The ground a settlement stands on: world height at a world (x, z); nothing off the terrain.
    using SettlementGround = std::function<std::optional<float>(glm::vec2 world)>;

    // One building of a layout, in world space.
    struct SettlementBuilding
    {
        std::uint64_t id = 0;     // stable for the same settings and ground; bit 63 set (a generated foliage instance)
        std::uint32_t type = 0;   // index into SettlementSettings::buildings
        glm::vec3 position{0.0f}; // the footprint's middle, on the ground
        float yaw = 0.0f;         // radians about +Y; the street front (+Z) faces (sin yaw, cos yaw)
        glm::vec3 scale{1.0f};    // the lot is the type's footprint times (x, z)
    };

    struct SettlementStats
    {
        std::size_t blocks = 0;    // built blocks (after the boulevards cut them)
        std::size_t plazas = 0;
        std::size_t parks = 0;
        std::size_t openCells = 0; // cells left open: water, steep ground, past the edge
        std::size_t buildings = 0;
        std::size_t rejected = 0;  // lots dropped for water, slope or the block's shape
    };

    class SettlementLayout
    {
    public:
        // Lays a settlement out around `centre` (world x, z). Deterministic: the same settings and ground give the same
        // layout on every machine. Without a ground everything is taken as flat at height 0.
        [[nodiscard]] static std::shared_ptr<const SettlementLayout> Generate(const SettlementSettings &settings, glm::vec2 centre,
                                                                            const SettlementGround &ground = {});

        // 0..1: how much of a world (x, z) is this part, eased over about a metre at its edges.
        [[nodiscard]] float Coverage(SettlementPart part, glm::vec2 world) const;
        [[nodiscard]] const std::vector<SettlementBuilding> &Buildings() const { return m_buildings; }
        [[nodiscard]] const SettlementSettings &Settings() const { return m_settings; }
        [[nodiscard]] const SettlementStats &Stats() const { return m_stats; }
        [[nodiscard]] glm::vec2 Centre() const { return m_centre; }
        // Everything the layout covers lies inside this world rectangle.
        [[nodiscard]] glm::vec2 BoundsMin() const { return m_boundsMin; }
        [[nodiscard]] glm::vec2 BoundsMax() const { return m_boundsMax; }
        // The sRGB roof colour, linear, for the overview bake.
        [[nodiscard]] glm::vec3 LinearRoofColour() const;

    private:
        enum class PieceKind : std::uint8_t
        {
            Built,
            Plaza,
            Park,
        };
        struct Piece
        {
            std::vector<glm::vec2> polygon; // convex, counter-clockwise in (x, z)
            PieceKind kind = PieceKind::Built;
        };
        struct Cell
        {
            glm::vec2 seed{0.0f};
            bool used = false;
            float density = 0.0f;
            std::vector<Piece> pieces;
        };

        [[nodiscard]] std::uint64_t GridKey(int x, int z) const;
        // The nearest seed's index and the second nearest (-1 when there is none).
        void NearestCells(glm::vec2 world, int &nearest, int &second) const;

        SettlementSettings m_settings;
        glm::vec2 m_centre{0.0f};
        glm::vec2 m_boundsMin{0.0f}, m_boundsMax{0.0f};
        std::vector<Cell> m_cells;
        float m_gridSize = 32.0f;
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_cellGrid; // seeds by grid cell
        std::vector<SettlementBuilding> m_buildings;
        float m_buildingGridSize = 48.0f;
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_buildingGrid; // buildings by the grid cells they touch
        SettlementStats m_stats;
    };

    // Every settlement in a scene, for rules that read the Settlement input. Immutable once built, so procedural
    // generation can read it on worker threads.
    class SettlementSet
    {
    public:
        void Add(std::string name, std::shared_ptr<const SettlementLayout> layout);
        [[nodiscard]] bool Empty() const { return m_settlements.empty(); }
        // A query is a part ("Streets") or a settlement's part ("Lyon:Streets"); the most of it any matching
        // settlement has at the point. 0 for an unknown part.
        [[nodiscard]] float Coverage(std::string_view query, glm::vec2 world) const;
        // Roof cover and colour (linear) at a point, for the overview bake: the most covering settlement's.
        [[nodiscard]] float Roofs(glm::vec2 world, glm::vec3 &linearColour) const;

    private:
        struct Entry
        {
            std::string name;
            std::shared_ptr<const SettlementLayout> layout;
        };
        std::vector<Entry> m_settlements;
    };
}
