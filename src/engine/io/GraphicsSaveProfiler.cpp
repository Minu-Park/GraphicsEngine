#include "GraphicsSaveProfiler.h"

#include <QMutex>
#include <QMutexLocker>

#include <utility>
#include <vector>

namespace
{
/** One active save operation on the calling thread. */
struct ActiveSession
{
    QString operation;
    QString destination;
    std::chrono::steady_clock::time_point begin;
    QVector<GraphicsSaveProfiler::Stage> stages;
};

QMutex gSinkMutex;
GraphicsSaveProfiler::Sink gSink;
thread_local std::vector<ActiveSession> gSessions;

GraphicsSaveProfiler::Sink sinkCopy()
{
    QMutexLocker locker(&gSinkMutex);
    return gSink;
}
} // namespace

namespace GraphicsSaveProfiler
{
void setSink(Sink sink)
{
    QMutexLocker locker(&gSinkMutex);
    gSink = std::move(sink);
}

bool enabled() noexcept
{
    QMutexLocker locker(&gSinkMutex);
    return static_cast<bool>(gSink);
}

void recordStage(const char* name, const qint64 nanoseconds, const qint64 bytes)
{
    if (name == nullptr || gSessions.empty())
    {
        return;
    }
    try
    {
        Stage stage;
        stage.name = QString::fromLatin1(name);
        stage.milliseconds = static_cast<double>(nanoseconds) / 1'000'000.0;
        stage.bytes = bytes;
        gSessions.back().stages.push_back(std::move(stage));
    }
    catch (...)
    {
        // Profiling must not change save behavior under allocation failure.
    }
}

Session::Session(QString operation, QString destination) : m_begin(std::chrono::steady_clock::now())
{
    if (!enabled())
    {
        return;
    }
    try
    {
        ActiveSession session;
        session.operation = std::move(operation);
        session.destination = std::move(destination);
        session.begin = m_begin;
        gSessions.push_back(std::move(session));
        m_depth = gSessions.size() - 1U;
        m_active = true;
    }
    catch (...)
    {
        m_active = false;
    }
}

Session::~Session()
{
    if (!m_active || m_depth >= gSessions.size())
    {
        return;
    }
    // Saves do not nest, so an older session must be the top entry.
    if (m_depth != gSessions.size() - 1U)
    {
        return;
    }
    ActiveSession active = std::move(gSessions.back());
    gSessions.pop_back();

    try
    {
        Report report;
        report.operation = std::move(active.operation);
        report.destination = std::move(active.destination);
        report.stages = std::move(active.stages);
        report.totalMilliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - active.begin).count();

        const Sink sink = sinkCopy();
        if (sink)
        {
            sink(report);
        }
    }
    catch (...)
    {
        // A diagnostic sink must not escape a save operation.
    }
}

void Session::setDestination(const QString& destination)
{
    if (!m_active || m_depth >= gSessions.size())
    {
        return;
    }
    try
    {
        gSessions[m_depth].destination = destination;
    }
    catch (...)
    {
        // Destination text is diagnostic only.
    }
}

StageTimer::StageTimer(const char* name) : m_name(name), m_begin(std::chrono::steady_clock::now())
{
    m_active = name != nullptr && !gSessions.empty() && enabled();
}

StageTimer::~StageTimer()
{
    if (!m_active || gSessions.empty())
    {
        return;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - m_begin).count();
    recordStage(m_name, elapsed, m_bytes);
}

void StageTimer::setBytes(const qint64 bytes) noexcept
{
    m_bytes = bytes;
}
} // namespace GraphicsSaveProfiler
