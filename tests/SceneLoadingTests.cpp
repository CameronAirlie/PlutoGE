#include <glad/glad.h>
#include "PlutoGE/core/LoadingScreenSession.h"
#include "LoadingScreenScriptApi.h"
#include "PlutoGE/assets/LoadingScreenAsset.h"
#include "PlutoGE/render/RmlUiRuntime.h"
#include <sstream>
#include "PlutoGE/core/SceneLoading.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/platform/LoadingWork.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "PlutoGE/render/rhi/opengl/OpenGLDevice.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
    void Check(bool condition, const char *message)
    { if (!condition) throw std::runtime_error(message); }

    using PlutoGE::core::LoadingScreenRequest;
    using Source = LoadingScreenRequest::Source;

    void TestLoadingScreenSelection()
    {
        PlutoGE::core::LoadingScreenSelector selector;
        Check(selector.Resolve({}, "").source == Source::None, "Empty chain must show no loading screen");
        auto resolved = selector.Resolve({}, "project://UI/Project.plutoloading");
        Check(resolved.source == Source::Asset && resolved.asset == "project://UI/Project.plutoloading",
              "Project screen not used by default");

        auto sessionDefault = LoadingScreenRequest::FromDefinition({"UI/Session.rml", "Game.Session"});
        sessionDefault.parameters = {{"tip", "session"}, {"theme", "night"}};
        sessionDefault.minimumDisplaySeconds = 2;
        Check(selector.SetRuntimeDefault(sessionDefault), "Valid runtime default rejected");
        Check(selector.GetRuntimeDefault()->definition.document == "project://UI/Session.rml",
              "Runtime default document not given the project scheme");

        LoadingScreenRequest refine;
        refine.parameters = {{"tip", "call"}};
        resolved = selector.Resolve(refine, "project://UI/Project.plutoloading");
        Check(resolved.source == Source::Definition && resolved.definition.controller == "Game.Session",
              "Runtime default did not override the project screen");
        Check(resolved.FindParameter("tip") && *resolved.FindParameter("tip") == "call" &&
              resolved.FindParameter("theme") && *resolved.FindParameter("theme") == "night",
              "Inherit request must refine the inherited screen's parameters");
        Check(resolved.minimumDisplaySeconds == 2, "Inherited minimum display time lost");
        refine.minimumDisplaySeconds = 0.5f;
        Check(selector.Resolve(refine, "").minimumDisplaySeconds == 0.5f, "Request minimum display time ignored");

        auto explicitScreen = LoadingScreenRequest::FromAsset("UI/Forest.plutoloading");
        explicitScreen.parameters = {{"region", "forest"}};
        Check(explicitScreen.Normalize() && explicitScreen.asset == "project://UI/Forest.plutoloading",
              "Relative asset reference not normalized");
        resolved = selector.Resolve(explicitScreen, "project://UI/Project.plutoloading");
        Check(resolved.source == Source::Asset && resolved.asset == explicitScreen.asset,
              "Per-transition screen must win over every default");
        Check(!resolved.FindParameter("theme") && resolved.parameters.size() == 1,
              "An overridden default leaked its parameters into another screen");
        Check(selector.Resolve(LoadingScreenRequest::None(), "project://UI/Project.plutoloading").source == Source::None,
              "Explicit None must suppress the default screens");

        Check(selector.SetRuntimeDefault({}) && !selector.GetRuntimeDefault(), "Inherit did not clear the runtime default");
        Check(selector.Resolve({}, "project://UI/Project.plutoloading").source == Source::Asset,
              "Clearing the runtime default did not restore the project screen");

        auto invalid = LoadingScreenRequest::FromAsset("UI/screen.png");
        Check(!invalid.Normalize(), "Non-.plutoloading asset accepted");
        invalid = LoadingScreenRequest::FromDefinition({"UI/screen.png", ""});
        Check(!invalid.Normalize(), "Non-RML loading document accepted");
        invalid = LoadingScreenRequest::FromDefinition({"project://../escape.rml", ""});
        Check(!invalid.Normalize(), "Loading document escaped the project");
        invalid = {};
        invalid.parameters = {{"", "x"}};
        Check(!invalid.Normalize(), "Empty parameter name accepted");
        invalid = {};
        invalid.minimumDisplaySeconds = -1;
        Check(!invalid.Normalize(), "Negative minimum display time accepted");
        std::string error;
        Check(!selector.SetRuntimeDefault(LoadingScreenRequest::FromAsset("bad.txt"), &error) && !error.empty() &&
              !selector.GetRuntimeDefault(), "Invalid runtime default stored or unexplained");
        LoadingScreenRequest clamped;
        clamped.minimumDisplaySeconds = 1000;
        clamped.parameters = {{"k", "first"}, {"k", "last"}};
        Check(clamped.Normalize() && clamped.minimumDisplaySeconds == LoadingScreenRequest::kMaxMinimumDisplaySeconds &&
              clamped.parameters.size() == 1 && clamped.parameters[0].second == "last",
              "Normalization must clamp the display time and keep the last duplicate value");
    }

    // The native half of ScriptBridge.LoadingScreens.cs, as the managed side calls it.
    void TestScriptApi()
    {
        using namespace PlutoGE;
        using Operation = scripting::LoadingScreenScriptOperation;
        auto &engine = core::Engine::GetInstance();
        const auto call = [](scripting::NativeLoadingScreenRequest request, std::string &text)
        {
            const bool success = scripting::ControlLoadingScreens(&request) != 0;
            text = request.text ? request.text : "";
            return success;
        };
        std::string text;
        Check(scripting::ControlLoadingScreens(nullptr) == 0, "Null request accepted");

        scripting::NativeLoadingScreenRequest setDefault;
        setDefault.operation = static_cast<std::int32_t>(Operation::SetDefault);
        setDefault.source = static_cast<std::int32_t>(Source::Definition);
        setDefault.document = "UI/Loading/Tips.rml";
        setDefault.controller = "Game.Tips";
        // Split literals: "\x1fa" would otherwise parse as one hex escape.
        setDefault.parameters = "title\x1f" "Woods\x1e" "tips\x1f" "a|b";
        setDefault.minimumDisplaySeconds = 1.5f;
        Check(call(setDefault, text), "Bridge rejected a valid session default");
        const auto &stored = engine.GetLoadingScreens().GetRuntimeDefault();
        Check(stored && stored->definition.document == "project://UI/Loading/Tips.rml" &&
              stored->definition.controller == "Game.Tips" && stored->minimumDisplaySeconds == 1.5f &&
              stored->FindParameter("title") && *stored->FindParameter("title") == "Woods" &&
              stored->FindParameter("tips") && *stored->FindParameter("tips") == "a|b",
              "Bridge did not decode the session default");

        setDefault.parameters = "missing-separator";
        Check(!call(setDefault, text) && !text.empty(), "Malformed parameters accepted");
        setDefault.parameters = nullptr;
        setDefault.source = 99;
        Check(!call(setDefault, text) && !text.empty(), "Unknown source accepted");
        setDefault.source = static_cast<std::int32_t>(Source::Asset);
        setDefault.asset = "UI/Loading/Tips.rml";
        Check(!call(setDefault, text) && text.find(".plutoloading") != std::string::npos,
              "Non-asset reference accepted or unexplained");
        Check(engine.GetLoadingScreens().GetRuntimeDefault()->definition.controller == "Game.Tips",
              "A rejected default replaced the stored one");

        scripting::NativeLoadingScreenRequest clear;
        clear.operation = static_cast<std::int32_t>(Operation::SetDefault);
        Check(call(clear, text) && !engine.GetLoadingScreens().GetRuntimeDefault(), "Inherit did not clear the default");

        scripting::NativeLoadingScreenRequest load;
        load.operation = static_cast<std::int32_t>(Operation::LoadScene);
        load.source = static_cast<std::int32_t>(Source::None);
        load.scene = "Scenes/Next.plutoscene";
        Check(!call(load, text) && text.find("running game") != std::string::npos,
              "Transition outside a running game accepted or unexplained");
        load.scene = "";
        Check(!call(load, text) && !text.empty(), "Empty scene accepted");

        for (auto operation : {Operation::GetParameters, Operation::GetTargetScene, Operation::SetKeepOpen})
        {
            scripting::NativeLoadingScreenRequest controllerOnly;
            controllerOnly.operation = static_cast<std::int32_t>(operation);
            Check(!call(controllerOnly, text) && text.find("LoadingScreenController") != std::string::npos,
                  "Controller services must be rejected outside loading callbacks");
        }
        scripting::NativeLoadingScreenRequest unknown;
        unknown.operation = 42;
        Check(!call(unknown, text) && !text.empty(), "Unknown operation accepted");
    }

    void TestFinishGate()
    {
        using namespace PlutoGE;
        core::SceneLoading loading;
        unsigned presented = 0, asked = 0, presentedAfterWork = 0;
        bool workDone = false;
        const auto present = [&](const core::SceneLoadStatus &) { ++presented; presentedAfterWork += workDone; };
        Check(loading.Activate([&] { workDone = true; }, present,
            [&](const core::SceneLoadStatus &status)
            {
                Check(status.stage == core::SceneLoadStage::Complete, "Finish gate asked before completion");
                return ++asked >= 4;
            }), "Held transition failed");
        Check(asked == 4 && presentedAfterWork >= 4, "Finish gate did not keep presenting until ready");

        asked = 0;
        Check(!loading.Activate([] { throw std::runtime_error("expected"); }, present,
            [&](const core::SceneLoadStatus &status)
            {
                Check(status.stage == core::SceneLoadStage::Failed, "Failed transition reported the wrong stage");
                return ++asked >= 2;
            }), "Failure was not reported through a finish gate");
        Check(asked == 2, "Failed transitions must also honour the finish gate");

        Check(loading.Activate([] {}, present, [](const core::SceneLoadStatus &) -> bool
            { throw std::runtime_error("expected gate failure"); }), "Throwing finish gate changed the load result");
        Check(!loading.IsLoading(), "Finish gate leaked the active transition");
    }
}

int main(int argc, char **argv) try
{
    using namespace PlutoGE;
    using namespace std::chrono_literals;
    assets::LoadingScreenAsset asset{"project://UI/loading.rml", "Game.Loader"};
    std::stringstream serialized;
    Check(assets::WriteLoadingScreenAsset(serialized, asset), "Valid asset rejected");
    assets::LoadingScreenAsset parsed;
    Check(assets::ReadLoadingScreenAsset(serialized, parsed) && parsed.document == asset.document &&
        parsed.controller == asset.controller, "Loading asset round trip failed");
    for (const auto *invalid : {"LoadingScreenVersion=2\nDocument=project://UI/a.rml\n",
        "LoadingScreenVersion=1\nDocument=project://../a.rml\n",
        "LoadingScreenVersion=1\nDocument=project://UI/a.rml\nDocument=project://UI/b.rml\n",
        "LoadingScreenVersion=1\nDocument=project://UI/a.png\n"})
    {
        std::istringstream input(invalid);
        Check(!assets::ReadLoadingScreenAsset(input, parsed) && parsed.document == asset.document,
            "Invalid asset accepted or partially applied");
    }
    const auto owner = std::this_thread::get_id();
    unsigned frames = 0;
    {
        platform::LoadingWork work([&]
        {
            Check(std::this_thread::get_id() == owner, "Presentation escaped the owner thread");
            ++frames;
            platform::LoadingWork::Checkpoint(true); // Must not reenter presentation.
        }, 1ms);
        const auto worker = platform::LoadingWork::Prepare([]
        {
            Check(!platform::LoadingWork::IsActive(), "Worker inherited main-thread loading context");
            std::this_thread::sleep_for(50ms);
            return std::this_thread::get_id();
        });
        Check(worker != owner && frames >= 3, "Background preparation blocked presentation");
        try { platform::LoadingWork::Prepare([]() -> int { throw std::runtime_error("worker"); }); }
        catch (const std::runtime_error &) { ++frames; }
    }
    Check(!platform::LoadingWork::IsActive(), "Loading scope leaked");
    const auto path = std::filesystem::temp_directory_path() /
        ("PlutoGE-loading-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".plutoscene");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code e; std::filesystem::remove(path, e); } } cleanup{path};
    {
        std::ofstream file(path);
        file << "SCENE\t1\n";
        for (int i=1; i<=2000; ++i)
            file << "ENTITY\t" << i << "\t0\t1\tFixture " << i << "\t0,0,0\t0,0,0\t1,1,1\n";
    }
    core::SceneLoading loading;
    std::unique_ptr<scene::Scene> active;
    std::vector<core::SceneLoadStage> stages;
    auto present = [&](const core::SceneLoadStatus &status)
    {
        Check(std::this_thread::get_id() == owner, "Scene construction left owner thread");
        Check(loading.IsLoading(), "Transition not marked active while presenting");
        stages.push_back(status.stage);
    };
    Check(loading.Load(path.string(), [&](auto scene)
    {
        Check(loading.Status().stage == core::SceneLoadStage::Activating, "Activation stage missing");
        Check(!loading.Load(path.string(), {}, present), "Nested transition accepted");
        active = std::move(scene);
    }, present), "Fixture load failed");
    Check(active && active->GetRootEntities().size() == 2000, "Fixture entities missing");
    Check(stages.front() == core::SceneLoadStage::Reading && stages.back() == core::SceneLoadStage::Complete,
          "Stage lifecycle missing");
    Check(!loading.IsLoading() && !platform::LoadingWork::IsActive(), "Transition lifetime leaked");
    auto *original = active.get();
    { std::ofstream file(path); file << "invalid header\n"; }
    bool activated = false;
    Check(!loading.Load(path.string(), [&](auto) { activated = true; }, present), "Invalid scene accepted");
    Check(!activated && active.get() == original && !loading.Status().error.empty(), "Failure replaced the old scene");
    Check(!loading.Activate([] { throw std::runtime_error("activation failed"); }, present), "Activation failure escaped");
    Check(loading.Activate([] {}, present), "Retry after failure failed");
    TestLoadingScreenSelection();
    TestFinishGate();
    TestScriptApi();
    if (argc > 1)
    {
        auto &engine = core::Engine::GetInstance();
        core::EngineConfig config;
        config.windowConfig.title = "PlutoGE Loading Screen Fixture";
        config.windowConfig.width = 640;
        config.windowConfig.height = 360;
        config.windowConfig.visible = false;
        config.graphicsApi = std::string(argv[1]) == "--opengl"
            ? render::rhi::GraphicsApi::OpenGL : render::rhi::GraphicsApi::Vulkan;
        Check(engine.Initialize(config), "Graphics fixture initialization failed");
        const bool success = [&]
        {
            core::LoadingScreenSession blank(engine, core::LoadingScreenRequest::None());
            return engine.GetSceneLoading().Activate([]
            {
                platform::LoadingWork::Prepare([] { std::this_thread::sleep_for(1500ms); return 0; });
            }, [&](const auto &status) { blank.Present(status); },
               [&](const auto &status) { return blank.IsReadyToFinish(status); });
        }();
        const auto status = engine.GetSceneLoading().Status();
        const auto readTexture = [&](render::rhi::TextureHandle texture)
        {
            if (config.graphicsApi == render::rhi::GraphicsApi::Vulkan)
                return static_cast<render::rhi::vulkan::VulkanDevice &>(*engine.GetRenderDevice()).ReadTextureRgba8(texture);
            auto &device = static_cast<render::rhi::opengl::OpenGLDevice &>(*engine.GetRenderDevice());
            std::vector<std::byte> pixels(640*360*4);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(device.GetTextureNativeHandle(texture)));
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        {
            // The engine has no built-in screen: without one, frames are cleared black.
            core::LoadingScreenSession blank(engine, core::LoadingScreenRequest::None());
            core::SceneLoadStatus reading; reading.stage = core::SceneLoadStage::Reading;
            Check(blank.Render(reading, 640, 360) && blank.GetError().empty() && !blank.HasDocument(),
                  "Empty loading screen failed to render");
            const auto pixels = readTexture(blank.GetTexture());
            for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
                Check(std::to_integer<unsigned>(pixels[i]) == 0 && std::to_integer<unsigned>(pixels[i+1]) == 0 &&
                      std::to_integer<unsigned>(pixels[i+2]) == 0, "No-screen transition drew content");
            Check(blank.IsReadyToFinish(reading), "Empty loading screen held the transition");
        }
        const auto fixture = std::filesystem::temp_directory_path() /
            ("PlutoGE-loading-ui-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(fixture / "Assets");
        struct FixtureCleanup { std::filesystem::path path; ~FixtureCleanup() { std::error_code e; std::filesystem::remove_all(path, e); } } fixtureCleanup{fixture};
        engine.GetAssetManager().SetProjectContext(fixture.string());
        { std::ofstream file(fixture / "Assets/test.plutoloading");
          Check(assets::WriteLoadingScreenAsset(file, {"project://test.rml", "Test.Loading"}), "Fixture asset write failed"); }
        { std::ofstream file(fixture / "Assets/test.rml"); file << R"(<rml><head><link type="text/rcss" href="test.rcss"/></head><body>
            <div id="top"/><div id="bottom"/><div id="spin"/><div id="flag"/>
            <div id="loading-stage"/><div id="loading-error"/></body></rml>)"; }
        { std::ofstream file(fixture / "Assets/test.rcss"); file << R"(
            body { width: 100%; height: 100%; margin: 0; background-color: #101820; }
            #top { position: absolute; top: 0; left: 0; width: 80px; height: 40px; background-color: #ff0000; }
            #bottom { position: absolute; bottom: 0; left: 0; width: 80px; height: 40px; background-color: #00ff00; }
            #flag { position: absolute; top: 0; right: 0; width: 40px; height: 40px; }
            #spin { position: absolute; top: 100px; left: 300px; width: 40px; height: 10px; background-color: #ffffff; animation: 1s linear infinite turn; }
            #loading-stage, #loading-error { display: none; }
            @keyframes turn { from { transform: rotate(0deg); } to { transform: rotate(360deg); } }
        )"; }
        int creates = 0, updates = 0, destroys = 0;
        struct Controller : scripting::ScriptInstance
        {
            int &creates, &updates, &destroys;
            Controller(int &a, int &b, int &c) : creates(a), updates(b), destroys(c) {}
            void OnCreate() override { ++creates; }
            void OnUpdate(float) override
            {
                ++updates;
                auto &ui = render::RmlUiRuntime::Get();
                Check(ui.GetElementText("loading://active", "loading-stage") == "Reading scene", "Stage binding missing");
                Check(ui.SetElementStyle("loading://active", "flag", "background-color", "#0000ff"), "Controller cannot access loading document");
            }
            void OnDestroy() override { ++destroys; }
        };
        scripting::ScriptClassDefinition controller;
        controller.namespaceName = "Test"; controller.className = "Loading";
        controller.assignableTypeNames = {"PlutoGE.ScriptCore.LoadingScreenController"};
        engine.GetScriptEngine().RegisterNativeClass(controller, [&] { return std::make_unique<Controller>(creates, updates, destroys); });
        auto custom = core::LoadingScreenRequest::FromAsset("project://test.plutoloading");
        {
            core::LoadingScreenSession session(engine, custom);
            core::SceneLoadStatus reading; reading.stage = core::SceneLoadStage::Reading;
            Check(session.Render(reading, 640, 360) && session.GetError().empty(), "Custom RML failed to render");
            const auto before = readTexture(session.GetTexture());
            Check(std::to_integer<unsigned>(before[((359-20)*640+20)*4]) > 200 &&
                  std::to_integer<unsigned>(before[(20*640+20)*4+1]) > 200,
                  "RML document is upside down");
            Check(std::to_integer<unsigned>(before[((359-20)*640+620)*4+2]) > 200, "Controller style did not render");
            render::RmlUiRuntime::Get().ResetRuntimeState();
            std::this_thread::sleep_for(150ms);
            Check(session.Render(reading, 640, 360) && session.GetError().empty(), "Scene reset destroyed loading UI");
            Check(readTexture(session.GetTexture()) != before, "RCSS animation did not advance");
            Check(creates == 1 && updates == 2 && destroys == 0, "Controller lifetime incorrect");
            if (argc > 2)
            {
                std::ofstream image(argv[2], std::ios::binary);
                image << "P6\n640 360\n255\n";
                for (int y = 359; y >= 0; --y)
                    for (int x = 0; x < 640; ++x)
                        image.write(reinterpret_cast<const char *>(before.data() + (y*640+x)*4), 3);
            }
        }
        Check(destroys == 1, "Controller not destroyed with transition");
        Check(core::LoadingScreenSession::Current() == nullptr, "Active loading session escaped callback scope");
        Check(!render::RmlUiRuntime::Get().SetElementText("loading://active", "loading-stage", "stale"), "Loading alias escaped callback scope");
        { core::LoadingScreenSession preview(engine, custom, false);
          Check(preview.Render({}, 640, 360), "Preview failed"); }
        Check(creates == 1 && destroys == 1, "Preview ran project script");
        { custom.asset = "project://missing.plutoloading";
          core::LoadingScreenSession fallback(engine, custom);
          Check(fallback.Render({}, 640, 360) && !fallback.GetError().empty() && !fallback.HasDocument(),
                "Broken asset did not fall back to an empty frame"); }
        struct BrokenController : scripting::ScriptInstance
        {
            void OnCreate() override { throw std::runtime_error("Expected controller initialization failure"); }
            void OnDestroy() override { render::RmlUiRuntime::Get().ShowDocument("loading://active", false); }
        };
        controller.className = "Broken";
        engine.GetScriptEngine().RegisterNativeClass(controller, [] { return std::make_unique<BrokenController>(); });
        { std::ofstream file(fixture / "Assets/broken.plutoloading");
          Check(assets::WriteLoadingScreenAsset(file, {"project://test.rml", "Test.Broken"}), "Broken controller fixture write failed"); }
        {
            custom.asset = "project://broken.plutoloading";
            core::LoadingScreenSession broken(engine, custom);
            Check(broken.Render({}, 640, 360) && !broken.GetError().empty(), "Controller initialization error was not contained");
            const auto image = readTexture(broken.GetTexture());
            Check(std::to_integer<unsigned>(image[((359-20)*640+20)*4]) > 200,
                "Controller cleanup hid the authored loading screen");
        }
        {
            int heldUpdates = 0;
            std::string seenRegion;
            struct HoldingController : scripting::ScriptInstance
            {
                int &updates;
                std::string &region;
                HoldingController(int &u, std::string &r) : updates(u), region(r) {}
                void OnCreate() override
                {
                    auto *session = core::LoadingScreenSession::Current();
                    Check(session != nullptr, "Controller cannot reach its loading session");
                    if (const auto *value = session->GetRequest().FindParameter("region")) region = *value;
                    // Through the script bridge, as a managed controller reads and holds the screen.
                    scripting::NativeLoadingScreenRequest request;
                    request.operation = static_cast<std::int32_t>(scripting::LoadingScreenScriptOperation::GetParameters);
                    Check(scripting::ControlLoadingScreens(&request) == 1 && std::string(request.text) == "region\x1f" "Forest",
                          "Bridge did not return the controller's parameters");
                    request = {};
                    request.operation = static_cast<std::int32_t>(scripting::LoadingScreenScriptOperation::SetKeepOpen);
                    request.flag = 1;
                    Check(scripting::ControlLoadingScreens(&request) == 1 && session->IsKeptOpen(),
                          "Bridge did not hold the screen open");
                }
                void OnUpdate(float) override
                {
                    auto *session = core::LoadingScreenSession::Current();
                    if (++updates >= 6 && session->GetTargetScene().empty()) session->SetKeepOpen(false);
                }
            };
            controller.className = "Holding";
            engine.GetScriptEngine().RegisterNativeClass(controller,
                [&] { return std::make_unique<HoldingController>(heldUpdates, seenRegion); });
            auto request = core::LoadingScreenRequest::FromDefinition({"test.rml", "Test.Holding"});
            request.parameters = {{"region", "Forest"}};
            request.minimumDisplaySeconds = 0.3f;
            Check(request.Normalize(), "Code-defined loading screen rejected");
            core::LoadingScreenSession held(engine, engine.GetLoadingScreens().Resolve(request, "project://test.plutoloading"));
            const auto started = std::chrono::steady_clock::now();
            Check(engine.GetSceneLoading().Activate([] {},
                [&](const auto &status) { held.Present(status); },
                [&](const auto &status) { return held.IsReadyToFinish(status); }), "Held transition failed");
            const auto heldFor = std::chrono::steady_clock::now() - started;
            Check(held.GetError().empty() && held.HasDocument(), "Code-defined loading screen did not render");
            Check(seenRegion == "Forest", "Controller did not receive its parameters");
            Check(heldUpdates >= 6, "KeepOpen did not keep the screen running after completion");
            Check(heldFor >= 300ms, "Minimum display time not honoured");
            Check(held.IsReadyToFinish(engine.GetSceneLoading().Status()), "Released screen still reported held");
        }
        if (argc > 3)
        {
            std::string error;
            auto project = assets::Project::Load(argv[3], &error);
            Check(project != nullptr, "Project loading fixture manifest could not load");
            engine.GetAssetManager().SetProjectContext(project->GetRootDirectory().string(), project->GetManifest().assetDirectory);
            Check(engine.GetScriptEngine().LoadAssembly(project->ResolveAssetReference(project->GetManifest().scriptAssembly)),
                "Project managed assembly could not load");
            Check(!engine.GetScriptEngine().GetLoadingScreenClassNames().empty(), "Managed loading controller was not discovered");
            core::LoadingScreenSession projectScreen(engine,
                engine.GetLoadingScreens().Resolve({}, project->GetManifest().loadingScreen));
            core::SceneLoadStatus reading; reading.stage = core::SceneLoadStage::Reading;
            for (int i = 0; i < 3; ++i)
            {
                Check(projectScreen.Render(reading, 640, 360) && projectScreen.GetError().empty(), "Project RML/controller failed");
                std::this_thread::sleep_for(50ms);
            }
            const auto imagePixels = readTexture(projectScreen.GetTexture());
            std::ofstream image(std::string(argv[2]) + ".custom.ppm", std::ios::binary);
            image << "P6\n640 360\n255\n";
            for (int y = 359; y >= 0; --y)
                for (int x = 0; x < 640; ++x)
                    image.write(reinterpret_cast<const char *>(imagePixels.data() + (y*640+x)*4), 3);
        }
        engine.GetAssetManager().ClearProjectContext();
        std::cout << "Loading frames: " << status.presentedFrames << "; longest interval: " << status.longestFrameMs << " ms\n";
        engine.Shutdown();
        Check(success && status.presentedFrames >= 10, "Loading screen did not keep presenting");
    }
    std::cout << "PASS: worker isolation, responsive owner-thread pump, reentrancy, scene stages, activation, failures, retry, "
                 "loading screen selection and finish gate\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
