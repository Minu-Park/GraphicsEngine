#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QElapsedTimer>
#include <array>
#include <algorithm>
#include <cmath>

/** @brief Bounded, mergeable timing distribution; percentiles are bucket upper bounds. */
struct GraphicsDiagnosticTiming {
    std::array<quint64, 64> bins{};
    quint64 count = 0, totalUs = 0, maxUs = 0;
    /** @brief Adds one CPU wall duration in microseconds without allocating. */
    void add(quint64 us) {
        unsigned int bin = 0;
        for (quint64 value = us; value > 1 && bin < 63; value = (value >> 1) + (value & 1)) ++bin;
        ++bins[bin]; ++count; totalUs += us; maxUs = std::max(maxUs, us);
    }
    /** @brief Returns the log2 bucket upper bound for a quantile. */
    quint64 percentile(double fraction) const {
        if (!count) return 0;
        const auto target = static_cast<quint64>(std::ceil(count * fraction));
        quint64 cumulative = 0;
        for (unsigned int i = 0; i < bins.size(); ++i) {
            cumulative += bins[i];
            if (cumulative >= target) return quint64(1) << i;
        }
        return maxUs;
    }
    /** @brief Serializes the bounded histogram outside the frame path. */
    QJsonObject json() const {
        QJsonArray histogram;
        for (const auto bin : bins) histogram.append(QString::number(bin));
        return {{"samples", QString::number(count)}, {"meanUs", count ? double(totalUs) / count : 0},
            {"p50UpperBoundUs", QString::number(percentile(.50))},
            {"p95UpperBoundUs", QString::number(percentile(.95))},
            {"maxUs", QString::number(maxUs)}, {"log2UsHistogram", histogram}};
    }
};

