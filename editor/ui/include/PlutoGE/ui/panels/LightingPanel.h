#pragma once
// The Lighting panel: one place to bake the scene's lighting and see what it holds (docs/BAKED_LIGHTING.md).
//
// Top to bottom:
// - Status and the Bake Lighting button, with progress and Cancel while a bake runs.
// - The setup guide: the steps from an unlit scene to baked shadows and bounce light, each ticked off from the scene's
//   state, with a button that does it or selects what it is about (DescribeSetup).
// - Issues the last bake reported, each with a button.
// - Scene settings: how baked and realtime lighting combine.
// - Probe volumes, reflection captures and streamed sections.
// - Lightmap quality, with the rarely needed settings folded away.
// - Clearing the bake.
//
// The bake runs through EditorShell (RequestLightingBake), so the Scene > Lighting menu and this panel start the same
// bake. What the panel shows of the scene is gathered at most a few times a second (Summary).
#include "PlutoGE/ui/panels/Panel.h"

#include "PlutoGE/render/BakedLighting.h"

#include <cstdint>
#include <functional>
#include <optional>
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

        // One step of the setup guide. Done and ToDo count towards its progress; Optional steps are advice.
        enum class StepState
        {
            Done,
            ToDo,
            Optional
        };
        struct StepAction
        {
            std::string label;
            std::string tooltip;
            std::function<void()> run;
        };
        struct SetupStep
        {
            std::string title;
            StepState state = StepState::Done;
            std::string text;
            std::vector<StepAction> actions;
        };
        // The guide's steps for a scene as the panel shows them; tests read them without drawing. Actions edit the
        // scene through the editor, so they run only inside the editor (or a test that sets one up).
        std::vector<SetupStep> DescribeSetup(scene::Scene &scene);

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
            // The renderer's sun (the scene's first directional light), whose Mode decides whether shadows bake.
            struct Sun
            {
                std::uint32_t id = 0;
                std::string name;
                render::LightBakeMode mode = render::LightBakeMode::Realtime;
                bool castsShadows = false;
            };
            std::optional<Sun> sun;
            std::vector<std::uint32_t> realtimeLamps; // Realtime lights other than the sun
            int otherLights = 0;                      // lights other than the sun
            bool hasSky = false;                      // a physical sky or an environment map
            std::vector<std::uint32_t> inactiveVolumes; // probe volumes switched off (component or object)
            std::vector<NamedEntity> adaptiveVolumes, ambientVolumes;
            // Automatic probes (BakedLightingComponent): on unless turned off; what the last bake made of them.
            bool automaticProbes = true;
            std::size_t automaticProbeCount = 0;
            float automaticProbeSpacing = 0.0f; // the baked finest spacing, wider than asked when over budget
            int manualCaptures = 0, automaticCaptures = 0;
            std::uint64_t fingerprint = 0;
        };

        // Where the scene's bake stands, for the status line and the guide's last step.
        enum class BakeState
        {
            NotBaked,
            Changed,      // lights or static objects changed since the bake
            VolumeMoved,  // a probe volume moved or was resized since its bake
            UpToDate
        };
        void RefreshSummary(const scene::Scene &scene);
        void RefreshSummaryIfStale(const scene::Scene &scene);
        [[nodiscard]] BakeState GetBakeState(const scene::Scene &scene) const;
        void RenderStatus(scene::Scene &scene);
        void RenderGuide(scene::Scene &scene);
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
