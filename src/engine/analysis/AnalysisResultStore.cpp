#include "AnalysisResultStore.h"
#include <QLoggingCategory>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
Q_LOGGING_CATEGORY(analysisDiagnosticLog, "diagnostics.GraphicsEngine.Analysis", QtInfoMsg)

#include <utility>

AnalysisResultPtr AnalysisResultStore::append(AnalysisResult result)
{
    if (result.resultId.isNull())
    {
        result.resultId = QUuid::createUuid();
    }

    auto published = std::make_shared<const AnalysisResult>(std::move(result));
    m_results.push_back(published);
    if (analysisDiagnosticLog().isDebugEnabled()) {
        QJsonArray fields, statistics, vertices;
        for (const auto& field : published->source.fieldIds) fields.append(field);
        for (const auto& point : published->region.vertices) vertices.append(QJsonArray{point.x(), point.y()});
        if (published->compatibilityData) {
            for (const auto& row : published->compatibilityData->statistics)
                statistics.append(QJsonObject{{"name", row.name}, {"count", QString::number(row.count)},
                    {"minimum", row.minimum}, {"maximum", row.maximum}, {"mean", row.mean}, {"stddev", row.stddev}});
        }
        const auto& region = published->region;
        const QString mode = isMeasurementMode(published->mode) ? "Measure"
            : published->mode == AnalysisMode::Histogram ? "Histogram"
            : published->mode == AnalysisMode::ProjectionProfile ? "ProjectionProfile" : "LineProfile";
        qCDebug(analysisDiagnosticLog).noquote() << "@diagnostic " + QString::fromUtf8(QJsonDocument(QJsonObject{
            {"event", "analysis_result"}, {"fields", QJsonObject{
            {"resultId", published->resultId.toString(QUuid::WithoutBraces)}, {"mode", mode},
            {"state", static_cast<int>(published->state)}, {"errorCode", static_cast<int>(published->errorCode)},
            {"diagnostic", published->diagnostic}, {"algorithmVersion", published->algorithmVersion},
            {"sourceId", published->source.sourceId}, {"frameId", published->source.producerFrameId},
            {"generation", QString::number(published->source.generation)}, {"fields", fields},
            {"regionId", QString::number(region.id)}, {"shape", static_cast<int>(region.shape)},
            {"centerX", region.center.x()}, {"centerY", region.center.y()}, {"width", region.width},
            {"height", region.height}, {"angle", region.angle}, {"line", QJsonArray{region.line.x1(), region.line.y1(), region.line.x2(), region.line.y2()}},
            {"vertices", vertices}, {"histogramBins", published->request.bins},
            {"histogramMode", static_cast<int>(published->request.histogramBinMode)}, {"histogramWidth", published->request.histogramBinWidth},
            {"samplesTotal", QString::number(published->sampleCounts.total)},
            {"samplesValid", QString::number(published->sampleCounts.valid)},
            {"samplesInvalid", QString::number(published->sampleCounts.invalid)},
            {"countsExact", published->sampleCounts.exact}, {"statistics", statistics}}}}).toJson(QJsonDocument::Compact));
    }
    return published;
}

bool AnalysisResultStore::remove(const QUuid& resultId)
{
    for (auto it = m_results.begin(); it != m_results.end(); ++it)
    {
        if (*it != nullptr && (*it)->resultId == resultId)
        {
            m_results.erase(it);
            return true;
        }
    }
    return false;
}

int AnalysisResultStore::removeRegion(const AnalysisRegionKey& regionKey)
{
    int removed = 0;
    for (auto it = m_results.begin(); it != m_results.end();)
    {
        if (*it != nullptr && (*it)->region.key() == regionKey)
        {
            it = m_results.erase(it);
            ++removed;
        }
        else
        {
            ++it;
        }
    }
    return removed;
}

void AnalysisResultStore::clear()
{
    m_results.clear();
}

QVector<AnalysisResultPtr> AnalysisResultStore::results() const
{
    return m_results;
}

bool AnalysisResultStore::contains(const QUuid& resultId) const
{
    for (const AnalysisResultPtr& result : m_results)
    {
        if (result != nullptr && result->resultId == resultId)
        {
            return true;
        }
    }
    return false;
}

int AnalysisResultStore::size() const noexcept
{
    return m_results.size();
}
