#pragma once

#include <memory>
#include <optional>
#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace PlutoGE::render
{
    class GpuLightmapBaker;
}

namespace PlutoGE::scene
{
    struct AdaptiveProbeVolume;
    class Scene;
    struct BakedProbeVolume;
    struct ReflectionProbePlacement { glm::vec3 position{0}, size{1}; };

    struct SceneBakeSettings
    {
        int probeDirectionCount = 64;
        float probeSpacing = 2.0f;
        float probeSurfaceClearance = 0.02f;
        std::uint32_t ambientVolumeEntity = 0; // Zero bakes all enabled ambient volume components.
        std::optional<glm::vec3> probeVolumeOrigin, probeVolumeSize; // Snapshot of component bounds.
        std::optional<glm::mat3> probeGridBasis;
        int maxProbeCount = 4096;
        bool bakeProbeVolume = true;
        // Leave direct sky light out of probe SH and store sky visibility instead, so the
        // renderer applies the current physical sky. Ignored without a physical sky.
        bool probeLiveSky = true;
        bool probesOnly = false;
        // Lightmaps for static meshes with lightmap UVs, with the scene's Baked Lighting settings (created when the
        // scene has none). Ignored by probe-only bakes.
        bool bakeLightmaps = true;
        bool logProbeDiagnostics = false; // Read-only source attribution for bake troubleshooting.
        float probeBounceStrength = 0.65f;
        // Integrates lightmap texels on the GPU (render/GpuLightmapBaker.h) when set; probes stay on the CPU, and the
        // CPU takes over if the GPU fails. The host must pump the baker until a BeginBake task finishes; the
        // synchronous Bake pumps it itself (PumpFrame), so call that on the baker's device thread.
        std::shared_ptr<render::GpuLightmapBaker> gpuBaker;
        // What lights moving objects where the scene has no probe volume of its own (docs/ADAPTIVE_PROBE_VOLUMES.md).
        //  Adaptive: automatic probes fitted to the static geometry (FitAutomaticProbeBounds), kept by the Baked Lighting
        //    object (created when the scene has none) and skipped while an Adaptive Probe Volume is placed or the
        //    object's Automatic Probes is off.
        //  Grid: the legacy uniform grid over the geometry's whole bounds (probeSpacing, maxProbeCount), stored in an
        //    Ambient Light Volume the bake creates when the scene has none.
        enum class AutomaticProbes { Adaptive, Grid };
        AutomaticProbes automaticProbes = AutomaticProbes::Adaptive;

        static SceneBakeSettings Final();
    };

    // Something a bake reports for the user to act on, with the scene's objects it is about (empty when it is about
    // the scene as a whole, or objects of streamed sections).
    struct SceneBakeIssue
    {
        enum class Kind
        {
            MissingLightmapUvs,     // static meshes without lightmap UVs: lit like moving objects
            UnusableLightmapUvs,    // lightmap UVs outside 0..1 or without area
            OversizedDraws,         // draws too large for a page, baked at lower density
            LightmapDensityLowered, // the whole atlas lost density to fit Max Atlas Pages
            Probes,                 // probe volumes that baked nothing
            CutoutLightmapped,      // lightmapped meshes with alpha-tested materials (foliage bakes blotchy)
        };
        Kind kind = Kind::Probes;
        std::string message;
        std::vector<std::uint32_t> entities;
        // OversizedDraws: parallel to `entities`, the Lightmap Scale at which each fits a page at the density it got,
        // so accepting the lower resolution clears the warning without changing the result.
        std::vector<float> fittingLightmapScales;
    };

    // Where a running bake is: step `step` of `stepCount` (probes, then lightmaps), and how far through it, 0..1, or
    // negative while unknown.
    struct SceneBakeProgress
    {
        int step = 0;
        int stepCount = 0;
        std::string stage;
        float fraction = -1.0f;
    };

    struct SceneBakeResult
    {
        bool succeeded = false;
        int bakedProbeCount = 0;
        int lightmappedDrawCount = 0;
        std::string message;
        // The message reports something to act on: meshes left out, draws capped, or density lowered to fit.
        bool warnings = false;
        // The same, one entry each, for the editor to list (the message keeps them all as text).
        std::vector<SceneBakeIssue> issues;
    };

    class SceneBakeTask
    {
    public:
        SceneBakeTask(const SceneBakeTask &) = delete;
        SceneBakeTask &operator=(const SceneBakeTask &) = delete;
        SceneBakeTask(SceneBakeTask &&) noexcept;
        SceneBakeTask &operator=(SceneBakeTask &&) noexcept;
        ~SceneBakeTask();

        void Cancel();
        bool IsRunning() const;
        bool IsFinished() const;
        bool IsCancelled() const;
        std::string GetStatusMessage() const;
        SceneBakeProgress GetProgress() const;
        SceneBakeResult Finalize(Scene &scene);

    private:
        struct Impl;
        explicit SceneBakeTask(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> m_impl;

        friend class SceneBaker;
    };

    // A hash of what baked lighting depends on: static meshes (their mesh, transform, Lightmap Scale) and the lights
    // that take part in baking (Mixed and Baked), as they are now. The editor stores it with a bake
    // (BakedLightingComponent::SetBakeFingerprint) and compares, to say when the bake is out of date. Positions are
    // rounded to a millimetre so a scene saved and loaded again hashes the same. Sky and material changes are not
    // included.
    std::uint64_t ComputeLightingFingerprint(const Scene &scene);

    class SceneBaker
    {
    public:
        static glm::ivec3 CalculateProbeGridResolution(glm::vec3 size, float spacing, int budget);
        static std::vector<ReflectionProbePlacement> GenerateReflectionProbeLayout(const BakedProbeVolume &volume, int count = 4);
        // The same from an adaptive volume's valid probes (placed or automatic), at most kMaxReflectionCandidates of
        // them spread evenly over the volume's probe list.
        static std::vector<ReflectionProbePlacement> GenerateReflectionProbeLayout(const AdaptiveProbeVolume &volume, int count = 4);
        static constexpr std::size_t kMaxReflectionCandidates = 4096;
        SceneBakeResult Bake(Scene &scene, const SceneBakeSettings &settings) const;
        SceneBakeResult Bake(Scene &scene) const;
        std::unique_ptr<SceneBakeTask> BeginBake(Scene &scene, const SceneBakeSettings &settings, SceneBakeResult *outImmediateResult = nullptr) const;
    };
}
