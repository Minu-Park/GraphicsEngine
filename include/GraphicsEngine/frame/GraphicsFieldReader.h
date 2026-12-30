#pragma once

/**
 * @file GraphicsFieldReader.h
 * @brief Reads the calibrated values of a field.
 */

#include "GraphicsChannelReader.h"
#include "GraphicsField.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace graphics_channel_detail
{
/** Like std::isfinite(), which is a function call for each sample with some compilers. */
[[nodiscard]] inline bool isFinite(const double value) noexcept { return value - value == 0.0; }

/**
 * `stored * scale + offset` for an integer that `double` can round. The parts that the operations round away are added
 * at the end, so that a large offset does not leave a wrong small number.
 */
[[nodiscard]] inline double calibrateExactly(const GraphicsNumber& stored, const double scale, const double offset) noexcept
{
    const double nearest = stored.toDouble();
    double rest = 0.0;
    if (const auto integer = stored.as<std::uint64_t>())
    {
        const std::uint64_t low = *integer & 0xFFFFFFFFU;
        rest = static_cast<double>(low) - (nearest - static_cast<double>(*integer - low));
    }
    else if (const auto negative = stored.as<std::int64_t>())
    {
        const std::int64_t low = *negative % 0x100000000;
        rest = static_cast<double>(low) - (nearest - static_cast<double>(*negative - low));
    }
    // Not `nearest * scale`: a compiler may join that with the sums below, whose rounding errors would then be unknown.
    const double product = std::fma(nearest, scale, 0.0);
    const double productRest = std::fma(nearest, scale, -product) + rest * scale;
    const double sum = product + offset;
    const double added = sum - product;
    const double sumRest = (product - (sum - added)) + (offset - added);
    return sum + (sumRest + productRest);
}

/** Whether a validity channel marks a sample as valid. Only a finite number other than zero does. */
[[nodiscard]] inline bool isMarkedValid(const GraphicsChannelReader& validity, const int column, const int row) noexcept
{
    const auto mark = validity.value(column, row);
    return mark && *mark != 0.0 && isFinite(*mark);
}

/** Calibrated samples; an invalid one is NaN. */
template <typename Samples>
struct CalibratedSamples
{
    Samples samples;
    double scale;
    double offset;
    /** NaN, which equals nothing, if no value is invalid. */
    double invalid;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        const double stored = samples(column, row);
        const double value = stored * scale + offset;
        return stored == invalid || !isFinite(value) ? std::numeric_limits<double>::quiet_NaN() : value;
    }
};

/** Calibrated samples with a byte for each of them that is zero for an invalid one. */
template <typename Samples>
struct MaskedSamples
{
    CalibratedSamples<Samples> values;
    GraphicsChannelView<std::uint8_t> mask;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        return mask(column, row) == 0U ? std::numeric_limits<double>::quiet_NaN() : values(column, row);
    }
};
} // namespace graphics_channel_detail

/**
 * @brief The values of one field, in the unit of the resource that holds it.
 *
 * GraphicsFrame::read() opens it. Like a GraphicsChannelReader it keeps the memory of the frame, so use it within one
 * operation and do not store it.
 */
class GraphicsFieldReader final
{
public:
    GraphicsFieldReader() noexcept = default;

    /** `field` supplies the calibration. `validity` is the reader of `field.validity`, if the field has one. */
    GraphicsFieldReader(GraphicsChannelReader samples, const GraphicsField& field,
                        std::optional<GraphicsChannelReader> validity = std::nullopt)
        : m_samples(std::move(samples))
        , m_validity(std::move(validity))
        , m_scale(field.scale)
        , m_offset(field.offset)
        , m_invalid(invalidDouble(field.invalidValue))
        , m_problem(m_samples.problem())
    {
        if (m_problem != nullptr) return;
        if (m_samples.hasWideIntegers())
        {
            m_wideInvalid = field.invalidValue;
            m_calibratesExactly = m_scale != 1.0 || m_offset != 0.0;
        }
        if (!std::isfinite(m_scale) || !std::isfinite(m_offset)) m_problem = "the scale and the offset must be finite";
        else if (static_cast<bool>(field.validity) != m_validity.has_value()) m_problem = "the validity channel was not opened";
        else if (!m_validity) return;
        else if (!*m_validity) m_problem = m_validity->problem();
        else if (m_validity->width() != m_samples.width() || m_validity->height() != m_samples.height())
            m_problem = "the validity channel has another size than the samples";
        else m_mask = m_validity->view<std::uint8_t>().value_or(GraphicsChannelView<std::uint8_t>{});
    }

    /** Whether the field can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_problem == nullptr; }
    /** Why the field cannot be read, or null. */
    [[nodiscard]] const char* problem() const noexcept { return m_problem; }

    [[nodiscard]] int width() const noexcept { return m_problem == nullptr ? m_samples.width() : 0; }
    [[nodiscard]] int height() const noexcept { return m_problem == nullptr ? m_samples.height() : 0; }

    /** The channel itself, for its type and for stored values whether they are valid or not. */
    [[nodiscard]] const GraphicsChannelReader& samples() const noexcept { return m_samples; }

    /**
     * The value as the producer stored it. Nothing for a missing sample; an invalid one keeps its value.
     * GraphicsChannelReader::value() explains integers of more than 53 bits.
     */
    [[nodiscard]] std::optional<double> value(const int column, const int row) const noexcept
    {
        return m_problem == nullptr ? m_samples.value(column, row) : std::nullopt;
    }

    /**
     * The calibrated value. Nothing for an invalid or missing sample. An integer of more than 53 bits is calibrated
     * before it is rounded, so the difference to a large offset is right.
     */
    [[nodiscard]] std::optional<double> physical(const int column, const int row) const noexcept
    {
        const auto stored = value(column, row);
        if (!stored || (m_wideInvalid ? m_samples.exactValue(column, row) == m_wideInvalid : *stored == m_invalid))
            return std::nullopt;
        if (m_mask.data != nullptr)
        {
            if (m_mask(column, row) == 0U) return std::nullopt;
        }
        else if (m_validity && !graphics_channel_detail::isMarkedValid(*m_validity, column, row)) return std::nullopt;
        const double calibrated = m_calibratesExactly
            ? graphics_channel_detail::calibrateExactly(*m_samples.exactValue(column, row), m_scale, m_offset)
            : *stored * m_scale + m_offset;
        return graphics_channel_detail::isFinite(calibrated) ? std::optional<double>(calibrated) : std::nullopt;
    }

    /**
     * @brief Calls `body` once with a function `values(column, row)` that returns the calibrated value as a double.
     *
     * An invalid or missing sample is NaN. The rules of GraphicsChannelReader::visit() apply.
     */
    template <typename Body>
    void visit(Body&& body) const
    {
        if (m_problem != nullptr) return;
        if (!hasLoop())
        {
            body([this](const int column, const int row) noexcept {
                return physical(column, row).value_or(std::numeric_limits<double>::quiet_NaN());
            });
            return;
        }
        m_samples.visit([&](const auto& samples) { calibrate(samples, body); });
    }

    /**
     * Like visit(), for a large `body`: it is compiled only for samples that the memory holds as numbers of the types T,
     * and once for every other kind of storage, whose samples are read one by one.
     */
    template <typename... T, typename Body>
    void visitAs(Body&& body) const
    {
        if (m_problem != nullptr) return;
        const auto tryType = [&](auto zero) {
            const auto samples = m_samples.view<decltype(zero)>();
            if (samples) calibrate(*samples, body);
            return samples.has_value();
        };
        if (hasLoop() && (tryType(T{}) || ...)) return;
        body([this](const int column, const int row) noexcept {
            return physical(column, row).value_or(std::numeric_limits<double>::quiet_NaN());
        });
    }

private:
    /** The invalid value for a comparison with samples that `double` holds: NaN, which equals nothing, if there is none. */
    [[nodiscard]] static double invalidDouble(const std::optional<GraphicsNumber>& invalid) noexcept
    {
        const auto value = invalid ? invalid->as<double>() : std::nullopt;
        return value.value_or(std::numeric_limits<double>::quiet_NaN());
    }

    /**
     * Whether CalibratedSamples can read the field. Validity that is not one byte for each sample, and an invalid value
     * or a calibration of integers that `double` rounds, are rare and are examined sample by sample.
     */
    [[nodiscard]] bool hasLoop() const noexcept
    {
        return (!m_validity || m_mask.data != nullptr) && !m_wideInvalid && !m_calibratesExactly;
    }

    template <typename Samples, typename Body>
    void calibrate(const Samples& samples, Body& body) const
    {
        using namespace graphics_channel_detail;
        const CalibratedSamples<Samples> values{samples, m_scale, m_offset, m_invalid};
        if (m_mask.data != nullptr) body(MaskedSamples<Samples>{values, m_mask});
        else body(values);
    }

    GraphicsChannelReader m_samples;
    std::optional<GraphicsChannelReader> m_validity;
    /** The validity directly, if it is one byte for each sample. */
    GraphicsChannelView<std::uint8_t> m_mask;
    double m_scale = 1.0;
    double m_offset = 0.0;
    double m_invalid = std::numeric_limits<double>::quiet_NaN();
    /** The invalid value if the samples are integers that `double` can round. */
    std::optional<GraphicsNumber> m_wideInvalid;
    /** Whether the samples are such integers and have a scale or an offset. */
    bool m_calibratesExactly = false;
    const char* m_problem = "no field was opened";
};
