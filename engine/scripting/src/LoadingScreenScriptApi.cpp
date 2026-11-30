#include "LoadingScreenScriptApi.h"

#include "PlutoGE/core/Engine.h"
#include "PlutoGE/core/LoadingScreenSession.h"

#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace PlutoGE::scripting
{
    namespace
    {
        constexpr char kUnitSeparator = '\x1f';
        constexpr char kRecordSeparator = '\x1e';

        std::string_view Text(const char *value) { return value ? std::string_view(value) : std::string_view{}; }

        bool Decode(std::string_view encoded, std::vector<core::LoadingScreenRequest::Parameter> &parameters)
        {
            while (!encoded.empty())
            {
                const auto end = encoded.find(kRecordSeparator);
                const auto record = encoded.substr(0, end);
                const auto split = record.find(kUnitSeparator);
                if (split == std::string_view::npos) return false;
                parameters.emplace_back(std::string(record.substr(0, split)), std::string(record.substr(split + 1)));
                if (end == std::string_view::npos) break;
                encoded.remove_prefix(end + 1);
            }
            return true;
        }

        std::string Encode(const std::vector<core::LoadingScreenRequest::Parameter> &parameters)
        {
            std::string encoded;
            for (const auto &[key, value] : parameters)
            {
                if (!encoded.empty()) encoded += kRecordSeparator;
                encoded.append(key).append(1, kUnitSeparator).append(value);
            }
            return encoded;
        }

        bool ReadScreen(const NativeLoadingScreenRequest &request, core::LoadingScreenRequest &screen, std::string &error)
        {
            using Source = core::LoadingScreenRequest::Source;
            if (request.source < static_cast<std::int32_t>(Source::Inherit) ||
                request.source > static_cast<std::int32_t>(Source::Definition))
            {
                error = "Unknown loading screen source";
                return false;
            }
            screen.source = static_cast<Source>(request.source);
            screen.asset = Text(request.asset);
            screen.definition = {std::string(Text(request.document)), std::string(Text(request.controller))};
            screen.minimumDisplaySeconds = request.minimumDisplaySeconds;
            if (!Decode(Text(request.parameters), screen.parameters))
            {
                error = "Malformed loading screen parameters";
                return false;
            }
            return screen.Normalize(&error);
        }

        core::LoadingScreenSession &ActiveSession()
        {
            auto *session = core::LoadingScreenSession::Current();
            if (!session) throw std::runtime_error("Only available inside LoadingScreenController callbacks");
            return *session;
        }
    }

    std::int32_t PLUTO_LOADING_SCREEN_API_CALL ControlLoadingScreens(NativeLoadingScreenRequest *request)
    {
        if (!request) return 0;
        static thread_local std::string text;
        text.clear();
        request->text = nullptr;
        const auto finish = [&](bool success) { request->text = text.c_str(); return success ? 1 : 0; };
        try
        {
            auto &engine = core::Engine::GetInstance();
            switch (static_cast<LoadingScreenScriptOperation>(request->operation))
            {
            case LoadingScreenScriptOperation::LoadScene:
            {
                core::LoadingScreenRequest screen;
                if (!ReadScreen(*request, screen, text)) return finish(false);
                const auto scene = Text(request->scene);
                if (scene.empty()) { text = "Scene reference is empty"; return finish(false); }
                if (!engine.RequestSceneLoad(std::string(scene), std::move(screen)))
                {
                    text = engine.GetSceneLoading().IsLoading() ? "A scene transition is already running"
                         : !engine.IsRuntimeRunning() ? "Scene transitions require a running game"
                         : "Another scene transition is already queued for this frame";
                    return finish(false);
                }
                return finish(true);
            }
            case LoadingScreenScriptOperation::SetDefault:
            {
                core::LoadingScreenRequest screen;
                if (!ReadScreen(*request, screen, text)) return finish(false);
                return finish(engine.GetLoadingScreens().SetRuntimeDefault(std::move(screen), &text));
            }
            case LoadingScreenScriptOperation::GetParameters:
                text = Encode(ActiveSession().GetRequest().parameters);
                return finish(true);
            case LoadingScreenScriptOperation::GetTargetScene:
                text = ActiveSession().GetTargetScene();
                return finish(true);
            case LoadingScreenScriptOperation::SetKeepOpen:
                ActiveSession().SetKeepOpen(request->flag != 0);
                return finish(true);
            default:
                text = "Unknown loading screen operation";
                return finish(false);
            }
        }
        catch (const std::exception &error) { text = error.what(); }
        catch (...) { text = "Loading screen API failure"; }
        return finish(false);
    }
}
