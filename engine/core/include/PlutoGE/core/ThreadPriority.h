#pragma once

namespace PlutoGE::core
{
    // Scheduling classes for engine threads. Streaming builds work on many worker threads at normal priority (terrain
    // generation and meshes, sun-occlusion sweeps); with every core busy, Windows time-slices the frame's threads among
    // them and a frame loses a whole scheduler quantum (15-30 ms) wherever it happens to be. Frame threads (the game
    // thread and the render thread) therefore run above normal and background workers below it.
    enum class ThreadPriority
    {
        Background, // Long work no frame waits on.
        Normal,
        Frame,      // A thread every frame waits on.
    };

    // Applies to the calling thread. Does nothing where the platform offers no thread priorities.
    void SetCurrentThreadPriority(ThreadPriority priority) noexcept;
}
