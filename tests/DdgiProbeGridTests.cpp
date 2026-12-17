#include "PlutoGE/render/DdgiConfig.h"
#include "PlutoGE/render/DdgiProbeGrid.h"
#include "PlutoGE/render/DdgiPacket.h"
#include "PlutoGE/render/GraphicsQuality.h"
#include "PlutoGE/render/postprocess/DDGIEffect.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace PlutoGE::render;

namespace
{
    void Check(bool condition, const char *message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // Storage slots are a bijection of the grid, and scrolling keeps a probe's slot while it stays in range.
    void CheckAddressing()
    {
        DdgiGridSettings settings;
        settings.counts = {5, 3, 4};
        settings.spacing = 2.0f;
        DdgiProbeGrid grid(settings);
        Check(grid.Recenter({0, 0, 0}).reset, "first placement must reset");
        std::set<std::uint32_t> slots;
        for (int z = 0; z < 4; ++z)
            for (int y = 0; y < 3; ++y)
                for (int x = 0; x < 5; ++x)
                    slots.insert(grid.StorageIndex(grid.StorageCoordinate({x, y, z})));
        Check(slots.size() == 60 && *slots.rbegin() == 59, "storage indices are not a bijection");
        const auto tiles = DdgiAtlasTiles(grid.ProbeCount());
        Check(tiles.x * tiles.y >= 60 && tiles.x == 8, "atlas tiles");

        const auto before = grid.OriginCell();
        // Within a cell of the centre: no scroll (hysteresis).
        Check(grid.Recenter({1.9f, 0, 0}).delta == glm::ivec3(0), "scrolled inside the hysteresis band");
        const auto kept = grid.StorageIndex(grid.StorageCoordinate({3, 1, 2}));
        const auto scroll = grid.Recenter({4.5f, 0, 0});
        Check(!scroll.reset && scroll.delta == glm::ivec3(2, 0, 0) && grid.OriginCell() == before + glm::ivec3(2, 0, 0),
              "scroll delta");
        // Probe (3, 1, 2) before the scroll is probe (1, 1, 2) after it: same world point, same slot.
        Check(grid.StorageIndex(grid.StorageCoordinate({1, 1, 2})) == kept, "scrolling moved a probe's data");
        std::vector<std::uint32_t> entered;
        grid.AppendEnteredProbes(scroll, entered);
        Check(entered.size() == 2 * 3 * 4, "entered slab size");
        for (int z = 0; z < 4; ++z)
            for (int y = 0; y < 3; ++y)
                for (int x = 3; x < 5; ++x)
                    Check(std::find(entered.begin(), entered.end(),
                                    grid.StorageIndex(grid.StorageCoordinate({x, y, z}))) != entered.end(),
                          "entered probes are the new slab");
        Check(grid.Recenter({100, 0, 0}).reset, "teleport must reset");
    }

    void CheckScheduler()
    {
        DdgiProbeScheduler scheduler;
        scheduler.Reset(100);
        std::vector<std::uint32_t> probes;
        std::set<std::uint32_t> seen;
        for (int frame = 0; frame < 4; ++frame)
        {
            scheduler.Next(25, probes);
            Check(probes.size() == 25, "budget not used");
            Check(std::set<std::uint32_t>(probes.begin(), probes.end()).size() == probes.size(), "duplicate in a frame");
            seen.insert(probes.begin(), probes.end());
        }
        Check(seen.size() == 100, "a sweep must visit every probe");
        // Queued probes go first, once, and are not repeated by the sweep in the same frame.
        const std::array queued{7u, 7u, 42u, 99u};
        scheduler.Enqueue(queued);
        Check(scheduler.Pending() == 3, "queue deduplication");
        scheduler.Next(10, probes);
        Check(probes[0] == 7 && probes[1] == 42 && probes[2] == 99 && scheduler.Pending() == 0, "queue order");
        Check(std::set<std::uint32_t>(probes.begin(), probes.end()).size() == probes.size(), "queue and sweep overlap");
        scheduler.Enqueue(std::array{1u, 2u, 3u});
        scheduler.Next(2, probes);
        Check(probes.size() == 2 && scheduler.Pending() == 1, "queue beyond the budget waits");

        // Probes that scroll in are updated every frame until their history counts as settled, while the sweep goes on.
        scheduler.Reset(100);
        scheduler.Enqueue(std::array{7u, 42u});
        for (int frame = 0; frame < PLUTO_DDGI_MATURE_UPDATES; ++frame)
        {
            scheduler.Next(10, probes);
            const std::set<std::uint32_t> listed(probes.begin(), probes.end());
            Check(listed.contains(7) && listed.contains(42), "an entered probe was not updated until it settled");
            Check(listed.size() == 10 && probes.size() == 10, "settling repeated a probe or stopped the sweep");
        }
        Check(scheduler.Settling() == 0, "settled probes must leave the queue");
        // More than the share covers: the sweep keeps its part, and every probe settles in turn.
        std::vector<std::uint32_t> slab(40);
        for (std::uint32_t probe = 0; probe < slab.size(); ++probe) slab[probe] = probe;
        scheduler.Enqueue(slab);
        std::array<int, 100> updates{};
        int frames = 0;
        for (; frames < 200 && (frames == 0 || scheduler.Pending() + scheduler.Settling() != 0); ++frames)
        {
            scheduler.Next(20, probes);
            Check(probes.size() == 20, "settling left budget unused");
            for (const auto probe : probes) ++updates[probe];
        }
        Check(frames < 30, "a slab took too long to settle");
        for (const auto probe : slab) Check(updates[probe] >= PLUTO_DDGI_MATURE_UPDATES, "a probe of the slab did not settle");
        Check(std::all_of(updates.begin() + 40, updates.end(), [](int count) { return count > 0; }), "settling stalled the sweep");
    }

    void CheckSettings()
    {
        DdgiGridSettings huge;
        huge.counts = {64, 32, 64};
        huge.spacing = -1.0f;
        huge.blendedRays = 4;
        huge.probesPerFrame = 0;
        const auto sane = huge.Sanitized();
        Check(sane.TotalProbes() <= DdgiGridSettings::MaxProbes && sane.spacing > 0.0f, "grid limits");
        // At least one probe per cascade per frame.
        Check(sane.blendedRays == 32 && sane.probesPerFrame == 4 && sane.FramesPerSweep(3) == sane.ProbeCount(),
              "ray and budget limits");
        const DdgiGridSettings defaults;
        Check(defaults.TracedRays() == PLUTO_DDGI_FIXED_RAYS + 96 && defaults.cascades == 4, "defaults");
        Check(defaults.MemoryBytes() > 60u << 20 && defaults.MemoryBytes() < 80u << 20, "memory estimate");
        // The radiance atlas has the visibility atlas' tiles: Medium's 27,648 probes at 16 x 16 RGBA16F texels.
        Check(defaults.RadianceAtlasBytes() > 52u << 20 && defaults.RadianceAtlasBytes() < 60u << 20,
              "radiance atlas estimate");
        // Cascades triple in spacing and split the budget 8:4:2:1, so the finest refreshes most often.
        Check(defaults.CascadeSpacing(2) == 18.0f && defaults.Extent(2).x == 23 * 18.0f && defaults.CascadeSpacing(3) == 54.0f,
              "cascade spacing");
        Check(defaults.CascadeBudget(0) == 921 && defaults.CascadeBudget(1) == 460 && defaults.CascadeBudget(2) == 230 &&
                  defaults.CascadeBudget(3) == 115 && defaults.FrameBudget() == 921 + 460 + 230 + 115, "cascade budgets");
        Check(defaults.FramesPerSweep(0) == 8 && defaults.FramesPerSweep(2) == 31 && defaults.FramesPerSweep(3) == 61,
              "cascade refresh");
        DdgiGridSettings single = defaults;
        single.cascades = 1;
        Check(single.CascadeBudget(0) == 1728 && single.TotalProbes() == single.ProbeCount(), "single cascade");
        const DdgiProbeGrid outer(defaults, 2);
        Check(outer.Spacing() == 18.0f && outer.GlobalIndex(5) == 2 * defaults.ProbeCount() + 5, "cascade indices");

        for (const auto rotation : {DdgiRayRotation(0), DdgiRayRotation(1), DdgiRayRotation(12345)})
        {
            const auto identity = glm::transpose(rotation) * rotation;
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 3; ++column)
                    Check(std::abs(identity[row][column] - (row == column ? 1.0f : 0.0f)) < 1e-4f, "ray rotation");
        }
        Check(DdgiRayRotation(3) != DdgiRayRotation(4), "rays must rotate between updates");

        DdgiSettings settings;
        settings.debugView = PLUTO_DDGI_VIEW_PROBES;
        settings.voxels.injectLocalLights = false;
        settings.relocation = false;
        settings.relocateFromThinSurfaces = true;
        settings.stableHysteresis = 0.985f;
        settings.leakReduction = 0.6f;
        settings.intensity = 1.5f;
        settings.reflectionOcclusion = 0.25f;
        settings.surfaceCache = {.enabled = true, .distance = 80.0f, .minimumRadius = 0.5f};
        settings.reflectionTrace = true;
        settings.reflectionTraceRoughness = 0.37f;
        const auto decoded = DecodeDdgiPacket(EncodeDdgiPacket(settings, &settings));
        Check(decoded == settings.Sanitized(), "packet round trip");
        // Every switch travels in one flags lane: each must round-trip on its own.
        for (int flag = 0; flag < 8; ++flag)
        {
            DdgiSettings single;
            single.relocation = flag != 0;
            single.classification = flag != 1;
            single.multipleBounces = flag != 2;
            single.relocateFromThinSurfaces = flag == 3;
            single.glossyReflections = flag != 4;
            single.transparentSurfaces = flag != 5;
            single.surfaceCache.enabled = flag == 6;
            single.reflectionTrace = flag == 7;
            single.reflectionTraceRoughness = 0.05f + 0.1f * static_cast<float>(flag);
            single.fallbackProbeStride = flag;
            Check(DecodeDdgiPacket(EncodeDdgiPacket(single, &single)) == single.Sanitized(), "packet flags");
        }
        // The surface cache's debug views travel too.
        DdgiSettings view;
        view.debugView = PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE;
        Check(DecodeDdgiPacket(EncodeDdgiPacket(view, &view)).debugView == PLUTO_DDGI_VIEW_SURFACE_CACHE_RADIANCE,
              "surface cache debug view");
        for (std::size_t level = 0; level < DdgiQualityNames.size(); ++level)
        {
            const auto quality = static_cast<DdgiQuality>(level);
            Check(MatchesDdgiQuality(ApplyDdgiQuality(settings, quality), quality), "quality levels");
        }
        Check(MatchesDdgiQuality(DdgiSettings{}, DdgiQuality::Medium), "defaults are Medium quality");
    }

    void CheckEffect()
    {
        DDGIEffect effect;
        Check(effect.GetQuality() == DdgiQuality::Medium && !effect.GetSummary().empty(), "effect defaults");
        auto parameters = effect.GetParameters();
        // The inspector passes every parameter back; choosing a quality applies it over the unchanged others.
        for (auto &parameter : parameters)
            if (parameter.name == "Quality") parameter.value = "2";
        effect.ApplyParameters(parameters);
        Check(effect.GetQuality() == DdgiQuality::High && effect.GetSettings().grid.counts.x == 32, "quality choice");
        // Editing a controlled value makes it custom, and the same list re-applied keeps it so.
        parameters = effect.GetParameters();
        for (auto &parameter : parameters)
            if (parameter.name == "Rays Per Probe") parameter.value = "200";
        effect.ApplyParameters(parameters);
        Check(!effect.GetQuality() && effect.GetSettings().grid.blendedRays == 200, "custom settings");
        const auto saved = effect.GetParameters();
        DDGIEffect loaded;
        loaded.ApplyParameters(saved);
        Check(loaded.GetSettings() == effect.GetSettings(), "parameters must restore the same settings");
        Check(loaded.GetParameters().front().value == "4", "custom quality label");

        // Lookups no longer move towards the camera: View Bias is not offered, and a saved stack's View Bias adds half of
        // itself to its Normal Bias (0.2 + 0.3 / 2, the new default), with the former Normal Bias default when absent.
        {
            DDGIEffect legacy;
            auto legacyParameters = legacy.GetParameters();
            Check(std::ranges::none_of(legacyParameters, [](const auto &p) { return p.name == "View Bias"; }),
                  "View Bias is retired");
            for (auto &parameter : legacyParameters)
                if (parameter.name == "Normal Bias") parameter.value = "0.2";
            legacyParameters.push_back({.name = "View Bias", .type = PostProcessParameterType::Float, .value = "0.3"});
            legacy.ApplyParameters(legacyParameters);
            Check(std::abs(legacy.GetSettings().normalBias - 0.35f) < 1e-4f, "legacy View Bias folds into Normal Bias");
            DDGIEffect viewOnly;
            viewOnly.ApplyParameters({{.name = "View Bias", .type = PostProcessParameterType::Float, .value = "0.4"}});
            Check(std::abs(viewOnly.GetSettings().normalBias - 0.4f) < 1e-4f, "legacy View Bias without Normal Bias");
            Check(std::abs(DdgiSettings{}.normalBias - 0.35f) < 1e-4f, "default Normal Bias");
        }

        // Reflection occlusion is not quality-controlled: changing it keeps the quality level.
        DDGIEffect occluded;
        auto occlusionParameters = occluded.GetParameters();
        bool listed = false;
        for (auto &parameter : occlusionParameters)
            if (parameter.name == "Reflection Occlusion")
            {
                parameter.value = "0.5";
                listed = true;
            }
        occluded.ApplyParameters(occlusionParameters);
        Check(listed && occluded.GetSettings().reflectionOcclusion == 0.5f &&
                  occluded.GetQuality() == DdgiQuality::Medium, "reflection occlusion parameter");

        // Stable hysteresis is listed, not quality-controlled, and never below the hysteresis.
        DDGIEffect stable;
        auto stableParameters = stable.GetParameters();
        listed = false;
        for (auto &parameter : stableParameters)
            if (parameter.name == "Stable Hysteresis")
            {
                parameter.value = "0.99";
                listed = true;
            }
        stable.ApplyParameters(stableParameters);
        Check(listed && stable.GetSettings().stableHysteresis == 0.99f && stable.GetQuality() == DdgiQuality::Medium,
              "stable hysteresis parameter");
        DdgiSettings belowHysteresis;
        belowHysteresis.hysteresis = 0.95f;
        belowHysteresis.stableHysteresis = 0.5f;
        Check(belowHysteresis.Sanitized().stableHysteresis == 0.95f, "stable hysteresis is at least the hysteresis");

        // Leak reduction is listed and not quality-controlled; 0 turns it (and the probe occlusion volume) off.
        DDGIEffect leaks;
        Check(leaks.GetSettings().leakReduction > 0.0f, "leak reduction defaults on");
        auto leakParameters = leaks.GetParameters();
        listed = false;
        for (auto &parameter : leakParameters)
            if (parameter.name == "Leak Reduction")
            {
                parameter.value = "0";
                listed = true;
            }
        leaks.ApplyParameters(leakParameters);
        Check(listed && leaks.GetSettings().leakReduction == 0.0f && leaks.GetQuality() == DdgiQuality::Medium,
              "leak reduction parameter");

        // Relocating from thin surfaces is off by default and is not quality-controlled either.
        DDGIEffect thin;
        Check(!thin.GetSettings().relocateFromThinSurfaces, "thin-surface relocation defaults off");
        auto thinParameters = thin.GetParameters();
        listed = false;
        for (auto &parameter : thinParameters)
            if (parameter.name == "Relocate From Thin Surfaces")
            {
                parameter.value = "true";
                listed = true;
            }
        thin.ApplyParameters(thinParameters);
        Check(listed && thin.GetSettings().relocateFromThinSurfaces && thin.GetQuality() == DdgiQuality::Medium,
              "thin-surface relocation parameter");

        const auto packet = AdaptPostProcessEffect(effect);
        Check(packet && packet->type == BasicPostProcessEffectType::DDGI && packet->historyOwner == &effect &&
                  DecodeDdgiPacket(*packet) == effect.GetSettings(), "adapter");
        Check(IsRhiPostProcessEffectSupported("DDGI"), "adapter registration");
        Check(StageFor(BasicPostProcessEffectType::DDGI) < StageFor(BasicPostProcessEffectType::SSGI) &&
                  StageFor(BasicPostProcessEffectType::SSGI) < StageFor(BasicPostProcessEffectType::SSAO),
              "DDGI, then SSGI, then SSAO");
        Check(HasInput(InputsFor(BasicPostProcessEffectType::DDGI), BasicPostProcessInput::Indirect) &&
                  HasInput(InputsFor(BasicPostProcessEffectType::SSGI), BasicPostProcessInput::Indirect),
              "GI effects need the indirect target");
        // DDGI occludes the sky share of the geometry pass's environment reflection.
        Check(HasInput(InputsFor(BasicPostProcessEffectType::DDGI), BasicPostProcessInput::EnvironmentSpecular),
              "DDGI needs the environment reflection");
        Check(DdgiViewReplacesImage(PLUTO_DDGI_VIEW_SKY_VISIBILITY) && DdgiViewReplacesImage(PLUTO_DDGI_VIEW_REFLECTIONS) &&
                  DdgiViewReplacesImage(PLUTO_DDGI_VIEW_IRRADIANCE) && !DdgiViewReplacesImage(PLUTO_DDGI_VIEW_PROBES) &&
                  !DdgiViewReplacesImage(PLUTO_DDGI_VIEW_NONE),
              "debug views that replace the image");
        Check(!GraphicsQuality::FromPreset(GraphicsPreset::Low).Allows(BasicPostProcessEffectType::DDGI),
              "quality gating");
    }
}

int main()
{
    try
    {
        CheckAddressing();
        CheckScheduler();
        CheckSettings();
        CheckEffect();
    }
    catch (const std::exception &error)
    {
        std::cerr << "DDGI probe grid tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "DDGI probe grid, scheduling, settings and effect tests passed\n";
    return 0;
}
