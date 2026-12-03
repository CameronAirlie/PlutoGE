#include "PlutoGE/assets/Project.h"
#include "PlutoGE/render/RhiRenderService.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace PlutoGE;
namespace
{
    void Check(bool value, const std::string &message)
    { if (!value) throw std::runtime_error(message); }
    struct Scratch
    {
        const std::filesystem::path parent = std::filesystem::absolute(std::filesystem::temp_directory_path()).lexically_normal();
        const std::filesystem::path root = parent / ("PlutoGE-quality-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Scratch() { std::filesystem::create_directories(root); }
        ~Scratch()
        {
            if (root.parent_path() == parent && root.filename().string().starts_with("PlutoGE-quality-"))
            { std::error_code error; std::filesystem::remove_all(root, error); }
        }
    };
    std::string Read(const std::filesystem::path &path)
    { std::ifstream file(path); return {(std::istreambuf_iterator<char>(file)), {}}; }
}
int main(int argc, char **argv)
{
    try
    {
        Scratch scratch;
        const auto path = scratch.root / "Quality.plutoproject";
        std::string error;
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nNAME\tOld project\n"; }
        auto project = assets::Project::Load(path, &error);
        Check(project != nullptr, "Legacy project load failed");
        Check(project->GetManifest().graphicsQualityPresets == render::GraphicsQualityPresets{}, "Missing tiers did not retain engine defaults");
        auto &presets = project->GetManifest().graphicsQualityPresets;
        for (std::size_t i = 0; i < presets.tiers.size(); ++i)
        {
            auto &q = presets.tiers[i];
            q.enabled = i != 2;
            q.shadowResolution = 768 + static_cast<unsigned>(i) * 256;
            q.shadowCascades = 4 - static_cast<unsigned>(i);
            q.shadowDistance = 123.45678f + static_cast<float>(i);
            q.cascadedShadows = q.globalIllumination = q.volumetrics = q.depthOfField = i % 2 == 0;
            q.ambientOcclusion = q.reflections = q.bloom = q.motionBlur = i % 2 != 0;
            q.foliageDetail = 0.3f + 0.123f * static_cast<float>(i);
            q.contactShadows = i % 2 == 0;
            q.tracedShadows = i % 2 != 0;
            q.foliageShadowSway = i % 2 == 0;
            q.terrainAntiTiling = i % 2 != 0;
            q.grassDensity = 0.15f + 0.1234567f * static_cast<float>(i);
            q.grassDistance = 0.3f + 0.1765432f * static_cast<float>(i);
            q.fogSteps = 5 + static_cast<unsigned>(i) * 13;
            q.fogResolution = 0.26f + 0.1987654f * static_cast<float>(i);
            q.fogFroxelDetail = 0.27f + 0.1876543f * static_cast<float>(i);
            q.textureDetail = 0.3f + 0.1111111f * static_cast<float>(i);
            q.anisotropicFiltering = 1u << i;
            q.decalDistance = 12.345678f * static_cast<float>(i + 1);
            q.particleDensity = 0.2f + 0.2f * static_cast<float>(i);
        }
        Check(project->Save(&error), "Custom preset save failed");
        auto loaded = assets::Project::Load(path, &error);
        Check(loaded && loaded->GetManifest().graphicsQualityPresets == presets, "Quality fields or float precision were lost on reload");
        {
            const auto text = Read(path);
            Check(text.find("QUALITY_TIER\t0\tenabled=1\t") != std::string::npos &&
                      text.find("QUALITY_PRESET") == std::string::npos,
                  "Tiers should be saved as keyed QUALITY_TIER records");
        }
        // Runtime/export manifests are copied from the project manifest.
        assets::Project exported(scratch.root / "Game.plutoproject", loaded->GetManifest());
        Check(exported.Save(&error), "Runtime manifest save failed");
        const auto exportedLoaded = assets::Project::Load(exported.GetManifestPath(), &error);
        Check(exportedLoaded && exportedLoaded->GetManifest().graphicsQualityPresets == presets, "Runtime manifest lost tier definitions");
        render::RhiRenderService service;
        Check(service.SetGraphicsQualityPresets(presets), "Runtime rejected project presets");
        Check(service.GetGraphicsPreset(render::GraphicsPreset::Low) == presets.tiers[0], "Runtime lookup ignored project definitions");
        Check(!service.GetGraphicsQuality().enabled, "Loading definitions changed active player quality");
        auto invalid = presets;
        invalid.tiers[3].shadowDistance = std::numeric_limits<float>::quiet_NaN();
        Check(!service.SetGraphicsQualityPresets(invalid), "Invalid definitions accepted");
        Check(service.GetGraphicsPreset(render::GraphicsPreset::Low) == presets.tiers[0], "Invalid definitions partially changed runtime table");
        const auto saved = Read(path);
        presets = invalid;
        Check(!project->Save(&error) && Read(path) == saved, "Invalid save overwrote project");
        Check(service.SetGraphicsQualityPresets({}), "Project reset failed");
        Check(service.GetGraphicsPreset(render::GraphicsPreset::Low) == render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low), "Previous project's tiers leaked into defaults");
        for (const auto *record : {
            "QUALITY_PRESET\t0\t1\t512\t1\tnan\t1\t0\t0\t0\t0\t0\t0\t0",
            "QUALITY_PRESET\t0\t1\t255\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0",
            "QUALITY_PRESET\t4\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t2\t0\t0\t0\t0\t0\t0",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t3",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\tx",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t2\t0.4\t0.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.01\t0.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t1.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t2",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t0\t0\t0\t8\t0.25",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t0\t0\t0\t2\t0.25\t0.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t0\t0\t0\t-8\t0.25\t0.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t0\t0\t0\t8\t0.1\t0.5",
            "QUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t0\t0.4\t0.5\t0\t0\t0\t8\t0.25\tx",
            "QUALITY_PRESET\t0",
            "QUALITY_TIER\t4\tenabled=1",
            "QUALITY_TIER\tx\tenabled=1",
            "QUALITY_TIER",
            "QUALITY_TIER\t0\tshadowResolution=100",
            "QUALITY_TIER\t0\tbloom=2",
            "QUALITY_TIER\t0\tshadowDistance"})
        {
            { std::ofstream file(path); file << "PLUTOPROJECT\t3\n" << record << '\n'; }
            Check(!assets::Project::Load(path, &error) && error.find(std::string_view(record).substr(0, 12)) != std::string::npos,
                  std::string("Malformed quality definition was not rejected: ") + record);
        }
        // A keyed record takes its tier's defaults for what it lacks and ignores ids since removed.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_TIER\t1\tenabled=1\tshadowDistance=61.5\tremovedSetting=7\n"; }
        {
            const auto keyed = assets::Project::Load(path, &error);
            auto expected = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Medium);
            expected.shadowDistance = 61.5f;
            Check(keyed && keyed->GetManifest().graphicsQualityPresets.tiers[1] == expected,
                  "A keyed record did not take its tier's defaults for absent settings");
        }
        // Positional records predate the texture, geometry, lighting and effect ceilings: they take the tier's
        // defaults, so an old project's Low tier still lowers texture detail and draw distance.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\n"; }
        {
            const auto legacy = assets::Project::Load(path, &error);
            const auto lowDefaults = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low);
            const auto &tier = legacy->GetManifest().graphicsQualityPresets.tiers[0];
            Check(legacy && tier.textureDetail == lowDefaults.textureDetail &&
                      tier.anisotropicFiltering == lowDefaults.anisotropicFiltering &&
                      tier.drawDistance == lowDefaults.drawDistance && tier.particleDensity == lowDefaults.particleDensity,
                  "A positional record did not take its tier's defaults for later settings");
        }
        // Records written before foliage detail existed take their tier's engine default.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\n"; }
        const auto legacyTier = assets::Project::Load(path, &error);
        Check(legacyTier && legacyTier->GetManifest().graphicsQualityPresets.tiers[0].foliageDetail ==
                                render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low).foliageDetail,
              "A legacy quality record did not take its tier's default foliage detail");
        // A tier caps foliage detail; a disabled tier leaves it as authored.
        render::BasicLighting lighting;
        auto lowTier = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low);
        lowTier.Apply(lighting);
        Check(lighting.foliageDetail == lowTier.foliageDetail && lowTier.foliageDetail < 1.0f, "The Low tier did not cap foliage detail");
        render::BasicLighting authored;
        authored.foliageDetail = 0.4f;
        lowTier.Apply(authored);
        render::GraphicsQuality{}.Apply(authored);
        Check(authored.foliageDetail == 0.4f, "A tier raised foliage detail, or a disabled tier changed it");
        {
            // Grass ceilings scale density and every distance together; Ultra and disabled tiers leave layers as authored.
            const auto low = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low);
            const auto ultra = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Ultra);
            const render::DetailGrassLayer layer;
            auto grass = layer;
            low.Apply(grass);
            Check(grass.density == layer.density * low.grassDensity && grass.drawDistance == layer.drawDistance * low.grassDistance &&
                  grass.fullDensityDistance == layer.fullDensityDistance * low.grassDistance &&
                  grass.lod1Distance == layer.lod1Distance * low.grassDistance && grass.lod2Distance == layer.lod2Distance * low.grassDistance,
                  "The Low tier did not scale grass density and distances");
            grass = layer; ultra.Apply(grass);
            Check(grass == layer, "Ultra changed authored grass");
            grass = layer; render::GraphicsQuality{}.Apply(grass);
            Check(grass == layer, "A disabled tier changed authored grass");
        }
        // Records written before contact shadows and grass ceilings take their tier's engine defaults.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_PRESET\t1\t1\t1024\t2\t80\t1\t1\t0\t0\t0\t1\t0\t0\t0.5\n"; }
        const auto fifteenField = assets::Project::Load(path, &error);
        const auto medium = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Medium);
        Check(fifteenField && fifteenField->GetManifest().graphicsQualityPresets.tiers[1].foliageDetail == 0.5f &&
                  fifteenField->GetManifest().graphicsQualityPresets.tiers[1].grassDensity == medium.grassDensity &&
                  fifteenField->GetManifest().graphicsQualityPresets.tiers[1].contactShadows == medium.contactShadows,
              "A fifteen-field quality record did not take its tier's grass and contact-shadow defaults");
        // Records written before traced shadows take their tier's default: off on Low, on above it.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t1\t0.4\t0.5\n"
                                             "QUALITY_PRESET\t2\t1\t2048\t4\t150\t0\t1\t1\t1\t1\t1\t0\t0\t1\t1\t1\t1\n"; }
        const auto eighteenField = assets::Project::Load(path, &error);
        Check(eighteenField && !eighteenField->GetManifest().graphicsQualityPresets.tiers[0].tracedShadows &&
                  eighteenField->GetManifest().graphicsQualityPresets.tiers[2].tracedShadows,
              "An eighteen-field quality record did not take its tier's traced-shadow default");
        // Records written before foliage shadow sway take their tier's default: off on Low, on above it.
        { std::ofstream file(path); file << "PLUTOPROJECT\t3\nQUALITY_PRESET\t0\t1\t512\t1\t40\t1\t0\t0\t0\t0\t0\t0\t0\t0.6\t1\t0.4\t0.5\t1\n"
                                             "QUALITY_PRESET\t2\t1\t2048\t4\t150\t0\t1\t1\t1\t1\t1\t0\t0\t1\t1\t1\t1\t1\n"; }
        const auto nineteenField = assets::Project::Load(path, &error);
        Check(nineteenField && !nineteenField->GetManifest().graphicsQualityPresets.tiers[0].foliageShadowSway &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[2].foliageShadowSway &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[0].tracedShadows,
              "A nineteen-field quality record did not take its tier's foliage-shadow-sway default");
        Check(!nineteenField->GetManifest().graphicsQualityPresets.tiers[0].terrainAntiTiling &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[2].terrainAntiTiling,
              "A record without terrain anti-tiling did not take its tier's default");
        // Records written before the fog ceilings take their tier's defaults: capped on Low, as authored on High.
        Check(nineteenField->GetManifest().graphicsQualityPresets.tiers[0].fogSteps ==
                      render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low).fogSteps &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[0].fogResolution == 0.25f &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[0].fogFroxelDetail == 0.5f &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[2].fogSteps == render::GraphicsQuality::MaxFogSteps &&
                  nineteenField->GetManifest().graphicsQualityPresets.tiers[2].fogResolution == 1.0f,
              "A record without fog ceilings did not take its tier's defaults");
        if (argc > 1)
        {
            const auto activeProject = assets::Project::Load(argv[1], &error);
            Check(activeProject && activeProject->GetManifest().graphicsQualityPresets.IsValid(), "Active project manifest failed quality validation");
            Check(service.SetGraphicsQualityPresets(activeProject->GetManifest().graphicsQualityPresets), "Active project definitions were not installed");
        }
        std::cout << "PASS: legacy defaults, tier roundtrip, runtime manifest, runtime lookup, invalid-save preservation and malformed records\n";
        return 0;
    }
    catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
