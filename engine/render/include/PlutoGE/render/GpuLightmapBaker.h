#pragma once

// The GPU lightmap integrator (static lighting plan, phase 3; docs/BAKED_LIGHTING.md "GPU baking"): the same per-texel
// integration as the CPU kernel (scene/src/lightmap/LightmapBake.cpp: sky visibility, baked direct light, the shadow
// mask and gathered bounces, with the same sample sequences), traced with hardware ray queries; and the probes of probe
// volumes (scene/src/SceneBaker.cpp BakeProbe), the same way. Shader-graph materials run their bytecode in the
// renderer's interpreter (ShaderGraphEvaluation.slang), as the CPU runs it.
//
// The scene library flattens its bake snapshot into a GpuBakeScene and texels into a GpuBakeIntegration; this class
// never sees scene types. It shares the host's device, whose immediate context belongs to one thread: any thread opens
// sessions and queues integrations, and the device's thread advances them with Pump, once a frame, between the
// context's BeginFrame and Submit. Work is cut into dispatches of about RaysPerPump rays, so a pumping editor keeps
// drawing frames while it bakes.

#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/rhi/RenderDevice.h"

#include <glm/glm.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace PlutoGE::render
{
    // One corner of a traced triangle, 32 bytes: the acceleration structure reads the position, the shader the rest.
    // Triangles are three consecutive vertices. `word` is the material index on a triangle's first vertex and, for a
    // shader-graph triangle, its first GpuBakeScene::graphUv2 entry on its second (kNoGraphUv2 otherwise).
    struct GpuBakeVertex
    {
        glm::vec3 position{0.0f};
        glm::vec2 uv{0.0f};     // primary texture coordinates, material UV scale applied
        glm::vec2 normal{0.0f}; // world shading normal, octahedral (EncodeGpuBakeNormal)
        std::uint32_t word = 0;
    };
    static_assert(sizeof(GpuBakeVertex) == 32);
    inline constexpr std::uint32_t kNoGraphUv2 = ~std::uint32_t{0};

    [[nodiscard]] glm::vec2 EncodeGpuBakeNormal(glm::vec3 normal) noexcept;

    // Triangle buckets, in vertex order: each becomes a bottom level of its own, so shadow rays leave out triangles
    // that cast no shadow (by instance mask) and only masked triangles pay for alpha tests.
    enum GpuBakeBucket : std::uint32_t
    {
        GpuBakeCastingOpaque,
        GpuBakeCastingMasked,
        GpuBakeNonCastingOpaque,
        GpuBakeNonCastingMasked,
        GpuBakeBucketCount
    };

    struct GpuBakeMaterial
    {
        static constexpr std::uint32_t Graph = 1u; // albedo, alpha, emission and normal come from `graph`
        static constexpr std::uint32_t Unlit = 2u; // a graph surface whose colour is radiance
        static constexpr std::uint32_t NoTexture = ~std::uint32_t{0};
        glm::vec4 baseColorAlpha{1.0f};   // base colour and alpha factors
        glm::vec4 emissionCutoff{0.0f};   // the material's emission (tinted by albedo at hits) and alpha cutoff
        std::uint32_t texture = NoTexture; // GpuBakeScene::textures
        std::uint32_t flags = 0;
        std::uint32_t graph = 0;           // GpuBakeScene::graphMaterials and graphPrograms, with the Graph flag
        std::uint32_t pad = 0;
    };
    static_assert(sizeof(GpuBakeMaterial) == 48);

    // An RGBA8 image in GpuBakeScene::pixels (one uint per texel): albedo maps are sampled as the CPU kernel samples its
    // cache, graph textures as EvaluateMaterialShaderGraph samples them.
    struct GpuBakeTexture
    {
        std::uint32_t offset = 0, width = 0, height = 0, pad = 0;
    };

    // What EvaluateMaterialShaderGraph reads of a graph material before its program runs: factors, the texture of
    // each sampler slot and how the emission map is read.
    struct GpuBakeGraphMaterial
    {
        // Slots of `textures`: 0-3 albedo, normal, metallic, roughness; 4-7 graph textures; 8 emission (sampler 10).
        static constexpr std::uint32_t EmissionSlot = 8;
        glm::vec4 color{1.0f};
        glm::vec4 emissionTime{0.0f};     // material emission, graph time
        glm::vec4 metallicRoughness{0.0f}; // factors, then the metallic and roughness maps' channels
        std::uint32_t textures[12]{};      // GpuBakeScene::textures or GpuBakeMaterial::NoTexture
        std::uint32_t samplers[4]{};       // graph textures' sampler modes (MaterialConfig::graphSamplers)
        // The emission map's UV set, whether it maps channels, and whether the material names one at all (one whose
        // pixels cannot be read samples as white, as on the CPU).
        std::uint32_t emissionTexCoord = 0, emissionChannelMask = 0, hasEmissionTexture = 0, pad = 0;
        glm::vec4 emissionChannels[3]{};
    };
    static_assert(sizeof(GpuBakeGraphMaterial) == 176);

    struct GpuBakeLight
    {
        static constexpr std::uint32_t Directional = 0, Local = 1, Spot = 2;
        glm::vec4 positionRange{0.0f};
        glm::vec4 colorIntensity{0.0f};  // colour and intensity, already a photometric profile's mean
        glm::vec4 directionSoftness{0.0f};
        glm::vec4 spotCosines{0.0f};
        std::uint32_t type = Local;
        std::uint32_t castsShadows = 0;
        std::uint32_t baked = 0;         // lights texels directly (LightBakeMode::Baked); every light lights bounces
        std::uint32_t pad = 0;
    };
    static_assert(sizeof(GpuBakeLight) == 80);

    // What a bake traces and shades, built once and shared by every atlas of the bake.
    struct GpuBakeScene
    {
        std::vector<GpuBakeVertex> vertices;
        std::array<std::uint32_t, GpuBakeBucketCount> bucketTriangles{}; // triangles per bucket, in that order
        std::vector<GpuBakeMaterial> materials;
        std::vector<GpuBakeTexture> textures;
        std::vector<std::uint32_t> pixels;
        std::vector<GpuBakeGraphMaterial> graphMaterials;
        std::vector<ShaderGraphProgramData> graphPrograms; // parallel to graphMaterials
        std::vector<glm::vec4> graphUv2;                   // secondary UVs of graph triangles' corners (emission maps)
        std::vector<GpuBakeLight> lights;
        // Sky radiance as six cube faces of skyResolution squared, in the CPU environment's face layout; read nearest
        // (a cube map environment, exactly as the CPU reads it) or bilinear (a tabulated physical sky).
        std::vector<glm::vec4> sky;
        std::uint32_t skyResolution = 0;
        bool skyBilinear = false;
    };

    struct GpuBakeTexel
    {
        glm::vec4 positionEpsilon{0.0f};
        glm::vec4 normalSeed{0.0f}; // shading normal; w the texel's atlas index (as a uint) that seeds its sequences
        glm::vec4 geometricNormal{0.0f};
    };

    struct GpuBakeTexelResult
    {
        glm::vec4 direct{0.0f};             // baked direct radiance, shadow mask
        glm::vec4 directDirection{0.0f};    // luminance-weighted direction, indirect variance
        glm::vec4 indirect{0.0f};           // gathered radiance, sky visibility variance
        glm::vec4 indirectDirection{0.0f};  // luminance-weighted direction
        glm::vec4 skyVisibility{0.0f, 0.0f, 0.0f, 1.0f};
    };
    static_assert(sizeof(GpuBakeTexelResult) == 80);

    struct GpuBakeIntegration
    {
        int directShadowSamples = 16;
        int indirectSamples = 128;
        int bounces = 2;
        float bounceStrength = 1.0f;
        bool keepDirection = true;
        int shadowMaskLight = -1;          // index into GpuBakeScene::lights, or -1
        std::vector<glm::vec4> skyDirections; // bake::GenerateSphereDirections; empty: no sky visibility
        std::vector<GpuBakeTexel> texels;
    };

    // A probe volume's probes (scene/src/SceneBaker.cpp BakeProbe, per probe): relocation out of nearby surfaces and
    // back-face validity, the 8 x 8 distance map, SH of the light arriving along `directions`, sky visibility, the
    // Mixed sun's visibility and Baked lights' direct light.
    struct GpuProbeBake
    {
        float clearance = 0.02f;
        float maxRay = 1.0f;        // the reach of placement and distance rays
        float bounceStrength = 1.0f;
        bool liveSky = false;       // sky radiance stays out of the SH (the renderer adds the live sky)
        int sunLight = -1;          // GpuBakeScene::lights index of the Mixed sun, or -1
        int sunShadowSamples = 16;
        std::vector<glm::vec4> placementDirections; // bake::GenerateSphereDirections(64)
        std::vector<glm::vec4> directions;          // the lighting quadrature (GenerateSphereDirections)
        std::vector<glm::vec4> environment;         // sky radiance per direction; shorter: black past its end
        std::vector<glm::vec4> positions;           // where each probe starts (xyz)
    };

    struct GpuProbeResult
    {
        static constexpr std::size_t VisibilityTexels = 64;
        glm::vec4 positionValid{0.0f};  // the relocated position; w 1 when the probe is valid (when 0 nothing else is set)
        float sh[28]{};                 // 9 RGB coefficients, then the sun's visibility
        glm::vec4 skyVisibility{0.0f};  // SkyVisibilityAccumulator::Result
        glm::vec4 irradiance{0.0f};     // the grid's weighted mean irradiance
        float distances[VisibilityTexels]{};
        float normals[VisibilityTexels * 3]{}; // geometric normals of the distance rays' hits (zero for misses)
    };
    static_assert(sizeof(GpuProbeResult) == 74 * 16);

    struct GpuBakeJob; // queued work (GpuLightmapBaker.cpp)

    class GpuLightmapBaker
    {
    public:
        // Rays a Pump dispatches at most (an estimate from sample counts), about 30 ms on a mid-range GPU.
        static constexpr double DefaultRaysPerPump = 32.0e6;

        // Null, with the reason, when the device has no hardware ray queries or the shader package lacks the
        // integrator. The baker must be destroyed on the device's thread, before the device.
        static std::shared_ptr<GpuLightmapBaker> Create(rhi::IRenderDevice &device, std::string *reason = nullptr);
        ~GpuLightmapBaker();
        GpuLightmapBaker(const GpuLightmapBaker &) = delete;
        GpuLightmapBaker &operator=(const GpuLightmapBaker &) = delete;

        class Session;
        // Any thread. The scene's GPU data lives until the session is released (its last reference dropped).
        [[nodiscard]] std::shared_ptr<Session> Open(std::shared_ptr<const GpuBakeScene> scene);

        // The device's thread, between BeginFrame and Submit, outside rendering: builds what queued sessions need,
        // dispatches up to RaysPerPump of their work and collects finished results. Cheap when idle.
        void Pump(rhi::ICommandContext &commands);
        // Pump inside a frame of the device's immediate context of its own, for hosts without a frame loop (tools,
        // tests) and between an editor's frames.
        void PumpFrame();
        // Whether there is queued or running work, or a released session's memory to give back: a host keeps pumping
        // while it is, also after a bake was cancelled.
        [[nodiscard]] bool Busy() const;
        void SetRaysPerPump(double rays) noexcept { m_raysPerPump.store(rays, std::memory_order_relaxed); }
        // For hosts that call PumpFrame once per frame of their own (an editor): with a budget above 0, PumpFrame
        // scales the rays per pump so that its calls stay about `seconds` apart, the frame rate staying near
        // 1 / seconds while the GPU bakes in the rest of each frame. 0 (the default) keeps the rays per pump fixed.
        void SetFrameBudget(double seconds) noexcept { m_frameBudget = seconds; }

        class Session
        {
        public:
            ~Session();
            // Any thread. Results come in texel order. `completedTexels` (optional) counts texels as their results
            // arrive. A set `cancel` stops the work; the future then holds what finished. A waiter may abandon the
            // future: the work keeps what it needs alive.
            std::future<std::vector<GpuBakeTexelResult>> Integrate(GpuBakeIntegration integration,
                                                                   std::shared_ptr<std::atomic<bool>> cancel = {},
                                                                   std::shared_ptr<std::atomic<std::size_t>> completedTexels = {});
            // Any thread: as Integrate, for probes (results in `positions` order).
            std::future<std::vector<GpuProbeResult>> BakeProbes(GpuProbeBake bake,
                                                                std::shared_ptr<std::atomic<bool>> cancel = {},
                                                                std::shared_ptr<std::atomic<std::size_t>> completedProbes = {});

            struct State; // opaque: the scene's GPU data and where its work queues

        private:
            friend class GpuLightmapBaker;
            explicit Session(std::shared_ptr<State> state);
            void Queue(std::shared_ptr<GpuBakeJob> job);
            std::shared_ptr<State> m_state;
        };

    private:
        struct Impl;
        explicit GpuLightmapBaker(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_impl;
        std::atomic<double> m_raysPerPump{DefaultRaysPerPump};
        // The device's thread only.
        double m_frameBudget = 0.0;
        double m_adaptiveRays = 2.0e6;
        std::chrono::steady_clock::time_point m_lastPumpFrame{};
    };
}
