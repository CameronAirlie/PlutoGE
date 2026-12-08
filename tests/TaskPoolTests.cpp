#include "PlutoGE/core/TaskPool.h"
#include <algorithm>

#include <atomic>
#include <chrono>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using PlutoGE::core::TaskPool;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    // Every index runs exactly once, whatever the worker count.
    void RunsEachTaskOnce(unsigned workers)
    {
        TaskPool pool(workers);
        for (std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{100}})
        {
            std::vector<std::atomic<int>> hits(count);
            pool.Run(count, [&](std::size_t index) { hits[index].fetch_add(1); });
            for (std::size_t index = 0; index < count; ++index)
                Require(hits[index].load() == 1, "task " + std::to_string(index) + " of " + std::to_string(count) +
                                                       " ran " + std::to_string(hits[index].load()) + " times");
        }
    }

    // Tasks of one batch overlap: a two-task barrier only completes if both run at once.
    void TasksRunConcurrently()
    {
        TaskPool pool(1);
        std::atomic<int> arrived{0};
        pool.Run(2, [&](std::size_t)
        {
            arrived.fetch_add(1);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (arrived.load() < 2)
            {
                if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("tasks did not overlap");
                std::this_thread::yield();
            }
        });
    }

    void ExceptionsReachTheCaller()
    {
        TaskPool pool(2);
        std::atomic<int> ran{0};
        bool caught = false;
        try
        {
            pool.Run(8, [&](std::size_t index)
            {
                ran.fetch_add(1);
                if (index == 3) throw std::runtime_error("task failed");
            });
        }
        catch (const std::runtime_error &error)
        {
            caught = std::string(error.what()) == "task failed";
        }
        Require(caught, "a task's exception did not reach Run's caller");
        Require(ran.load() == 8, "a failing task stopped the rest of its batch");
        // The pool stays usable.
        std::atomic<int> after{0};
        pool.Run(4, [&](std::size_t) { after.fetch_add(1); });
        Require(after.load() == 4, "the pool did not recover after an exception");
    }

    // Ranges cover every item once, in order, and never exceed the pool's concurrency.
    void RangesCoverItemsInOrder()
    {
        for (unsigned workers : {0u, 3u})
        {
            TaskPool pool(workers);
            for (std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{1000}})
                for (std::size_t grain : {std::size_t{1}, std::size_t{64}})
                {
                    const auto ranges = pool.RangeCount(count, grain);
                    Require(ranges <= pool.Concurrency() && (count == 0) == (ranges == 0), "range count");
                    std::vector<std::pair<std::size_t, std::size_t>> bounds(ranges);
                    pool.RunRanges(count, grain, [&](std::size_t range, std::size_t begin, std::size_t end)
                    {
                        bounds[range] = {begin, end};
                    });
                    std::size_t expected = 0;
                    for (const auto &[begin, end] : bounds)
                    {
                        Require(begin == expected && end > begin, "ranges must be contiguous and non-empty");
                        expected = end;
                    }
                    Require(expected == count, "ranges must cover every item");
                }
        }
    }

    // A batch from another thread runs while one is in progress (a render thread recording while the game thread
    // animates): its caller works through it rather than waiting for the first batch to finish.
    void BatchesFromThreadsOverlap()
    {
        TaskPool pool(2);
        std::atomic<bool> secondDone{false};
        std::atomic<int> firstStarted{0};
        std::thread first([&]
        {
            pool.Run(2, [&](std::size_t)
            {
                firstStarted.fetch_add(1);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!secondDone)
                {
                    if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("batches were serialized");
                    std::this_thread::yield();
                }
            });
        });
        while (firstStarted.load() == 0) std::this_thread::yield();
        std::atomic<int> ran{0};
        pool.Run(16, [&](std::size_t) { ran.fetch_add(1); });
        Require(ran.load() == 16, "the second thread's batch did not run every task");
        secondDone = true;
        first.join();
        // Both finished batches leave the pool usable.
        std::atomic<int> after{0};
        pool.Run(8, [&](std::size_t) { after.fetch_add(1); });
        Require(after.load() == 8, "the pool did not recover after overlapping batches");
    }

    void NestedRunsExecuteInline()
    {
        TaskPool pool(2);
        std::atomic<int> inner{0};
        pool.Run(3, [&](std::size_t)
        {
            Require(TaskPool::InsideTask(), "InsideTask is false inside a task");
            pool.Run(4, [&](std::size_t) { inner.fetch_add(1); });
        });
        Require(inner.load() == 12, "nested batches did not all run");
        Require(!TaskPool::InsideTask(), "InsideTask stayed true after the batch");
    }

    // Background workers run below normal priority; they still finish every batch, and the shared background pool
    // keeps one worker per hardware thread but the caller's.
    void BackgroundPoolsRunEveryTask()
    {
        TaskPool pool(3, TaskPool::WorkerPriority::Background);
        std::vector<std::atomic<int>> counts(257);
        pool.Run(counts.size(), [&](std::size_t index) { counts[index].fetch_add(1); });
        for (const auto &count : counts)
            Require(count.load() == 1, "a background pool did not run every task exactly once");

        const unsigned hardware = std::max(std::thread::hardware_concurrency(), 1u);
        Require(TaskPool::Background().WorkerCount() == hardware - 1, "background pool size");
        std::atomic<int> ran{0};
        TaskPool::Background().Run(64, [&](std::size_t) { ran.fetch_add(1); });
        Require(ran.load() == 64, "the shared background pool did not run every task");
    }
}

int main()
{
    try
    {
        for (unsigned workers : {0u, 1u, 3u})
            RunsEachTaskOnce(workers);
        TasksRunConcurrently();
        ExceptionsReachTheCaller();
        NestedRunsExecuteInline();
        RangesCoverItemsInOrder();
        BatchesFromThreadsOverlap();
        Require(TaskPool::Shared().WorkerCount() == TaskPool::DefaultWorkerCount(), "shared pool size");
        BackgroundPoolsRunEveryTask();
        std::cout << "Task pool tests passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
