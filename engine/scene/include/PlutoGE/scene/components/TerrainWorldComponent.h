#pragma once

#include "PlutoGE/render/Material.h"
#include "PlutoGE/scene/volume/VolumeFarProxy.h"
#include "PlutoGE/scene/TerrainEditSurface.h"
#include "PlutoGE/scene/TerrainHoleMask.h"
#include "PlutoGE/scene/TerrainTileSource.h"
#include "PlutoGE/scene/TerrainWorldGrid.h"
#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/procedural/ProceduralGeneration.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <vector>

namespace PlutoGE::scene
{
    class Entity;
    class TerrainComponent;

    // A terrain world too large for one terrain (docs/TERRAIN_WORLDS.md): a grid of tiles (TerrainWorldGrid), each a
    // .plutoheight file, streamed in and out around a viewer as transient child entities, with a low-detail overview
    // drawn wherever a detailed tile is not loaded.
    //
    // A tile is built from the tile prefab when there is one (any components: the terrain's material and layers, a
    // collider, detail grass, a ProceduralTerrainComponent that paints and plants it) or else from a terrain with the
    // tile material and a terrain collider; then it takes its height file. Reading and decoding run on worker threads,
    // and so does procedural generation; a few tiles a frame become terrains. The tiles keep their height file, so
    // sculpting a tile in the editor saves into it.
    class TerrainWorldComponent : public TypedComponent<TerrainWorldComponent>
    {
    public:
        TerrainWorldComponent() = default;
        ~TerrainWorldComponent() override;

        void Update(float deltaTime) override;
        void OnRemoved() override;
        void OnEnabledChanged() override;
        std::vector<Property> Serialize() const override;
        void Deserialize(const std::vector<Property> &properties) override;

        const TerrainWorldGrid &GetGrid() const { return m_grid; }
        // Changing the grid unloads every tile.
        void SetGrid(const TerrainWorldGrid &grid);
        const TerrainStreamingSettings &GetStreaming() const { return m_streaming; }
        void SetStreaming(const TerrainStreamingSettings &settings) { m_streaming = settings; }
        // Tile files: an asset reference pattern with {x} and {z}.
        const std::string &GetTileFiles() const { return m_tileFiles; }
        void SetTileFiles(std::string pattern);
        const std::string &GetTilePrefab() const { return m_tilePrefab; }
        void SetTilePrefab(std::string prefab) { m_tilePrefab = std::move(prefab); }
        const std::string &GetTileMaterial() const { return m_tileMaterial; }
        void SetTileMaterial(std::string material) { m_tileMaterial = std::move(material); }
        float GetTileSkirtDepth() const { return m_tileSkirtDepth; }
        void SetTileSkirtDepth(float depth) { m_tileSkirtDepth = std::max(depth, 0.0f); }
        // The overview: a .plutoheight of the whole world at low detail, drawn where tiles are not loaded.
        const std::string &GetOverviewFile() const { return m_overviewFile; }
        void SetOverviewFile(std::string file);
        const std::string &GetOverviewMaterial() const { return m_overviewMaterial; }
        void SetOverviewMaterial(std::string material) { m_overviewMaterial = std::move(material); }
        // Optional colour for the overview, shown as a painted albedo instead of the overview material's flat colour:
        //  - one image for the whole world (a file name without {x} and {z}; top row at the world's -Z edge): each
        //    overview tile shows its part of it, so neighbouring tiles blend at every distance;
        //  - or one image per tile, named by a pattern with {x} and {z} (like Tile Files; top row at the tile's -Z
        //    edge). Older worlds use these; their tile edges can show as faint lines far away, where the images' edges
        //    filter on their own. Tiles whose image is missing keep the material.
        const std::string &GetOverviewAlbedoFiles() const { return m_overviewAlbedoFiles; }
        void SetOverviewAlbedoFiles(std::string pattern);
        std::string OverviewAlbedoFile(TerrainTileCoord tile) const;
        // True when Overview Albedo Files names one image for the whole world.
        [[nodiscard]] bool OverviewAlbedoShared() const;
        bool GetStreamInEditor() const { return m_streamInEditor; }
        void SetStreamInEditor(bool stream) { m_streamInEditor = stream; }

        // ---- baking the overview from the tiles ------------------------------------------------------------------
        // How BakeOverview colours the far terrain. Saved with the world, so baking again gives the same result.
        struct OverviewBakeSettings
        {
            int albedoResolution = 64;                     // pixels a side of each tile's colour image
            glm::vec3 canopyColour{0.13f, 0.18f, 0.09f};   // sRGB of the biomes' plants seen from far above
            // Crown radius over each scatter rule's footprint: how much ground the plants hide (0: no canopy).
            float crownSize = 1.4f;
            bool operator==(const OverviewBakeSettings &) const = default;
        };
        const OverviewBakeSettings &GetOverviewBakeSettings() const { return m_overviewBake; }
        void SetOverviewBakeSettings(const OverviewBakeSettings &settings);
        struct OverviewBakeResult
        {
            int tiles = 0;                       // tiles read
            bool heights = false;                // the overview's heights were written
            int albedos = 0;                     // tiles coloured (an image each, or their part of the shared one)
            std::vector<std::string> files;      // every file written (resolved paths), for asset refreshes
            std::vector<std::string> warnings;   // biome generation warnings, missing tiles (each once)
            std::string error;
            [[nodiscard]] bool Ok() const { return error.empty(); }
        };
        // Remakes what draws in the distance from the tiles' files, after sculpting, painting or changing biomes:
        //  - `heights`: the overview file from every tile's heights, at the overview's current detail (16 cells a tile
        //    when there is none yet);
        //  - `colours`: the Overview Albedo Files (one image for the world, or one per tile): each tile's layer weights (its painted weight files, else
        //    what its biomes paint) in each layer's mean colour, the colour a tile shows past its Detail Distance, with
        //    the expected canopy of the biomes' scatter over it.
        // Files go beside the tiles when the world names none (Overview File, Overview Albedo Files): set those first
        // with DefaultOverviewFile / DefaultOverviewAlbedoFiles, as a scene edit. The overview is rebuilt afterwards.
        OverviewBakeResult BakeOverview(bool heights = true, bool colours = true);
        // Files beside the tile files: <folder>/overview.plutoheight and <folder>/overview_albedo.png (one for the world).
        [[nodiscard]] std::string DefaultOverviewFile() const;
        [[nodiscard]] std::string DefaultOverviewAlbedoFiles() const;

        // Where the world streams around: an override (gameplay, tests), else the editor's camera while the game is not
        // running, else the scene's main camera.
        void SetViewerOverride(std::optional<glm::vec3> worldPosition) { m_viewerOverride = worldPosition; }
        static void SetEditorViewer(std::optional<glm::vec3> worldPosition);
        [[nodiscard]] std::optional<glm::vec3> GetViewer() const;

        [[nodiscard]] TerrainTileState GetTileState(TerrainTileCoord tile) const;
        [[nodiscard]] Entity *GetTileEntity(TerrainTileCoord tile) const;
        [[nodiscard]] TerrainComponent *GetTileTerrain(TerrainTileCoord tile) const;
        [[nodiscard]] Entity *GetOverviewEntity(TerrainTileCoord tile) const;
        [[nodiscard]] std::size_t GetActiveTileCount() const;
        // Problems met while streaming (missing files, decoding errors), newest last; kept short.
        [[nodiscard]] const std::vector<std::string> &GetStreamingErrors() const { return m_errors; }

        // Streams around a position until every tile within the load radius is active and generated, or the timeout
        // passes (loading screens, tests, tools). True when everything arrived.
        bool LoadAround(glm::vec3 worldPosition, std::chrono::milliseconds timeout = std::chrono::seconds(30));
        void UnloadAll();
        // Drops the tiles and the overview so both are read again (after the files were rewritten).
        void Reload();

        // The ground at a world position: the detailed tile when loaded, else the overview. Nothing off the world.
        [[nodiscard]] std::optional<float> SampleHeight(glm::vec3 worldPosition) const;

        // The ground over a world rectangle as the tiles' height files hold it (not the loaded tiles, which are only
        // near the viewer): world heights on the tiles' sample grid, for placing things anywhere in the world
        // (settlements). Tiles are read in parallel; where a tile's file is missing there is no ground.
        struct WorldHeights
        {
            glm::vec2 origin{0.0f}; // world x, z of sample (0, 0)
            float cellSize = 1.0f;
            int width = 0;
            int depth = 0;
            std::vector<float> heights; // world y, row by row along +z; NaN where there is no tile
            // Bilinear; nothing outside the rectangle or next to a missing tile.
            [[nodiscard]] std::optional<float> Sample(glm::vec2 world) const;
        };
        [[nodiscard]] std::optional<WorldHeights> ReadWorldHeights(glm::vec2 worldMin, glm::vec2 worldMax, std::string *error = nullptr) const;

        // ---- where tiles come from -------------------------------------------------------------------------------
        // The Tile Template: an inactive child entity (tagged TileTemplateTag) whose components every tile copies:
        // terrain settings and material layers, collider, foliage types, detail grass, biomes. Edited like any entity;
        // the world notices changes and refreshes the loaded tiles. A tile prefab, when set, is used instead.
        static constexpr std::string_view TileTemplateTag = "TerrainTileTemplate";
        [[nodiscard]] Entity *GetTileTemplate() const;
        // The template, created (a terrain with the tile material and a terrain collider) when there is none.
        Entity *EnsureTileTemplate();
        [[nodiscard]] static bool IsTileTemplate(const Entity &entity);
        // The source tiles are made from now: the prefab, else the template, else a plain terrain.
        [[nodiscard]] std::unique_ptr<TerrainTileSource> MakeTileSource() const;
        // Applies the source's settings to the loaded tiles (heights, holes and painted weights stay) and regenerates
        // their biomes; rebuilds them when that cannot be done in place.
        void RefreshTiles();

        // ---- editing ---------------------------------------------------------------------------------------------
        // The loaded tiles' terrains, for brushes.
        [[nodiscard]] TerrainEditSurface GetEditSurface() const;
        // The tile an entity is (a loaded tile entity), if any.
        [[nodiscard]] std::optional<TerrainTileCoord> FindTile(const Entity &entity) const;
        [[nodiscard]] std::optional<TerrainTileCoord> FindTile(const TerrainComponent &terrain) const;
        // After the touched tiles' heights changed: makes the samples they share with their neighbours agree and
        // refreshes everyone's border rings. Loaded neighbours change in memory, unloaded ones in their files.
        // Returns the loaded terrains whose heights changed (whose height files the caller saves).
        std::vector<TerrainComponent *> SyncTileEdges(const std::vector<TerrainTileCoord> &touched);
        // Writes a region of heights into a tile: the loaded terrain (returned, for the caller to save), or the tile's
        // file when it is not loaded (null). False when neither is possible.
        bool PatchTileHeights(TerrainTileCoord tile, const TerrainHeightRegion &region, TerrainComponent **loaded = nullptr);
        // A tile's layer weight file (beside its height file): painted tiles keep their weights, and biomes then only
        // plant them.
        [[nodiscard]] std::string TileWeightFile(TerrainTileCoord tile, std::size_t plane) const;
        // A tile's hole file (beside its height file; TerrainHoleFile). Tiles without holes have none.
        [[nodiscard]] std::string TileHoleFile(TerrainTileCoord tile) const;
        // Writes a loaded tile's holes to its hole file, or removes the file when the tile has none. False when the tile
        // is not loaded or the file cannot be written.
        bool SaveTileHoles(TerrainTileCoord tile);
        // Gives a tile these holes: the loaded terrain (then saved), or the tile's file when it is not loaded (undo
        // after the tile streamed out). False when neither is possible.
        bool StoreTileHoles(TerrainTileCoord tile, const TerrainHoleMask &holes);
        // A tile's volume file (beside its height file; volume::VolumeFile): the stored chunks of the tile's
        // TerrainVolumeComponent, when its source has one. Tiles nothing was dug in have none.
        [[nodiscard]] std::string TileVolumeFile(TerrainTileCoord tile) const;
        // Gives a tile these volume edits (VolumeFile bytes): the loaded tile's volume (then saved), or the tile's file
        // when it is not loaded (undo after the tile streamed out). False when neither is possible.
        bool StoreTileVolume(TerrainTileCoord tile, std::span<const std::uint8_t> edits);

        // ---- terrain volume edits at runtime ------------------------------------------------------------------------
        // Tiles' volume edits that are not in their files (digging during play) stay with the world while their tiles
        // stream out and back in, and leave and return as one blob for save games (volume::VolumeEditArchive, one
        // entry per tile). The editor saves tiles' volume files instead, which these never touch.
        [[nodiscard]] std::vector<std::uint8_t> ExportVolumeEdits();
        // Replaces the kept edits; loaded tiles take theirs now, and tiles the blob has none for go back to their files.
        // False (with a reason, and nothing changed) when the blob is damaged.
        bool ImportVolumeEdits(std::span<const std::uint8_t> bytes, std::string *error = nullptr);
        // Forgets the kept edits: every tile goes back to its file.
        void ClearVolumeEdits();
        // Foliage instances dug away on a tile (procedural instance IDs are positional, so they name the same plants
        // after the tile regenerates): removed again whenever the tile's foliage is generated. Kept with the volume edits.
        void SuppressFoliage(TerrainTileCoord tile, std::span<const std::uint64_t> instanceIds);
        [[nodiscard]] std::size_t GetSuppressedFoliageCount(TerrainTileCoord tile) const;

        // ---- far proxies (terrain volumes, phase 9) --------------------------------------------------------------------
        // When a tile with dug ground or caves streams out, its overview keeps their shape: the overview's cells are cut
        // and coarse meshes fill them (TerrainVolumeComponent::BuildFarProxy), voxels this many metres (0: off).
        [[nodiscard]] float GetFarVolumeVoxel() const { return m_farVolumeVoxel; }
        void SetFarVolumeVoxel(float metres) { m_farVolumeVoxel = std::max(metres, 0.0f); }
        [[nodiscard]] bool HasFarProxy(TerrainTileCoord tile) const { return m_farProxies.contains(tile); }
        // Tiles with kept edits (loaded tiles count once they have unsaved edits).
        [[nodiscard]] std::size_t GetVolumeEditTileCount();

        // Writes a world's files: one .plutoheight per tile (with border rings) and the overview. `heights` is the whole
        // world in world units (WorldSamplesX x WorldSamplesZ; other sizes are resampled). Paths are file paths, the
        // tile one a pattern with {x} and {z}.
        struct WriteResult
        {
            int tilesWritten = 0;
            std::string error;
            [[nodiscard]] bool Ok() const { return error.empty(); }
        };
        static WriteResult WriteWorldFiles(const TerrainHeightField &heights, const TerrainWorldGrid &grid, const std::string &tilePathPattern,
                                           const std::string &overviewPath, int overviewSamplesPerTile = 16,
                                           TerrainHeightEncoding encoding = TerrainHeightEncoding::Float32);

    private:
        // What a worker reads for a tile: its heights and, when it has a hole file, its holes.
        struct TileFiles
        {
            TerrainHeightData heights;
            std::optional<TerrainHoleMask> holes;
            std::optional<std::vector<std::uint8_t>> volume; // the volume file's bytes, when there is one
            std::string error; // a file that was there but could not be used (the tile still loads)
        };
        struct Tile
        {
            TerrainTileState state = TerrainTileState::Unloaded;
            std::future<std::optional<TileFiles>> load;
            std::optional<TileFiles> data;
            std::uint32_t entity = 0;
            std::future<procedural::ProceduralGenerationResult> generation;
            bool generating = false;
            bool paintedWeights = false; // the tile's weights come from its own files, not its biomes
            bool overviewHidden = false; // the tile's mesh draws, so its overview tile is hidden
            std::uint64_t sourceSignature = 0; // the tile source's signature when the tile was made or refreshed
        };

        void Stream(bool unbudgeted);
        void StartLoad(TerrainTileCoord tile, Tile &state);
        void Activate(TerrainTileCoord tile, Tile &state);
        void Unload(TerrainTileCoord tile, Tile &state);
        void PollGeneration(Tile &state, bool wait);
        // Hides the overview under each loaded tile whose own mesh can draw (tiles build their meshes on workers).
        void HideOverviewsUnderReadyTiles();
        void EnsureOverview();
        void ClearOverview();
        void ValidateEntities();
        void InvalidateNavigation(TerrainTileCoord tile) const;
        // The path of a file beside a tile's height file: tile_x_z<suffix>.
        [[nodiscard]] std::string TileSidecarFile(TerrainTileCoord tile, std::string_view suffix) const;
        void ReportError(std::string message);
        void Abandon(Tile &state);
        void StartGeneration(Tile &state, Entity &tile);
        void WatchTileSource(float deltaTime);
        // Copies a loaded tile's volume edits into m_volumeEdits when they differ from its file.
        void KeepVolumeEdits(TerrainTileCoord tile, Entity &entity);

        TerrainWorldGrid m_grid;
        TerrainStreamingSettings m_streaming;
        std::string m_tileFiles = "project://TerrainWorld/tile_{x}_{z}.plutoheight";
        std::string m_tilePrefab;
        std::string m_tileMaterial;
        float m_tileSkirtDepth = 2.0f;
        std::string m_overviewFile;
        std::string m_overviewMaterial;
        std::string m_overviewAlbedoFiles;
        float m_overviewSkirtDepth = 20.0f;
        OverviewBakeSettings m_overviewBake;
        bool m_streamInEditor = true;
        std::optional<glm::vec3> m_viewerOverride;

        std::map<TerrainTileCoord, Tile> m_tiles;
        // Tiles' volume edits made since their files were read (VolumeFile bytes), kept across streaming.
        std::map<TerrainTileCoord, std::vector<std::uint8_t>> m_volumeEdits;
        std::map<TerrainTileCoord, std::set<std::uint64_t>> m_suppressedFoliage;

        // A tile's far proxy: what it was built from, the material its meshes draw with (owned here: the tile that
        // lent its layers is gone) and the mesh entities under the overview.
        struct FarProxy
        {
            volume::VolumeFarProxy proxy;
            std::unique_ptr<render::Material> material;
            std::vector<std::uint32_t> entities;
            // A newer proxy being built on a worker (meshing a tile's caves takes a few hundred milliseconds).
            std::future<volume::VolumeFarProxy> pending;
        };
        std::map<TerrainTileCoord, FarProxy> m_farProxies;
        float m_farVolumeVoxel = 2.0f;
        void BuildFarProxy(TerrainTileCoord tile, Entity &tileEntity);
        // Shows the proxies whose builds finished; with `wait`, waits for every build first.
        void CollectFarProxies(bool wait);
        void ShowFarProxy(TerrainTileCoord tile);
        void ApplySuppressedFoliage(TerrainTileCoord tile, Entity &entity) const;
        // Work whose result is no longer wanted; kept until it finishes (a future from std::async blocks when dropped).
        std::vector<std::future<std::optional<TileFiles>>> m_abandonedLoads;
        std::vector<std::future<procedural::ProceduralGenerationResult>> m_abandonedGenerations;
        std::vector<std::future<volume::VolumeFarProxy>> m_abandonedFarProxies;

        std::optional<TerrainHeightField> m_overview;
        bool m_overviewTried = false;
        std::map<TerrainTileCoord, std::uint32_t> m_overviewEntities;
        std::vector<std::string> m_errors;
        // When the tile source is next checked for changes.
        float m_sourceCheckTimer = 0.0f;
    };
}
