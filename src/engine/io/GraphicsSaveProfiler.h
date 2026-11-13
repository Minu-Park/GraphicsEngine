#pragma once

/**
 * @file GraphicsSaveProfiler.h
 * @brief Opt-in stage timing for save entry points and file writers.
 */

#include <QtGlobal>

#include <QString>
#include <QVector>

#include <chrono>
#include <cstddef>
#include <functional>

namespace GraphicsSaveProfiler
{
/** One measured save stage. `bytes` is -1 when the stage has no byte count. */
struct Stage
{
    QString name;
    double milliseconds = 0.0;
    qint64 bytes = -1;
};

/** Completed timing for one save operation. */
struct Report
{
    QString operation;
    QString destination;
    double totalMilliseconds = 0.0;
    QVector<Stage> stages;
};

/** Receives a report when its session ends. An empty sink disables profiling. */
using Sink = std::function<void(const Report&)>;

/**
 * @brief Installs the process-wide report sink.
 * @details The sink is copied under a lock and called outside it. Pass an empty
 *          sink to disable collection. Collection is off by default.
 */
void setSink(Sink sink);

/** Returns true when a sink is installed. */
[[nodiscard]] bool enabled() noexcept;

/** Records an already measured interval into the active session. */
void recordStage(const char* name, qint64 nanoseconds, qint64 bytes = -1);

/**
 * @brief One top-level save operation.
 * @details Stage timers created while this session is active attach to it. The
 *          report is delivered when the outermost active session ends.
 */
class Session final
{
public:
    explicit Session(QString operation, QString destination = {});
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /** Sets or replaces the destination after the Save dialog resolves it. */
    void setDestination(const QString& destination);

private:
    bool m_active = false;
    std::size_t m_depth = 0;
    std::chrono::steady_clock::time_point m_begin;
};

/** RAII timer for one stage; inert when profiling is disabled. */
class StageTimer final
{
public:
    explicit StageTimer(const char* name);
    ~StageTimer();
    StageTimer(const StageTimer&) = delete;
    StageTimer& operator=(const StageTimer&) = delete;

    void setBytes(qint64 bytes) noexcept;

private:
    const char* m_name = nullptr;
    qint64 m_bytes = -1;
    bool m_active = false;
    std::chrono::steady_clock::time_point m_begin;
};
} // namespace GraphicsSaveProfiler
