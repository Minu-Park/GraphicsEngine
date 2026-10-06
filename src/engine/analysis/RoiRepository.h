#pragma once
#include "engine/analysis/AnalysisTypes.h"
#include <QThread>
#include <QUuid>
#include <map>
#include <memory>
#include <limits>
#include <stdexcept>

/** @brief Stores editable source geometry independently of scene items.
 * @note Mutable leases are for the owning-thread interaction/presentation implementation.
 * Consumers observe copied records; a geometry lease cannot restore a removed identity.
 */
struct RoiGeometry : AnalysisRegion {
    QPoint start;
    QPoint end;
    QString name;
};

/** @brief Copies a repository-lifetime identity, geometry and query-observed revision. */
struct RoiRecord {
    QString id;
    quint64 revision = 0;
    AnalysisRegion region;
    QString name;
};
/** @brief Classifies ROI command refusal before scene/model effects. */
enum class RoiError { None, InvalidArgument, NotFound, Conflict, Unsupported, Busy };
/** @brief Copies the outcome of one geometry command without exposing mutable storage. */
struct RoiResult { RoiError error = RoiError::None; std::optional<RoiRecord> record; };

/** @brief Owns source-local ROI geometry and lifetime identities without widgets or SDK data.
 * @note Owning-thread only. Revisions count observed geometry/name changes, not mouse events.
 * Clearing never reuses local ids; a new repository has a fresh external identity namespace.
 */
class RoiRepository final {
public:
    /** @brief Creates a fresh geometry namespace on the calling thread. */
    RoiRepository() : _owner(QThread::currentThread()), _instance(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}
    /** @brief Creates owning geometry storage for an existing interaction controller. */
    std::shared_ptr<RoiGeometry> create(AnalysisRegionShape shape) {
        assertThread();
        if (_nextId == std::numeric_limits<quint64>::max()) throw std::overflow_error("ROI identity space exhausted.");
        auto geometry = std::make_shared<RoiGeometry>(); geometry->id = _nextId++; geometry->shape = shape;
        _entries.emplace(geometry->id, Entry{geometry}); return geometry;
    }
    /** @brief Removes exactly one identity without deleting immutable analysis results. */
    bool remove(quint64 localId) { assertThread(); return _entries.erase(localId) != 0; }
    /** @brief Removes all geometry identities while preserving the increasing id allocator. */
    void clear() { assertThread(); _entries.clear(); }
    /** @brief Copies current records in creation order without retaining mutable geometry. */
    QVector<RoiRecord> records() {
        assertThread(); QVector<RoiRecord> result; result.reserve(static_cast<qsizetype>(_entries.size()));
        for (auto& [id, entry] : _entries) result.append(observe(id, entry));
        return result;
    }
    /** @brief Reads one local identity; a removed or foreign identity has no record. */
    std::optional<RoiRecord> read(quint64 localId) {
        assertThread(); const auto found = _entries.find(localId);
        return found == _entries.end() ? std::optional<RoiRecord>{} : observe(localId, found->second);
    }
    /** @brief Returns the fresh namespace used to qualify external ROI identities. */
    QString instanceId() const { assertThread(); return _instance; }
private:
    struct Entry { std::shared_ptr<RoiGeometry> geometry; std::optional<RoiRecord> observed; };
    void assertThread() const { Q_ASSERT(QThread::currentThread() == _owner); }
    static bool equal(const AnalysisRegion& left, const AnalysisRegion& right) {
        return left.id == right.id && left.shape == right.shape && left.line == right.line && left.center == right.center
            && left.width == right.width && left.height == right.height && left.angle == right.angle
            && left.vertices == right.vertices && left.sourceId == right.sourceId;
    }
    RoiRecord observe(quint64 id, Entry& entry) {
        AnalysisRegion copied = *entry.geometry;
        if (copied.shape == AnalysisRegionShape::Line) copied.line = QLine(entry.geometry->start, entry.geometry->end);
        if (!entry.observed || !equal(entry.observed->region, copied) || entry.observed->name != entry.geometry->name) {
            if (_nextRevision == std::numeric_limits<quint64>::max()) throw std::overflow_error("ROI revision space exhausted.");
            entry.observed = RoiRecord{_instance + ":" + QString::number(id), _nextRevision++, std::move(copied), entry.geometry->name};
        }
        return *entry.observed;
    }
    QThread* _owner;
    QString _instance;
    quint64 _nextId = 1, _nextRevision = 1;
    std::map<quint64, Entry> _entries;
};
