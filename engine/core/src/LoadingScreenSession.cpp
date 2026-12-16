#include "PlutoGE/core/LoadingScreenSession.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/scripting/ScriptEngine.h"
#include "PlutoGE/render/rhi/RenderDevice.h"
#include "PlutoGE/assets/LoadingScreenAsset.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/render/RmlLoadingDocument.h"
#include "PlutoGE/render/RmlUiRuntime.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace PlutoGE::core
{
    namespace
    {
        constexpr const char *kControllerBase = "PlutoGE.ScriptCore.LoadingScreenController";
        constexpr const char *kDocumentReference = "loading://active";
        thread_local LoadingScreenSession *s_current = nullptr;
    }

    // Binds the reserved loading://active document and Current() for the
    // duration of a controller callback. Restores both on exit, so nested
    // sessions (a preview rendered from a callback) cannot leak.
    class LoadingScreenSession::CallbackScope
    {
    public:
        explicit CallbackScope(LoadingScreenSession &session)
            : m_previousDocument(render::RmlUiRuntime::Get().SetLoadingDocumentTarget(
                  session.m_document ? session.m_document->GetDocument() : nullptr)),
              m_previousSession(std::exchange(s_current, &session)) {}
        ~CallbackScope()
        {
            render::RmlUiRuntime::Get().SetLoadingDocumentTarget(m_previousDocument);
            s_current = m_previousSession;
        }
        CallbackScope(const CallbackScope &) = delete;
        CallbackScope &operator=(const CallbackScope &) = delete;
    private:
        Rml::ElementDocument *m_previousDocument;
        LoadingScreenSession *m_previousSession;
    };

    LoadingScreenSession::LoadingScreenSession(Engine &engine, LoadingScreenRequest request, bool runController)
        : m_engine(engine), m_request(std::move(request)), m_started(std::chrono::steady_clock::now()),
          m_previous(m_started), m_runController(runController) {}

    LoadingScreenSession::~LoadingScreenSession() { StopController(); }

    LoadingScreenSession *LoadingScreenSession::Current() noexcept { return s_current; }

    float LoadingScreenSession::GetElapsedSeconds() const
    {
        return std::chrono::duration<float>(std::chrono::steady_clock::now() - m_started).count();
    }

    void LoadingScreenSession::ReportError(std::string message)
    {
        m_error = std::move(message);
        std::cerr << "Loading screen: " << m_error << '\n';
    }

    void LoadingScreenSession::StopController() noexcept
    {
        m_keepOpen = false;
        if (!m_controller) return;
        try { CallbackScope scope(*this); m_controller->OnDestroy(); }
        catch (const std::exception &e) { std::cerr << "Loading controller cleanup: " << e.what() << '\n'; }
        catch (...) {}
        m_controller.reset();
    }

    void LoadingScreenSession::Prepare()
    {
        m_prepared = true;
        // Minimum display time counts from the first frame, not from construction.
        m_started = m_previous = std::chrono::steady_clock::now();
        try
        {
            assets::LoadingScreenAsset definition;
            switch (m_request.source)
            {
            case LoadingScreenRequest::Source::Asset:
            {
                content::InputFile file(m_engine.GetAssetManager().ResolveAssetPath(m_request.asset));
                if (!file.is_open() || !assets::ReadLoadingScreenAsset(file, definition))
                    throw std::runtime_error("Invalid loading-screen asset: " + m_request.asset);
                break;
            }
            case LoadingScreenRequest::Source::Definition:
                definition = m_request.definition;
                if (!assets::IsValidLoadingScreenAsset(definition))
                    throw std::runtime_error("Invalid loading-screen definition: " + definition.document);
                break;
            default:
                return;
            }
            m_document = render::RmlUiRuntime::Get().CreateLoadingDocument(
                definition.document, m_engine.GetWindow(), *m_engine.GetRenderDevice());
            if (!m_document) throw std::runtime_error("Cannot load RML: " + definition.document);
            if (m_runController && !definition.controller.empty())
            {
                auto &scripts = m_engine.GetScriptEngine();
                const auto *type = scripts.FindClass(definition.controller);
                if (!type || std::find(type->assignableTypeNames.begin(), type->assignableTypeNames.end(),
                    kControllerBase) == type->assignableTypeNames.end())
                    throw std::runtime_error("Loading controller must derive from LoadingScreenController: " + definition.controller);
                m_controller = scripts.CreateInstance(definition.controller);
                if (!m_controller) throw std::runtime_error("Cannot create loading controller: " + definition.controller);
                CallbackScope scope(*this);
                m_controller->OnCreate();
            }
        }
        catch (const std::exception &e)
        {
            ReportError(e.what());
            StopController();
            // Controller cleanup may hide its document (RmlDocument.Dispose).
            // Keep valid authored UI visible when controller setup fails.
            if (m_document)
            {
                CallbackScope scope(*this);
                render::RmlUiRuntime::Get().ShowDocument(kDocumentReference, true);
            }
        }
    }

    bool LoadingScreenSession::Render(const SceneLoadStatus &status, unsigned width, unsigned height)
    {
        auto *device = m_engine.GetRenderDevice();
        if (!width || !height || !device) return false;
        if (!m_prepared) Prepare();
        if (!m_target.IsInitialized() && !m_target.Initialize(*device)) return false;
        const auto now = std::chrono::steady_clock::now();
        const float delta = std::chrono::duration<float>(now - m_previous).count();
        m_previous = now;
        m_targetScene = status.path;
        if (!m_target.Clear(width, height)) return false;
        if (!m_document) return true;
        try
        {
            CallbackScope scope(*this);
            auto &ui = render::RmlUiRuntime::Get();
            constexpr const char *labels[] = {"Preparing", "Reading scene", "Building scene", "Starting scene", "Ready", "Loading failed"};
            const auto stage = static_cast<unsigned>(status.stage);
            ui.SetElementText(kDocumentReference, "loading-stage", labels[std::min(stage, 5u)]);
            ui.SetElementText(kDocumentReference, "loading-scene", status.path);
            ui.SetElementText(kDocumentReference, "loading-error", status.error);
            if (m_controller) m_controller->OnUpdate(delta);
            if (m_document->Render(GetTexture(), static_cast<int>(width), static_cast<int>(height))) return true;
            throw std::runtime_error("Loading RML context is no longer available");
        }
        catch (const std::exception &e)
        {
            ReportError(e.what());
            device->GetImmediateContext().RecoverInterruptedFrame();
            StopController();
            m_document.reset();
        }
        // Never show a half-drawn document.
        return m_target.Clear(width, height);
    }

    bool LoadingScreenSession::IsReadyToFinish(const SceneLoadStatus &) const
    {
        // Closing the window always wins over a held screen.
        if (m_engine.GetWindow().ShouldClose()) return true;
        if (!m_prepared) return true;
        return GetElapsedSeconds() >= m_request.minimumDisplaySeconds && !IsKeptOpen();
    }

    void LoadingScreenSession::Present(const SceneLoadStatus &status)
    {
        if (m_engine.GetConfig().isEditorHost) throw std::logic_error("Editor loading requires viewport composition");
        auto &window = m_engine.GetWindow();
        window.PollEvents();
        const auto extents = window.GetExtents();
        if (window.ShouldClose() || extents.width <= 0 || extents.height <= 0) return;
        auto *swapchain = m_engine.GetSwapchain();
        if (!swapchain) throw std::runtime_error("Loading screen requires a swapchain");
        const auto width = static_cast<unsigned>(extents.width), height = static_cast<unsigned>(extents.height);
        if (swapchain->GetWidth() != width || swapchain->GetHeight() != height)
            if (!m_engine.GetRhiRenderService().Resize(width, height)) return;
        // Through the render service, which encodes the frame when the display is in HDR.
        if (!Render(status, width, height) || !m_engine.GetRhiRenderService().PresentTexture(GetTexture(), /*flipY=*/true))
            throw std::runtime_error("Could not present loading screen");
    }
}
