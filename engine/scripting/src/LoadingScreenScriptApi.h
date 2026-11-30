#pragma once

#include <cstdint>

#ifdef _WIN32
#define PLUTO_LOADING_SCREEN_API_CALL __cdecl
#else
#define PLUTO_LOADING_SCREEN_API_CALL
#endif

namespace PlutoGE::scripting
{
    // The native side of the managed loading screen API (ScriptBridge.LoadingScreens.cs,
    // RegisterLoadingScreenApi): one entry point taking a request whose layout both
    // sides check by size. `source` carries core::LoadingScreenRequest::Source.
    // Parameters travel as UTF-8 "key US value RS key US value ..." (0x1F / 0x1E);
    // the managed side rejects keys and values containing either separator.
    enum class LoadingScreenScriptOperation : std::int32_t
    {
        // scene + screen fields -> 1 when the transition was queued.
        LoadScene = 0,
        // screen fields -> 1 when stored as this play session's default (Inherit clears it).
        SetDefault = 1,
        // Active controller only: -> text = encoded parameters.
        GetParameters = 2,
        // Active controller only: -> text = target scene path (empty when activating in place).
        GetTargetScene = 3,
        // Active controller only: flag -> keeps the screen up after loading finishes.
        SetKeepOpen = 4,
    };

    struct NativeLoadingScreenRequest
    {
        std::int32_t operation = 0;
        std::int32_t source = 0;
        float minimumDisplaySeconds = 0;
        std::int32_t flag = 0;
        const char *scene = nullptr;
        const char *asset = nullptr;
        const char *document = nullptr;
        const char *controller = nullptr;
        const char *parameters = nullptr;
        // Out: requested text, or the error when the call returns 0. Valid until
        // the next call on this thread.
        const char *text = nullptr;
    };
    static_assert(sizeof(NativeLoadingScreenRequest) == 64, "Keep in step with ScriptBridge.LoadingScreens.cs");

    std::int32_t PLUTO_LOADING_SCREEN_API_CALL ControlLoadingScreens(NativeLoadingScreenRequest *request);
}
