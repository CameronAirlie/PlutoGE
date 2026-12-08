#pragma once

#include <cstddef>
#include <functional>
#include <memory>

namespace PlutoGE::core
{
    // A fixed set of worker threads that run batches of independent tasks. The calling thread takes part in every
    // batch, so a pool of N workers runs up to N + 1 tasks at once, and Run returns only once each task has finished.
    // Tasks of one batch must not wait on each other. A Run issued from inside a task (a nested batch) executes
    // inline on that thread instead of deadlocking. If tasks throw, the batch still completes and the first exception
    // is rethrown from Run. Batches from different threads (a render thread and the game thread, say) run at the
    // same time and share the workers; each caller works on its own batch.
    class TaskPool
    {
    public:
        // Background workers run below normal priority, so frame-critical threads (the game and render threads) take
        // a core from them whenever they need one. For long work that no frame waits on, such as terrain generation.
        enum class WorkerPriority { Normal, Background };

        // workerCount 0 makes every batch run on the caller (useful for tests and single-core machines).
        explicit TaskPool(unsigned workerCount = DefaultWorkerCount(), WorkerPriority priority = WorkerPriority::Normal);
        ~TaskPool();
        TaskPool(const TaskPool &) = delete;
        TaskPool &operator=(const TaskPool &) = delete;

        // Hardware threads minus the caller, at most MaxDefaultWorkers.
        [[nodiscard]] static unsigned DefaultWorkerCount() noexcept;
        static constexpr unsigned MaxDefaultWorkers = 7;

        [[nodiscard]] unsigned WorkerCount() const noexcept;
        // Tasks that can run at once: the workers plus the caller.
        [[nodiscard]] unsigned Concurrency() const noexcept { return WorkerCount() + 1; }

        // Runs task(0) .. task(count - 1), each exactly once, in any order and on any participating thread.
        void Run(std::size_t count, const std::function<void(std::size_t)> &task);

        // Splits [0, count) into RangeCount(count, grain) contiguous ranges of nearly equal size and runs
        // task(range, begin, end) once for each. Ranges follow item order, so a caller can give each range its own
        // output and concatenate them to get the result a serial loop would produce. `grain` is the fewest items worth
        // a range of their own.
        void RunRanges(std::size_t count, std::size_t grain,
                       const std::function<void(std::size_t range, std::size_t begin, std::size_t end)> &task);
        [[nodiscard]] std::size_t RangeCount(std::size_t count, std::size_t grain) const noexcept;

        // True on a thread currently executing a task of any pool.
        [[nodiscard]] static bool InsideTask() noexcept;

        // The process-wide pool engine systems share (created on first use).
        [[nodiscard]] static TaskPool &Shared();
        // The process-wide pool for background work (created on first use): one background-priority worker per
        // hardware thread but the caller's. Its workers persist; starting threads per batch stalls the process (and
        // with a debugger attached every thread start and exit pauses all of it).
        [[nodiscard]] static TaskPool &Background();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
