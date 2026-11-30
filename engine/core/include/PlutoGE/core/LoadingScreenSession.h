#pragma once
#include "PlutoGE/core/LoadingScreenRequest.h"
#include "PlutoGE/render/LoadingScreenTarget.h"
#include <chrono>
#include <memory>
#include <string>

namespace PlutoGE::render { class RmlLoadingDocument; }
namespace PlutoGE::scripting { class ScriptInstance; }
namespace PlutoGE::core
{
    class Engine;
    struct SceneLoadStatus;

    // Presents one transition's loading screen (or an editor preview). Owns the
    // output target, the optional RML document and the optional controller. No
    // scene ownership, gameplay ticking or editor dependency.
    //
    // The engine has no built-in screen: a None request, or a screen that fails
    // to load, presents cleared black frames so the window stays responsive.
    // Destroy before Engine::Shutdown.
    class LoadingScreenSession
    {
    public:
        // `request` should come from LoadingScreenSelector::Resolve. Inherit is
        // treated as None.
        LoadingScreenSession(Engine &engine, LoadingScreenRequest request, bool runController = true);
        ~LoadingScreenSession();
        LoadingScreenSession(const LoadingScreenSession &) = delete;
        LoadingScreenSession &operator=(const LoadingScreenSession &) = delete;

        bool Render(const SceneLoadStatus &status, unsigned width, unsigned height);
        // Standalone adapter: renders at window size and presents to the swapchain.
        void Present(const SceneLoadStatus &status);
        // SceneLoading::FinishGate: true once the minimum display time has passed
        // and the controller no longer keeps the screen open.
        [[nodiscard]] bool IsReadyToFinish(const SceneLoadStatus &status) const;

        [[nodiscard]] render::rhi::TextureHandle GetTexture() const { return m_target.GetColorTexture(); }
        [[nodiscard]] const std::string &GetError() const { return m_error; }
        [[nodiscard]] const LoadingScreenRequest &GetRequest() const noexcept { return m_request; }
        [[nodiscard]] bool HasDocument() const noexcept { return m_document != nullptr; }
        [[nodiscard]] float GetElapsedSeconds() const;
        // Scene path from the most recent status; empty when activating in place.
        [[nodiscard]] const std::string &GetTargetScene() const noexcept { return m_targetScene; }

        // Controller services. Current() is non-null only while this thread is
        // inside one of the session's controller callbacks.
        [[nodiscard]] static LoadingScreenSession *Current() noexcept;
        void SetKeepOpen(bool keepOpen) noexcept { m_keepOpen = keepOpen; }
        [[nodiscard]] bool IsKeptOpen() const noexcept { return m_keepOpen && m_controller; }
    private:
        class CallbackScope;
        void Prepare();
        void StopController() noexcept;
        void ReportError(std::string message);
        Engine &m_engine;
        LoadingScreenRequest m_request;
        render::LoadingScreenTarget m_target;
        std::shared_ptr<render::RmlLoadingDocument> m_document;
        std::unique_ptr<scripting::ScriptInstance> m_controller;
        std::chrono::steady_clock::time_point m_started, m_previous;
        std::string m_error, m_targetScene;
        bool m_prepared = false;
        bool m_runController;
        bool m_keepOpen = false;
    };
}
