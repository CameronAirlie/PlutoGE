#include "LaunchOptions.h"
#include "ProjectBenchmark.h"
#include <array>
#include <algorithm>
#include <chrono>
#include <iostream>

int main() try
{
    using namespace PlutoGE;
    const std::array defaults{"game.plutoproject", "results.csv"};
    const auto options = ProjectBenchmarkOptions::Parse(defaults);
    if (options.frames != 600 || options.warmup != 120) throw std::runtime_error("Wrong defaults");
    const std::array custom{"game.plutoproject", "results.csv", "12", "0"};
    if (ProjectBenchmarkOptions::Parse(custom).warmup != 0) throw std::runtime_error("Zero warmup rejected");
    for (const auto *bad : {"0", "-1", "12junk", "100001", ""})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid frame count accepted");
    }
    const std::array frozen{"game.plutoproject", "results.csv", "10", "2", "--frozen-render", "--scalar-shadows"};
    const auto frozenOptions = ProjectBenchmarkOptions::Parse(frozen);
    if (!frozenOptions.frozenRender || frozenOptions.frames != 10 ||
        frozenOptions.geometryDiagnostic != render::GeometryDiagnosticMode::ReferenceDirectionalShadows)
        throw std::runtime_error("Frozen benchmark options lost");
    const std::array diagnostic{"game.plutoproject", "results.csv", "--frozen-render", "--geometry-diagnostic=material-only"};
    if (ProjectBenchmarkOptions::Parse(diagnostic).geometryDiagnostic != render::GeometryDiagnosticMode::MaterialOnly)
        throw std::runtime_error("Geometry diagnostic option lost");
    // Live (streaming) runs take diagnostics too: a still camera compares like a frozen one.
    const std::array liveDiagnostic{"game.plutoproject", "results.csv", "--geometry-diagnostic=minimal-shading"};
    if (ProjectBenchmarkOptions::Parse(liveDiagnostic).geometryDiagnostic != render::GeometryDiagnosticMode::MinimalShading)
        throw std::runtime_error("Live geometry diagnostic option lost");
    for (const auto *bad : {"--unknown"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid benchmark switch accepted");
    }
    for (const auto *bad : {"--geometry-diagnostic=bogus", "--geometry-diagnostic=sweep", "--geometry-diagnostic=none"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", "--frozen-render", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Unsupported geometry diagnostic accepted");
    }
    if (options.quality) throw std::runtime_error("Quality override applied by default");
    const std::array quality{"game.plutoproject", "results.csv", "--frozen-render", "--quality=low"};
    if (ProjectBenchmarkOptions::Parse(quality).quality != render::GraphicsPreset::Low)
        throw std::runtime_error("Quality option lost");
    for (const auto *bad : {"--quality=", "--quality=Low", "--quality=epic"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid quality accepted");
    }
    // Settings of the tier, by id: repeatable, checked against the settings table, and only with --quality.
    {
        const std::array settings{"game.plutoproject", "results.csv", "--quality=low", "--quality-setting=textureDetail=1",
                                  "--quality-setting=bloom=1", "--foliage-detail=0.5"};
        auto tier = render::GraphicsQuality::FromPreset(render::GraphicsPreset::Low);
        if (!render::ParseGraphicsQuality(ProjectBenchmarkOptions::Parse(settings).qualityOverrides, tier,
                                          render::UnknownGraphicsQualityKeys::Reject) ||
            tier.textureDetail != 1.0f || !tier.bloom || tier.foliageDetail != 0.5f)
            throw std::runtime_error("Quality settings lost");
        for (const auto *bad : {"--quality-setting=noSuchSetting=1", "--quality-setting=bloom=2",
                                "--quality-setting=shadowResolution=100", "--quality-setting=bloom", "--foliage-detail=9"})
        {
            bool rejected = false;
            try { const std::array args{"game.plutoproject", "results.csv", "--quality=low", bad}; ProjectBenchmarkOptions::Parse(args); }
            catch (const std::invalid_argument &) { rejected = true; }
            if (!rejected) throw std::runtime_error(std::string("Invalid quality setting accepted: ") + bad);
        }
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", "--quality-setting=bloom=1"}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("A quality setting was accepted without --quality");
    }
    if (options.cameraPanDegrees != 0.0f || options.CameraPanOffset(30) != 0.0f) throw std::runtime_error("Camera pans by default");
    const std::array pan{"game.plutoproject", "results.csv", "--camera-pan=10"};
    const auto panOptions = ProjectBenchmarkOptions::Parse(pan);
    if (panOptions.cameraPanDegrees != 10.0f || std::abs(panOptions.CameraPanOffset(ProjectBenchmarkOptions::CameraPanPeriodFrames / 4) - 10.0f) > 1e-4f ||
        panOptions.CameraPanOffset(0) != 0.0f)
        throw std::runtime_error("Camera pan option or offsets wrong");
    if (options.cameraTravelMetres != 0.0f || options.CameraTravelOffset(30) != 0.0f) throw std::runtime_error("Camera travels by default");
    const std::array travel{"game.plutoproject", "results.csv", "--camera-travel=25"};
    const auto travelOptions = ProjectBenchmarkOptions::Parse(travel);
    if (travelOptions.cameraTravelMetres != 25.0f ||
        std::abs(travelOptions.CameraTravelOffset(ProjectBenchmarkOptions::CameraTravelPeriodFrames / 4) - 25.0f) > 1e-3f)
        throw std::runtime_error("Camera travel option or offsets wrong");
    for (const auto *bad : {"--camera-pan=0", "--camera-pan=-5", "--camera-pan=200", "--camera-pan=x",
                            "--camera-travel=0", "--camera-travel=-1", "--camera-travel=x"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid camera pan or travel accepted");
    }
    {
        const std::array sequence{"game.plutoproject", "results.csv", "--capture=frame.png", "--capture-sequence=12"};
        if (options.captureSequence != 0 || ProjectBenchmarkOptions::Parse(sequence).captureSequence != 12)
            throw std::runtime_error("Capture sequence option wrong");
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", "--capture-sequence=12"}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("A capture sequence was accepted without --capture");
    }
    if (options.noInstanceBatching) throw std::runtime_error("Instance batching is off by default");
    const std::array unbatched{"game.plutoproject", "results.csv", "--serial-render", "--no-instance-batching"};
    if (!ProjectBenchmarkOptions::Parse(unbatched).noInstanceBatching) throw std::runtime_error("--no-instance-batching ignored");
    if (options.windowSize) throw std::runtime_error("The project's window size is the default");
    const std::array window{"game.plutoproject", "results.csv", "--window=1920x1080"};
    if (ProjectBenchmarkOptions::Parse(window).windowSize != std::pair<std::uint32_t, std::uint32_t>{1920, 1080})
        throw std::runtime_error("--window ignored");
    const std::array upscaled{"game.plutoproject", "results.csv", "--upscaler=dlss:performance"};
    const auto upscaler = ProjectBenchmarkOptions::Parse(upscaled).upscaler;
    if (!upscaler || upscaler->first != render::rhi::TemporalUpscaler::Dlss || upscaler->second != render::rhi::UpscalerQuality::Performance)
        throw std::runtime_error("--upscaler ignored");
    const std::array defaultQuality{"game.plutoproject", "results.csv", "--upscaler=fsr2"};
    if (ProjectBenchmarkOptions::Parse(defaultQuality).upscaler->second != render::rhi::UpscalerQuality::Quality)
        throw std::runtime_error("--upscaler should default to Quality");
    for (const auto *bad : {"--window=1920", "--window=0x1080", "--window=axb", "--window=1920x99999",
                            "--upscaler=taa", "--upscaler=dlss:ultra"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid window accepted");
    }
    const std::array capture{"game.plutoproject", "results.csv", "--capture=out/frame.png"};
    if (ProjectBenchmarkOptions::Parse(capture).capture != std::filesystem::path("out/frame.png"))
        throw std::runtime_error("Capture path lost");
    for (const auto *bad : {"--capture=frame.jpg", "--capture="})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid capture path accepted");
    }
    if (!options.disabledEffects.empty() || options.DisablesEffect("SSAO")) throw std::runtime_error("Effects disabled by default");
    const std::array disabled{"game.plutoproject", "results.csv", "--disable-effects=SSAO,DDGI"};
    const auto disabledOptions = ProjectBenchmarkOptions::Parse(disabled);
    if (!disabledOptions.DisablesEffect("SSAO") || !disabledOptions.DisablesEffect("DDGI") || disabledOptions.DisablesEffect("SSR"))
        throw std::runtime_error("Disabled effect list wrong");
    const std::array everyEffect{"game.plutoproject", "results.csv", "--disable-effects=all"};
    if (!ProjectBenchmarkOptions::Parse(everyEffect).DisablesEffect("TAA")) throw std::runtime_error("'all' did not disable every effect");
    for (const auto *bad : {"--disable-effects=", "--disable-effects=SSAO,", "--disable-effects=,SSAO"})
    {
        bool rejected = false;
        try { const std::array args{"game.plutoproject", "results.csv", bad}; ProjectBenchmarkOptions::Parse(args); }
        catch (const std::invalid_argument &) { rejected = true; }
        if (!rejected) throw std::runtime_error("Empty disabled effect name accepted");
    }
    struct TempFile
    {
        std::filesystem::path path = std::filesystem::temp_directory_path() /
            ("pluto-benchmark-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".csv");
        ~TempFile() { std::error_code ignored; std::filesystem::remove(path, ignored); }
    } file;
    std::array samples{ProjectBenchmarkSample{.frameMs = 4.5, .gpuMs = 2, .gpuAvailable = true}, ProjectBenchmarkSample{}};
    samples[0].details.back() = 123;
    WriteProjectBenchmark(file.path, samples);
    std::ifstream input(file.path);
    std::string line;
    std::getline(input, line);
    if (!line.starts_with("sample,frame_ms,")) throw std::runtime_error("CSV header missing");
    const auto columnSeparators = std::count(line.begin(), line.end(), ',');
    if (columnSeparators != 8 + ProjectBenchmarkSample::DetailNames.size() || !line.ends_with(",gpu_observation_id"))
        throw std::runtime_error("Detailed CSV header invalid");
    std::getline(input, line);
    if (!line.starts_with("0,4.500000,") || line.find(",2.000000,1,") == std::string::npos)
        throw std::runtime_error("CSV metrics invalid");
    if (std::count(line.begin(), line.end(), ',') != columnSeparators || !line.ends_with(",123.000000"))
        throw std::runtime_error("Detailed CSV values misaligned");
    std::getline(input, line);
    if (!line.starts_with("1,")) throw std::runtime_error("Chronological sample order lost");
    TempFile gpuFile;
    const auto gpuOutput = gpuFile.path;
    gpuFile.path.replace_extension(".gpu.csv");
    WriteProjectBenchmarkGpuScopes(gpuOutput, {{"Pass, \"quoted\"", {1, 2, 3, 4}}});
    std::ifstream gpuInput(gpuFile.path);
    std::getline(gpuInput, line);
    std::getline(gpuInput, line);
    if (line != "\"Pass, \"\"quoted\"\"\",4,2.500000,4.000000,4.000000")
        throw std::runtime_error("GPU scope CSV statistics or escaping invalid");

    std::vector<ProjectBenchmarkSample> summarySamples(20);
    for (std::size_t index = 0; index < summarySamples.size(); ++index)
        summarySamples[index].frameMs = static_cast<double>(index + 1);
    const auto summary = SummarizeProjectBenchmark(summarySamples, {{"Cheap", {0.5f}}, {"Costly", {3.0f, 5.0f}}, {"Empty", {}}});
    if (summary.find("mean 10.5 ms, p95 19.0 ms, max 20.0 ms over 20 frames") == std::string::npos ||
        summary.find("Costly") > summary.find("Cheap") || summary.find("Empty") != std::string::npos)
        throw std::runtime_error("Benchmark summary wrong: " + summary);
    if (!SummarizeProjectBenchmark({}, {}).empty()) throw std::runtime_error("Empty benchmark summarised");

    std::string launchError;
    std::vector<char *> remaining;
    RuntimeLaunchOptions launch;
    std::array<std::string, 7> launchArgs{"runtime.exe", "--scene=project://Scenes/A.plutoscene", "--arg=start=Loch",
                                          "--arg=note=a=b", "--benchmark-project", "--bake-terrain-overview", "game.plutoproject"};
    std::vector<char *> launchArgv;
    for (auto &argument : launchArgs) launchArgv.push_back(argument.data());
    if (!RuntimeLaunchOptions::Extract(launchArgv, launch, remaining, launchError) || remaining.size() != 3 ||
        std::string_view(remaining[1]) != "--benchmark-project" || launch.scene != "project://Scenes/A.plutoscene" ||
        !launch.bakeTerrainOverview || launch.arguments.size() != 2 || launch.arguments[1].first != "note" ||
        launch.arguments[1].second != "a=b")
        throw std::runtime_error("Launch options not extracted");
    for (std::string bad : {"--arg=novalue", "--arg==value"})
    {
        RuntimeLaunchOptions rejected;
        std::vector<char *> badRemaining, badArgv{bad.data()};
        if (RuntimeLaunchOptions::Extract(badArgv, rejected, badRemaining, launchError))
            throw std::runtime_error("Malformed launch argument accepted: " + bad);
    }
    if (!launch.Apply(launchError)) throw std::runtime_error(launchError);
    const char *passed = std::getenv(RuntimeLaunchOptions::ArgumentsVariable);
    if (!passed || std::string_view(passed) != "start=Loch\nnote=a=b\n")
        throw std::runtime_error("Launch arguments not passed through the environment");
    std::cout << "Project benchmark tests passed\n";
    return 0;
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
