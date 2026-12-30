#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include "data/GraphicsResourceHandle.h"
#include "graphics/data/MeasurementIdentity.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * @brief Which field of a Range is shown or measured.
 *
 * A scalar field is chosen by its name, so the choice stays the same from frame to frame wherever the field is in the
 * list. A frame can lack the chosen field.
 */
class RangeFrameChannel final
{
public:
    enum Kind : std::uint8_t
    {
        /** Height or distance. */
        Range,
        Intensity,
        /** The producer's quality value of each sample. */
        Confidence,
        /** One of RangeFrame::scalarFields. */
        Scalar
    };

    /** For Scalar use scalar(), which has the name. */
    RangeFrameChannel(const Kind kind = Range) noexcept
        : m_kind(kind)
    {
    }
    [[nodiscard]] static RangeFrameChannel scalar(std::string name)
    {
        RangeFrameChannel channel(Scalar);
        channel.m_name = std::move(name);
        return channel;
    }

    [[nodiscard]] Kind kind() const noexcept { return m_kind; }
    /** The name of the scalar field, and empty for the other kinds. */
    [[nodiscard]] const std::string& name() const noexcept { return m_name; }

    /** The text for programs and files: `range`, `intensity`, `confidence` or `scalar:` with the name. */
    [[nodiscard]] std::string text() const
    {
        switch (m_kind)
        {
        case Range: return "range";
        case Intensity: return "intensity";
        case Confidence: return "confidence";
        case Scalar: break;
        }
        return std::string(kScalarPrefix) + m_name;
    }
    /** The channel of a text(), or nothing for any other text. */
    [[nodiscard]] static std::optional<RangeFrameChannel> fromText(const std::string_view text)
    {
        for (const Kind kind : {Range, Intensity, Confidence})
            if (RangeFrameChannel(kind).text() == text) return RangeFrameChannel(kind);
        if (text.size() <= kScalarPrefix.size() || text.substr(0U, kScalarPrefix.size()) != kScalarPrefix) return std::nullopt;
        return scalar(std::string(text.substr(kScalarPrefix.size())));
    }

    [[nodiscard]] friend bool operator==(const RangeFrameChannel& a, const RangeFrameChannel& b) noexcept
    {
        return a.m_kind == b.m_kind && a.m_name == b.m_name;
    }
    [[nodiscard]] friend bool operator!=(const RangeFrameChannel& a, const RangeFrameChannel& b) noexcept { return !(a == b); }
    [[nodiscard]] friend bool operator==(const RangeFrameChannel& a, const Kind b) noexcept { return a.m_kind == b; }
    [[nodiscard]] friend bool operator!=(const RangeFrameChannel& a, const Kind b) noexcept { return a.m_kind != b; }

private:
    static constexpr std::string_view kScalarPrefix = "scalar:";

    Kind m_kind;
    std::string m_name;
};

/** The scalar field with this name, or null. */
[[nodiscard]] inline const ScalarField* rangeFrameScalarField(const RangeFrame& frame, const std::string_view name) noexcept
{
    const auto found = std::find_if(frame.scalarFields.begin(), frame.scalarFields.end(),
                                    [name](const ScalarField& field) { return field.name == name; });
    return found != frame.scalarFields.end() ? &*found : nullptr;
}

/** The samples of a channel, or null if the Range does not have them. */
[[nodiscard]] inline const GraphicsField* rangeFrameField(const RangeFrame& frame, const RangeFrameChannel& channel) noexcept
{
    const GraphicsField* field = &frame.z;
    if (channel == RangeFrameChannel::Intensity) field = &frame.intensity;
    else if (channel == RangeFrameChannel::Confidence) field = &frame.confidence;
    else if (channel == RangeFrameChannel::Scalar)
    {
        const ScalarField* const scalar = rangeFrameScalarField(frame, channel.name());
        field = scalar != nullptr ? &scalar->values : nullptr;
    }
    return field != nullptr && *field ? field : nullptr;
}

/** The name of a scalar field for people. */
[[nodiscard]] inline const std::string& scalarFieldLabel(const ScalarField& field) noexcept
{
    return field.descriptor.displayName.empty() ? field.name : field.descriptor.displayName;
}

/**
 * The description of a channel. It always has an id and a name to show, also if the producer gave none or the Range does
 * not have the channel. What the producer left open about the stored samples comes from the samples themselves.
 */
[[nodiscard]] inline MeasurementFieldIdentity rangeFrameDescriptor(const GraphicsRangeHandle& range,
                                                                   const RangeFrameChannel& channel)
{
    MeasurementFieldIdentity descriptor;
    const char* name = "Range";
    switch (channel.kind())
    {
    case RangeFrameChannel::Range:
        descriptor = range->rangeField;
        break;
    case RangeFrameChannel::Intensity:
        descriptor = range->intensityField;
        name = "Intensity";
        break;
    case RangeFrameChannel::Confidence:
        descriptor = range->confidenceField;
        name = "Confidence";
        break;
    case RangeFrameChannel::Scalar:
        if (const ScalarField* const scalar = rangeFrameScalarField(*range, channel.name())) descriptor = scalar->descriptor;
        name = channel.name().c_str();
        break;
    }
    const GraphicsField* const field = rangeFrameField(*range, channel);
    descriptor.calibrated = field != nullptr && (field->scale != 1.0 || field->offset != 0.0);
    if (!descriptor.isValid())
    {
        if (descriptor.id.empty()) descriptor.id = channel.text();
        descriptor.displayName = name;
        descriptor.sampleKind = MeasurementSampleKind::GridSample;
        if (descriptor.calibrated) descriptor.domain = MeasurementValueDomain::Calibrated;
    }
    if (field != nullptr)
    {
        const GraphicsChannel stored = range.frame().read(field->samples).channel();
        descriptor.numberType = stored.type;
        if (descriptor.bitsPerSample == 0U) descriptor.bitsPerSample = stored.bits;
    }
    return descriptor;
}

/** `wanted` as a name for one more scalar field of a Range, with `_` at the end if the Range cannot have it. */
[[nodiscard]] inline std::string rangeScalarFieldName(const RangeFrame& frame, std::string wanted)
{
    if (wanted.empty()) wanted = "ScalarField";
    while (graphics_frame_detail::isRangeFieldName(wanted) || rangeFrameScalarField(frame, wanted) != nullptr) wanted += '_';
    return wanted;
}

[[nodiscard]] inline bool rangeFrameHasChannel(const RangeFrame& frame, const RangeFrameChannel& channel) noexcept
{
    return frame.isValid() && rangeFrameField(frame, channel) != nullptr;
}

/** Whether both have the same channels in the same order and show the same names for them. */
[[nodiscard]] inline bool rangeFrameHaveSameChannels(const RangeFrame& a, const RangeFrame& b) noexcept
{
    return static_cast<bool>(a.intensity) == static_cast<bool>(b.intensity)
        && static_cast<bool>(a.confidence) == static_cast<bool>(b.confidence)
        && std::equal(a.scalarFields.begin(), a.scalarFields.end(), b.scalarFields.begin(), b.scalarFields.end(),
                      [](const ScalarField& left, const ScalarField& right) {
                          return left.name == right.name && scalarFieldLabel(left) == scalarFieldLabel(right);
                      });
}

/** The channels that a Range has, in the order in which a list shows them. */
[[nodiscard]] inline std::vector<RangeFrameChannel> rangeFrameChannels(const RangeFrame& frame)
{
    std::vector<RangeFrameChannel> channels;
    if (!frame.isValid()) return channels;
    for (const auto kind : {RangeFrameChannel::Range, RangeFrameChannel::Intensity, RangeFrameChannel::Confidence})
        if (rangeFrameField(frame, kind) != nullptr) channels.emplace_back(kind);
    for (const ScalarField& field : frame.scalarFields) channels.push_back(RangeFrameChannel::scalar(field.name));
    return channels;
}
