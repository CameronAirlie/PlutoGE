#include "PlutoGE/core/ThreadPriority.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace PlutoGE::core
{
    void SetCurrentThreadPriority([[maybe_unused]] ThreadPriority priority) noexcept
    {
#ifdef _WIN32
        const int value = priority == ThreadPriority::Background ? THREAD_PRIORITY_BELOW_NORMAL
                        : priority == ThreadPriority::Frame      ? THREAD_PRIORITY_ABOVE_NORMAL
                                                                 : THREAD_PRIORITY_NORMAL;
        SetThreadPriority(GetCurrentThread(), value);
#endif
    }
}
