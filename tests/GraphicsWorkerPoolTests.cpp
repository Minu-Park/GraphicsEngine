#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsWorkerPool.h"

#include "TestHangLimit.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <ctime>
#endif

namespace {

using GraphicsCpu::parallelParts;
using GraphicsCpu::parallelRows;

/** Processor time that all threads of this process have used, in seconds. */
double processorSeconds()
{
#if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{};
    assert(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user));
    const auto seconds = [](const FILETIME& time) {
        return ((static_cast<unsigned long long>(time.dwHighDateTime) << 32U) | time.dwLowDateTime) * 1e-7;
    };
    return seconds(kernel) + seconds(user);
#else
    return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
#endif
}

void visitsEveryRowOnce()
{
    for (const int threads : {0, 1, 2, 3, 1000})
        for (const int rows : {0, 1, 2, 3, 7, 97, 4096})
        {
            std::vector<std::atomic<int>> visits(static_cast<std::size_t>(rows));
            parallelRows(rows, threads, [&](const int row) { ++visits[static_cast<std::size_t>(row)]; });
            assert(std::all_of(visits.begin(), visits.end(), [](const auto& count) { return count == 1; }));
        }
}

/** Two parts wait for each other, so the call can only return if two threads run them at the same time. */
void workersHelpTheCaller()
{
    if (GraphicsCpu::workerPoolThreads() < 2) return;
    std::mutex mutex;
    std::condition_variable arrived;
    int inside = 0;
    parallelRows(2, 0, [&](int) {
        std::unique_lock lock(mutex);
        ++inside;
        arrived.notify_all();
        const bool met = arrived.wait_for(lock, graphics_test::hangLimit, [&] { return inside == 2; });
        assert(met);
    });
}

void staysWithinTheThreadLimit()
{
    for (const int limit : {1, 2, 3})
    {
        std::atomic<int> inside{0};
        std::atomic<int> most{0};
        parallelRows(200, limit, [&](int) {
            const int now = ++inside;
            int known = most;
            while (known < now && !most.compare_exchange_weak(known, now)) {}
            std::this_thread::yield();
            --inside;
        });
        assert(most >= 1 && most <= limit);
    }
}

void aCallInsideABodyStaysOnItsThread()
{
    for (const auto& [outerRows, outerLimit] : {std::pair{64, 0}, std::pair{1, 0}, std::pair{64, 1}})
    {
        std::atomic<int> total{0};
        parallelRows(outerRows, outerLimit, [&](int) {
            const auto thread = std::this_thread::get_id();
            parallelRows(64, 0, [&](int) {
                assert(std::this_thread::get_id() == thread);
                ++total;
                // Give any wrongly enlisted worker an opportunity to run; no timing verdict.
                std::this_thread::yield();
            });
        });
        assert(total == outerRows * 64);
        workersHelpTheCaller(); // leaving the body must not leave the independent caller in serial mode
    }
}

void nestedExceptionsKeepAndRestoreTheBodyContext()
{
    for (const auto& [outerRows, outerLimit] : {std::pair{64, 0}, std::pair{1, 0}, std::pair{64, 1}})
    {
        bool outerCaught = false;
        std::atomic<int> innerCaught{0};
        try
        {
            parallelRows(outerRows, outerLimit, [&](int) {
                const auto thread = std::this_thread::get_id();
                try
                {
                    parallelRows(64, 0, [&](int) {
                        assert(std::this_thread::get_id() == thread);
                        throw std::runtime_error("inner");
                    });
                    assert(false);
                }
                catch (const std::runtime_error& failure)
                {
                    assert(std::string_view(failure.what()) == "inner");
                    ++innerCaught;
                }
                // Catching the inner exception must not make the enclosing body an independent caller.
                int visited = 0;
                parallelRows(64, 0, [&](int) {
                    assert(std::this_thread::get_id() == thread);
                    ++visited;
                    std::this_thread::yield();
                });
                assert(visited == 64);
                throw std::runtime_error("outer");
            });
        }
        catch (const std::runtime_error& failure)
        {
            assert(std::string_view(failure.what()) == "outer");
            outerCaught = true;
        }
        assert(outerCaught && innerCaught > 0);
        // Use the same independent caller and the pool after unwinding, with a real two-thread rendezvous.
        workersHelpTheCaller();
    }
}

/** Bodies that occupy every worker do not keep another call from finishing. */
void aCallFinishesWhileAllWorkersAreBusy()
{
    const int threads = GraphicsCpu::workerPoolThreads();
    std::mutex mutex;
    std::condition_variable changed;
    bool release = false;
    int occupied = 0;
    std::thread other([&] {
        parallelRows(threads, 0, [&](int) {
            std::unique_lock lock(mutex);
            ++occupied;
            changed.notify_all();
            const bool released = changed.wait_for(lock, graphics_test::hangLimit, [&] { return release; });
            assert(released);
        });
    });
    {
        std::unique_lock lock(mutex);
        const bool busy = changed.wait_for(lock, graphics_test::hangLimit, [&] { return occupied == threads; });
        assert(busy);
    }
    std::atomic<int> rows{0};
    parallelRows(500, 0, [&](int) { ++rows; });
    assert(rows == 500);
    {
        const std::lock_guard lock(mutex);
        release = true;
    }
    changed.notify_all();
    other.join();
}

void simultaneousCallsKeepTheirOwnResults()
{
    std::vector<std::thread> callers;
    for (int caller = 0; caller < 8; ++caller)
        callers.emplace_back([caller] {
            for (int repeat = 0; repeat < 200; ++repeat)
            {
                std::vector<int> values(333, -1);
                parallelRows(333, 0, [&](const int row) { values[static_cast<std::size_t>(row)] = row + caller; });
                for (int row = 0; row < 333; ++row) assert(values[static_cast<std::size_t>(row)] == row + caller);
            }
        });
    for (auto& caller : callers) caller.join();
}

void anExceptionReachesTheCaller()
{
    for (const int threads : {0, 1})
    {
        bool caught = false;
        try
        {
            parallelRows(1000, threads, [](const int row) { if (row == 500) throw std::runtime_error("row 500"); });
        }
        catch (const std::runtime_error&)
        {
            caught = true;
        }
        assert(caught);
        std::atomic<int> rows{0};
        parallelRows(1000, threads, [&](int) { ++rows; });
        assert(rows == 1000);
    }
}

/** A worker that waits by spinning would use the whole interval. A busy computer can only lower the measured time. */
void idleWorkersUseNoProcessorTime()
{
    parallelRows(1000, 0, [](int) {});
    const double before = processorSeconds();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    assert(processorSeconds() - before < 0.25);
}

} // namespace

int main()
{
    visitsEveryRowOnce();
    workersHelpTheCaller();
    staysWithinTheThreadLimit();
    aCallInsideABodyStaysOnItsThread();
    nestedExceptionsKeepAndRestoreTheBodyContext();
    aCallFinishesWhileAllWorkersAreBusy();
    simultaneousCallsKeepTheirOwnResults();
    anExceptionReachesTheCaller();
    idleWorkersUseNoProcessorTime();
}
