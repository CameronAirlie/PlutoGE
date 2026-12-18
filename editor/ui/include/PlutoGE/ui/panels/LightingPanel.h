#pragma once
// The Lighting panel: one place to bake the scene's lighting and see what it holds (docs/BAKED_LIGHTING.md).
//
// Top to bottom:
// - Status and the Bake Lighting button, with progress and Cancel while a bake runs.
// - Issues, each with a button that fixes it or selects what it is about.
// - Scene settings: how baked and realtime lighting combine.
// - What a bake covers.
// - Lightmap quality, with the rarely needed settings folded away.
// - Clearing the bake.
//
// The bake runs through EditorShell (RequestLightingBake), so the Scene > Lighting menu and this panel start the same
// bake. What the panel shows of the scene is gathered at most a few times a second (Summary).
#include "PlutoGE/ui/panels/Panel.h"

#include <cstdint>
#include <string>
#include <vector>

namespace PlutoGE::scene
{
    class Scene;
}

namespace PlutoGE::ui
{
    class LightingPanel : public Panel
    {
    public:
        explicit LightingPanel(const PanelConfig &config) : Panel(config) {}
        void Render() override;
        // The panel's contents for a scene, inside a window the caller began (Render uses the editor's scene; tests
        // pass their own).
        void RenderContent(scene::Scene &scene);

    private:
        struct NamedEntity
        {
            std::uint32_t id = 0;
            std::string name;
            bool baked = false;   // its bake is usable
            bool stale = false;   // it has a bake that no longer fits it (moved or resized)
        };
        // What the scene holds that baking cares about.
        struct Summary
        {
            int lightmappedMeshes = 0;
            std::vector<std::uint32_t> meshesWithoutUvs;
            std::string firstModelWithoutUvs; // a mesh asset to reveal for its import settings
            int bakedLights = 0;              // Mixed or Baked
            int realtimeLights = 0;
            std::vector<NamedEntity> adaptiveVolumes, ambientVolumes;
            int manualCaptures = 0, automaticCaptures = 0;
            std::uint64_t fingerprint = 0;
        };

        void RefreshSummary(const scene::Scene &scene);
        void RenderStatus(scene::Scene &scene);
        void RenderIssues(scene::Scene &scene);
        void RenderSceneSettings(scene::Scene &scene);
        void RenderContents(scene::Scene &scene);
        void RenderQuality(scene::Scene &scene);
        void RenderBakedData(scene::Scene &scene);

        Summary m_summary;
        double m_summaryTime = -1.0;
        std::uint64_t m_summaryRevision = 0;
        const scene::Scene *m_summaryScene = nullptr;
        bool m_confirmClear = false;
    };
}
