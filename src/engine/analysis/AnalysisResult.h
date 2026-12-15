#pragma once

/**
 * @file AnalysisResult.h
 * @brief Defines immutable analysis-result state and source provenance.
 */

#include "engine/GraphicsViewerTypes.h"
#include "engine/analysis/AnalysisTypes.h"


#include <QDateTime>
#include <QString>
#include <QUuid>
#include <QVector>

#include <cstdint>
#include <memory>
#include <optional>

enum class AnalysisResultState
{
    Ready,
    Empty,
    Error,
    Cancelled
};

enum class AnalysisErrorCode
{
    None,
    EmptySource,
    NoValidSamples,
    InvalidRequest,
    UnsupportedSource,
    CalculationFailed,
    Cancelled
};

/**
 * @brief Counts the source samples considered by one analysis operation.
 *
 * @note exact=false means source observation counts are unavailable. Rendered
 *       series are not used to infer source observations.
 */
struct AnalysisSampleCounts
{
    std::uint64_t total = 0;
    std::uint64_t valid = 0;
    std::uint64_t invalid = 0;
    std::uint64_t excluded = 0;
    std::uint64_t saturated = 0;
    bool exact = false;
};

/**
 * @brief Identifies the source snapshot used for a result.
 *
 * The generation is owned by the GraphicsEngine ingress and changes whenever
 * an accepted source payload is replaced. It prevents a result from being
 * mistaken for a measurement of a later live frame.
 */
struct AnalysisSourceIdentity
{
    QString sourceId;
    /** Opaque retained-input and resource identities; empty for unqualified current-source requests. */
    QString inputId;
    QString resourceId;
    /** Accepted payload kind used by the result. */
    AnalysisSourceKind kind = AnalysisSourceKind::Image;
    /** RangeFrame field used by the result, when applicable. */
    std::optional<RangeFrameChannel> rangeChannel;
    /** Ordered field descriptor IDs represented by the result payload. */
    QVector<QString> fieldIds;
    std::uint64_t generation = 0;
    QString producerFrameId;
    QDateTime capturedAtUtc;
    QString sourceFormat;
    /** Owning live viewer source binding; empty for viewer-free or captured-snapshot calculations. */
    std::optional<GraphicsSourceBinding> sourceBinding;
};

/**
 * @brief Published analysis output with explicit lifecycle state.
 *
 * Once wrapped in a shared_ptr<const AnalysisResult>, the result and its
 * source metadata are not mutated. The dataset is the single payload shared by
 * plot, Measure table, result retention and external query consumers.
 */
struct AnalysisResult
{
    QUuid resultId;
    std::optional<QUuid> parentResultId;
    AnalysisResultState state = AnalysisResultState::Ready;
    AnalysisErrorCode errorCode = AnalysisErrorCode::None;
    AnalysisMode mode = AnalysisMode::LineProfile;
    /** Request metadata required to reproduce an analysis from the source snapshot. */
    AnalysisRequest request;
    AnalysisRegion region;
    QString title;
    QString diagnostic;
    QString algorithmVersion;
    AnalysisSourceIdentity source;
    AnalysisSampleCounts sampleCounts;
    std::shared_ptr<const AnalysisDataset> dataset;

    /**
     * @brief Returns whether the result may be rendered as a completed analysis.
     * @return true only for a Ready result with compatibility data.
     */
    [[nodiscard]] bool isReady() const noexcept
    {
        return state == AnalysisResultState::Ready && dataset != nullptr;
    }
};

using AnalysisResultPtr = std::shared_ptr<const AnalysisResult>;
