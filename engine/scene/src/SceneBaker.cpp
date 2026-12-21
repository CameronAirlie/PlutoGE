#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/SceneBaker.h"
#include "bake/BakeKernel.h"
#include "bake/GpuBakeScene.h"
#include "lightmap/LightmapBake.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"

#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/Mesh.h"
#include "PlutoGE/render/Texture.h"
#include "PlutoGE/render/SkyIrradiance.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <iomanip>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

namespace PlutoGE::scene
{
    namespace
    {
        using namespace bake;

        constexpr std::size_t kMinProbeCellsPerBakeWorker = 1;
        // Shadow rays per probe toward the Mixed sun: soft, as its probe shadow is interpolated between probes anyway.
        constexpr int kSunVisibilitySamples = 16;

        // `section`: 0 for the scene's own volumes, otherwise the index into PreparedSceneBake::sections plus one, with
        // `entity` the section file's ID.
        struct ProbeBakeRequest { EntityID entity; SceneBakeSettings settings; std::size_t section = 0; };
        struct ComponentVolume { std::size_t section = 0; EntityID entity = 0; BakedProbeVolume volume; };
        // An Adaptive Probe Volume of the scene's own; entity 0 is the automatic probes (BakedLightingComponent).
        struct AdaptiveBakeRequest { EntityID entity = 0; SceneBakeSettings settings; AdaptiveProbeLayoutSettings layout; };
        struct AdaptiveBakeOutput { EntityID entity = 0; AdaptiveProbeVolume volume; std::string message; };

        // Where the background bake is, for SceneBakeTask::GetProgress. Probe volumes bake one after another, each
        // over all cores: the current volume's probes and how many volumes are done.
        struct BakeStageProgress
        {
            enum Stage : int { Starting, Probes, Lightmaps };
            std::atomic<int> stage{Starting};
            std::atomic<std::size_t> volumesDone{0}, volumesTotal{0}, probesDone{0}, probesTotal{0};
        };

        struct PreparedSceneBake
        {
            SceneBakeSettings settings;
            std::vector<ProbeBakeRequest> probeRequests;
            std::vector<AdaptiveBakeRequest> adaptiveRequests;
            std::chrono::steady_clock::time_point bakeStartTime;
            std::vector<BakeLight> lights;
            std::vector<BakeTriangle> triangles;
            std::unordered_map<render::Texture *, CpuTextureData> albedoTextureCache;
            std::map<int,std::vector<glm::vec3>> probeEnvironments;
            BakeEnvironment environment;
            bool shouldStoreProbeVolume = false;
            // The probe environment is a physical sky, which the renderer can re-evaluate live.
            bool physicalSkyEnvironment = false;
            // Ambient volumes exist but none is enabled and active, so no probes are baked.
            bool probeVolumesInactive = false;
            // The bake fits automatic probes (adaptiveRequests holds one with entity 0).
            bool automaticProbes = false;
            // Neither volumes nor automatic probes: Automatic Probes is off.
            bool automaticProbesOff = false;

            // Lightmap stage (lightmap/LightmapBake.h); no layout skips it.
            std::vector<lightmap::LightmapTarget> lightmapTargets;
            std::optional<lightmap::LightmapLayout> lightmapLayout;
            // Streamed sections (BakedLightingComponent::GetStreamedSections), loaded for the bake: their geometry
            // and lights take part like the scene's, and their draws go into atlases of their own. The scenes stay
            // alive while the bake runs (triangles point at their meshes and textures).
            struct SectionStage
            {
                std::string reference;
                std::unique_ptr<Scene> scene;
                std::vector<lightmap::LightmapTarget> targets;
                std::optional<lightmap::LightmapLayout> layout;
            };
            std::vector<SectionStage> sections;
            lightmap::LightmapTargetReport lightmapReport;
            int shadowMaskLight = -1;
            // The stage ran (lightmaps were requested), whether or not anything could be lightmapped.
            bool lightmapStageRan = false;
            LightmapBakeSettings lightmapSettings;
            std::shared_ptr<lightmap::LightmapProgress> lightmapProgress = std::make_shared<lightmap::LightmapProgress>();
            std::shared_ptr<BakeStageProgress> progress = std::make_shared<BakeStageProgress>();
        };

        struct BackgroundBakeOutput
        {
            bool cancelled = false;
            bool shouldStoreProbeVolume = false;
            BakedProbeVolume probeVolume;
            std::vector<ComponentVolume> componentVolumes;
            std::vector<AdaptiveBakeOutput> adaptiveVolumes;
            render::LightmapAtlas lightmapAtlas;
            std::vector<render::LightmapAtlas> sectionAtlases; // parallel to PreparedSceneBake::sections
            long long elapsedMs = 0;
        };

        // What one probe bake reads; shared by grids (BuildProbeVolume) and adaptive volumes (BuildAdaptiveProbeVolume).
        struct ProbeBakeContext
        {
            const std::vector<BakeLight> &lights;
            const BakeLight *sun;
            const std::vector<BakeTriangle> &triangles;
            const BakeAccelerationStructure &acceleration;
            const SceneBakeSettings &settings;
            const std::unordered_map<render::Texture *, CpuTextureData> &textureCache;
            const std::vector<glm::vec3> &environment;
            const std::vector<glm::vec3> &probeDirections;
            float clearance = 0.02f;
            float maxRay = 1.0f;
            bool liveSky = false;
            const std::shared_ptr<std::atomic<bool>> &cancelRequested;
        };

        struct ProbeBakeSample
        {
            glm::vec3 position{0.0f}; // relocated
            bool valid = false;
            std::array<glm::vec3, 9> sh{};
            std::array<float, 64> visibility{};
            std::array<glm::vec3, 64> visibilityNormals{};
            glm::vec4 skyVisibility{0.0f};
            float sunVisibility = 1.0f;
            glm::vec3 irradiance{0.0f};
        };

        // One probe at `probePosition`: relocation out of nearby surfaces, validity, the 8 x 8 visibility map, SH of the
        // incoming light, sky and sun visibility and Baked lights' direct light. `inside` says whether the relocated probe
        // still belongs to its volume.
        ProbeBakeSample BakeProbe(const ProbeBakeContext &context, glm::vec3 probePosition,
                                  const std::function<bool(glm::vec3)> &inside, std::size_t diagnosticsIndex)
        {
            const auto &[lights, sun, triangles, acceleration, settings, textureCache, environment, probeDirections,
                         clearance, maxRay, liveSky, cancelRequested] = context;
            ProbeBakeSample sample;
            // Relocate near surfaces, then reject cells predominantly seeing back faces
            // (inside closed solids). Never fill invalid cells with neighbouring light.
            int backFaces = 0;
            float closest = clearance;
            glm::vec3 escape(0);
            const auto placementDirections = GenerateSphereDirections(64);
            for (const auto &direction : placementDirections) {
                const auto hit = TraceScene(probePosition, direction, maxRay, triangles, acceleration, &textureCache);
                if (!hit) continue;
                const auto n = ComputeTriangleNormal(triangles[hit->triangleIndex]);
                if (glm::dot(n, direction) > 0) ++backFaces;
                else if (hit->distance < closest) { closest = hit->distance; escape = n * (clearance - closest); }
            }
            // Clearance must fit the local free space. In a narrow slot,
            // moving away from one wall must not push a probe through the other.
            const float escapeLength=glm::length(escape);
            if (escapeLength>0.000001f) {
                const auto opposite=TraceScene(probePosition,escape/escapeLength,escapeLength+clearance,
                    triangles,acceleration,&textureCache);
                if (opposite) escape*=std::min(1.0f,opposite->distance*.45f/escapeLength);
            }
            probePosition += escape;
            bool valid = backFaces <= 16;
            if (glm::length(escape) > 0) {
                backFaces = 0;
                for (const auto &direction : placementDirections) {
                    const auto hit = TraceScene(probePosition, direction, maxRay, triangles, acceleration, &textureCache);
                    if (hit && glm::dot(ComputeTriangleNormal(triangles[hit->triangleIndex]), direction) > 0) ++backFaces;
                }
                valid = backFaces <= 16;
            }
            valid = valid && inside(probePosition);
            sample.position = probePosition;
            sample.valid = valid;
            if (!valid) return sample;
            // Octahedral visibility is sampled independently from lighting quadrature.
            for (int v = 0; v < 8; ++v) for (int u = 0; u < 8; ++u) {
                glm::vec2 oct((u + 0.5f) / 4.0f - 1, (v + 0.5f) / 4.0f - 1);
                glm::vec3 d(oct, 1 - std::abs(oct.x) - std::abs(oct.y));
                if (d.z < 0) { d.x = (1 - std::abs(oct.y)) * (oct.x >= 0 ? 1 : -1); d.y = (1 - std::abs(oct.x)) * (oct.y >= 0 ? 1 : -1); }
                d = glm::normalize(d);
                const auto hit = TraceScene(probePosition, d, maxRay, triangles, acceleration, &textureCache);
                sample.visibility[u + v * 8] = hit ? hit->distance : maxRay;
                sample.visibilityNormals[u + v * 8] = hit ? ComputeTriangleNormal(triangles[hit->triangleIndex]) : glm::vec3(0);
            }


            glm::vec3 accumulatedIrradiance{0.0f};
            glm::vec3 environmentSum(0),surfaceSum(0),emissionSum(0),incidentSum(0),albedoSum(0);
            int surfaceHits=0;
            std::size_t dominantTriangle=0; float dominantEnergy=0;
            glm::vec3 dominantHit(0);
            int escapeRays=0;
            render::SkyVisibilityAccumulator skyVisibility;
            float totalWeight = 0.0f;
            std::size_t directionIndex = 0;
            const auto accumulateSh = [&](glm::vec3 radiance, glm::vec3 direction) {
                const float basis[] = {0.282095f, 0.488603f*direction.y, 0.488603f*direction.z, 0.488603f*direction.x,
                    1.092548f*direction.x*direction.y, 1.092548f*direction.y*direction.z, 0.315392f*(3*direction.z*direction.z-1),
                    1.092548f*direction.x*direction.z, 0.546274f*(direction.x*direction.x-direction.y*direction.y)};
                for (int c = 0; c < 9; ++c)
                    sample.sh[c] += radiance * (basis[c] * settings.probeBounceStrength *
                        4.0f / static_cast<float>(probeDirections.size()) * (c == 0 ? 3.14159265f : c < 4 ? 2.0943951f : 0.78539816f));
            };
            for (const auto &direction : probeDirections)
            {
                if (IsBakeCancelled(cancelRequested))
                {
                    return sample;
                }

                const glm::vec3 environmentRadiance = directionIndex < environment.size() ? environment[directionIndex] : glm::vec3(0);
                ++directionIndex;
                const auto hit = TraceScene(probePosition, direction, std::numeric_limits<float>::max(), triangles, acceleration, &textureCache);
                skyVisibility.Add(direction, !hit.has_value());
                if (!hit.has_value()) {
                    if (settings.logProbeDiagnostics) { environmentSum+=environmentRadiance*3.14159265f; ++escapeRays; }
                    totalWeight += 1;
                    if (liveSky) continue;
                    accumulateSh(environmentRadiance * 3.14159265f, direction);
                    accumulatedIrradiance += environmentRadiance * 3.14159265f * settings.probeBounceStrength;
                    continue;
                }

                const auto &triangle = triangles[hit->triangleIndex];
                const glm::vec3 hitPosition = triangle.worldPositions[0] * hit->barycentric.x + triangle.worldPositions[1] * hit->barycentric.y + triangle.worldPositions[2] * hit->barycentric.z;
                const glm::vec3 hitGeometricNormal = ComputeTriangleNormal(triangle);
                const glm::vec3 hitShadingNormal = ResolveInterpolatedNormal(triangle, hit->barycentric);
                const float weight = glm::max(glm::dot(hitShadingNormal, -direction), 0.0f);
                if (weight <= 0.0f)
                {
                    continue;
                }

                const float hitRayEpsilon = ResolveRayEpsilon(triangle);
                const glm::vec3 directIrradiance = EvaluateStaticLightIrradiance(hitPosition, hitShadingNormal, hitGeometricNormal, hitRayEpsilon, lights, triangles, acceleration, textureCache, 1, true);
                const auto albedo = SampleTriangleAlbedo(triangle, hit->barycentric, textureCache);
                glm::vec3 radiance = directIrradiance * albedo + triangle.graphMaterial->emission * albedo * 3.14159265f;
                if (triangle.graphMaterial->shaderGraphProgram)
                {
                    const auto surface = SampleBakeGraph(triangle, hit->barycentric);
                    if (triangle.graphMaterial->shaderGraphProgram->data.header.y != 0) radiance = glm::vec3(surface.color) * 3.14159265f;
                    radiance += surface.emission * 3.14159265f;
                }
                if (settings.logProbeDiagnostics) {
                    const auto reflected=directIrradiance*albedo;
                    surfaceSum+=reflected; emissionSum+=radiance-reflected;
                    incidentSum+=directIrradiance; albedoSum+=albedo; ++surfaceHits;
                    const float energy=glm::dot(radiance,glm::vec3(.2126f,.7152f,.0722f));
                    if (energy>dominantEnergy) { dominantEnergy=energy; dominantTriangle=hit->triangleIndex; dominantHit=hitPosition; }
                }
                accumulateSh(radiance, direction);
                accumulatedIrradiance += radiance * (weight * settings.probeBounceStrength);
                totalWeight += weight;
            }
            // How much of the Mixed sun static geometry lets through: soft, like the lightmap's shadow mask.
            if (sun)
            {
                const auto path = ResolveBakeLightPath(*sun, probePosition, clearance);
                sample.sunVisibility = TraceBakeLightVisibility(*sun, probePosition, path, triangles,
                    acceleration, textureCache, kSunVisibilitySamples, false);
            }
            // Baked lights have no realtime contribution, so dynamic objects take their direct light from the
            // probes: each adds its irradiance from one direction, projected as accumulateSh projects a quadrature
            // sample (E0 * Y(l) * A, with no bounce scale).
            for (const auto &light : lights)
            {
                if (light.mode != render::LightBakeMode::Baked)
                    continue;
                const auto path = ResolveBakeLightPath(light, probePosition, clearance);
                if (path.attenuation <= 0.0f)
                    continue;
                const float visibility = TraceBakeLightVisibility(light, probePosition, path, triangles, acceleration,
                                                                  textureCache, 4, true);
                const glm::vec3 irradiance = light.color * (light.intensity * path.attenuation * visibility);
                if (irradiance == glm::vec3(0.0f))
                    continue;
                const auto &l = path.direction;
                const float basis[] = {0.282095f, 0.488603f*l.y, 0.488603f*l.z, 0.488603f*l.x,
                    1.092548f*l.x*l.y, 1.092548f*l.y*l.z, 0.315392f*(3*l.z*l.z-1), 1.092548f*l.x*l.z, 0.546274f*(l.x*l.x-l.y*l.y)};
                for (int c = 0; c < 9; ++c)
                    sample.sh[c] += irradiance * (basis[c] *
                        (c == 0 ? 3.14159265f : c < 4 ? 2.0943951f : 0.78539816f));
            }

            if (totalWeight > 0.0f)
            {
                sample.irradiance = accumulatedIrradiance / totalWeight;
            }
            sample.skyVisibility = skyVisibility.Result();
            if (settings.logProbeDiagnostics) {
                const auto luminance=[](glm::vec3 value){ return glm::dot(value,glm::vec3(.2126f,.7152f,.0722f)); };
                const auto factor=settings.probeBounceStrength/static_cast<float>(probeDirections.size());
                std::ostringstream report;
                report << "ProbeSource index=" << diagnosticsIndex << " position=" << probePosition.x << ',' << probePosition.y << ',' << probePosition.z
                    << " sky=" << luminance(environmentSum)*factor << " reflected=" << luminance(surfaceSum)*factor
                    << " emission=" << luminance(emissionSum)*factor << " escapeRays=" << escapeRays << '/' << probeDirections.size();
                // Separates unlit hit points from black albedo when reflected light is zero.
                if (surfaceHits>0) report << " surfaceHits=" << surfaceHits
                    << " meanIncident=" << luminance(incidentSum)/surfaceHits << " meanAlbedo=" << luminance(albedoSum)/surfaceHits;
                if (dominantEnergy>0) {
                    const auto &source=triangles[dominantTriangle];
                    report << " brightestSurface=" << (source.meshComponent && source.meshComponent->GetOwner() ? source.meshComponent->GetOwner()->GetName() : "terrain/foliage")
                        << " material=" << (source.albedoTexture ? source.albedoTexture->GetFilePath() : "untextured")
                        << " hit=" << dominantHit.x << ',' << dominantHit.y << ',' << dominantHit.z;
                }
                LogBakeMessage(report.str());
            }
            return sample;
        }

        // Where a volume's probes bake besides the CPU: the bake's GPU session, if any, and how to wait for the BVH that
        // CPU probes trace (GPU probes never need it, so they bake while it builds).
        struct ProbeBakeBackends
        {
            render::GpuLightmapBaker::Session *gpu = nullptr;
            std::function<void()> awaitAcceleration;
        };

        // The probes `start(0..count-1)` baked on the GPU (LightmapBakeIntegrate.slang probeMain, BakeProbe's port),
        // each handed to `store` as BakeProbe would return it. False when they could not be (no session, diagnostics
        // wanted, or the GPU failed: the reason logged), for the caller to bake them on the CPU; true also when the
        // bake was cancelled. Probes go in batches, two in flight, so their results never all wait in memory at once.
        bool BakeProbesOnGpu(const ProbeBakeContext &context, render::GpuLightmapBaker::Session *gpu, std::size_t count,
                             const std::function<glm::vec3(std::size_t)> &start,
                             const std::function<bool(glm::vec3)> &inside,
                             const std::function<void(std::size_t, const ProbeBakeSample &)> &store,
                             BakeStageProgress *progress)
        {
            if (!gpu || context.settings.logProbeDiagnostics || count == 0)
                return false;
            render::GpuProbeBake shape;
            shape.clearance = context.clearance;
            shape.maxRay = context.maxRay;
            shape.bounceStrength = context.settings.probeBounceStrength;
            shape.liveSky = context.liveSky;
            shape.sunLight = context.sun ? static_cast<int>(context.sun - context.lights.data()) : -1;
            shape.sunShadowSamples = kSunVisibilitySamples;
            for (const auto &direction : GenerateSphereDirections(64))
                shape.placementDirections.emplace_back(direction, 0.0f);
            for (const auto &direction : context.probeDirections)
                shape.directions.emplace_back(direction, 0.0f);
            for (const auto &radiance : context.environment)
                shape.environment.emplace_back(radiance, 0.0f);

            constexpr std::size_t kBatchProbes = 32768;
            const auto stop = std::make_shared<std::atomic<bool>>(false);
            const auto completed = std::make_shared<std::atomic<std::size_t>>(0);
            std::deque<std::pair<std::size_t, std::future<std::vector<render::GpuProbeResult>>>> inFlight;
            std::size_t next = 0;
            const auto submit = [&]
            {
                auto batch = shape;
                const std::size_t size = std::min(kBatchProbes, count - next);
                batch.positions.reserve(size);
                for (std::size_t index = next; index < next + size; ++index)
                    batch.positions.emplace_back(start(index), 1.0f);
                inFlight.emplace_back(next, gpu->BakeProbes(std::move(batch), stop, completed));
                next += size;
            };
            const auto fail = [&](const std::string &why)
            {
                stop->store(true);
                LogBakeMessage("Probes bake on the CPU instead: " + why);
                return false;
            };
            if (progress)
            {
                progress->probesDone = 0;
                progress->probesTotal = count;
            }
            try
            {
                while (next < count && inFlight.size() < 2)
                    submit();
                while (!inFlight.empty())
                {
                    auto [first, future] = std::move(inFlight.front());
                    inFlight.pop_front();
                    while (future.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready)
                    {
                        if (IsBakeCancelled(context.cancelRequested))
                            stop->store(true);
                        if (progress)
                            progress->probesDone = completed->load(std::memory_order_relaxed);
                    }
                    auto results = future.get();
                    if (IsBakeCancelled(context.cancelRequested))
                    {
                        stop->store(true);
                        return true;
                    }
                    if (next < count)
                        submit();
                    ParallelFor(results.size(), ResolveBakeWorkerCount(results.size(), 256), [&](std::size_t index, std::size_t)
                    {
                        const auto &result = results[index];
                        ProbeBakeSample sample;
                        sample.position = glm::vec3(result.positionValid);
                        sample.valid = result.positionValid.w > 0.0f && inside(sample.position);
                        if (sample.valid)
                        {
                            for (int coefficient = 0; coefficient < 9; ++coefficient)
                                sample.sh[coefficient] = glm::vec3(result.sh[coefficient * 3], result.sh[coefficient * 3 + 1],
                                                                   result.sh[coefficient * 3 + 2]);
                            sample.sunVisibility = result.sh[27];
                            sample.skyVisibility = result.skyVisibility;
                            sample.irradiance = glm::vec3(result.irradiance);
                            for (std::size_t texel = 0; texel < sample.visibility.size(); ++texel)
                            {
                                sample.visibility[texel] = result.distances[texel];
                                sample.visibilityNormals[texel] = glm::vec3(result.normals[texel * 3], result.normals[texel * 3 + 1],
                                                                            result.normals[texel * 3 + 2]);
                            }
                        }
                        store(first + index, sample);
                    });
                }
            }
            catch (const std::exception &error)
            {
                return fail(error.what());
            }
            if (progress)
                progress->probesDone = count;
            return true;
        }

        // `sun` is the Mixed directional light whose static shadows are baked (FindShadowMaskLight), or null: each
        // probe records how much of it reaches the probe, shadowmask's static shadow for surfaces without lightmaps.
        BakedProbeVolume BuildProbeVolume(const std::vector<BakeLight> &lights, const BakeLight *sun,
                                          const std::vector<BakeTriangle> &triangles,
                                          const BakeAccelerationStructure &acceleration,
                                          const SceneBakeSettings &settings,
                                          const std::unordered_map<render::Texture *, CpuTextureData> &textureCache,
                                          const std::vector<glm::vec3> &environment,
                                          const ProbeBakeBackends &backends,
                                          const std::shared_ptr<std::atomic<bool>> &cancelRequested = {},
                                          BakeStageProgress *progress = nullptr)
        {
            BakedProbeVolume probeVolume;
            if (triangles.empty() || settings.probeDirectionCount <= 0 || settings.probeBounceStrength <= 0.0f)
            {
                return probeVolume;
            }

            glm::vec3 minBounds(std::numeric_limits<float>::max());
            glm::vec3 maxBounds(std::numeric_limits<float>::lowest());
            for (const auto &triangle : triangles)
            {
                for (const auto &position : triangle.worldPositions)
                {
                    minBounds = glm::min(minBounds, position);
                    maxBounds = glm::max(maxBounds, position);
                }
            }

            const glm::vec3 extent = glm::max(maxBounds - minBounds, glm::vec3(1.0f));
            probeVolume.origin = minBounds - extent * 0.05f;
            probeVolume.size = extent * 1.10f;
            if (settings.probeVolumeOrigin && settings.probeVolumeSize) {
                probeVolume.origin=*settings.probeVolumeOrigin; probeVolume.size=*settings.probeVolumeSize;
            }
            if (settings.probeGridBasis) probeVolume.gridBasis=*settings.probeGridBasis;
            const float spacing = std::max(settings.probeSpacing, 0.05f);
            probeVolume.resolution = SceneBaker::CalculateProbeGridResolution(probeVolume.size, spacing, settings.maxProbeCount);

            // Probes have no surface normal, so they must sample the entire
            // sphere. The old upper-hemisphere sampling made lighting depend on
            // world orientation and missed walls/ceilings below the probe.
            const auto probeDirections = GenerateSphereDirections(std::clamp(settings.probeDirectionCount, 64, 4096));
            const std::size_t probeCount = static_cast<std::size_t>(probeVolume.resolution.x * probeVolume.resolution.y * probeVolume.resolution.z);
            probeVolume.irradiance.assign(probeCount, glm::vec3(0.0f));
            probeVolume.positions.resize(probeCount);
            probeVolume.sphericalHarmonics.resize(probeCount);
            probeVolume.visibility.resize(probeCount);
            probeVolume.visibilityNormals.resize(probeCount);
            probeVolume.skyVisibility.assign(probeCount, glm::vec4(0.0f));
            if (sun)
            {
                probeVolume.sunVisibility.assign(probeCount, 1.0f);
                probeVolume.sunVisibilityDirection = sun->direction;
            }
            // A live sky leaves sky radiance out of the SH; the renderer adds the current
            // sky times the baked visibility (render/SkyIrradiance.h). The scale converts
            // mean radiance back to the irradiance these SH hold, bounce strength included.
            const bool liveSky = settings.probeLiveSky;
            probeVolume.skyIrradianceScale = liveSky ? settings.probeBounceStrength * 3.14159265f : 0.0f;
            const float clearance = std::clamp(settings.probeSurfaceClearance, 0.001f, std::min(.05f, spacing * 0.1f));
            const float maxRay = glm::length(probeVolume.size);

            const std::size_t workerCount = ResolveBakeWorkerCount(probeCount, kMinProbeCellsPerBakeWorker);

            const ProbeBakeContext context{lights, sun, triangles, acceleration, settings, textureCache, environment,
                                           probeDirections, clearance, maxRay, liveSky, cancelRequested};
            const auto startPosition = [&](std::size_t probeIndex)
            {
                const int sliceArea = probeVolume.resolution.x * probeVolume.resolution.y;
                const int z = static_cast<int>(probeIndex / static_cast<std::size_t>(sliceArea));
                const int sliceOffset = static_cast<int>(probeIndex % static_cast<std::size_t>(sliceArea));
                const int y = sliceOffset / probeVolume.resolution.x;
                const int x = sliceOffset % probeVolume.resolution.x;
                const glm::vec3 uvw(
                    (static_cast<float>(x) + 0.5f) / static_cast<float>(probeVolume.resolution.x),
                    (static_cast<float>(y) + 0.5f) / static_cast<float>(probeVolume.resolution.y),
                    (static_cast<float>(z) + 0.5f) / static_cast<float>(probeVolume.resolution.z));
                return probeVolume.GridToWorld(uvw);
            };
            const auto inside = [&](glm::vec3 position) {
                const auto grid = probeVolume.WorldToGrid(position);
                return glm::all(glm::greaterThanEqual(grid, glm::vec3(0))) && glm::all(glm::lessThanEqual(grid, glm::vec3(1)));
            };
            // Probe indices are the grid's flattened cells (flatten(x, y, z) == probeIndex).
            const auto store = [&](std::size_t probeIndex, const ProbeBakeSample &sample)
            {
                probeVolume.positions[probeIndex] = glm::vec4(sample.position, sample.valid ? 1.0f : 0.0f);
                if (!sample.valid) return;
                probeVolume.visibility[probeIndex] = sample.visibility;
                probeVolume.visibilityNormals[probeIndex] = sample.visibilityNormals;
                probeVolume.sphericalHarmonics[probeIndex] = sample.sh;
                if (sun) probeVolume.sunVisibility[probeIndex] = sample.sunVisibility;
                probeVolume.irradiance[probeIndex] = sample.irradiance;
                probeVolume.skyVisibility[probeIndex] = sample.skyVisibility;
            };
            if (BakeProbesOnGpu(context, backends.gpu, probeCount, startPosition, inside, store, progress))
            {
                LogBakeMessage("Probe volume baked on the GPU across " + std::to_string(probeCount) + " cell(s).");
                return probeVolume;
            }
            if (backends.awaitAcceleration)
                backends.awaitAcceleration();
            LogBakeMessage("Probe volume using " + std::to_string(workerCount) + " worker(s) across " + std::to_string(probeCount) + " cell(s).");
            if (progress)
            {
                progress->probesDone = 0;
                progress->probesTotal = probeCount;
            }
            ParallelFor(probeCount, workerCount, [&](std::size_t probeIndex, std::size_t workerIndex)
                        {
                static_cast<void>(workerIndex);
                if (progress)
                    progress->probesDone.fetch_add(1, std::memory_order_relaxed);
                if (IsBakeCancelled(cancelRequested))
                {
                    return;
                }
                store(probeIndex, BakeProbe(context, startPosition(probeIndex), inside, probeIndex));
                });

            return probeVolume;
        }

        // An Adaptive Probe Volume: bricks planned around the static triangles (PlanAdaptiveProbeVolume), every probe
        // baked as a grid probe is (BakeProbe), then stitched across changes of level.
        AdaptiveBakeOutput BuildAdaptiveProbeVolume(const AdaptiveBakeRequest &request, const std::vector<BakeLight> &lights,
                                                    const BakeLight *sun, const std::vector<BakeTriangle> &triangles,
                                                    const BakeAccelerationStructure &acceleration,
                                                    const std::unordered_map<render::Texture *, CpuTextureData> &textureCache,
                                                    const std::vector<glm::vec3> &environment,
                                                    const std::vector<std::string> &sectionReferences,
                                                    const ProbeBakeBackends &backends,
                                                    const std::shared_ptr<std::atomic<bool>> &cancelRequested,
                                                    BakeStageProgress *progress = nullptr)
        {
            AdaptiveBakeOutput output;
            output.entity = request.entity;
            const auto &settings = request.settings;
            if (triangles.empty() || settings.probeBounceStrength <= 0.0f)
                return output;
            const auto planStart = std::chrono::steady_clock::now();
            std::vector<glm::vec3> corners;
            corners.reserve(triangles.size() * 3);
            // A streamed section's triangles (lightmapGroup: its index + 1) refine bricks that page with it.
            std::vector<std::int32_t> owners;
            owners.reserve(triangles.size());
            for (const auto &triangle : triangles)
            {
                corners.insert(corners.end(), std::begin(triangle.worldPositions), std::end(triangle.worldPositions));
                owners.push_back(triangle.lightmapGroup > 0 && triangle.lightmapGroup <= sectionReferences.size()
                    ? static_cast<std::int32_t>(triangle.lightmapGroup - 1) : -1);
            }
            auto planned = PlanAdaptiveProbeVolume(request.layout, corners, &output.message, owners);
            LogBakeTiming("Adaptive probe layout", planStart);
            if (!planned)
                return output;
            auto &volume = *planned;
            if (!volume.groups.empty())
                volume.sections = sectionReferences;
            LogBakeMessage("Adaptive probe volume: " + std::to_string(volume.ProbeCount()) + " probe(s) in " +
                           std::to_string(volume.bricks.size()) + " brick(s), " + std::to_string(volume.levels) +
                           " level(s), finest spacing " + std::to_string(volume.spacing) + ", " +
                           std::to_string(volume.groups.size()) + " streamed section group(s).");
            const auto probeDirections = GenerateSphereDirections(std::clamp(settings.probeDirectionCount, 64, 4096));
            const float clearance = std::clamp(settings.probeSurfaceClearance, 0.001f, std::min(0.05f, volume.spacing * 0.1f));
            const float maxRay = glm::length(volume.size);
            const bool liveSky = settings.probeLiveSky;
            const ProbeBakeContext context{lights, sun, triangles, acceleration, settings, textureCache, environment,
                                           probeDirections, clearance, maxRay, liveSky, cancelRequested};
            volume.skyIrradianceScale = liveSky ? settings.probeBounceStrength * 3.14159265f : 0.0f;
            volume.hasSkyVisibility = true;
            volume.hasSunVisibility = sun != nullptr;
            volume.sunVisibilityDirection = sun ? sun->direction : glm::vec3(0.0f);
            // A relocated probe stays within a cell of the box.
            const glm::vec3 low = volume.origin - volume.spacing, high = volume.origin + volume.size + volume.spacing;
            const auto inside = [&](glm::vec3 position) {
                return glm::all(glm::greaterThanEqual(position, low)) && glm::all(glm::lessThanEqual(position, high));
            };
            const auto bakeStart = std::chrono::steady_clock::now();
            const std::size_t probeCount = volume.ProbeCount();
            const std::size_t workerCount = ResolveBakeWorkerCount(probeCount, kMinProbeCellsPerBakeWorker);
            const auto lattice = [&](std::size_t probeIndex) { return volume.LatticePosition(volume.probeLattice[probeIndex]); };
            const auto store = [&](std::size_t probeIndex, const ProbeBakeSample &sample)
            {
                AdaptiveProbe probe;
                probe.valid = sample.valid;
                probe.offset = sample.position - lattice(probeIndex);
                probe.sh = sample.sh;
                probe.skyVisibility = sample.skyVisibility;
                probe.sunVisibility = sample.sunVisibility;
                probe.distances = sample.visibility;
                volume.SetProbe(probeIndex, probe); // each probe writes its own texels
            };
            const bool onGpu = BakeProbesOnGpu(context, backends.gpu, probeCount, lattice, inside, store, progress);
            if (!onGpu)
            {
                if (backends.awaitAcceleration)
                    backends.awaitAcceleration();
                if (progress)
                {
                    progress->probesDone = 0;
                    progress->probesTotal = probeCount;
                }
                ParallelFor(probeCount, workerCount, [&](std::size_t probeIndex, std::size_t)
                {
                    if (progress)
                        progress->probesDone.fetch_add(1, std::memory_order_relaxed);
                    if (IsBakeCancelled(cancelRequested))
                        return;
                    store(probeIndex, BakeProbe(context, lattice(probeIndex), inside, probeIndex));
                });
            }
            LogBakeTiming(onGpu ? "Adaptive probes (GPU)" : "Adaptive probes", bakeStart);
            if (IsBakeCancelled(cancelRequested))
                return output;
            StitchAdaptiveProbeVolume(volume);
            output.volume = std::move(volume);
            return output;
        }

        // The scene's Baked Lighting component: switched back on when it was off, created when the scene has none.
        BakedLightingComponent &EnsureBakedLighting(Scene &scene)
        {
            return scene.EnsureBakedLighting();
        }

        // The light whose static shadows bakes record (the lightmap's shadow mask, the probes' sun visibility): the
        // light the renderer treats as the sun, the scene's first enabled directional light (render/SceneEnvironment.cpp),
        // when it is Mixed and casts shadows. An index into `lights`, or -1.
        int FindShadowMaskLight(Scene &scene, const std::vector<BakeLight> &lights)
        {
            for (const auto &light : SnapshotStaticLights(scene, true))
                if (light.type == LightType::Directional)
                {
                    if (light.mode == render::LightBakeMode::Mixed && light.castsShadows)
                        for (std::size_t index = 0; index < lights.size(); ++index)
                            if (lights[index].entity == light.entity)
                                return static_cast<int>(index);
                    return -1;
                }
            return -1;
        }

        void PrepareLightmapStage(Scene &scene, PreparedSceneBake &preparedBake)
        {
            const auto start = std::chrono::steady_clock::now();
            auto &bakedLighting = EnsureBakedLighting(scene);
            preparedBake.lightmapSettings = bakedLighting.GetBakeSettings();
            auto targets = lightmap::CollectTargets(preparedBake.triangles, preparedBake.lightmapReport);
            // Each section's draws are laid out on pages of their own, so they load and unload with it.
            for (auto &target : targets)
            {
                if (target.group == 0)
                    preparedBake.lightmapTargets.push_back(std::move(target));
                else if (target.group <= preparedBake.sections.size())
                    preparedBake.sections[target.group - 1].targets.push_back(std::move(target));
            }
            const auto layOut = [&](std::vector<lightmap::LightmapTarget> &stageTargets,
                                    std::optional<lightmap::LightmapLayout> &layout, const std::string &name) {
                layout = lightmap::LayoutTargets(stageTargets, preparedBake.lightmapSettings);
                if (!layout)
                {
                    stageTargets.clear();
                    return;
                }
                LogBakeMessage("Lightmaps" + name + ": " + std::to_string(stageTargets.size()) + " draw(s) in " +
                               std::to_string(layout->pages) + " page(s) of " + std::to_string(layout->width) + "x" +
                               std::to_string(layout->height) + " at " + std::to_string(layout->texelsPerUnit) +
                               " texels per metre.");
            };
            layOut(preparedBake.lightmapTargets, preparedBake.lightmapLayout, "");
            for (auto &section : preparedBake.sections)
                layOut(section.targets, section.layout, " (" + section.reference + ")");
            LogBakeTiming("Lightmap layout", start);
        }

        // Loads the scene's streamed sections for a lightmap bake. False, with the reason, when one cannot be loaded:
        // a bake without it would leave its meshes unlit and its shadows out of the rest.
        bool LoadStreamedSections(Scene &scene, PreparedSceneBake &preparedBake, std::string &error)
        {
            const auto *bakedLighting = scene.GetBakedLighting();
            if (!bakedLighting)
                return true;
            auto &assets = core::Engine::GetInstance().GetAssetManager();
            for (const auto &reference : bakedLighting->GetStreamedSections())
            {
                const auto path = assets.ResolveAssetPath(reference);
                std::string loadError;
                auto section = path.empty() ? nullptr : SceneSerializer::Load(path, &loadError);
                if (!section)
                {
                    error = "Bake skipped: the streamed section " + reference + " could not be loaded" +
                            (loadError.empty() ? std::string(".") : ": " + loadError);
                    return false;
                }
                // As in the scene it streams into, stretched built-in shapes take lightmap UVs fitted to their scale
                // (MeshComponent::GetLightmapMesh asks for a Baked Lighting component).
                EnsureBakedLighting(*section);
                preparedBake.sections.push_back({reference, std::move(section), {}, std::nullopt});
            }
            return true;
        }

        std::optional<PreparedSceneBake> PrepareSceneBake(Scene &scene, const SceneBakeSettings &settings, SceneBakeResult &outImmediateResult)
        {
            const auto preparationStart = std::chrono::steady_clock::now();
            PreparedSceneBake preparedBake;
            preparedBake.settings = settings;
            preparedBake.bakeStartTime = std::chrono::steady_clock::now();
            const auto lightSnapshotStart = std::chrono::steady_clock::now();
            preparedBake.lights = SnapshotStaticLights(scene, settings.probesOnly);
            preparedBake.environment = BakeEnvironment::Capture(scene);
            if (settings.bakeProbeVolume) {
                const PhysicalSkyComponent *sky = nullptr;
                for (const auto *candidate : scene.GetPhysicalSkyComponents())
                    if (candidate && candidate->IsEnabled() && candidate->GetOwner() && candidate->GetOwner()->IsActive()) { sky = candidate; break; }
                preparedBake.physicalSkyEnvironment = sky != nullptr;
                preparedBake.settings.probeLiveSky = settings.probeLiveSky && sky != nullptr;
                // Each component can override the quadrature count. Its sky
                // samples must correspond to that exact direction sequence.
                std::vector<int> directionCounts{std::clamp(settings.probeDirectionCount,64,4096)};
                for (const auto *volume:scene.GetAmbientLightVolumes())
                    if (std::find(directionCounts.begin(),directionCounts.end(),volume->GetDirectionCount())==directionCounts.end())
                        directionCounts.push_back(volume->GetDirectionCount());
                for (const auto *volume:scene.GetAdaptiveProbeVolumes())
                    if (std::find(directionCounts.begin(),directionCounts.end(),volume->GetDirectionCount())==directionCounts.end())
                        directionCounts.push_back(volume->GetDirectionCount());
                for (const auto count:directionCounts) {
                    auto &environment=preparedBake.probeEnvironments[count];
                    const auto directions=GenerateSphereDirections(count);
                    environment.reserve(directions.size());
                    // Broad sky radiance matching the GPU environment; the
                    // directional light owns the sun and moon discs.
                    for (auto d : directions)
                        environment.push_back(preparedBake.environment.Radiance(d));
                }
            }
            LogBakeTiming("Snapshot static lights", lightSnapshotStart);

            const int staticLightCount = static_cast<int>(preparedBake.lights.size());
            const bool skyLit = preparedBake.environment.IsPhysicalSky() || scene.GetEnvironmentMapTexture();
            if (staticLightCount == 0 && !settings.probesOnly && !skyLit)
            {
                outImmediateResult.message = "Bake skipped: nothing lights the bake. Set the lights you want baked to Mixed or Baked, "
                                             "or add a Physical Sky.";
                return std::nullopt;
            }

            LogBakeMessage("Starting scene bake with " + std::to_string(staticLightCount) + " Mixed or Baked light(s).");
            LogBakeMessage("Bake settings: " + std::to_string(settings.probeDirectionCount) + " probe direction(s).");

            // Before geometry: stretched built-in shapes take lightmap UVs fitted to their scale only in scenes with
            // baked lighting (MeshComponent::GetLightmapMesh), and the bake must see the layout they will draw with.
            if (settings.bakeLightmaps && !settings.probesOnly)
                EnsureBakedLighting(scene);
            const auto geometryCollectionStart = std::chrono::steady_clock::now();
            CollectStaticTriangles(scene, preparedBake.triangles);
            // Sections light and shadow probes too: a bake of the ambient volumes alone loads them as well.
            if ((settings.bakeLightmaps && !settings.probesOnly) || settings.bakeProbeVolume)
            {
                if (!LoadStreamedSections(scene, preparedBake, outImmediateResult.message))
                    return std::nullopt;
                for (std::size_t index = 0; index < preparedBake.sections.size(); ++index)
                {
                    const auto &section = *preparedBake.sections[index].scene;
                    const auto first = preparedBake.triangles.size();
                    CollectStaticTriangles(section, preparedBake.triangles);
                    for (auto triangle = first; triangle < preparedBake.triangles.size(); ++triangle)
                        preparedBake.triangles[triangle].lightmapGroup = static_cast<std::uint32_t>(index + 1);
                    // The section's Mixed and Baked lights light the bake too (its lamps light the street around it).
                    auto sectionLights = SnapshotStaticLights(section, settings.probesOnly);
                    preparedBake.lights.insert(preparedBake.lights.end(), sectionLights.begin(), sectionLights.end());
                }
                if (!preparedBake.sections.empty())
                    LogBakeMessage("Baking with " + std::to_string(preparedBake.sections.size()) + " streamed section(s).");
            }
            LogBakeTiming("Collect geometry", geometryCollectionStart);
            LogBakeMessage("Collected " + std::to_string(preparedBake.triangles.size()) + " triangle(s).");
            if (preparedBake.triangles.empty())
            {
                outImmediateResult.message = "No static meshes were found to bake.";
                return std::nullopt;
            }

            const auto textureCaptureStart = std::chrono::steady_clock::now();
            preparedBake.albedoTextureCache = BuildAlbedoTextureCache(preparedBake.triangles);
            LogBakeTiming("Capture bake textures", textureCaptureStart);
            LogBakeMessage("Captured " + std::to_string(preparedBake.albedoTextureCache.size()) + " albedo texture(s) for bake sampling.");

            for (auto *volume : scene.GetAmbientLightVolumes()) {
                if (!volume->IsEnabled() || !volume->GetOwner()->IsActive()) continue;
                if (settings.ambientVolumeEntity && volume->GetOwner()->GetID()!=settings.ambientVolumeEntity) continue;
                auto local=settings;
                const auto layout=volume->GetGridLayout();
                if (std::abs(glm::determinant(layout.gridBasis))<.000001f) continue;
                local.probeVolumeOrigin=layout.origin; local.probeVolumeSize=layout.size; local.probeGridBasis=layout.gridBasis;
                local.probeSpacing=volume->GetProbeSpacing(); local.probeSurfaceClearance=volume->GetSurfaceClearance();
                local.maxProbeCount=volume->GetProbeBudget(); local.probeDirectionCount=volume->GetDirectionCount();
                local.probeLiveSky=volume->GetSkyLighting()==AmbientSkyLighting::Live && preparedBake.physicalSkyEnvironment;
                preparedBake.probeRequests.push_back({volume->GetOwner()->GetID(),local});
            }
            // Volumes in streamed sections, unless one volume of the scene's own is being baked. Each direction count
            // needs its sky samples, as the scene's volumes' got above.
            for (const auto &section : preparedBake.sections)
                for (const auto *volume : section.scene->GetAmbientLightVolumes())
                    if (settings.bakeProbeVolume && !preparedBake.probeEnvironments.contains(volume->GetDirectionCount())) {
                        auto &environment=preparedBake.probeEnvironments[volume->GetDirectionCount()];
                        for (auto d : GenerateSphereDirections(volume->GetDirectionCount()))
                            environment.push_back(preparedBake.environment.Radiance(d));
                    }
            bool sectionVolumes=false;
            for (std::size_t index=0; index<preparedBake.sections.size(); ++index)
                for (auto *volume : preparedBake.sections[index].scene->GetAmbientLightVolumes()) {
                    sectionVolumes=true;
                    if (settings.ambientVolumeEntity || !volume->IsEnabled() || !volume->GetOwner()->IsActive()) continue;
                    auto local=settings;
                    const auto layout=volume->GetGridLayout();
                    if (std::abs(glm::determinant(layout.gridBasis))<.000001f) continue;
                    local.probeVolumeOrigin=layout.origin; local.probeVolumeSize=layout.size; local.probeGridBasis=layout.gridBasis;
                    local.probeSpacing=volume->GetProbeSpacing(); local.probeSurfaceClearance=volume->GetSurfaceClearance();
                    local.maxProbeCount=volume->GetProbeBudget(); local.probeDirectionCount=volume->GetDirectionCount();
                    local.probeLiveSky=volume->GetSkyLighting()==AmbientSkyLighting::Live && preparedBake.physicalSkyEnvironment;
                    preparedBake.probeRequests.push_back({volume->GetOwner()->GetID(),local,index+1});
                }
            // Adaptive probe volumes of the scene's own (one is drawn: Scene::GetActiveAdaptiveProbeVolume).
            const auto adaptiveVolumes = scene.GetAdaptiveProbeVolumes();
            if (settings.bakeProbeVolume)
                for (auto *volume : adaptiveVolumes) {
                    if (!volume->IsEnabled() || !volume->GetOwner()->IsActive()) continue;
                    if (settings.ambientVolumeEntity && volume->GetOwner()->GetID()!=settings.ambientVolumeEntity) continue;
                    AdaptiveBakeRequest request;
                    request.entity = volume->GetOwner()->GetID();
                    request.settings = settings;
                    request.settings.probeSurfaceClearance = volume->GetSurfaceClearance();
                    request.settings.probeDirectionCount = volume->GetDirectionCount();
                    request.settings.probeLiveSky = volume->GetSkyLighting()==AmbientSkyLighting::Live && preparedBake.physicalSkyEnvironment;
                    volume->GetWorldBounds(request.layout.origin, request.layout.size);
                    request.layout.spacing = volume->GetProbeSpacing();
                    request.layout.levels = volume->GetDetailLevels();
                    request.layout.probeBudget = static_cast<std::size_t>(volume->GetProbeBudget());
                    preparedBake.adaptiveRequests.push_back(std::move(request));
                }
            // Automatic probes where no Adaptive Probe Volume is placed: fitted to the static geometry, outliers left out.
            const bool placedAdaptive = std::any_of(adaptiveVolumes.begin(), adaptiveVolumes.end(), [](const auto *volume) {
                return volume->IsEnabled() && volume->GetOwner() && volume->GetOwner()->IsActive();
            });
            const auto *bakedLightingSettings = scene.GetBakedLighting();
            const bool automaticOn = !bakedLightingSettings || bakedLightingSettings->GetAutomaticProbes();
            if (settings.bakeProbeVolume && settings.automaticProbes == SceneBakeSettings::AutomaticProbes::Adaptive &&
                !settings.ambientVolumeEntity && !placedAdaptive && automaticOn)
            {
                std::vector<glm::vec3> corners;
                corners.reserve(preparedBake.triangles.size() * 3);
                for (const auto &triangle : preparedBake.triangles)
                    corners.insert(corners.end(), std::begin(triangle.worldPositions), std::end(triangle.worldPositions));
                if (const auto bounds = FitAutomaticProbeBounds(corners))
                {
                    AdaptiveBakeRequest request;
                    request.settings = settings;
                    request.settings.probeLiveSky = settings.probeLiveSky && preparedBake.physicalSkyEnvironment;
                    request.layout.origin = bounds->origin;
                    request.layout.size = bounds->size;
                    request.layout.spacing = bakedLightingSettings ? bakedLightingSettings->GetAutomaticProbeSpacing() : 1.0f;
                    request.layout.levels = 3;
                    request.layout.probeBudget = static_cast<std::size_t>(AdaptiveProbeVolumeComponent::kDefaultBudget);
                    preparedBake.adaptiveRequests.push_back(std::move(request));
                    preparedBake.automaticProbes = true;
                    LogBakeMessage("Automatic probes fitted to " + std::to_string(bounds->size.x) + " x " +
                                   std::to_string(bounds->size.y) + " x " + std::to_string(bounds->size.z) + " of static geometry.");
                }
            }
            const bool anyRequest = !preparedBake.probeRequests.empty() || !preparedBake.adaptiveRequests.empty();
            const bool hasComponents=!scene.GetAmbientLightVolumes().empty() || sectionVolumes || !adaptiveVolumes.empty();
            if ((settings.ambientVolumeEntity || (settings.probesOnly && settings.bakeProbeVolume && hasComponents)) && !anyRequest) {
                outImmediateResult.message="Ambient volume is missing, disabled or inactive.";
                return std::nullopt;
            }
            // The legacy grid fills in for a scene without volumes only when asked for (SceneBakeSettings::AutomaticProbes).
            const bool legacyGrid = settings.automaticProbes == SceneBakeSettings::AutomaticProbes::Grid;
            preparedBake.shouldStoreProbeVolume = settings.bakeProbeVolume && ((legacyGrid && !hasComponents) || anyRequest);
            preparedBake.probeVolumesInactive = settings.bakeProbeVolume && hasComponents && !anyRequest;
            preparedBake.automaticProbesOff = settings.bakeProbeVolume && !legacyGrid && !hasComponents && !anyRequest && !automaticOn;
            if (preparedBake.shouldStoreProbeVolume)
            {
                LogBakeMessage("Baking probe volume for dynamic objects.");
            }
            else
            {
                LogBakeMessage("Probe volume disabled in bake settings.");
            }

            preparedBake.shadowMaskLight = FindShadowMaskLight(scene, preparedBake.lights);
            if (settings.bakeLightmaps && !settings.probesOnly)
            {
                PrepareLightmapStage(scene, preparedBake);
                preparedBake.lightmapStageRan = true;
            }
            const bool anySectionLayout = std::any_of(preparedBake.sections.begin(), preparedBake.sections.end(),
                                                      [](const auto &section) { return section.layout.has_value(); });
            if (!preparedBake.shouldStoreProbeVolume && !preparedBake.lightmapLayout && !anySectionLayout)
            {
                outImmediateResult.message = preparedBake.probeVolumesInactive
                    ? "Nothing to bake: the Ambient Light Volume is disabled or its object is inactive, and no static mesh can be lightmapped."
                    : preparedBake.automaticProbesOff
                    ? "Nothing to bake: Automatic Probes is off, the scene has no probe volume, and no static mesh can be lightmapped."
                    : "Nothing to bake: probe volume baking is off and no static mesh can be lightmapped.";
                if (!preparedBake.lightmapReport.withoutUvs.empty())
                    outImmediateResult.message += " " + std::to_string(preparedBake.lightmapReport.withoutUvs.size()) +
                        " static mesh(es) have no lightmap UVs: enable Generate lightmap UVs in their model import settings.";
                return std::nullopt;
            }

            LogBakeTiming("Scene bake preparation total", preparationStart);
            return preparedBake;
        }

        BackgroundBakeOutput ExecutePreparedBake(const PreparedSceneBake &preparedBake,
                                                 const std::shared_ptr<std::atomic<bool>> &cancelRequested)
        {
            const auto backgroundStart = std::chrono::steady_clock::now();
            BackgroundBakeOutput output;
            output.shouldStoreProbeVolume = preparedBake.shouldStoreProbeVolume;

            auto &progress = *preparedBake.progress;
            // The BVH builds on a thread of its own: probes and the CPU integrator wait for it, while the GPU scene
            // is packed meanwhile and GPU integration never needs it. (Built here, not in PrepareSceneBake, so an
            // editor's thread does not wait for it: 1.4 s on Bistro.)
            BakeAccelerationStructure acceleration;
            auto accelerationBuild = std::async(std::launch::async, [&]
            {
                const auto bvhBuildStart = std::chrono::steady_clock::now();
                acceleration = BuildAccelerationStructure(preparedBake.triangles);
                LogBakeTiming("Build BVH", bvhBuildStart);
                LogBakeMessage("Built bake BVH with " + std::to_string(acceleration.nodes.size()) + " node(s).");
            });
            const auto awaitAcceleration = [&] { accelerationBuild.wait(); };

            const bool bakesLightmaps = preparedBake.lightmapLayout ||
                std::ranges::any_of(preparedBake.sections, [](const auto &section) { return section.layout.has_value(); });
            // Every atlas of the bake traces one GPU scene, packed while the BVH builds.
            std::shared_ptr<render::GpuLightmapBaker::Session> gpuSession;
            if ((bakesLightmaps || preparedBake.shouldStoreProbeVolume) && preparedBake.settings.gpuBaker &&
                !preparedBake.triangles.empty() && !IsBakeCancelled(cancelRequested))
            {
                const auto gpuStart = std::chrono::steady_clock::now();
                bake::GpuBakeSceneStats stats;
                gpuSession = preparedBake.settings.gpuBaker->Open(bake::BuildGpuBakeScene(
                    preparedBake.triangles, preparedBake.albedoTextureCache, preparedBake.lights, preparedBake.environment, &stats));
                LogBakeTiming("GPU bake scene", gpuStart);
                LogBakeMessage(std::string(bakesLightmaps ? "Integrating lightmaps" : "Baking probes") + " on the GPU (" +
                               std::to_string(stats.graphTriangles) +
                               " shader-graph triangle(s), evaluated per hit as on the CPU).");
            }
            const ProbeBakeBackends probeBackends{gpuSession.get(), awaitAcceleration};
            if (preparedBake.shouldStoreProbeVolume)
            {
                progress.stage = BakeStageProgress::Probes;
                progress.volumesTotal = std::max<std::size_t>(preparedBake.probeRequests.size() + preparedBake.adaptiveRequests.size(), 1);
                const auto probeBakeStart = std::chrono::steady_clock::now();
                const auto bakeVolume = [&](const SceneBakeSettings &settings) {
                    const auto environment=preparedBake.probeEnvironments.find(std::clamp(settings.probeDirectionCount,64,4096));
                    static const std::vector<glm::vec3> emptyEnvironment;
                    const BakeLight *sun = preparedBake.shadowMaskLight >= 0
                        ? &preparedBake.lights[static_cast<std::size_t>(preparedBake.shadowMaskLight)] : nullptr;
                    return BuildProbeVolume(preparedBake.lights, sun, preparedBake.triangles, acceleration,
                        settings, preparedBake.albedoTextureCache,
                        environment!=preparedBake.probeEnvironments.end() ? environment->second : emptyEnvironment,
                        probeBackends, cancelRequested, &progress);
                };
                if (preparedBake.probeRequests.empty() && preparedBake.adaptiveRequests.empty())
                    output.probeVolume=bakeVolume(preparedBake.settings);
                else for (const auto &request:preparedBake.probeRequests) {
                    if (IsBakeCancelled(cancelRequested)) break;
                    auto volume=bakeVolume(request.settings);
                    if (output.componentVolumes.empty()) output.probeVolume=volume;
                    output.componentVolumes.push_back({request.section,request.entity,std::move(volume)});
                    ++progress.volumesDone;
                }
                std::vector<std::string> sectionReferences;
                for (const auto &section : preparedBake.sections) sectionReferences.push_back(section.reference);
                for (const auto &request : preparedBake.adaptiveRequests) {
                    if (IsBakeCancelled(cancelRequested)) break;
                    const auto environment=preparedBake.probeEnvironments.find(std::clamp(request.settings.probeDirectionCount,64,4096));
                    static const std::vector<glm::vec3> emptyEnvironment;
                    const BakeLight *sun = preparedBake.shadowMaskLight >= 0
                        ? &preparedBake.lights[static_cast<std::size_t>(preparedBake.shadowMaskLight)] : nullptr;
                    output.adaptiveVolumes.push_back(BuildAdaptiveProbeVolume(request, preparedBake.lights, sun,
                        preparedBake.triangles, acceleration, preparedBake.albedoTextureCache,
                        environment!=preparedBake.probeEnvironments.end() ? environment->second : emptyEnvironment,
                        sectionReferences, probeBackends, cancelRequested, &progress));
                    ++progress.volumesDone;
                }
                LogBakeTiming("Probe volume", probeBakeStart);
                if (IsBakeCancelled(cancelRequested))
                {
                    output.cancelled = true;
                }
                else if (!output.probeVolume.IsValid() && output.adaptiveVolumes.empty())
                {
                    LogBakeMessage("Probe volume bake produced no valid samples.");
                }
            }

            if (bakesLightmaps)
                progress.stage = BakeStageProgress::Lightmaps;
            if (preparedBake.lightmapLayout && !IsBakeCancelled(cancelRequested))
            {
                const auto lightmapStart = std::chrono::steady_clock::now();
                lightmap::LightmapBakeInput input;
                input.triangles = &preparedBake.triangles;
                input.acceleration = &acceleration;
                input.awaitAcceleration = awaitAcceleration;
                input.textures = &preparedBake.albedoTextureCache;
                input.environment = &preparedBake.environment;
                input.lights = &preparedBake.lights;
                input.shadowMaskLight = preparedBake.shadowMaskLight;
                input.settings = preparedBake.lightmapSettings;
                input.gpu = gpuSession.get();
                output.lightmapAtlas = lightmap::BakeAtlas(preparedBake.lightmapTargets, *preparedBake.lightmapLayout, input,
                                                           cancelRequested, preparedBake.lightmapProgress.get());
                LogBakeTiming("Lightmaps", lightmapStart);
            }
            output.sectionAtlases.resize(preparedBake.sections.size());
            for (std::size_t index = 0; index < preparedBake.sections.size() && !IsBakeCancelled(cancelRequested); ++index)
            {
                const auto &section = preparedBake.sections[index];
                if (!section.layout)
                    continue;
                const auto lightmapStart = std::chrono::steady_clock::now();
                lightmap::LightmapBakeInput input;
                input.triangles = &preparedBake.triangles;
                input.acceleration = &acceleration;
                input.awaitAcceleration = awaitAcceleration;
                input.textures = &preparedBake.albedoTextureCache;
                input.environment = &preparedBake.environment;
                input.lights = &preparedBake.lights;
                input.shadowMaskLight = preparedBake.shadowMaskLight;
                input.settings = preparedBake.lightmapSettings;
                input.gpu = gpuSession.get();
                output.sectionAtlases[index] = lightmap::BakeAtlas(section.targets, *section.layout, input, cancelRequested,
                                                                   preparedBake.lightmapProgress.get());
                LogBakeTiming("Lightmaps (" + section.reference + ")", lightmapStart);
            }
            if (IsBakeCancelled(cancelRequested))
                output.cancelled = true;

            const auto bakeEndTime = std::chrono::steady_clock::now();
            output.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(bakeEndTime - preparedBake.bakeStartTime).count();
            LogBakeTiming("Background bake total", backgroundStart);
            return output;
        }

        SceneBakeResult BuildBakeResult(const PreparedSceneBake &preparedBake, const BakedProbeVolume &probeVolume,
                                        long long elapsedMs, int componentProbeCount, int lightmappedDraws)
        {
            SceneBakeResult result;
            result.bakedProbeCount = !probeVolume.IsValid() ? 0 : probeVolume.HasDirectionalData()
                ? static_cast<int>(std::count_if(probeVolume.positions.begin(), probeVolume.positions.end(),
                    [](const glm::vec4 &p) { return p.w > 0.5f; }))
                : static_cast<int>(probeVolume.irradiance.size());
            if (componentProbeCount>=0) result.bakedProbeCount=componentProbeCount;
            result.lightmappedDrawCount = lightmappedDraws;
            result.succeeded = result.bakedProbeCount > 0 || lightmappedDraws > 0;

            std::ostringstream message;
            message << std::setprecision(3); // densities read 17 and 0.78, not 17.0061 and 0.780004
            // Every atlas the bake wrote: the scene's own, then each streamed section's.
            struct AtlasStage
            {
                std::string name; // empty for the scene's own
                const std::vector<lightmap::LightmapTarget> *targets;
                const lightmap::LightmapLayout *layout;
            };
            std::vector<AtlasStage> stages;
            if (lightmappedDraws > 0)
            {
                if (preparedBake.lightmapLayout)
                    stages.push_back({"", &preparedBake.lightmapTargets, &*preparedBake.lightmapLayout});
                for (const auto &section : preparedBake.sections)
                    if (section.layout)
                        stages.push_back({section.reference, &section.targets, &*section.layout});
            }
            const auto describe = [&](const lightmap::LightmapLayout &layout) {
                message << layout.pages << " page(s) of " << layout.width << "x" << layout.height << " ("
                        << layout.texelsPerUnit << " texels/m)";
            };
            if (stages.size() == 1 && stages.front().name.empty())
            {
                message << "Lightmapped " << lightmappedDraws << " draw(s) in ";
                describe(*stages.front().layout);
                message << ". ";
            }
            else if (!stages.empty())
            {
                message << "Lightmapped " << lightmappedDraws << " draw(s):";
                for (std::size_t index = 0; index < stages.size(); ++index)
                {
                    message << (index ? "; " : " ")
                            << (stages[index].name.empty() ? std::string("the scene") : "section " + stages[index].name)
                            << " " << stages[index].targets->size() << " in ";
                    describe(*stages[index].layout);
                }
                message << ". ";
            }
            // Each finding goes in the message and, for the editor's list, in `issues`.
            const auto issue = [&](SceneBakeIssue::Kind kind, const std::string &text, std::vector<std::uint32_t> entities = {}) {
                result.issues.push_back({kind, text, std::move(entities)});
            };
            if (result.bakedProbeCount > 0)
                message << "Generated " << result.bakedProbeCount << " probe samples.";
            else if (preparedBake.automaticProbesOff)
            {
                message << "No probes: Automatic Probes is off and the scene has no probe volume.";
                issue(SceneBakeIssue::Kind::Probes, "No probes were baked: Automatic Probes is off and the scene has no probe "
                      "volume, so moving objects get no baked light.");
            }
            else if (preparedBake.probeVolumesInactive)
            {
                message << "No probes: the Ambient Light Volume is disabled or its object is inactive.";
                issue(SceneBakeIssue::Kind::Probes, "No probes were baked: every probe volume is disabled or its object is inactive.");
            }
            else if (preparedBake.shouldStoreProbeVolume && preparedBake.adaptiveRequests.empty())
            {
                message << "No probe samples were baked: every probe was inside geometry.";
                issue(SceneBakeIssue::Kind::Probes, "No probes were baked: every probe was inside geometry.");
            }
            const auto &report = preparedBake.lightmapReport;
            result.warnings = !report.withoutUvs.empty() || !report.unusableUvs.empty();
            if (!report.withoutUvs.empty())
            {
                message << " " << report.withoutUvs.size() << " static mesh(es) have no lightmap UVs (first: " << report.withoutUvs.front()
                        << "); enable Generate lightmap UVs in their import settings.";
                issue(SceneBakeIssue::Kind::MissingLightmapUvs,
                      std::to_string(report.withoutUvs.size()) + " static mesh(es) have no lightmap UVs and are lit like moving objects. "
                      "Turn on Generate Lightmap UVs in the model's import settings.", report.withoutUvEntities);
            }
            if (!report.unusableUvs.empty())
            {
                message << " " << report.unusableUvs.size() << " have overlapping or out-of-range lightmap UVs and are lit by probes (first: "
                        << report.unusableUvs.front() << ").";
                issue(SceneBakeIssue::Kind::UnusableLightmapUvs,
                      std::to_string(report.unusableUvs.size()) + " static mesh(es) have lightmap UVs that overlap, leave 0..1 "
                      "or have no area, so probes light them instead of lightmaps. That suits foliage and small props; "
                      "for lightmaps, turn on Generate Lightmap UVs in the model's import settings.",
                      report.unusableUvEntities);
            }
            if (!report.cutoutEntities.empty())
                issue(SceneBakeIssue::Kind::CutoutLightmapped,
                      std::to_string(report.cutoutEntities.size()) + " lightmapped static mesh(es) have cut-out (alpha-tested) "
                      "materials, such as leaves or grates. A lightmap texel spans their leaves and gaps, so foliage bakes "
                      "blotchy; probes light it better.", report.cutoutEntities);
            for (const auto &stage : stages)
            {
                const std::string where = stage.name.empty() ? std::string() : " in section " + stage.name;
                const auto &placements = stage.layout->placements;
                const auto capped = std::count_if(placements.begin(), placements.end(), [](const auto &p) { return p.capped; });
                if (const auto first = std::find_if(placements.begin(), placements.end(), [](const auto &p) { return p.capped; });
                    first != placements.end())
                {
                    result.warnings = true;
                    // On one page a draw may take only a quarter of its width (kMaxTargetAtlasFraction); with more
                    // pages it may fill one of its own.
                    const bool onePage = preparedBake.lightmapSettings.maxPages <= 1;
                    const std::string remedy = onePage
                        ? "Raise Max Atlas Pages so each can fill a page of its own, lower their Lightmap Scale, or set it to 0 for ground planes."
                        : "Lower their Lightmap Scale, or set it to 0 for ground planes.";
                    message << " " << capped << " draw(s)" << where << " too large for the atlas were baked at lower density (first: "
                            << (*stage.targets)[std::size_t(first - placements.begin())].name << ", "
                            << first->texelsPerUnit << " texels/m). " << remedy;
                    std::vector<std::uint32_t> entities;
                    std::vector<float> fittingScales;
                    if (stage.name.empty())
                        for (std::size_t index = 0; index < placements.size(); ++index)
                            if (placements[index].capped)
                            {
                                entities.push_back((*stage.targets)[index].key.entity);
                                // The density it got, as a share of the layout's; a little under, so the next layout
                                // fits it without capping.
                                const float layoutDensity = std::max(stage.layout->texelsPerUnit, 1.0e-6f);
                                fittingScales.push_back(std::max(placements[index].texelsPerUnit / layoutDensity * 0.95f, 1.0e-4f));
                            }
                    issue(SceneBakeIssue::Kind::OversizedDraws,
                          std::to_string(capped) + " mesh(es)" + where + " are too large for one lightmap page and were baked "
                          "blurrier. " + remedy, std::move(entities));
                    result.issues.back().fittingLightmapScales = std::move(fittingScales);
                }
                // The whole atlas lost density: say which setting buys it back, and its cost.
                const auto &layout = *stage.layout;
                const auto &settings = preparedBake.lightmapSettings;
                if (layout.texelsPerUnit < settings.texelsPerUnit * 0.999f)
                {
                    result.warnings = true;
                    message << " Texels Per Unit was lowered from " << settings.texelsPerUnit << " to " << layout.texelsPerUnit
                            << where << " to fit " << settings.maxPages << " page(s) of " << settings.maxAtlasSize << ": ";
                    LightmapBakeSettings raised = settings;
                    raised.maxPages = settings.maxPages + 1;
                    SanitizeLightmapBakeSettings(raised);
                    if (raised.maxPages > settings.maxPages)
                        message << "raise Max Atlas Pages (about " << LightmapPageMegabytes(settings) << " MB on the GPU per page), or ";
                    message << "lower distant meshes' Lightmap Scale.";
                    std::ostringstream text;
                    text << std::setprecision(3) << "The lightmap resolution" << where << " was lowered from " << settings.texelsPerUnit
                         << " to " << layout.texelsPerUnit << " texels per metre to fit " << settings.maxPages
                         << " page(s). Allow more pages (about " << LightmapPageMegabytes(settings)
                         << " MB each), or lower distant meshes' Lightmap Scale.";
                    issue(SceneBakeIssue::Kind::LightmapDensityLowered, text.str());
                }
            }

            message << " Bake time: " << elapsedMs << " ms.";
            result.message = message.str();
            return result;
        }

        SceneBakeResult BuildCancelledBakeResult(long long elapsedMs)
        {
            SceneBakeResult result;
            result.message = "Bake cancelled. Bake time: " + std::to_string(elapsedMs) + " ms.";
            return result;
        }

        SceneBakeResult FinalizePreparedBake(Scene &scene,
                                             const PreparedSceneBake &preparedBake,
                                             const BackgroundBakeOutput &output)
        {
            const auto finalizationStart = std::chrono::steady_clock::now();
            if (output.cancelled)
            {
                LogBakeMessage("Bake cancelled.");
                return BuildCancelledBakeResult(output.elapsedMs);
            }

            if (!output.componentVolumes.empty()) {
                for (const auto &[section,id,volume]:output.componentVolumes) {
                    if (section!=0) continue; // stored with the scene's Baked Lighting below
                    if (auto *entity=scene.FindEntityByID(id))
                        if (auto *component=entity->GetComponent<AmbientLightVolumeComponent>()) component->SetBakedVolume(volume);
                }
            } else if (preparedBake.shouldStoreProbeVolume && output.probeVolume.IsValid()) {
                scene.SetBakedProbeVolume(output.probeVolume);
                scene.GetAmbientLightVolumes().front()->Configure(preparedBake.settings.probeSpacing,
                    preparedBake.settings.probeSurfaceClearance,preparedBake.settings.maxProbeCount,preparedBake.settings.probeDirectionCount);
            }

            // The editor saves new adaptive volumes into the project and names their files (SaveBakedLightmaps).
            int adaptiveProbeCount=0;
            std::string adaptiveMessages;
            for (const auto &adaptive : output.adaptiveVolumes) {
                if (!adaptive.message.empty()) adaptiveMessages += " " + adaptive.message;
                if (adaptive.entity == 0) {
                    // The automatic probes, kept (and saved by the editor) with the scene's Baked Lighting.
                    auto &bakedLighting = EnsureBakedLighting(scene);
                    if (adaptive.volume.IsValid()) {
                        adaptiveProbeCount+=static_cast<int>(adaptive.volume.ProbeCount());
                        bakedLighting.SetAutomaticProbeVolume(adaptive.volume);
                    } else
                        bakedLighting.ClearAutomaticProbeVolume();
                    continue;
                }
                auto *entity=scene.FindEntityByID(adaptive.entity);
                auto *component=entity ? entity->GetComponent<AdaptiveProbeVolumeComponent>() : nullptr;
                if (!component || !adaptive.volume.IsValid()) continue;
                adaptiveProbeCount+=static_cast<int>(adaptive.volume.ProbeCount());
                component->SetBakedVolume(adaptive.volume);
            }

            // A full probe bake that fitted no automatic probes (a volume is placed, or Automatic Probes is off) drops
            // older ones, which would describe the scene as it was.
            if (preparedBake.settings.bakeProbeVolume && !preparedBake.settings.ambientVolumeEntity &&
                !preparedBake.automaticProbes && !output.cancelled)
                if (auto *bakedLighting = scene.GetBakedLighting())
                    bakedLighting->ClearAutomaticProbeVolume();

            int componentProbeCount=-1;
            if (!output.componentVolumes.empty()) {
                componentProbeCount=0;
                for (const auto &[section,id,volume]:output.componentVolumes) {
                    if (!volume.IsValid()) continue;
                    componentProbeCount+=volume.HasDirectionalData() ? static_cast<int>(std::count_if(volume.positions.begin(),volume.positions.end(),[](const auto &p){return p.w>.5f;})) : static_cast<int>(volume.irradiance.size());
                }
            }
            int lightmappedDraws = 0;
            const bool ownAtlas = preparedBake.lightmapLayout && output.lightmapAtlas.IsValid();
            LightmapBakeOutput bake;
            if (ownAtlas)
            {
                bake.atlas = std::make_shared<const render::LightmapAtlas>(output.lightmapAtlas);
                for (std::size_t index = 0; index < preparedBake.lightmapTargets.size(); ++index)
                    bake.rects[preparedBake.lightmapTargets[index].key] = preparedBake.lightmapLayout->placements[index].rect;
                lightmappedDraws = static_cast<int>(preparedBake.lightmapTargets.size());
            }
            for (std::size_t index = 0; index < preparedBake.sections.size(); ++index)
            {
                const auto &stage = preparedBake.sections[index];
                const auto &atlas = output.sectionAtlases[index];
                if (!stage.layout || !atlas.IsValid())
                    continue;
                LightmapSectionBake section;
                section.scene = stage.reference;
                section.atlas = std::make_shared<const render::LightmapAtlas>(atlas);
                for (std::size_t target = 0; target < stage.targets.size(); ++target)
                    section.rects[stage.targets[target].key] = stage.layout->placements[target].rect;
                lightmappedDraws += static_cast<int>(stage.targets.size());
                bake.sections.push_back(std::move(section));
            }
            if (!bake.sections.empty())
            {
                // One page size for the scene's pages and every section's, whichever are loaded together.
                if (bake.atlas)
                    bake.pageSize = {bake.atlas->width, bake.atlas->height};
                for (const auto &section : bake.sections)
                    if (section.atlas)
                        bake.pageSize = glm::max(bake.pageSize, glm::uvec2(section.atlas->width, section.atlas->height));
            }
            if (lightmappedDraws > 0)
            {
                if (preparedBake.shadowMaskLight >= 0)
                {
                    bake.hasShadowMask = true;
                    bake.shadowMaskDirection = preparedBake.lights[static_cast<std::size_t>(preparedBake.shadowMaskLight)].direction;
                }
                // The atlases are saved by whoever owns the project (the editor), which then sets their references.
                EnsureBakedLighting(scene).SetBake(std::move(bake));
            }
            else if (preparedBake.lightmapStageRan)
            {
                // Nothing is lightmappable any more: an older bake would describe geometry that has changed.
                if (auto *bakedLighting = scene.GetBakedLighting(); bakedLighting && bakedLighting->HasBake())
                    bakedLighting->ClearBake();
            }
            // Streamed sections' volumes are kept with this scene's bake, as their lightmaps are: section files are never
            // rewritten. A bake of every volume replaces each loaded section's, a bake of one volume touches none.
            if (preparedBake.shouldStoreProbeVolume && !preparedBake.settings.ambientVolumeEntity && !preparedBake.sections.empty() &&
                !output.cancelled)
            {
                auto &bakedLighting = EnsureBakedLighting(scene);
                for (std::size_t index = 0; index < preparedBake.sections.size(); ++index)
                {
                    std::map<EntityID, std::shared_ptr<const BakedProbeVolume>> volumes;
                    for (const auto &[section, id, volume] : output.componentVolumes)
                        if (section == index + 1 && volume.IsValid())
                            volumes[id] = std::make_shared<const BakedProbeVolume>(volume);
                    bakedLighting.SetSectionVolumes(preparedBake.sections[index].reference, std::move(volumes));
                }
            }
            SceneBakeResult result = BuildBakeResult(preparedBake, output.probeVolume, output.elapsedMs, componentProbeCount,
                                                     lightmappedDraws);
            if (!output.adaptiveVolumes.empty())
            {
                const auto rest = result.message.find_first_not_of(' ');
                result.message = std::string(preparedBake.automaticProbes && output.adaptiveVolumes.size() == 1
                                                 ? "Automatic probes: " : "Adaptive probes: ") +
                                 std::to_string(adaptiveProbeCount) + "." + adaptiveMessages +
                                 (rest == std::string::npos ? std::string() : " " + result.message.substr(rest));
                result.warnings = result.warnings || !adaptiveMessages.empty();
                if (adaptiveProbeCount > 0)
                    result.succeeded = true;
            }
            LogBakeTiming("Finalize", finalizationStart);
            LogBakeMessage(result.message);
            return result;
        }
    }

    glm::ivec3 SceneBaker::CalculateProbeGridResolution(glm::vec3 size, float spacing, int budget)
    {
        size = glm::max(size, glm::vec3(.001f));
        spacing = std::max(spacing, .05f);
        budget = std::clamp(budget, 8, 16384);
        auto resolution = glm::ivec3(glm::clamp(glm::ceil(size / spacing), glm::vec3(2), glm::vec3(128)));
        while (resolution.x * resolution.y * resolution.z > budget) {
            // Reduce the axis whose resulting world-space cell is smallest.
            // Reducing the largest cell count instead forces elongated volumes
            // toward cubic resolutions, making their short axis far too dense.
            int axis = -1;
            float smallestCell = std::numeric_limits<float>::max();
            for (int candidate = 0; candidate < 3; ++candidate) {
                if (resolution[candidate] <= 2) continue;
                const float cell = size[candidate] / float(resolution[candidate] - 1);
                if (cell < smallestCell) { smallestCell = cell; axis = candidate; }
            }
            if (axis < 0) break;
            --resolution[axis];
        }
        return resolution;
    }

    std::vector<ReflectionProbePlacement> SceneBaker::GenerateReflectionProbeLayout(const AdaptiveProbeVolume &volume, int count)
    {
        // As a grid of the valid probes alone: positions and ray distances are all the layout reads.
        std::vector<std::size_t> valid;
        for (std::size_t index = 0; index < volume.ProbeCount(); ++index)
            if (volume.probeTexels[(index * kAdaptiveProbeTexels + 8) * 4 + 3] != 0)
                valid.push_back(index);
        if (valid.empty())
            return {};
        const std::size_t stride = (valid.size() + kMaxReflectionCandidates - 1) / kMaxReflectionCandidates;
        BakedProbeVolume grid;
        grid.origin = volume.origin;
        grid.size = volume.size;
        for (std::size_t slot = 0; slot < valid.size(); slot += stride)
        {
            const auto probe = volume.GetProbe(valid[slot]);
            grid.positions.push_back(glm::vec4(volume.ProbePosition(valid[slot]), 1.0f));
            grid.visibility.push_back(probe.distances);
        }
        const auto count3 = static_cast<int>(grid.positions.size());
        grid.resolution = {count3, 1, 1};
        grid.irradiance.assign(grid.positions.size(), glm::vec3(0.0f));
        grid.sphericalHarmonics.assign(grid.positions.size(), {});
        return GenerateReflectionProbeLayout(grid, count);
    }

    std::vector<ReflectionProbePlacement> SceneBaker::GenerateReflectionProbeLayout(const BakedProbeVolume &volume, int count)
    {
        std::vector<ReflectionProbePlacement> result;
        if (!volume.HasDirectionalData()) return result;
        count = std::clamp(count, 0, kMaxIblCaptureVolumes);
        std::vector<ReflectionProbePlacement> candidates;
        const auto inverseBasis = glm::inverse(volume.gridBasis);
        for (std::size_t i = 0; i < volume.positions.size(); ++i) {
            if (volume.positions[i].w < 0.5f) continue;
            const glm::vec3 position(volume.positions[i]);
            const auto uvw = volume.WorldToGrid(position);
            glm::vec3 radius(std::numeric_limits<float>::max());
            // Bound each world axis independently against the oriented grid faces.
            for (int axis = 0; axis < 3; ++axis) {
                const float margin = std::max(0.0f, std::min(uvw[axis], 1-uvw[axis])) * volume.size[axis];
                for (int worldAxis = 0; worldAxis < 3; ++worldAxis)
                    if (std::abs(inverseBasis[worldAxis][axis]) > .00001f)
                        radius[worldAxis] = std::min(radius[worldAxis], margin / std::abs(inverseBasis[worldAxis][axis]));
            }
            // A sheared/rotated grid needs a joint face constraint as well.
            for (int axis = 0; axis < 3; ++axis) {
                const glm::vec3 row(inverseBasis[0][axis], inverseBasis[1][axis], inverseBasis[2][axis]);
                const float extent = glm::dot(glm::abs(row), radius);
                const float margin = std::max(0.0f, std::min(uvw[axis], 1-uvw[axis])) * volume.size[axis];
                if (extent > margin && extent > 0) radius *= margin / extent;
            }
            // Reproject sampled hit planes instead of treating oblique ray
            // lengths as axis distances. Only nearby axis directions constrain
            // each extent; diagonal geometry must not shrink all axes to cubes.
            for (int axis = 0; axis < 3; ++axis) for (int sign : {-1, 1}) {
                glm::vec3 ray(0); ray[axis] = float(sign);
                float best = -1; int sample = 0; glm::vec3 direction(0);
                for (int v = 0; v < 8; ++v) for (int u = 0; u < 8; ++u) {
                    const glm::vec2 oct((u+.5f)/4-1, (v+.5f)/4-1);
                    glm::vec3 d(oct, 1-std::abs(oct.x)-std::abs(oct.y));
                    if (d.z < 0) { d.x=(1-std::abs(oct.y))*(oct.x>=0?1:-1); d.y=(1-std::abs(oct.x))*(oct.y>=0?1:-1); }
                    d=glm::normalize(d);
                    if (glm::dot(d,ray)>best) { best=glm::dot(d,ray); sample=u+v*8; direction=d; }
                }
                float distance = volume.visibility[i][sample] * best;
                if (volume.visibilityNormals.size() == volume.positions.size()) {
                    const auto normal = volume.visibilityNormals[i][sample];
                    const float denominator = glm::dot(normal,ray);
                    if (std::abs(denominator) > .0001f)
                        distance = volume.visibility[i][sample] * glm::dot(normal,direction) / denominator;
                }
                if (distance > 0) radius[axis] = std::min(radius[axis],distance);
            }
            candidates.push_back({position, glm::max(glm::vec3(.001f),radius*2.0f)});
        }
        // Spend the small capture budget on useful room coverage, rather than
        // farthest corner cells whose symmetric boxes barely cover anything.
        for (int capture = 0; capture < count && !candidates.empty(); ++capture) {
            float best = -1; std::size_t selected = 0;
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                const auto &candidate = candidates[i];
                float score = candidate.size.x*candidate.size.y*candidate.size.z;
                // Inclusion/exclusion avoids counting overlapping captures twice.
                for (unsigned mask = 1; mask < (1u << result.size()); ++mask) {
                    auto low = candidate.position-candidate.size*.5f;
                    auto high = candidate.position+candidate.size*.5f;
                    int intersections = 0;
                    for (std::size_t j = 0; j < result.size(); ++j) if (mask & (1u << j)) {
                        low = glm::max(low,result[j].position-result[j].size*.5f);
                        high = glm::min(high,result[j].position+result[j].size*.5f);
                        ++intersections;
                    }
                    const auto overlap = glm::max(glm::vec3(0),high-low);
                    score += (intersections % 2 ? -1.0f : 1.0f)*overlap.x*overlap.y*overlap.z;
                }
                if (score > best) { best=score; selected=i; }
            }
            result.push_back(candidates[selected]);
            candidates.erase(candidates.begin()+selected);
        }
        return result;
    }

    SceneBakeSettings SceneBakeSettings::Final()
    {
        SceneBakeSettings settings;
        settings.probeDirectionCount = 12;
        settings.bakeProbeVolume = true;
        settings.probeBounceStrength = 1.0f;
        return settings;
    }

    struct SceneBakeTask::Impl
    {
        struct BackgroundState
        {
            std::mutex mutex;
            std::optional<BackgroundBakeOutput> output;
            std::exception_ptr exception;
            std::atomic<bool> finished{false};
        };

        std::shared_ptr<PreparedSceneBake> preparedBake;
        std::shared_ptr<std::atomic<bool>> cancelRequested = std::make_shared<std::atomic<bool>>(false);
        std::shared_ptr<BackgroundState> backgroundState = std::make_shared<BackgroundState>();
        std::future<void> future;
        std::optional<BackgroundBakeOutput> completedOutput;
        std::optional<SceneBakeResult> finalizedResult;
    };

    SceneBakeTask::SceneBakeTask(std::unique_ptr<Impl> impl)
        : m_impl(std::move(impl))
    {
    }

    SceneBakeTask::SceneBakeTask(SceneBakeTask &&) noexcept = default;
    SceneBakeTask &SceneBakeTask::operator=(SceneBakeTask &&) noexcept = default;

    SceneBakeTask::~SceneBakeTask()
    {
        Cancel();
        if (m_impl && m_impl->future.valid())
        {
            m_impl->future.wait();
        }
    }

    void SceneBakeTask::Cancel()
    {
        if (m_impl)
        {
            m_impl->cancelRequested->store(true, std::memory_order_relaxed);
        }
    }

    bool SceneBakeTask::IsRunning() const
    {
        return m_impl && !IsFinished();
    }

    bool SceneBakeTask::IsFinished() const
    {
        if (!m_impl)
        {
            return true;
        }

        if (m_impl->completedOutput.has_value() || m_impl->finalizedResult.has_value())
        {
            return true;
        }

        return m_impl->backgroundState->finished.load(std::memory_order_acquire);
    }

    bool SceneBakeTask::IsCancelled() const
    {
        return m_impl && m_impl->cancelRequested->load(std::memory_order_relaxed);
    }

    std::string SceneBakeTask::GetStatusMessage() const
    {
        if (!m_impl)
        {
            return {};
        }

        if (m_impl->finalizedResult.has_value())
        {
            return m_impl->finalizedResult->message;
        }

        if (m_impl->backgroundState->finished.load(std::memory_order_acquire))
        {
            return "Bake computation complete; applying results...";
        }

        if (IsCancelled())
            return "Cancelling bake...";
        if (const auto &prepared = m_impl->preparedBake; prepared && prepared->lightmapProgress)
        {
            const auto total = prepared->lightmapProgress->totalTexels.load(std::memory_order_relaxed);
            if (total > 0)
            {
                const auto done = prepared->lightmapProgress->completedTexels.load(std::memory_order_relaxed);
                return "Baking lightmaps: " + std::to_string(done * 100 / total) + "% of " + std::to_string(total) + " texels...";
            }
        }
        return "Bake running in background...";
    }

    SceneBakeProgress SceneBakeTask::GetProgress() const
    {
        SceneBakeProgress result;
        if (!m_impl || !m_impl->preparedBake)
            return result;
        const auto &prepared = *m_impl->preparedBake;
        const bool probes = prepared.shouldStoreProbeVolume;
        const bool lightmaps = prepared.lightmapLayout ||
            std::ranges::any_of(prepared.sections, [](const auto &section) { return section.layout.has_value(); });
        result.stepCount = (probes ? 1 : 0) + (lightmaps ? 1 : 0);
        if (IsCancelled())
        {
            result.stage = "Cancelling";
            return result;
        }
        if (m_impl->backgroundState->finished.load(std::memory_order_acquire))
        {
            result.stage = "Applying results";
            result.step = result.stepCount;
            return result;
        }
        const auto &progress = *prepared.progress;
        switch (progress.stage.load(std::memory_order_relaxed))
        {
        case BakeStageProgress::Probes:
        {
            result.step = 1;
            const auto total = std::max<std::size_t>(progress.volumesTotal.load(std::memory_order_relaxed), 1);
            const auto done = std::min(progress.volumesDone.load(std::memory_order_relaxed), total);
            const auto probesTotal = progress.probesTotal.load(std::memory_order_relaxed);
            const double current = probesTotal && done < total
                ? std::min(1.0, double(progress.probesDone.load(std::memory_order_relaxed)) / double(probesTotal)) : 0.0;
            result.stage = total > 1 ? "Probes (volume " + std::to_string(std::min(done + 1, total)) + " of " + std::to_string(total) + ")"
                                     : std::string("Probes");
            result.fraction = static_cast<float>((double(done) + current) / double(total));
            break;
        }
        case BakeStageProgress::Lightmaps:
        {
            result.step = probes ? 2 : 1;
            result.stage = "Lightmaps";
            const auto total = prepared.lightmapProgress->totalTexels.load(std::memory_order_relaxed);
            if (total > 0)
                result.fraction = std::min(1.0f, float(double(prepared.lightmapProgress->completedTexels.load(std::memory_order_relaxed)) /
                                                       double(total)));
            break;
        }
        default:
            result.step = 1;
            result.stage = "Starting";
            break;
        }
        return result;
    }

    SceneBakeResult SceneBakeTask::Finalize(Scene &scene)
    {
        if (!m_impl)
        {
            SceneBakeResult result;
            result.message = "No bake task is active.";
            return result;
        }

        if (m_impl->finalizedResult.has_value())
        {
            return *m_impl->finalizedResult;
        }

        if (!m_impl->completedOutput.has_value())
        {
            if (!m_impl->backgroundState->finished.load(std::memory_order_acquire))
            {
                SceneBakeResult result;
                result.message = "Bake is still running.";
                return result;
            }

            if (m_impl->future.valid()) m_impl->future.get();
            std::exception_ptr backgroundException;
            {
                std::lock_guard<std::mutex> lock(m_impl->backgroundState->mutex);
                backgroundException = m_impl->backgroundState->exception;
                if (m_impl->backgroundState->output.has_value())
                {
                    m_impl->completedOutput = std::move(*m_impl->backgroundState->output);
                    m_impl->backgroundState->output.reset();
                }
            }

            if (backgroundException)
            {
                try
                {
                    std::rethrow_exception(backgroundException);
                }
                catch (const std::exception &exception)
                {
                    SceneBakeResult result;
                    result.message = std::string("Bake failed while finishing background work: ") + exception.what();
                    LogBakeMessage(result.message);
                    m_impl->finalizedResult = result;
                    return result;
                }
                catch (...)
                {
                    SceneBakeResult result;
                    result.message = "Bake failed while finishing background work with an unknown error.";
                    LogBakeMessage(result.message);
                    m_impl->finalizedResult = result;
                    return result;
                }
            }

            if (!m_impl->completedOutput.has_value())
            {
                SceneBakeResult result;
                result.message = "Bake finished without publishing its background output.";
                LogBakeMessage(result.message);
                m_impl->finalizedResult = result;
                return result;
            }
        }

        LogBakeMessage("Applying bake results to the scene.");
        m_impl->finalizedResult = FinalizePreparedBake(scene, *m_impl->preparedBake, *m_impl->completedOutput);
        m_impl->preparedBake.reset();
        m_impl->completedOutput.reset();
        return *m_impl->finalizedResult;
    }

    SceneBakeResult SceneBaker::Bake(Scene &scene) const
    {
        return Bake(scene, SceneBakeSettings::Final());
    }

    SceneBakeResult SceneBaker::Bake(Scene &scene, const SceneBakeSettings &settings) const
    {
        SceneBakeResult immediateResult;
        auto preparedBake = PrepareSceneBake(scene, settings, immediateResult);
        if (!preparedBake.has_value())
        {
            return immediateResult;
        }

        const auto cancelRequested = std::make_shared<std::atomic<bool>>(false);
        if (!settings.gpuBaker)
        {
            const auto backgroundOutput = ExecutePreparedBake(*preparedBake, cancelRequested);
            return FinalizePreparedBake(scene, *preparedBake, backgroundOutput);
        }
        // The GPU baker belongs to this thread's device: bake on a worker and pump here until it finishes.
        auto background = std::async(std::launch::async, [&] { return ExecutePreparedBake(*preparedBake, cancelRequested); });
        while (background.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        {
            if (settings.gpuBaker->Busy())
                settings.gpuBaker->PumpFrame();
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto backgroundOutput = background.get();
        return FinalizePreparedBake(scene, *preparedBake, backgroundOutput);
    }

    std::unique_ptr<SceneBakeTask> SceneBaker::BeginBake(Scene &scene, const SceneBakeSettings &settings, SceneBakeResult *outImmediateResult) const
    {
        SceneBakeResult immediateResult;
        auto preparedBake = PrepareSceneBake(scene, settings, immediateResult);
        if (!preparedBake.has_value())
        {
            if (outImmediateResult)
            {
                *outImmediateResult = immediateResult;
            }
            return nullptr;
        }

        auto impl = std::make_unique<SceneBakeTask::Impl>();
        impl->preparedBake = std::make_shared<PreparedSceneBake>(std::move(*preparedBake));
        impl->future = std::async(
            std::launch::async,
            [preparedBake = impl->preparedBake,
             cancelRequested = impl->cancelRequested,
             backgroundState = impl->backgroundState]()
            {
                try
                {
                    auto output = ExecutePreparedBake(*preparedBake, cancelRequested);
                    {
                        std::lock_guard<std::mutex> lock(backgroundState->mutex);
                        backgroundState->output = std::move(output);
                    }
                }
                catch (...)
                {
                    std::lock_guard<std::mutex> lock(backgroundState->mutex);
                    backgroundState->exception = std::current_exception();
                }
                backgroundState->finished.store(true, std::memory_order_release);
            });

        if (outImmediateResult)
        {
            *outImmediateResult = SceneBakeResult{};
        }

        return std::unique_ptr<SceneBakeTask>(new SceneBakeTask(std::move(impl)));
    }
}

namespace PlutoGE::scene
{
    std::uint64_t ComputeLightingFingerprint(const Scene &scene)
    {
        // FNV-1a over rounded values: millimetres and thousandths survive a save and load unchanged.
        std::uint64_t hash = 1469598103934665603ull;
        const auto bytes = [&](const void *data, std::size_t size) {
            const auto *byte = static_cast<const unsigned char *>(data);
            for (std::size_t i = 0; i < size; ++i)
                hash = (hash ^ byte[i]) * 1099511628211ull;
        };
        const auto integer = [&](std::int64_t value) { bytes(&value, sizeof(value)); };
        const auto number = [&](float value) { integer(std::isfinite(value) ? std::llround(double(value) * 1000.0) : 0); };
        const auto vector = [&](glm::vec3 value) { number(value.x); number(value.y); number(value.z); };
        const auto text = [&](const std::string &value) { integer(std::int64_t(value.size())); bytes(value.data(), value.size()); };
        const std::function<void(const Entity &)> visit = [&](const Entity &entity) {
            if (entity.IsActive())
            {
                const glm::mat4 world = entity.GetWorldTransform();
                if (const auto *mesh = entity.GetComponent<MeshComponent>(); mesh && mesh->IsEnabled() && mesh->IsStatic())
                {
                    integer(1);
                    integer(entity.GetID());
                    text(mesh->GetMeshAssetReference());
                    number(mesh->GetLightmapScale());
                    for (int column = 0; column < 4; ++column)
                        vector(glm::vec3(world[column]));
                }
                if (const auto *light = entity.GetComponent<LightComponent>();
                    light && light->IsEnabled() && light->GetBakeMode() != render::LightBakeMode::Realtime)
                {
                    const auto &config = light->GetLight();
                    integer(2);
                    integer(entity.GetID());
                    integer(static_cast<int>(config.type));
                    integer(static_cast<int>(config.bakeMode));
                    vector(config.color);
                    number(config.intensity);
                    number(config.rangeLimit);
                    number(config.spotCone.innerAngle);
                    number(config.spotCone.outerAngle);
                    number(config.sourceRadius);
                    number(config.sourceLength);
                    number(config.sourceWidth);
                    number(config.sourceHeight);
                    integer(config.castsShadows ? 1 : 0);
                    vector(config.direction); // a sun turned by the time of day, not its transform
                    vector(glm::vec3(world[3]));
                    vector(glm::vec3(world[2]));
                    vector(glm::vec3(world[1]));
                }
            }
            for (const auto *child : entity.GetChildren())
                visit(*child);
        };
        for (const auto *root : scene.GetRootEntities())
            visit(*root);
        return hash == 0 ? 1 : hash; // zero means "no fingerprint"
    }
}
