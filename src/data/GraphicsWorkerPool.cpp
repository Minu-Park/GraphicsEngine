#include "data/GraphicsWorkerPool.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace GraphicsCpu {
namespace {

// Small parts: a thread that gets a slow core, or loses it for a while, holds up little of the work, and a helper soon
// comes to the end of a part, where it can let other threads run.
constexpr std::ptrdiff_t kPartsPerThread = 16;

/** Whether this thread is inside a body. */
thread_local bool insideBody = false;

/** Establish the same body context for pooled and inline work, preserving it across nested calls and exceptions. */
class BodyContext final
{
public:
    BodyContext() noexcept : m_previous(insideBody) { insideBody = true; }
    ~BodyContext() { insideBody = m_previous; }
    BodyContext(const BodyContext&) = delete;
    BodyContext& operator=(const BodyContext&) = delete;

private:
    const bool m_previous;
};

void runInline(const std::ptrdiff_t count, const detail::PartFunction call, void* const body)
{
    const BodyContext context;
    call(body, 0, count);
}

/**
 * Lets a waiting thread run on this processor. A display that wakes up on Windows while all processors calculate waits
 * for a whole time slice otherwise. macOS runs the workers below the display (see serve()) and needs no such offer.
 */
void offerProcessor() noexcept
{
#if defined(_WIN32)
    SwitchToThread();
#endif
}

/** One runParts() call. It lives on the stack of its caller. */
struct Job
{
    std::ptrdiff_t count;
    std::ptrdiff_t part;
    detail::PartFunction call;
    void* body;
    std::atomic<std::ptrdiff_t> next{0};

    // Guarded by WorkerPool::m_mutex.
    int freeSeats = 0;
    int helpers = 0;
    std::exception_ptr failure;
    std::condition_variable helpersLeft;

    /** Calculates parts until none is left. A helper offers its processor to waiting threads after each part. */
    std::exception_ptr work(const bool helper) noexcept
    {
        std::exception_ptr caught;
        const BodyContext context;
        try
        {
            for (;;)
            {
                const auto begin = next.fetch_add(part, std::memory_order_relaxed);
                if (begin >= count) break;
                call(body, begin, std::min(count, begin + part));
                if (helper) offerProcessor();
            }
        }
        catch (...)
        {
            caught = std::current_exception();
            next.store(count, std::memory_order_relaxed);
        }
        return caught;
    }
};

class WorkerPool final
{
public:
    /**
     * The pool is never destroyed and its threads are never joined. A static destructor would have to join them, which
     * blocks forever on Windows while the library is unloaded, and code that still runs at exit could use the pool
     * after its end. Idle workers touch nothing but the pool.
     */
    static WorkerPool& instance()
    {
        static WorkerPool* const pool = new WorkerPool;
        return *pool;
    }

    [[nodiscard]] int threads() const noexcept { return m_threads; }

    void run(Job& job, const int helperLimit)
    {
        {
            const std::lock_guard lock(m_mutex);
            startWorkers();
            job.freeSeats = std::min(helperLimit, m_workers);
            m_jobs.push_back(&job);
        }
        if (helperLimit >= m_threads - 1) m_jobAdded.notify_all();
        else for (int i = 0; i < helperLimit; ++i) m_jobAdded.notify_one();

        auto failure = job.work(false);

        std::unique_lock lock(m_mutex);
        m_jobs.erase(std::find(m_jobs.begin(), m_jobs.end(), &job));
        job.helpersLeft.wait(lock, [&job] { return job.helpers == 0; });
        if (!failure) failure = std::move(job.failure);
        lock.unlock();
        if (failure) std::rethrow_exception(failure);
    }

private:
    WorkerPool()
        : m_threads(static_cast<int>(std::max(1U, std::thread::hardware_concurrency())))
    {
#if defined(_WIN32)
        // The code of the workers must stay loaded for as long as they exist.
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&insideBodyAnchor), &module);
#endif
    }

#if defined(_WIN32)
    static void insideBodyAnchor() {}
#endif

    void startWorkers()
    {
        if (m_started) return;
        m_started = true;
        m_jobs.reserve(16);
        try
        {
            for (; m_workers < m_threads - 1; ++m_workers) std::thread([this] { serve(); }).detach();
        }
        catch (const std::system_error&)
        {
            // The system gives no more threads. The calls go on with the workers there are.
        }
    }

    [[nodiscard]] Job* jobWithFewestHelpers() const noexcept
    {
        Job* chosen = nullptr;
        for (Job* const job : m_jobs)
            if (job->freeSeats > 0 && job->next.load(std::memory_order_relaxed) < job->count
                && (chosen == nullptr || job->helpers < chosen->helpers))
                chosen = job;
        return chosen;
    }

    void serve() noexcept
    {
#if defined(__APPLE__)
        // Somebody waits for every job, often the GUI thread. The default class can be moved to the efficiency cores.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
        std::unique_lock lock(m_mutex);
        for (;;)
        {
            Job* job = nullptr;
            m_jobAdded.wait(lock, [&] { return (job = jobWithFewestHelpers()) != nullptr; });
            --job->freeSeats;
            ++job->helpers;
            lock.unlock();
            auto failure = job->work(true);
            lock.lock();
            if (failure && !job->failure) job->failure = std::move(failure);
            if (--job->helpers == 0) job->helpersLeft.notify_one();
        }
    }

    const int m_threads;
    std::mutex m_mutex;
    std::condition_variable m_jobAdded;
    std::vector<Job*> m_jobs;
    int m_workers = 0;
    bool m_started = false;
};

} // namespace

int workerPoolThreads() noexcept
{
    return WorkerPool::instance().threads();
}

void detail::runParts(const std::ptrdiff_t count, const int threadLimit, const PartFunction call, void* const body)
{
    if (count <= 0) return;
    if (threadLimit == 1 || count == 1 || insideBody)
    {
        runInline(count, call, body);
        return;
    }
    WorkerPool& pool = WorkerPool::instance();
    const int allowed = threadLimit > 0 ? std::min(threadLimit, pool.threads()) : pool.threads();
    const auto threads = static_cast<int>(std::min<std::ptrdiff_t>(allowed, count));
    if (threads == 1)
    {
        runInline(count, call, body);
        return;
    }
    Job job{count, std::max<std::ptrdiff_t>(1, count / (threads * kPartsPerThread)), call, body};
    pool.run(job, threads - 1);
}

} // namespace GraphicsCpu
